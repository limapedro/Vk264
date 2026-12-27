#include "presets.hpp"
#include "encoder_backend.hpp"
#include "cavlc_codes.hpp"
#include "encode_loop.hpp"
#include "frame_source.hpp"
#include "profile.hpp"
#include "parity_sei.hpp"
#include "schedule.hpp"
#include "twopass.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

void listPresets() {
    std::cout << "{\"default\":\"" << defaultPreset.name << "\",\"presets\":[";
    const char* delimiter = "";
    for (const auto& preset : presets) {
        std::cout << delimiter << "{\"name\":\"" << preset.name << "\",\"search_radius\":" << preset.motionRadius
                  << ",\"satd_candidates\":" << preset.satdCandidates
                  << ",\"reference_frames\":" << preset.references << "}";
        delimiter = ",";
    }
    std::cout << "]}\n";
}

double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

std::uint32_t number(std::string_view s, std::uint32_t low, std::uint32_t high, const char* name) {
    std::uint32_t n = 0;
    auto parsed = std::from_chars(s.data(), s.data() + s.size(), n);
    if (parsed.ec != std::errc{} || parsed.ptr != s.data() + s.size() || n < low || n > high)
        throw std::runtime_error(std::string("Invalid ") + name + " (expected " + std::to_string(low) + "–" + std::to_string(high) + ")");
    return n;
}

double decimal(std::string_view s, double low, double high, const char* name) {
    double value = 0;
    auto parsed = std::from_chars(s.data(), s.data() + s.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != s.data() + s.size() ||
        !std::isfinite(value) || value < low || value > high)
        throw std::runtime_error(std::string("Invalid ") + name);
    return value;
}

bool envFlag(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || !value) return false;
    const bool set = value[0] != '\0';
    std::free(value);
    return set;
#else
    const char* value = std::getenv(name);
    return value && value[0] != '\0';
#endif
}

bool samePath(const fs::path& a, const fs::path& b) {
    auto first = fs::weakly_canonical(a).native();
    auto second = fs::weakly_canonical(b).native();
#ifdef _WIN32
    if (_wcsicmp(first.c_str(), second.c_str()) == 0) return true;
#else
    if (first == second) return true;
#endif
    return fs::exists(a) && fs::exists(b) && fs::equivalent(a, b);
}

// ---- Container (mp4/mov/...) input via ffmpeg/ffprobe -------------------
// Raw .yuv input stays the fast path. Container inputs are probed with
// ffprobe and decoded by ffmpeg to a temporary raw file that feeds the
// existing FrameSource unchanged; the temp file is removed on exit.
bool isContainerInput(const fs::path& path) {
    std::string ext = path.extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".mp4" || ext == ".mov" || ext == ".m4v" || ext == ".mkv" ||
           ext == ".webm" || ext == ".avi" || ext == ".ts" || ext == ".m2ts" ||
           ext == ".flv" || ext == ".wmv";
}

struct ContainerInfo {
    std::uint32_t width = 0, height = 0, fpsNum = 0, fpsDen = 1;
    std::uint64_t frames = 0; // 0 = unknown (resolved from decoded file size)
    std::string pixelFormat;
    std::uint32_t videoSignal = 0; // propagated H.264 VUI colour/range fields
};

struct TempFileGuard {
    fs::path path;
    ~TempFileGuard() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove(path, ec);
        }
    }
};

std::string quotedArg(const fs::path& path) {
    std::string out = "\"";
    for (char c : path.string()) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    return out + "\"";
}

std::string runCapture(const std::string& command, const char* tool) {
#ifdef _WIN32
    FILE* pipe = _popen(command.c_str(), "r");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    if (!pipe) throw std::runtime_error(std::string(tool) + " not found or could not be started; install ffmpeg or pass a raw .yuv file");
    std::string output;
    char buffer[4096];
    std::size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0) output.append(buffer, n);
#ifdef _WIN32
    const int status = _pclose(pipe);
#else
    const int status = pclose(pipe);
#endif
    if (status != 0) throw std::runtime_error(std::string(tool) + " failed (exit " + std::to_string(status) + "): " + command);
    return output;
}

std::uint32_t jsonUintField(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    const auto at = json.find(needle);
    if (at == std::string::npos) return 0;
    const auto colon = json.find(':', at + needle.size());
    if (colon == std::string::npos) return 0;
    std::size_t begin = colon + 1;
    while (begin < json.size() && json[begin] == ' ') ++begin;
    std::uint32_t value = 0;
    auto parsed = std::from_chars(json.data() + begin, json.data() + json.size(), value);
    return parsed.ec == std::errc{} ? value : 0;
}

std::string jsonStringField(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    const auto at = json.find(needle);
    if (at == std::string::npos) return {};
    const auto colon = json.find(':', at + needle.size());
    if (colon == std::string::npos) return {};
    const auto quote = json.find('"', colon + 1);
    if (quote == std::string::npos) return {};
    const auto end = json.find('"', quote + 1);
    if (end == std::string::npos) return {};
    return json.substr(quote + 1, end - quote - 1);
}

ContainerInfo probeContainer(const fs::path& path) {
    const std::string cmd = "ffprobe -v error -select_streams v:0 -show_entries stream=width,height,avg_frame_rate,r_frame_rate,nb_frames,pix_fmt,color_range,color_space,color_transfer,color_primaries -of json " + quotedArg(path)
#ifdef _WIN32
        + " 2>nul";
#else
        + " 2>/dev/null";
#endif
    const std::string json = runCapture(cmd, "ffprobe");
    ContainerInfo info;
    info.width = jsonUintField(json, "width");
    info.height = jsonUintField(json, "height");
    info.frames = jsonUintField(json, "nb_frames");
    info.pixelFormat = jsonStringField(json, "pix_fmt");
    auto parseRate = [&](const char* key) {
        const std::string needle = std::string("\"") + key + "\"";
        const auto at = json.find(needle);
        if (at == std::string::npos) return false;
        const auto quote = json.find('"', json.find(':', at));
        if (quote == std::string::npos) return false;
        const auto end = json.find('"', quote + 1);
        const std::string text = json.substr(quote + 1, end - quote - 1);
        const auto slash = text.find('/');
        try {
            info.fpsNum = static_cast<std::uint32_t>(std::stoul(text.substr(0, slash)));
            info.fpsDen = slash == std::string::npos ? 1u : static_cast<std::uint32_t>(std::stoul(text.substr(slash + 1)));
        } catch (...) {
            return false;
        }
        return info.fpsNum > 0 && info.fpsDen > 0;
    };
    if (!parseRate("avg_frame_rate")) parseRate("r_frame_rate");
    // ffprobe avg_frame_rate is often an unreduced frames/duration rational
    // (e.g. 107550000/1794293 for 59.94) that players reject in SPS VUI.
    // Snap to the best rational approximation with denominator <= 1001
    // (60000/1001 for 59.94) via continued fractions.
    if (info.fpsDen > 1001) {
        const double target = double(info.fpsNum) / double(info.fpsDen);
        std::uint64_t p0 = 0, p1 = 1, q0 = 1, q1 = 0;
        double x = target;
        for (int iter = 0; iter < 64; ++iter) {
            const auto a = static_cast<std::uint64_t>(x);
            const std::uint64_t p2 = a * p1 + p0;
            const std::uint64_t q2 = a * q1 + q0;
            if (q2 > 1001) break;
            p0 = p1; p1 = p2; q0 = q1; q1 = q2;
            const double frac = x - double(a);
            if (frac < 1e-12) break;
            x = 1.0 / frac;
        }
        if (q1 > 0 && p1 > 0) {
            info.fpsNum = static_cast<std::uint32_t>(p1);
            info.fpsDen = static_cast<std::uint32_t>(q1);
        }
    }
    if (!info.width || !info.height)
        throw std::runtime_error("ffprobe found no video stream in: " + path.string());
    if (info.width % 2 || info.height % 2)
        throw std::runtime_error("Container video has odd dimensions (yuv420p requires even): " +
                                 std::to_string(info.width) + "x" + std::to_string(info.height));
    // Do not let ffmpeg silently convert 10-bit, 4:2:2/4:4:4 or RGB input to
    // 8-bit 4:2:0 and then advertise it as SDR BT.709. Only the formats the
    // encoder actually consumes are accepted; the decode below is then a
    // sample-preserving rawvideo extraction.
    if (info.pixelFormat != "yuv420p" && info.pixelFormat != "yuvj420p")
        throw std::runtime_error("Container pixel format '" + info.pixelFormat +
                                 "' is not 8-bit 4:2:0 (yuv420p/yuvj420p); Vk264 does not convert "
                                 "bit depth, chroma format or colour space. Transcode to 8-bit 4:2:0 first.");
    info.videoSignal = vk264::containerVideoSignal(
        jsonStringField(json, "color_range"), jsonStringField(json, "color_space"),
        jsonStringField(json, "color_transfer"), jsonStringField(json, "color_primaries"),
        info.pixelFormat == "yuvj420p");
    return info;
}

fs::path decodeContainerToRaw(const fs::path& input, std::uint32_t wantedFrames) {
    const auto stamp = static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
    fs::path temp = fs::temp_directory_path() / ("vk264-decode-" + std::to_string(stamp) + ".yuv");
    for (int attempt = 0; fs::exists(temp) && attempt < 100; ++attempt)
        temp = fs::temp_directory_path() / ("vk264-decode-" + std::to_string(stamp) + "-" + std::to_string(attempt) + ".yuv");
    // Keep decoded samples untouched: no -pix_fmt conversion. probeContainer
    // has already restricted input to 8-bit 4:2:0, so rawvideo output has the
    // same I420 byte layout and range as the source; VUI is derived from the
    // container metadata instead of guessing a conversion.
    std::string cmd = "ffmpeg -v error -i " + quotedArg(input) + " -map 0:v:0 -fps_mode passthrough -f rawvideo";
    if (wantedFrames > 0) cmd += " -frames:v " + std::to_string(wantedFrames);
    cmd += " " + quotedArg(temp) + " -y";
    const int status = std::system(cmd.c_str());
    std::error_code ec;
    if (status != 0 || !fs::exists(temp) || fs::file_size(temp, ec) == 0)
        throw std::runtime_error("ffmpeg decode failed for: " + input.string() + " (install ffmpeg or pass a raw .yuv file)");
    return temp;
}

void usage() {
    std::cerr << "Usage: vk264 input.yuv output.h264 width height frames fps [--preset fast|medium|slow|veryslow]\n"
              << "             (container inputs mp4/mov/mkv/webm/avi/ts: width/height/frames/fps may be 0 = auto-detect via ffprobe; decoded with ffmpeg to a temp raw file)\n"
              << "             [--qp N] [--bitrate KBPS] [--satd-candidates N] [--ref N]\n"
              << "             [--gop N] [--search N] [--subpel 0|1] [--partitions 0|1] [--deblock 0|1|2]\n"
              << "             [--smooth-abr 0|1] (opt-in smoothed rate controller)\n"
              << "             [--twopass 1] (opt-in offline two-pass ABR; requires --bitrate)\n"
              << "             [--twopass-alpha X (0.3-1.0, default 1.0; lower varies QP but overshoots rate)]\n"
              << "             [--twopass-slope X] [--twopass-smooth N] [--twopass-idr-boost X] [--twopass-dither 0|1]\n"
              << "             [--p-slice-rows 1|2] [--flat-intra 0|1] [--aq 0|1] [--trellis 0|1|2] [--bframes 0|1] [--recon padded.yuv]\n"
              << "             [--colorimetry bt709|smpte170m|bt470bg|bt2020-sdr] [--range limited|full]\n"
              << "             [--backend cavlc|vulkan] (vulkan uses CABAC and its own search configuration)\n"
              << "             [--entropy cabac|cavlc] (Vulkan backend only)\n"
              << "             [--cabac 0|1] (native backend CABAC entropy; default on medium/slow/veryslow, I/P, 16x16 only)\n"
              << "             [--parity 0|1] (x264 byte-parity stream construction: SPS/PPS headers, IDR QP offset; aq bit 22)\n"
              << "             [--parity-default 0|1] (force x264-default AUD/level handling; auto for partitioned veryfast)\n"
              << "             [--timestamps] (enable GPU timestamp queries; off by default)\n"
              << "       vk264 --list-presets\n";
}
}

namespace {
// Wide argv (Windows wmain) so non-ANSI file paths survive process launch;
// narrow argv is only used for ASCII option parsing.
std::vector<std::wstring> g_wideArgv;
fs::path argvPath(int index, char** argv) {
#ifdef _WIN32
    if (index >= 0 && index < static_cast<int>(g_wideArgv.size())) return fs::path(g_wideArgv[index]);
#endif
    return fs::path(argv[index]);
}
} // namespace

static int runMain(int argc, char** argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--help") { usage(); return 0; }
    if (argc == 2 && std::string_view(argv[1]) == "--list-presets") { listPresets(); return 0; }
    bool useTimestamps = false;
    std::uint32_t trellis = 0;
    // Filter --timestamps into a private argv copy instead of rewriting the
    // caller's argv in place (which corrupts it for any embedding caller and
    // silently drops the flag's slot). Pointers stay valid: they reference
    // the original argument strings.
    std::vector<char*> filteredArgv{argv[0]};
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--timestamps") useTimestamps = true;
        else filteredArgv.push_back(argv[i]);
    }
    argv = filteredArgv.data();
    argc = static_cast<int>(filteredArgv.size());
    if (argc < 7 || (argc - 7) % 2 != 0) { usage(); return 1; }

    Preset preset = defaultPreset;
    std::uint32_t bFrames = 0;
    bool cabac = false; // native-backend CABAC entropy (aq bit 20)
    bool parityFlag = false; // x264 byte-parity stream construction (aq bit 22)
    int parityDefaultMode = -1; // -1=auto, 0=legacy AUD/level, 1=x264 default
    bool intra46Flag = false; // parity I4x4/I8x8 intra analysis enabled (aq bit 25)
    std::uint32_t paritySubme = 0; // parity x264 i_subpel_refine (aq bits 26-29)
    bool cabacExplicit = false, sliceRowsExplicit = false;
    bool useVulkanPort = false;
    bool useCavlc = false;
    bool smoothAbr = false;
    bool twoPass = false;
    // alpha=1.0 makes the plan a constant-QP allocation at the target rate.
    // Lower exponents do vary QP with complexity, but on this CAVLC I/P
    // pipeline the mixed-QP stream costs 10-17% more than the sum of the
    // per-frame fixed-QP probe predictions (12 such variants were measured
    // and rejected in docs/improvement_roadmap.md).  Keep 1.0 as the
    // rate-accurate default; lower values remain available for experiments.
    double twoPassAlpha = 1.0, twoPassIdrBoost = 1.0, twoPassSlope = 6.0;
    std::uint32_t twoPassSmooth = 0, twoPassDither = 1;
    for (int i = 7; i < argc; i += 2) {
        std::string_view option = argv[i];
        if (option == "--timestamps") continue;
        if (option == "--preset") preset = findPreset(argv[i + 1]);
        if (option == "--backend") {
            std::string_view backend = argv[i + 1];
            if (backend != "cavlc" && backend != "vulkan") throw std::runtime_error("Unknown encoder backend");
            useVulkanPort = backend == "vulkan";
        }
    }
    // Container input: probe first; positional 0 means auto-detect.
    // Copy to an ASCII temp name first: std::system/_popen go through the
    // ANSI codepage on Windows and mangle non-ANSI filenames (e.g. CJK +
    // '#' + spaces), while std::filesystem handles wide paths natively.
    const bool container = isContainerInput(argvPath(1, argv));
    ContainerInfo cinfo;
    TempFileGuard tempGuard;
    TempFileGuard inputCopyGuard;
    fs::path containerPath = argvPath(1, argv);
    if (container) {
        const auto stamp = static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
        inputCopyGuard.path = fs::temp_directory_path() /
            ("vk264-input-" + std::to_string(stamp) + containerPath.extension().string());
        std::error_code ec;
        fs::copy_file(containerPath, inputCopyGuard.path, fs::copy_options::none, ec);
        if (ec) throw std::runtime_error("Could not copy container input to temp file: " + containerPath.string());
        containerPath = inputCopyGuard.path;
        cinfo = probeContainer(containerPath);
    }
    auto dimOrProbed = [&](const char* token, std::uint32_t probed, const char* name) {
        if (std::string_view(token) == "0") return probed;
        const auto value = number(token, 2, maxFrameDimension, name);
        if (container && value != probed)
            throw std::runtime_error(std::string(name) + " does not match container stream (" +
                                     std::to_string(probed) + "); pass 0 to auto-detect");
        return value;
    };
    auto width = dimOrProbed(argv[3], cinfo.width, "width");
    auto height = dimOrProbed(argv[4], cinfo.height, "height");
    std::uint32_t frameCount = 0;
    const bool frameCountAuto = container && std::string_view(argv[5]) == "0";
    if (!frameCountAuto) frameCount = number(argv[5], 1, 1000000, "frame count");
    else frameCount = static_cast<std::uint32_t>(std::min<std::uint64_t>(cinfo.frames, 1000000));
    std::string_view frameRate = argv[6];
    std::uint32_t numerator = 0, denominator = 1;
    if (container && frameRate == "0") {
        if (!cinfo.fpsNum) throw std::runtime_error("Could not determine container frame rate; pass fps explicitly");
        numerator = cinfo.fpsNum;
        denominator = cinfo.fpsDen;
    } else {
        auto slash = frameRate.find('/');
        numerator = number(frameRate.substr(0, slash), 1, 0xffffffffu, "frame-rate numerator");
        denominator = slash == std::string_view::npos ? 1u :
            number(frameRate.substr(slash + 1), 1, 0xffffffffu, "frame-rate denominator");
    }
    auto config = makeFrameConfig(width, height, numerator, denominator, preset);
    // Inherit the container's colour metadata (x264 does the same for
    // non-raw inputs); explicit --colorimetry/--range options below override
    // only the fields they name.
    if (container) config.videoSignal = cinfo.videoSignal;
    fs::path reconPath;
    for (int i = 7; i < argc; i += 2) {
        std::string_view option = argv[i];
        if (useVulkanPort && (option == "--preset" || option == "--search" || option == "--satd-candidates" ||
            option == "--ref" || option == "--subpel" || option == "--partitions" || option == "--deblock" ||
            option == "--flat-intra" || option == "--aq" || option == "--p-slice-rows" ||
            option == "--bframes" || option == "--smooth-abr" || option == "--twopass" || option == "--twopass-alpha" ||
            option == "--twopass-slope" || option == "--twopass-smooth" || option == "--twopass-idr-boost" ||
            option == "--twopass-dither" || option == "--cabac" || option == "--parity" ||
            option == "--parity-default" || option == "--intra46" || option == "--psubme"))
            throw std::runtime_error("The Vulkan port does not support " + std::string(option));
        if (option == "--preset" || option == "--backend") continue;
        if (option == "--entropy") {
            const std::string_view entropy = argv[i + 1];
            if (!useVulkanPort || (entropy != "cabac" && entropy != "cavlc"))
                throw std::runtime_error("--entropy requires the Vulkan backend and cabac or cavlc");
            useCavlc = entropy == "cavlc";
            continue;
        }
        if (option == "--qp")
            config.initialQp = number(argv[i + 1], 0, 51, "QP");
        else if (option == "--gop") config.gop = number(argv[i + 1], 1, 65536, "GOP length");
        else if (option == "--search") config.motionRadius = number(argv[i + 1], 0, 32, "motion search radius");
        else if (option == "--satd-candidates") config.satdCandidates = number(argv[i + 1], 0, 8, "SATD candidate count");
        else if (option == "--ref") config.references = number(argv[i + 1], 1, 16, "reference picture count");
        else if (option == "--subpel") config.subpel = number(argv[i + 1], 0, 1, "subpixel refinement flag");
        else if (option == "--partitions") config.partitions = number(argv[i + 1], 0, 1, "8x8 partition flag");
        else if (option == "--deblock") config.deblock = number(argv[i + 1], 0, 2, "deblocking mode");
        else if (option == "--bframes") bFrames = number(argv[i + 1], 0, 1, "B frames between anchors");
        else if (option == "--flat-intra") config.flatIntra = number(argv[i + 1], 0, 1, "flat intra flag");
        else if (option == "--aq") config.aq = number(argv[i + 1], 0, 1, "adaptive quantization flag");
        else if (option == "--cabac") { cabac = number(argv[i + 1], 0, 1, "CABAC entropy flag") != 0u; cabacExplicit = true; }
        else if (option == "--parity") { parityFlag = number(argv[i + 1], 0, 1, "parity flag") != 0u; }
        else if (option == "--parity-default") { parityDefaultMode = int(number(argv[i + 1], 0, 1, "parity default-stream flag")); }
        else if (option == "--intra46") { intra46Flag = number(argv[i + 1], 0, 1, "parity I4x4/I8x8 flag") != 0u; }
        else if (option == "--psubme") { paritySubme = number(argv[i + 1], 0, 15, "parity subme") & 15u; }
        else if (option == "--smooth-abr") smoothAbr = number(argv[i + 1], 0, 1, "smoothed ABR flag") != 0u;
        else if (option == "--twopass") twoPass = number(argv[i + 1], 0, 1, "two-pass flag") != 0u;
        else if (option == "--twopass-alpha") twoPassAlpha = decimal(argv[i + 1], 0.3, 1.0, "two-pass qcomp exponent");
        else if (option == "--twopass-slope") twoPassSlope = decimal(argv[i + 1], 4.0, 12.0, "two-pass QP per bit doubling");
        else if (option == "--twopass-smooth") twoPassSmooth = number(argv[i + 1], 0, 12, "two-pass QP smoothing step");
        else if (option == "--twopass-dither") twoPassDither = number(argv[i + 1], 0, 1, "two-pass QP dither flag");
        else if (option == "--twopass-idr-boost") twoPassIdrBoost = decimal(argv[i + 1], 1.0, 2.0, "two-pass IDR boost");
        else if (option == "--p-slice-rows") { config.sliceRows = number(argv[i + 1], 1, 4, "P-slice row count"); sliceRowsExplicit = true; }
        else if (option == "--trellis") trellis = number(argv[i + 1], 0, 2, "trellis quantization");
        else if (option == "--bitrate") config.targetBits = bitsPerFrame(config, number(argv[i + 1], 1, 50000, "bitrate"));
        else if (option == "--colorimetry") {
            std::string_view value = argv[i + 1];
            std::uint32_t color;
            if (value == "bt709") color = colorSignal(1, 1, 1);
            else if (value == "smpte170m") color = colorSignal(6, 6, 6);
            else if (value == "bt470bg") color = colorSignal(5, 5, 5);
            // BT.2020 primaries/matrix with the BT.709 SDR transfer curve for
            // this 8-bit encoder (transfer 14 is 10-bit BT.2020, not SDR).
            else if (value == "bt2020-sdr") color = colorSignal(9, 1, 9);
            else throw std::runtime_error("Unknown colorimetry");
            config.videoSignal = color | (config.videoSignal & 1u);
        } else if (option == "--range") {
            std::string_view value = argv[i + 1];
            if (value != "limited" && value != "full")
                throw std::runtime_error("Range must be limited or full");
            if (!config.videoSignal) config.videoSignal = colorSignal(2, 2, 2);
            config.videoSignal = (config.videoSignal & ~1u) | std::uint32_t(value == "full");
        }
        else if (option == "--recon") reconPath = argvPath(i + 1, argv);
        else throw std::runtime_error("Unknown option " + std::string(option));
    }
    if (parityFlag && bFrames)
        throw std::runtime_error("--parity does not support --bframes yet");
    if (parityFlag && config.sliceRows < 2)
        throw std::runtime_error("--parity requires --p-slice-rows >= 2");
    if (bFrames) config.aq |= 1u << 19; // stream uses B pictures; also disables the async ring
    config.smoothAbr = smoothAbr ? 1u : 0u;
    if (twoPass && config.targetBits == 0u)
        throw std::runtime_error("--twopass requires --bitrate");
    if (twoPass && smoothAbr)
        throw std::runtime_error("--twopass and --smooth-abr are mutually exclusive");
    if (twoPass && useVulkanPort)
        throw std::runtime_error("--twopass is only available on the native CAVLC backend");
    auto requestedReferences = config.references;
    // The subme=4 partition profile is the first parity path that can use
    // two reference pictures.  Keep the existing one-reference restriction
    // for every other partitioned configuration, but do not discard the
    // requested reference count for this constrained profile.
    const bool preservePartitionReferences = parityFlag && intra46Flag &&
        paritySubme == 4u && config.partitions != 0u && config.sliceRows >= 2u &&
        config.references >= 1u && config.references <= 2u && config.subpel == 0u &&
        config.deblock == 0u && trellis == 0u && !bFrames;
    if (config.sliceRows < 2 || config.partitions) {
        if (!preservePartitionReferences) config.references = 1;
        config.flatIntra = 0;
        config.aq = 0;
        // With one-row slices top-neighbour availability is false inside a
        // slice, so deblock mode 1 (within-slice only) filters no horizontal
        // macroblock boundaries at all and leaves a visible 16-pixel grid.
        if (config.deblock == 1) config.deblock = 2;
    }
    if (useVulkanPort && !preservePartitionReferences) config.references = 1;
    // In average-rate mode a high --qp is only a STARTING point: the shader
    // rate controller adjusts at most +/-2 QP per frame, so starting at 34
    // leaves the first IDR (and every keyframe) far too coarse and permanently
    // lowers mean quality at the same achieved bitrate. Measured 640x360/60f
    // at 6 Mbps: initial 34 -> 14 raises PSNR-Y 51.28 -> 52.38 dB on one clip
    // and 55.10 -> 56.34 dB on another, both at ~6.2 Mb/s. Clamp only when
    // --bitrate was requested; fixed-QP mode keeps the caller's exact value.
    // Without an explicit --qp the preset leaves initialQp at 30, which would
    // start ABR far too coarse: the documented and OBS behaviour is QP 14.
    // --smooth-abr deliberately keeps the caller's start QP (it has its own
    // EMA controller) and two-pass ignores initialQp entirely.
    if (config.targetBits != 0u && !smoothAbr && !twoPass && config.initialQp > 14)
        config.initialQp = 14;
    // At >=50 fps the model controller uses a causal duplicate signal; start
    // from the rate-appropriate QP so the first second does not consume a
    // disproportionate share of the budget on repeated frames.
    if (config.targetBits != 0u && !twoPass && config.fps >= 50u)
        config.initialQp = estimateAbrInitialQp(config);
    // CABAC is the default entropy for medium/slow/veryslow on the native
    // backend (x264 enables CABAC for every preset except ultrafast;
    // measured -18% BD-rate vs CAVLC on Hangover at matched bitrate, still
    // faster than x264-slow wall-clock). Explicit --cabac 0 opts out; when
    // the v1 gates below would fail, silently stay on CAVLC for defaults.
    if (!cabac && !cabacExplicit && !useVulkanPort &&
        (preset.name == "medium" || preset.name == "slow" || preset.name == "veryslow") &&
        !bFrames && !config.partitions && config.sliceRows >= 2 && config.gop > 1 &&
        !(config.aq & 1u))
        cabac = true;
    if (cabac && !sliceRowsExplicit)
        config.sliceRows = 2; // more slices = more parallel CABAC workgroups
    if (cabac) {
        // Native CABAC scope: I/P slices, including the verified veryfast
        // partition shapes (AQ via cabac_qp_delta).
        if (bFrames) throw std::runtime_error("--cabac does not support --bframes yet");
        if (config.sliceRows < 2) throw std::runtime_error("--cabac requires --p-slice-rows >= 2");
        if (config.gop == 1 && !parityFlag) throw std::runtime_error("--cabac requires --gop > 1");
        config.aq |= 1u << 20; // cabacMode() in layout.glsl (AQ allowed: cabac_qp_delta implements per-MB QP)
        if (trellis) config.aq |= 1u << 21; // trellisMode(): CABAC trellis DP in residual
    }
    if (trellis && !cabac) throw std::runtime_error("--trellis requires CABAC entropy (CAVLC trellis not ported)");
    if (parityFlag) config.aq |= 1u << 22; // parityMode() in layout.glsl
    if (intra46Flag) config.aq |= 1u << 25; // intra46Mode() in layout.glsl
    config.aq |= paritySubme << 26; // paritySubme() in layout.glsl
    // Partitioned veryfast is the new x264-default profile.  Existing
    // constrained profiles stay on their explicit AUD + level 4.2 behavior;
    // --parity-default can force either convention for any parity profile.
    const bool parityDefaultStream = parityFlag && (parityDefaultMode == 1 ||
        (parityDefaultMode < 0 && intra46Flag && paritySubme == 2u && config.partitions != 0u));
    const bool parityCabac = (config.aq & (1u << 20)) != 0u;
    if (parityDefaultStream) config.aq |= 1u << 31;
    finalizeFrameConfig(config);
    if (parityFlag && paritySubme == 4u && config.partitions == 0u &&
        config.references > 3u)
        throw std::runtime_error("subme=4 P16 parity supports only one to three reference pictures");
    std::vector<char> paritySei;
    const bool fasterP16Parity = parityFlag && intra46Flag && paritySubme == 4u &&
        config.references >= 1u && config.references <= 3u && config.partitions == 0u &&
        config.subpel == 0u && config.deblock == 0u && trellis == 0u &&
        !twoPass && config.targetBits == 0u && !parityDefaultStream;
    const bool fasterPartitionParity = preservePartitionReferences &&
        !twoPass && config.targetBits == 0u && !parityDefaultStream;
    // The constrained subme=7 I/P profile has separately verified x264
    // settings SEI in both CAVLC and CABAC modes.  Keep it behind exactly the
    // same feature gates as the RD producer; other subme=7 configurations must
    // not inherit this option dump merely because they use the parity flag.
    const bool strictSubme7Parity = parityFlag && intra46Flag && paritySubme == 7u &&
        config.partitions == 0u && config.subpel == 0u && config.deblock == 0u &&
        config.references >= 1u && config.references <= 3u && trellis == 0 &&
        !twoPass && config.targetBits == 0u && !bFrames &&
        !(config.aq & 1u) && !parityDefaultStream;
    const bool earlyParitySei = parityFlag && !twoPass && !bFrames && !trellis &&
        config.targetBits == 0u && !(config.aq & 1u) &&
        (config.references == 1u || fasterP16Parity || fasterPartitionParity || strictSubme7Parity) &&
        config.subpel == 0u && config.deblock == 0u &&
        (config.partitions == 0u || (intra46Flag &&
         (paritySubme == 2u || (paritySubme == 4u && fasterPartitionParity)))) &&
        ((!intra46Flag && paritySubme == 0u) ||
         (intra46Flag && (paritySubme == 1u || paritySubme == 2u)) ||
         fasterP16Parity || fasterPartitionParity || strictSubme7Parity);
    if (earlyParitySei) {
        ParitySeiOptions options;
        options.cabac = cabac;
        options.superfast = intra46Flag && paritySubme == 1u;
        options.veryfast = intra46Flag && paritySubme == 2u;
        // Pure x264 ultrafast retains its default psy_rd=1.00 in the settings
        // SEI even though subme=0 does not use it. Constrained goldens instead
        // pass --psy-rd 0:0 and keep parityDefaultStream disabled.
        options.pureUltrafast = parityDefaultStream && !intra46Flag && paritySubme == 0u;
        options.references = config.references;
        options.deblock = config.deblock;
        options.subme = paritySubme;
        if (fasterP16Parity) {
            options.analyse = "0x1:0x1";
            options.me = "hex";
            options.trellis = 0;
        }
        if (fasterPartitionParity) {
            options.analyse = "0x1:0x11";
            options.me = "hex";
            options.trellis = 0;
        }
        if (strictSubme7Parity) {
            options.analyse = "0x1:0x1";
            options.me = "hex";
            options.trellis = 0;
            options.psy = false;
            options.chromaMe = false;
            options.fastPskip = false;
            options.mixedRef = 0;
            options.meRange = 16;
            options.decimate = true;
            options.weightp = 0;
        }
        options.gop = config.gop;
        options.fpsNumerator = config.fpsNumerator;
        options.fpsDenominator = config.fpsDenominator;
        options.initialQp = config.initialQp;
        paritySei = makeParitySeiNal(options);
    }
    fs::path inputPath = argvPath(1, argv), outputPath = argvPath(2, argv);
    fs::path probePath = twoPass ? fs::path(outputPath.string() + ".probe34.h264") : fs::path{};
    if (samePath(inputPath, outputPath) || (!reconPath.empty() &&
        (samePath(inputPath, reconPath) || samePath(outputPath, reconPath))) ||
        (!probePath.empty() && (samePath(probePath, inputPath) || samePath(probePath, outputPath) ||
                                (!reconPath.empty() && samePath(probePath, reconPath)))))
        throw std::runtime_error("Input, output, probe and reconstruction must be distinct files");

    std::uint32_t frameBytes = config.width * config.height * 3 / 2;
    const std::uint32_t reconBytes = config.mbWidth * config.mbHeight * 384;
    if (container) {
        tempGuard.path = decodeContainerToRaw(containerPath, frameCountAuto ? 0u : frameCount);
        inputPath = tempGuard.path;
        if (frameCountAuto) {
            const auto decoded = fs::file_size(inputPath) / frameBytes;
            if (decoded == 0 || decoded > 1000000) throw std::runtime_error("Decoded container has no usable frames");
            frameCount = static_cast<std::uint32_t>(decoded);
        }
    }
    if (fs::file_size(inputPath) < std::uint64_t(frameCount) * frameBytes)
        throw std::runtime_error("Input is shorter than the requested frame count");
    if (useVulkanPort) {
        const auto recon = reconPath.string();
        const auto result = x264_vulkan::encode({
            inputPath.string().c_str(), argv[2], recon.empty() ? nullptr : recon.c_str(), int(width), int(height), int(frameCount),
            int(config.fpsNumerator), int(config.fpsDenominator), int(config.gop), int(config.initialQp),
            int(config.targetBits), config.videoSignal, int(config.levelIdc), useCavlc ? cavlcCodes : nullptr,
        });
        std::cout << std::fixed << std::setprecision(4)
                  << "{\"backend\":\"x264-vulkan\",\"preset\":\"prototype\",\"gpu\":"
                  << std::quoted(result.deviceName) << ",\"settings\":{"
                  << "\"entropy\":\"" << (useCavlc ? "cavlc" : "cabac")
                  << "\",\"gop\":" << config.gop << ",\"reference_frames\":1"
                  << ",\"b_frames\":0,\"lookahead_frames\":0,\"slices_per_frame\":1,\"inter_8x8_transform\":1"
                  << ",\"rate_control\":\"" << (config.targetBits ? "average-rate" : "fixed-qp") << "\"}"
                  << ",\"frames\":" << frameCount << ",\"bytes\":" << result.bytes
                  << ",\"encode_seconds\":" << result.seconds << ",\"min_qp\":" << result.minQp
                  << ",\"max_qp\":" << result.maxQp << ",\"inter_8x8_blocks\":" << result.inter8x8Blocks << "}\n";
        return 0;
    }
    // Bounded-memory streaming source: frames are read on demand into a
    // small cache instead of holding the whole clip in RAM (the former
    // preload cost ~3.1 MB/frame at 1080p for the entire encode). Probe
    // passes are sequential and the B encode order revisits frames within
    // a couple of positions, so a small cache serves every access pattern.
    FrameSource source(inputPath, frameBytes);
    // ---- Offline probe stage -----------------------------------------
    // x264's rate-control notes (doc/ratecontrol.txt) define complexity as
    // frame size at constant QP and predict size at another QP via qscale =
    // 0.85 * 2^((QP-12)/6); Netflix's Dynamic Optimizer uses the same idea
    // (fixed-QP probes driving per-shot/per-frame decisions). We probe once
    // at QP 34, estimate the needed QP, probe once more at that QP to fit the
    // effective rate slope for this clip, then plan every frame's QP offline.
    // The final pass has no feedback, so the async host ring stays enabled.
    std::vector<std::uint32_t> plannedQp;
    double probeSeconds = 0.0, fittedSlope = 0.0, sumA = 0.0, sumB = 0.0, predictedFinal = 0.0;
    std::uint64_t probeBytes = 0;
    std::uint32_t calibrationQp = 0;
    if (twoPass) {
        auto probeStart = Clock::now();
        auto runProbe = [&](std::uint32_t qpValue, std::vector<std::uint32_t>& bits) {
            FrameConfig probeConfig = config;
            probeConfig.targetBits = 0u;
            probeConfig.initialQp = qpValue;
            probeConfig.plannedQp = 0u;
            probeConfig.twoPass = 0u;
            const fs::path path = outputPath.string() + ".probe" + std::to_string(qpValue) + ".h264";
            if (samePath(path, inputPath) || samePath(path, outputPath) ||
                (!reconPath.empty() && samePath(path, reconPath)))
                throw std::runtime_error("Probe output must be distinct from input, output and reconstruction");
            EncoderGpu probeGpu(probeConfig, false);
            std::ofstream probeOutput(path, std::ios::binary);
            if (!probeOutput) throw std::runtime_error("Could not open probe H.264 output");
            bits.assign(frameCount, 0u);
            std::uint64_t bytes = 0;
            auto record = [&](const EncodedFrame& frame, std::uint32_t index) {
                if (!frame.bytes) return;
                bytes += frame.bytes;
                // scan.comp counts bits as 32 * words; its output size is 4 * words.
                bits[index] = frame.bytes * 8u;
                if (!probeOutput.write(frame.annexB, frame.bytes))
                    throw std::runtime_error("Could not write probe H.264 frame");
            };
            const auto sequential = buildSchedule(frameCount, probeConfig.gop,
                                                  probeConfig.references, false);
            EncodeHooks hooks;
            hooks.prepare = [&](const Pic& pic) {
                probeConfig.frameIndex = pic.display;
#ifdef WX_RING
                probeGpu.beginFrame(probeConfig.frameIndex);
                std::copy_n(source.frame(probeConfig.frameIndex), frameBytes,
                            probeGpu.input(probeConfig.frameIndex));
#else
                std::copy_n(source.frame(probeConfig.frameIndex), frameBytes,
                            probeGpu.input());
#endif
                return probeConfig;
            };
            hooks.consume = [&](const EncodedFrame& frame, const Pic& completed) {
                record(frame, completed.display);
            };
            runEncodeLoop(probeGpu, sequential, hooks, frameCount);
            probeOutput.close();
            if (!probeOutput) throw std::runtime_error("Could not finalize probe H.264 output");
            return bytes;
        };
        constexpr std::uint32_t baseQp = 34u;
        const double targetTotal = double(config.targetBits) * frameCount;
        std::vector<std::uint32_t> bitsA, bitsB;
        probeBytes = runProbe(baseQp, bitsA);
        for (std::uint32_t value : bitsA) sumA += double(std::max(value, 1u));
        if (!(sumA > 0.0)) throw std::runtime_error("QP34 probe produced no measurable complexity");
        double estimate = double(baseQp) - twoPassSlope * std::log2(targetTotal / sumA);
        calibrationQp = static_cast<std::uint32_t>(std::clamp(double(std::lround(estimate)), 0.0, 51.0));
        if (calibrationQp != baseQp) probeBytes += runProbe(calibrationQp, bitsB);
        else bitsB = bitsA;
        probeSeconds = seconds(probeStart);

        const TwoPassParams params{twoPassAlpha, twoPassIdrBoost, twoPassSlope,
                                   twoPassSmooth, twoPassDither};
        auto plan = planTwoPass(bitsA, bitsB, baseQp, calibrationQp, targetTotal,
                                config.gop, width, height, params,
                                [&](std::uint32_t i) { return source.frame(i); });
        fittedSlope = plan.fittedSlope;
        sumB = plan.sumBitsB;
        predictedFinal = plan.predictedFinalBits;
        plannedQp = std::move(plan.plannedQp);
    }

    auto init = Clock::now();
    EncoderGpu gpu(config, !reconPath.empty(), {}, useTimestamps);
    RT("main: gpu constructed");
    double initSeconds = seconds(init);
    std::ofstream output(outputPath, std::ios::binary);
    if (!output) throw std::runtime_error("Could not open H.264 output");
    std::ofstream recon;
    if (!reconPath.empty()) {
        recon.open(reconPath, std::ios::binary);
        if (!recon) throw std::runtime_error("Could not open reconstruction output");
    }

    std::uint64_t bytes = 0, olderReferenceBlocks = 0, flatIntraBlocks = 0;
    bool paritySeiWritten = false;
    std::array<double, 13> stageMs{};
    std::vector<double> frameMs;
    frameMs.reserve(frameCount);
    unsigned minQp = 51, maxQp = 0, selectedReferenceDepth = 0;
    auto account = [&](const EncodedFrame& frame, std::uint32_t writtenBytes) {
        if (!frame.bytes) return;
        bytes += writtenBytes;
        olderReferenceBlocks += frame.olderReferenceBlocks;
        flatIntraBlocks += frame.flatIntraBlocks;
        selectedReferenceDepth = std::max(selectedReferenceDepth, frame.selectedReferenceDepth);
        minQp = std::min(minQp, frame.qp);
        maxQp = std::max(maxQp, frame.qp);
        for (std::size_t i = 0; i < stageMs.size(); ++i) stageMs[i] += frame.gpuMilliseconds[i];
    };
    auto loop = Clock::now();
    // Causal duplicate detection: only the current and previous source frames
    // are needed, so this works in OBS just as it does in the CLI.
    std::array<unsigned char, 256> thumbnail{}, previousThumbnail{};
    bool haveThumbnail = false;
    const std::uint32_t baseAq = config.aq;
    // Encode schedule (see schedule.hpp): plain display order without B
    // frames, I,P,B,P... in encode order with them.
    const auto order = buildSchedule(frameCount, config.gop, config.references, bFrames != 0u);
    std::vector<std::vector<char>> reconByDisplay(bFrames ? frameCount : 0u);
    std::uint32_t lastAnchorQp = config.initialQp;
    std::deque<Clock::time_point> starts;
    EncodeHooks hooks;
    hooks.prepare = [&](const Pic& pic) {
        config.frameIndex = pic.display;
        starts.push_back(Clock::now());
        FrameConfig frameConfig = config;
        if (twoPass || pic.b) {
            // QP+1 on the wire: 0 means "no plan".  B frames borrow their
            // anchor's QP; setting twoPass freezes feedback for that picture.
            const std::uint32_t src = twoPass ? config.frameIndex : (lastAnchorQp ? lastAnchorQp : config.initialQp);
            frameConfig.plannedQp = (twoPass ? plannedQp[src] + 1u : src + 1u);
            frameConfig.twoPass = 1u;
        }
#ifdef WX_RING
        if (pic.type != PicType::B) gpu.beginFrame(config.frameIndex);
#endif
        const unsigned char* pixels = source.frame(config.frameIndex);
        sampleThumbnail(pixels, config.width, config.width, config.height, thumbnail);
        const bool duplicate = haveThumbnail && thumbnailDuplicate(previousThumbnail, thumbnail);
        previousThumbnail = thumbnail;
        haveThumbnail = true;
        frameConfig.aq = baseAq | (duplicate ? duplicateFrameFlag : 0u);
        WX_PROF_START(copyIn);
#ifdef WX_RING
        std::copy_n(pixels, frameBytes, gpu.input(config.frameIndex));
#else
        std::copy_n(pixels, frameBytes, gpu.input());
#endif
        WX_PROF_ADD(copyIn);
        return frameConfig;
    };
    hooks.pictureInfo = [](const Pic& pic) {
        PictureInfo info{};
        info.b = pic.b; info.disposable = pic.type == PicType::B;
        info.idr = pic.type == PicType::IDR;
        info.frameNum = pic.frameNum; info.pocLsb = pic.poc;
        info.list0Slot = pic.l0; info.list1Slot = pic.l1; info.colSlot = pic.col;
        info.refInfo = pic.refInfo;
        return info;
    };
    hooks.consume = [&](const EncodedFrame& frame, const Pic& completed) {
        auto start = starts.front();
        starts.pop_front();
        // Per-frame diagnostics must stay opt-in: harness/check.py treats any
        // stderr output as failure, and at 60 fps this was pure log spam.
        if (completed.b && envFlag("VK264_DEBUG"))
            std::cerr << "BFRAME display=" << completed.display << " bytes=" << frame.bytes << " qp=" << frame.qp << "\n";
        RT("main: encoded");
        std::vector<char> framed;
        bool haveFramed = false;
        // Parity x264 streams have no AUD NALs.  Strip them after GPU assembly
        // so the writer's word-aligned slot packing remains intact.
        if (parityDefaultStream && frame.bytes) {
            framed = stripParityAud(frame.annexB, frame.bytes);
            haveFramed = true;
        }
        if ((parityDefaultStream || fasterPartitionParity) && frame.bytes) {
            const char* data = haveFramed ? framed.data() : frame.annexB;
            const std::uint32_t size = haveFramed ? static_cast<std::uint32_t>(framed.size()) : frame.bytes;
            framed = normalizeParityStartCodes(data, size, parityCabac);
            haveFramed = true;
        }
        // x264 writes its settings SEI once at stream start, not at every IDR.
        if (!paritySei.empty() && frame.bytes && !paritySeiWritten) {
            const char* data = haveFramed ? framed.data() : frame.annexB;
            const std::uint32_t size = haveFramed ? static_cast<std::uint32_t>(framed.size()) : frame.bytes;
            bool seiInserted = false, seiPresent = false;
            framed = insertParitySei(data, size, paritySei, &seiInserted, &seiPresent);
            haveFramed = true;
            paritySeiWritten = seiInserted || seiPresent;
        }
        const char* annexB = haveFramed ? framed.data() : frame.annexB;
        const std::uint32_t annexBSize = haveFramed ? static_cast<std::uint32_t>(framed.size()) : frame.bytes;
        WX_PROF_START(h264Write);
        if (frame.bytes && !output.write(annexB, annexBSize)) throw std::runtime_error("Could not write H.264 frame");
        WX_PROF_ADD(h264Write);
        if (completed.type != PicType::B) lastAnchorQp = frame.qp;
        WX_PROF_START(reconWrite);
        if (bFrames) {
            if (frame.reconstruction)
                reconByDisplay[completed.display].assign(frame.reconstruction,
                                                         frame.reconstruction + reconBytes);
        } else if (frame.reconstruction && !recon.write(frame.reconstruction, reconBytes))
            throw std::runtime_error("Could not write reconstruction frame");
        WX_PROF_ADD(reconWrite);
        account(frame, annexBSize);
        frameMs.push_back(seconds(start) * 1000);
    };
    runEncodeLoop(gpu, order, hooks, frameCount);
    if (bFrames) for (const auto& displayRecon : reconByDisplay)
        if (!displayRecon.empty() && !recon.write(displayRecon.data(), displayRecon.size()))
            throw std::runtime_error("Could not write reconstruction frame");
    output.close();
    if (recon.is_open()) recon.close();
    if (!output || !recon) throw std::runtime_error("Could not finalize output files");
    double elapsed = seconds(loop);
    std::sort(frameMs.begin(), frameMs.end());
    bool spatial = config.gop != 1 && !config.partitions && config.subpel && config.motionRadius >= 4;
    std::cout << std::fixed << std::setprecision(4)
              << "{\"gpu\":" << std::quoted(gpu.deviceName())
              << ",\"preset\":\"" << preset.name << "\""
              << ",\"settings\":{\"search_radius\":" << config.motionRadius
              << ",\"quarter_pel\":" << bool(config.subpel && config.motionRadius && config.gop != 1)
              << ",\"spatial_search\":" << spatial
              << ",\"satd_candidates\":" << (spatial ? config.satdCandidates : 0)
              << ",\"inter_8x8\":" << bool(config.partitions && config.motionRadius && config.gop != 1)
              << ",\"deblock\":" << bool(config.deblock)
              << ",\"deblock_mode\":" << config.deblock
              << ",\"flat_intra\":" << config.flatIntra
              << ",\"p_slice_rows\":" << (config.partitions ? 1 : config.sliceRows)
              << ",\"requested_reference_frames\":" << requestedReferences
              << ",\"reference_frames\":" << config.references << ",\"level_idc\":" << config.levelIdc
              << ",\"b_frames\":" << bFrames << ",\"lookahead_frames\":" << (bFrames ? 1u : 0u)
              << ",\"color\":{\"video_signal\":" << config.videoSignal
              << ",\"signal_present\":" << vk264::videoSignalTypePresent(config.videoSignal)
              << ",\"full_range\":" << vk264::effectiveColor(config.videoSignal).fullRange
              << ",\"primaries\":" << vk264::effectiveColor(config.videoSignal).primaries
              << ",\"transfer\":" << vk264::effectiveColor(config.videoSignal).transfer
              << ",\"matrix\":" << vk264::effectiveColor(config.videoSignal).matrix << "}"
              << ",\"entropy\":\"" << (cabac ? "cabac" : "cavlc") << "\",\"aq\":" << (config.aq & 1u) << ",\"trellis\":" << trellis << ",\"vbv\":0"
              << ",\"gop\":" << config.gop << ",\"initial_qp\":" << config.initialQp
              << ",\"rate_control\":\"" << (twoPass ? "two-pass offline"
                                                    : config.targetBits ? "average-rate" : "fixed-qp") << "\"}"
              << ",\"frames\":" << frameCount << ",\"bytes\":" << bytes
              << ",\"older_reference_macroblocks\":" << olderReferenceBlocks
              << ",\"flat_intra_macroblocks\":" << flatIntraBlocks
              << ",\"selected_reference_depth\":" << selectedReferenceDepth
              << ",\"achieved_kbps\":" << double(bytes) * 8 * config.fpsNumerator /
                      (1000.0 * frameCount * config.fpsDenominator)
              << ",\"initialization_seconds\":" << initSeconds << ",\"encode_loop_seconds\":" << elapsed
              << ",\"encode_loop_fps\":" << frameCount / elapsed
              << ",\"frame_p95_ms\":" << frameMs[(frameCount * 95u + 99u) / 100u - 1u]
              << ",\"min_qp\":" << minQp << ",\"max_qp\":" << maxQp
              << ",\"two_pass\":" << (twoPass ? 1u : 0u)
              << ",\"probe_seconds\":" << probeSeconds << ",\"probe_bytes\":" << probeBytes
              << ",\"planner\":{\"alpha\":" << twoPassAlpha << ",\"slope\":" << twoPassSlope
              << ",\"fitted_slope\":" << fittedSlope << ",\"calibration_qp\":" << calibrationQp
               << ",\"probe_sum_qp34_bytes\":" << (sumA / 8.0) << ",\"probe_sum_cal_bytes\":" << (sumB / 8.0)
               << ",\"predicted_bytes\":" << (predictedFinal / 8.0)
              << ",\"idr_boost\":" << twoPassIdrBoost << ",\"smooth\":" << twoPassSmooth
              << ",\"dither\":" << twoPassDither << "}"
              << ",\"gpu_stages_mean_ms\":{\"pyramid\":" << stageMs[0] / frameCount
              << ",\"halfpel\":" << stageMs[1] / frameCount << ",\"motion\":" << stageMs[2] / frameCount
              << ",\"spatial\":" << stageMs[3] / frameCount << ",\"older_references\":" << stageMs[4] / frameCount
              << ",\"residual\":" << stageMs[5] / frameCount << ",\"flat_intra\":" << stageMs[6] / frameCount
              << ",\"mb_flags\":" << stageMs[7] / frameCount << ",\"deblock\":" << stageMs[8] / frameCount
              << ",\"mb_entropy\":" << stageMs[9] / frameCount << ",\"entropy\":" << stageMs[10] / frameCount
              << ",\"scan\":" << stageMs[11] / frameCount << ",\"assemble\":" << stageMs[12] / frameCount << "}}\n";
    profileDump();
    return 0;
} catch (const std::exception& error) {
    std::cerr << "vk264: " << error.what() << '\n';
    return 1;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
namespace {
std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    g_wideArgv.assign(argv, argv + argc);
    static std::vector<std::string> storage;
    static std::vector<char*> args;
    storage.reserve(argc);
    args.reserve(argc);
    for (int i = 0; i < argc; ++i) {
        storage.push_back(wideToUtf8(g_wideArgv[i]));
        args.push_back(storage.back().data());
    }
    return runMain(argc, args.data());
}
#else
int main(int argc, char** argv) { return runMain(argc, argv); }
#endif
