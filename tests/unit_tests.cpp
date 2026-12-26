// GPU-free unit tests for the pure host modules (schedule, two-pass
// planner, frame source). Registered with CTest when BUILD_TESTING is on;
// they need no Vulkan device, Python, or FFmpeg.

#include "../src/color.hpp"
#include "../src/frame_source.hpp"
#include "../src/parity_sei.hpp"
#include "../src/schedule.hpp"
#include "../src/twopass.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
int failures = 0;
void check(bool condition, const char* what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << "\n";
        ++failures;
    }
}

void testScheduleNoB() {
    auto order = buildSchedule(5, 2, 4, false);
    check(order.size() == 5, "no-B schedule length");
    for (std::uint32_t d = 0; d < 5; ++d) {
        check(order[d].display == d && !order[d].b, "no-B display order");
        check(order[d].frameNum == d % 2, "no-B frameNum wraps at GOP");
    }
}

void testScheduleB() {
    // One B between anchors: display I B P P (gop 4); the B waits for its
    // future anchor (display 2), so encode order is I P B P.
    auto order = buildSchedule(4, 4, 4, true);
    check(order.size() == 4, "B schedule length");
    const std::uint32_t expectDisplay[4] = {0, 2, 1, 3};
    const bool expectB[4] = {false, false, true, false};
    for (int i = 0; i < 4; ++i) {
        check(order[i].display == expectDisplay[i], "B encode order");
        check(order[i].b == expectB[i], "B flags");
    }
    // POC is 2*display for anchors and the B alike.
    for (const auto& p : order) check(p.poc == 2u * p.display, "B poc = 2*display");
    // The B (display 1) must reference the future anchor (display 2, just
    // encoded -> its slot) as list1 and the past anchor as list0.
    const Pic& b = order[2];
    check(b.l1 == b.col, "B list1 == col slot");
    check(b.l0 != b.l1, "B list0 != list1");
    // Reference pictures increment frame_num; the disposable B reuses the
    // value after the just-encoded P anchor, as in the x264 slice header.
    check(order[0].frameNum == 0 && order[1].frameNum == 1 && order[3].frameNum == 2,
          "anchor frame_num monotonic");
    check(b.frameNum == 2, "B frame_num follows the reference counter");
}

void testScheduleBPartialGop() {
    // 6 frames, gop 4: second GOP is display 4(I) 5(P, last -> anchor).
    auto order = buildSchedule(6, 4, 4, true);
    check(order.size() == 6, "partial GOP length");
    const std::uint32_t expectDisplay[6] = {0, 2, 1, 3, 4, 5};
    for (int i = 0; i < 6; ++i) check(order[i].display == expectDisplay[i], "partial GOP order");
    check(!order.back().b, "last frame of short GOP is an anchor");
}

void testScheduleX264NonAdaptivePyramid() {
    // Canonical core-164 trace for 12 frames, keyint 8, subme 7,
    // b-adapt 0 and b-pyramid normal.  Each group is anchor, B-ref(s), B(s).
    const auto order = buildX264Schedule(12, 8, 3, 3, true);
    const std::uint32_t expectedDisplay[12] = {0, 4, 2, 1, 3, 7, 5, 6, 8, 11, 9, 10};
    const PicType expectedType[12] = {
        PicType::IDR, PicType::P, PicType::BRef, PicType::B,
        PicType::B, PicType::P, PicType::BRef, PicType::B,
        PicType::IDR, PicType::P, PicType::BRef, PicType::B,
    };
    const std::uint32_t expectedFrameNum[12] = {0, 1, 2, 3, 3, 3, 4, 5, 0, 1, 2, 3};
    const std::uint32_t expectedPoc[12] = {0, 8, 4, 2, 6, 14, 10, 12, 0, 6, 2, 4};
    check(order.size() == 12, "x264 non-adaptive schedule length");
    for (std::size_t i = 0; i < order.size() && i < 12; ++i) {
        check(order[i].display == expectedDisplay[i], "x264 non-adaptive encode order");
        check(order[i].type == expectedType[i], "x264 non-adaptive slice type");
        check(order[i].frameNum == expectedFrameNum[i], "x264 non-adaptive frame_num");
        check(order[i].poc == expectedPoc[i], "x264 non-adaptive IDR-relative POC");
    }
}

void testScheduleX264AdaptiveMediumTrace() {
    // The default medium adaptive decision for the same fixture produces a
    // shorter second minigop.  Supply those decided types explicitly; the
    // scheduler must not invent a fixed GOP pattern.
    const std::vector<PicType> types = {
        PicType::IDR, PicType::B, PicType::BRef, PicType::B, PicType::P, PicType::B,
        PicType::P, PicType::P, PicType::IDR, PicType::BRef, PicType::B, PicType::P,
    };
    const auto order = buildX264Schedule(12, 8, 3, 3, true, types);
    const std::uint32_t expectedDisplay[12] = {0, 4, 2, 1, 3, 6, 5, 7, 8, 11, 9, 10};
    const std::uint32_t expectedFrameNum[12] = {0, 1, 2, 3, 3, 3, 4, 4, 0, 1, 2, 3};
    const std::uint32_t expectedPoc[12] = {0, 8, 4, 2, 6, 12, 10, 14, 0, 6, 2, 4};
    check(order.size() == 12, "x264 adaptive medium schedule length");
    for (std::size_t i = 0; i < order.size() && i < 12; ++i) {
        check(order[i].display == expectedDisplay[i], "x264 adaptive medium encode order");
        check(order[i].frameNum == expectedFrameNum[i], "x264 adaptive medium frame_num");
        check(order[i].poc == expectedPoc[i], "x264 adaptive medium IDR-relative POC");
    }
    check(order[2].type == PicType::BRef && order[10].type == PicType::BRef,
          "adaptive medium preserves explicit B-references");
}

void testPlannerConstant() {
    // Identical frames at calibration QP: planned QP must hover at the
    // calibration QP and predicted bits must land near the target.
    const std::uint32_t frames = 8;
    std::vector<std::uint32_t> bitsA(frames, 8000), bitsB(frames, 8000);
    TwoPassParams params;
    auto luma = [](std::uint32_t) -> const unsigned char* {
        static const unsigned char flat[64 * 64] = {};
        return flat;
    };
    auto res = planTwoPass(bitsA, bitsB, 34, 34, 8000.0 * frames, 4, 64, 64, params, luma);
    check(res.plannedQp.size() == frames, "planner output length");
    for (auto qp : res.plannedQp) check(qp >= 32 && qp <= 36, "planner QP near calibration");
    check(std::abs(res.predictedFinalBits - 8000.0 * frames) < 0.05 * 8000.0 * frames,
          "planner predicted total near target");
}

void testPlannerDuplicatePinning() {
    // Frame 1 is an exact duplicate of frame 0 (same luma): its planned QP
    // must equal frame 0's even though its probe bits differ wildly.
    const std::uint32_t frames = 4;
    std::vector<std::uint32_t> bitsA = {4000, 16000, 4000, 4000};
    std::vector<std::uint32_t> bitsB = {4000, 16000, 4000, 4000};
    static unsigned char luma0[64 * 64];
    static unsigned char lumaOther[64 * 64];
    for (auto& v : luma0) v = 100;
    for (auto& v : lumaOther) v = 200;
    auto luma = [&](std::uint32_t i) -> const unsigned char* {
        return (i == 0 || i == 1) ? luma0 : lumaOther; // frames 2,3 also identical to each other
    };
    TwoPassParams params;
    params.dither = 0;
    auto res = planTwoPass(bitsA, bitsB, 34, 34, 4000.0 * 4 * 2, 4, 64, 64, params, luma);
    check(res.plannedQp[1] == res.plannedQp[0], "duplicate frame pinned to previous QP");
    check(res.plannedQp[3] == res.plannedQp[2], "second duplicate pair pinned");
}

void testPlannerThrowsOnEmpty() {
    bool threw = false;
    try {
        TwoPassParams params;
        planTwoPass({}, {}, 34, 34, 1000.0, 4, 64, 64, params,
                    [](std::uint32_t) -> const unsigned char* { return nullptr; });
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "planner rejects empty probes");
}

void testFrameSource() {
    const char* path = "vk264_unit_frame_source.yuv";
    const std::uint32_t frameBytes = 24; // 4x4 luma + 2x 2x2 chroma
    {
        std::ofstream out(path, std::ios::binary);
        for (std::uint32_t f = 0; f < 4; ++f)
            for (std::uint32_t i = 0; i < frameBytes; ++i)
                out.put(char(f * 40 + i));
    }
    FrameSource src(path, frameBytes, 2); // tiny cache forces eviction+re-read
    check(src.frame(0)[0] == 0 && src.frame(0)[23] == 23, "frame 0 contents");
    check(src.frame(3)[0] == 120, "frame 3 contents");
    check(src.frame(1)[5] == 45, "frame 1 after eviction");
    check(src.frame(0)[1] == 1, "frame 0 re-read after eviction");
    bool threw = false;
    try {
        (void)src.frame(99);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "short read throws");
    std::remove(path);
}

void testColorVuiRules() {
    using namespace vk264;
    // Default raw I420: unspecified colour, limited range, VUI signal absent.
    check(colorSignal(1, 1, 1) == 0x01010100u, "colorSignal packing");
    check(!videoSignalTypePresent(0u), "zero signal absent");
    check(!videoSignalTypePresent(colorSignal(2, 2, 2)), "limited unspecified absent");
    check(videoSignalTypePresent(colorSignal(1, 1, 1)), "bt709 present");
    check(videoSignalTypePresent(packColorSignal(2, 2, 2, true)), "full range present");
    check(!colorDescriptionPresent(packColorSignal(2, 2, 2, true)), "full range has no colour description");
    const auto full = effectiveColor(packColorSignal(2, 2, 2, true));
    check(full.fullRange && full.primaries == 2 && full.transfer == 2 && full.matrix == 2,
          "full range effective fields");
    const auto bt709 = effectiveColor(colorSignal(1, 1, 1));
    check(!bt709.fullRange && bt709.primaries == 1 && bt709.transfer == 1 && bt709.matrix == 1,
          "bt709 effective fields");

    // Container metadata inheritance: BT.709 TV and BT.2020 SDR.
    check(containerVideoSignal("tv", "bt709", "bt709", "bt709") == colorSignal(1, 1, 1),
          "container bt709 tv");
    check(containerVideoSignal("pc", "bt709", "bt709", "bt709") ==
              packColorSignal(1, 1, 1, true), "container bt709 pc");
    check(containerVideoSignal("unknown", "unknown", "unknown", "unknown") == 0u,
          "unknown container metadata stays absent");
    check(containerVideoSignal("unknown", "bt2020nc", "bt709", "bt2020") ==
              colorSignal(9, 1, 9), "container bt2020 sdr");
    check(containerVideoSignal("unknown", "unknown", "unknown", "unknown", true) ==
              packColorSignal(2, 2, 2, true), "yuvj420p implies full range");

    bool threw = false;
    try {
        (void)containerVideoSignal("tv", "bt709", "smpte2084", "bt2020");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "HDR transfer rejected rather than mis-tagged SDR");
    threw = false;
    try {
        (void)colorPrimariesCode("not-a-primaries");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "unknown primaries name rejected");
}
void testParitySei() {
    ParitySeiOptions options;
    options.gop = 120;
    options.fpsNumerator = 24;
    options.fpsDenominator = 1;
    options.initialQp = 30;
    const std::string expected =
        "cabac=0 ref=1 deblock=0:0:0 analyse=0:0 me=dia subme=0 psy=1 psy_rd=0.00:0.00 "
        "mixed_ref=0 me_range=16 chroma_me=1 trellis=0 8x8dct=0 cqm=0 deadzone=21,11 "
        "fast_pskip=1 chroma_qp_offset=0 threads=1 lookahead_threads=1 sliced_threads=0 "
        "nr=0 decimate=1 interlaced=0 bluray_compat=0 constrained_intra=0 bframes=0 weightp=0 "
        "keyint=120 keyint_min=12 scenecut=0 intra_refresh=0 rc=cqp mbtree=0 qp=30 ip_ratio=1.40 aq=0";
    check(parityOptionString(options) == expected, "x264 core 164 ultrafast option string");
    options.pureUltrafast = true;
    check(parityOptionString(options).find("psy_rd=1.00:0.00") != std::string::npos,
          "pure ultrafast default psy-rd option string");
    options.pureUltrafast = false;
    options.superfast = true;
    options.cabac = true;
    options.subme = 1;
    options.gop = 250;
    const std::string superfast = parityOptionString(options);
    check(superfast.find("analyse=0x1:0x1") != std::string::npos, "superfast analyse flags");
    check(superfast.find("keyint=250 keyint_min=24") != std::string::npos, "x264 keyint_min rounding");
    check(superfast.find("cabac=1") == 0, "CABAC option string");
    options.superfast = false;
    options.veryfast = true;
    options.subme = 2;
    const std::string veryfast = parityOptionString(options);
    check(veryfast.find("analyse=0x1:0x111") != std::string::npos, "veryfast analyse flags");
    check(veryfast.find("me=hex subme=2") != std::string::npos, "veryfast HEX and subme option string");
    ParitySeiOptions faster;
    faster.references = 2;
    faster.subme = 4;
    faster.analyse = "0x1:0x1";
    faster.me = "hex";
    const std::string fasterOptions = parityOptionString(faster);
    check(fasterOptions.find("ref=2") != std::string::npos, "faster reference option string");
    check(fasterOptions.find("analyse=0x1:0x1 me=hex subme=4") != std::string::npos,
          "faster P16 HEX/subme option string");
    check(fasterOptions.find("trellis=0") != std::string::npos, "faster constrained trellis option string");

    ParitySeiOptions fastProfile;
    fastProfile.references = 2;
    fastProfile.subme = 6;
    fastProfile.analyse = "0x1:0x1";
    fastProfile.me = "hex";
    fastProfile.psy = false;
    fastProfile.chromaMe = false;
    fastProfile.fastPskip = false;
    const std::string fastOptions = parityOptionString(fastProfile);
    check(fastOptions.find("psy=0 mixed_ref=0 me_range=16 chroma_me=0") != std::string::npos,
          "strict subme6 psy/chroma/reference option string");
    check(fastOptions.find("psy_rd") == std::string::npos,
          "no-psy omits psy-rd option string");
    check(fastOptions.find("fast_pskip=0") != std::string::npos,
          "strict subme6 fast-pskip option string");
    check(fastOptions.find("decimate=1") != std::string::npos,
          "strict subme6 decimation default remains explicit");
    fastProfile.decimate = false;
    check(parityOptionString(fastProfile).find("decimate=0") != std::string::npos,
          "strict subme6 no-decimation option string");

    const auto sei = makeParitySeiNal(ParitySeiOptions{});
    check(sei.size() > 16 && static_cast<unsigned char>(sei[3]) == 6, "SEI NAL header");
    const unsigned char inputBytes[] = {
        0, 0, 0, 1, 9, 16,       // AUD
        0, 0, 0, 1, 0x67, 0x42, // SPS
        0, 0, 0, 1, 0x68, 0xce, // PPS
        0, 0, 1, 0x65, 0x88,    // IDR, short slice start code
    };
    const char* inputBegin = reinterpret_cast<const char*>(inputBytes);
    const std::vector<char> input(inputBegin, inputBegin + sizeof(inputBytes));
    const auto output = insertParitySei(input.data(), static_cast<std::uint32_t>(input.size()), sei);
    check(output.size() == input.size() + sei.size(), "SEI insertion size");
    check(output.size() >= 18 + sei.size() && std::equal(sei.begin(), sei.end(), output.begin() + 18),
          "SEI follows PPS");
    const auto duplicate = insertParitySei(output.data(), static_cast<std::uint32_t>(output.size()), sei);
    check(duplicate.size() == output.size(), "existing SEI is not duplicated");
    bool duplicateInserted = true, duplicatePresent = false;
    (void)insertParitySei(output.data(), static_cast<std::uint32_t>(output.size()), sei,
                          &duplicateInserted, &duplicatePresent);
    check(!duplicateInserted && duplicatePresent, "SEI insertion reports an existing SEI");
    const unsigned char multiPpsBytes[] = {
        0, 0, 0, 1, 0x68, 0xce,       // first PPS
        0, 0, 0, 1, 0x68, 0xcf,       // repeated PPS at a later IDR
        0, 0, 1, 0x65, 0x88,
    };
    const char* multiPpsBegin = reinterpret_cast<const char*>(multiPpsBytes);
    const std::vector<char> multiPpsInput(multiPpsBegin, multiPpsBegin + sizeof(multiPpsBytes));
    bool multiInserted = false, multiPresent = false;
    const auto multi = insertParitySei(multiPpsInput.data(), static_cast<std::uint32_t>(multiPpsInput.size()),
                                       sei, &multiInserted, &multiPresent);
    check(multiInserted && !multiPresent && multi.size() == multiPpsInput.size() + sei.size() &&
          std::equal(sei.begin(), sei.end(), multi.begin() + 6),
          "only the first repeated PPS receives the settings SEI");
    const auto withoutAud = stripParityAud(input.data(), static_cast<std::uint32_t>(input.size()));
    check(withoutAud.size() == input.size() - 6, "AUD removal size");
    check(withoutAud.size() >= 5 && static_cast<unsigned char>(withoutAud[4]) == 0x67,
          "AUD removal preserves the following SPS start code");
    const unsigned char pBytes[] = { 0, 0, 1, 0x41, 0x88 };
    const char* pBegin = reinterpret_cast<const char*>(pBytes);
    const std::vector<char> pInput(pBegin, pBegin + sizeof(pBytes));
    const auto normalized = normalizeParityStartCodes(pInput.data(), static_cast<std::uint32_t>(pInput.size()));
    check(normalized.size() == pInput.size() + 1 && normalized[3] == 1 && normalized[4] == 0x41,
          "P slice start code is normalized to four bytes");

    // A word-aligned PPS slot can have a zero padding byte before a four-byte
    // SEI prefix.  x264 instead keeps the five-byte PPS RBSP and uses a short
    // SEI prefix; normalization must remove the padding without changing RBSP.
    const unsigned char paddedBytes[] = {
        0, 0, 0, 1, 0x68, 0xce, 0x03, 0x1c, 0x80, 0,
        0, 0, 0, 1, 0x06, 0x05,
    };
    const char* paddedBegin = reinterpret_cast<const char*>(paddedBytes);
    const std::vector<char> paddedInput(paddedBegin, paddedBegin + sizeof(paddedBytes));
    const auto canonical = normalizeParityStartCodes(paddedInput.data(), static_cast<std::uint32_t>(paddedInput.size()));
    const unsigned char canonicalBytes[] = {
        0, 0, 0, 1, 0x68, 0xce, 0x03, 0x1c, 0x80,
        0, 0, 1, 0x06, 0x05,
    };
    check(canonical.size() == sizeof(canonicalBytes) &&
          std::equal(canonical.begin(), canonical.end(), reinterpret_cast<const char*>(canonicalBytes)),
          "parity normalization removes slot padding and canonicalizes SEI prefix");

    const unsigned char twoSliceBytes[] = {
        0, 0, 0, 1, 0x41, 0x88,       // first P slice: long start code
        0, 0, 1, 0x41, 0x99,          // later slice: short start code
    };
    const char* twoSliceBegin = reinterpret_cast<const char*>(twoSliceBytes);
    const std::vector<char> twoSliceInput(twoSliceBegin, twoSliceBegin + sizeof(twoSliceBytes));
    const auto twoSlices = normalizeParityStartCodes(twoSliceInput.data(), static_cast<std::uint32_t>(twoSliceInput.size()));
    const unsigned char twoSliceExpected[] = {
        0, 0, 0, 1, 0x41, 0x88,
        0, 0, 1, 0x41, 0x99,
    };
    check(twoSlices.size() == sizeof(twoSliceExpected) &&
          std::equal(twoSlices.begin(), twoSlices.end(), reinterpret_cast<const char*>(twoSliceExpected)),
          "only the first access-unit NAL receives a long start code");

    // CABAC slice payloads are length-delimited and may end in zero. The GPU
    // emits short slice prefixes, so a payload zero immediately before the
    // next prefix must not be mistaken for a four-byte start code or trimmed.
    const unsigned char cabacZeroBytes[] = {
        0, 0, 0, 1, 0x09, 0x80,       // AUD: long prefix
        0, 0, 1, 0x41, 0x88, 0,       // first slice: short prefix, zero payload tail
        0, 0, 1, 0x41, 0x99,          // later slice: short prefix
    };
    const char* cabacZeroBegin = reinterpret_cast<const char*>(cabacZeroBytes);
    const std::vector<char> cabacZeroInput(cabacZeroBegin, cabacZeroBegin + sizeof(cabacZeroBytes));
    const auto cabacWithoutAud = stripParityAud(cabacZeroInput.data(), static_cast<std::uint32_t>(cabacZeroInput.size()));
    const auto cabacNormalized = normalizeParityStartCodes(cabacWithoutAud.data(),
                                                            static_cast<std::uint32_t>(cabacWithoutAud.size()), true);
    const unsigned char cabacZeroExpected[] = {
        0, 0, 0, 1, 0x41, 0x88, 0,    // first AU NAL: long prefix, payload preserved
        0, 0, 1, 0x41, 0x99,
    };
    check(cabacNormalized.size() == sizeof(cabacZeroExpected) &&
          std::equal(cabacNormalized.begin(), cabacNormalized.end(), reinterpret_cast<const char*>(cabacZeroExpected)),
          "CABAC normalization preserves a zero payload byte before the next prefix");
}
void testReferenceListMetadata() {
    using namespace x264_reference;
    check(x264TemporalDistanceScale(6, 0, 8) == 192,
          "temporal scale uses x264 POC ratio");
    check(x264TemporalDistanceScale(2, 0, 8) == 64,
          "temporal scale rounds before shifting");
    check(x264TemporalDistanceScale(6, 4, 8) == 128,
          "temporal scale uses current L0 POC");
    check(x264TemporalDistanceScale(2, 8, 0) == 192,
          "temporal scale handles negative POC distance");
    check(x264TemporalDistanceScale(6, 0, 0) == 256,
          "zero temporal distance uses unity scale");
    check(x264BipredWeight(2, 0, 8) == 48,
          "bipred weight uses the list0 POC ratio");
    check(x264BipredWeight(6, 4, 8) == 32,
          "equal list weights use the unweighted average");
    check(x264BipredWeight(2, 8, 0) == 16,
          "negative POC distance preserves signed bipred rounding");
    check(x264BipredWeight(6, 0, 0) == 32,
          "zero bipred distance uses the unweighted average");
    check(x264BipredWeight(2, 0, 8, false) == 32,
          "disabled weighted bipred always uses 32");

    std::vector<ReferencePicture> dpb;
    dpb.push_back({0, 0, 0});
    dpb.push_back({4, 1, 8});
    dpb.push_back({2, 2, 4});
    std::vector<PictureReferenceInfo> history(5);
    history[2].list[0].count = 1;
    history[2].list[0].entries[0].poc = 0;
    history[4].list[0].count = 1;
    history[4].list[0].entries[0].poc = 0;

    const auto first = buildPictureReferenceInfo(dpb, history, 1, 2, 3, 2, false);
    check(first.list[0].count == 1 && first.list[0].entries[0].display == 0,
          "reference list0 contains past pictures");
    check(first.list[1].count == 2 && first.list[1].entries[0].display == 2 &&
          first.list[1].entries[1].display == 4,
          "reference list1 is stable-sorted by display distance");
    check(first.colList0Count == 1 && first.colToList0[2] == 0,
          "collocated L0 POC maps to current L0");
    check(first.temporalScale[0] == 128, "scheduler metadata carries temporal scale");
    check(!first.directSpatial, "matching first L0 POC preserves requested temporal direct");

    const auto second = buildPictureReferenceInfo(dpb, history, 3, 6, 3, 2, false);
    check(second.list[0].count == 2 && second.list[0].entries[0].display == 2 &&
          second.list[0].entries[1].display == 0,
          "reference list0 uses nearest-first order");
    check(second.colToList0[2] == 1,
          "collocated POC remapping uses current list order");
    check(second.temporalScale[0] == 128 && second.temporalScale[1] == 192,
          "each current L0 reference gets its own temporal scale");
    check(second.directSpatial, "POC mismatch forces spatial direct");

    const auto packed = packPictureReferenceInfo(second);
    check(packed[0] == 2 && packed[1] == 1, "BAux metadata list counts");
    check(packed[2] == second.list[0].entries[0].slot &&
          packed[18] == second.list[1].entries[0].slot,
          "BAux metadata ordered reference slots");
    check(static_cast<std::int32_t>(packed[36]) == 1,
          "BAux metadata preserves signed collocated mapping");
    check(static_cast<std::int32_t>(packed[52]) == 128 &&
          static_cast<std::int32_t>(packed[53]) == 192,
          "BAux metadata temporal scale array");
    check(static_cast<std::int32_t>(packed[68]) == 32 &&
          static_cast<std::int32_t>(packed[68 + 16]) == 16,
          "BAux metadata packs the L0/L1 bipred-weight table");

    const auto limited = buildPictureReferenceInfo(dpb, history, 3, 6, 1, 1, true);
    check(limited.list[0].count == 1 && limited.list[1].count == 1,
          "reference and reorder limits are applied after sorting");

    check(x264ReferenceMetadataWords == 358, "reference metadata includes reorder flags and operations");
    {
        PictureReferenceInfo info;
        auto& l0 = info.list[0];
        l0.availableCount = 3;
        l0.count = 2; // the third entry must still participate in reorder detection
        l0.entries[0].poc = 6; l0.entries[0].frameNum = 2;
        l0.entries[1].poc = 4; l0.entries[1].frameNum = 3;
        l0.entries[2].poc = 5; l0.entries[2].frameNum = 4;
        auto& l1 = info.list[1];
        l1.availableCount = l1.count = 2;
        l1.entries[0].poc = 8; l1.entries[0].frameNum = 1;
        l1.entries[1].poc = 10; l1.entries[1].frameNum = 2;
        applyReferenceReorder(info, 5, 4, true);
        check(info.reorderFlags[0] == 1 && info.reorderFlags[1] == 0,
              "B reorder detection uses pre-limit POC order and list-specific defaults");
        check(info.reorderOps[0][0] == 2 && info.reorderOps[0][1] == 0x10000u,
              "B reorder operations use frame_num deltas and idc");
        const auto reorderedPacked = packPictureReferenceInfo(info);
        check(reorderedPacked[324] == 1 && reorderedPacked[326] == 2 &&
              reorderedPacked[327] == 0x10000u,
              "BAux metadata packs reorder flags and operations");
        l0.entries[0].frameNum = 5;
        applyReferenceReorder(info, 5, 4, true);
        check((info.reorderOps[0][0] & 0xffffu) == 15,
              "zero frame_num difference uses the masked -1 argument");
    }
    {
        PictureReferenceInfo info;
        auto& l0 = info.list[0];
        l0.availableCount = l0.count = 2;
        l0.entries[0].frameNum = 2;
        l0.entries[1].frameNum = 4;
        applyReferenceReorder(info, 5, 4, false);
        check(info.reorderFlags[0] == 1 && info.reorderOps[0][0] == 2 &&
              info.reorderOps[0][1] == 0x10001u,
              "P reorder detection and operations use frame_num order");
    }

    history[4].list[0].entries[0].poc = 4;
    const auto spatial = buildPictureReferenceInfo(dpb, history, 3, 6, 3, 2, false);
    check(!spatial.directSpatial, "matching first L0 POC preserves requested temporal direct");
}

void testSchedulerReferenceMetadata() {
    const auto order = buildX264Schedule(6, 4, 3, 3, true);
    const Pic* bRef = nullptr;
    const Pic* ordinaryB = nullptr;
    const Pic* anchor = nullptr;
    for (const auto& pic : order) {
        if (pic.display == 1) bRef = &pic;
        if (pic.display == 2) ordinaryB = &pic;
        if (pic.display == 3) anchor = &pic;
    }
    check(bRef && ordinaryB && anchor, "scheduler metadata fixture contains B pictures");
    if (!bRef || !ordinaryB || !anchor) return;
    check(bRef->refInfo.list[1].count == 1 &&
          bRef->refInfo.list[1].entries[0].display == 3,
          "B-reference receives its future anchor list");
    check(bRef->refInfo.colToList0[2] == 0 &&
          bRef->refInfo.temporalScale[0] == 85,
          "B-reference carries collocated mapping and scale");
    check(ordinaryB->refInfo.list[0].count == 2 &&
          ordinaryB->refInfo.list[0].entries[0].display == 1,
          "later B sees the encoded B-reference in L0");
    check(ordinaryB->refInfo.colToList0[2] == 1,
          "later B remaps the anchor collocated L0 POC");
    check(anchor->refInfo.list[1].count == 0 && anchor->refInfo.list[0].count == 1,
          "P anchor has no future list");
}

} // namespace

int main() {
    testScheduleNoB();
    testScheduleB();
    testScheduleBPartialGop();
    testScheduleX264NonAdaptivePyramid();
    testScheduleX264AdaptiveMediumTrace();
    testReferenceListMetadata();
    testSchedulerReferenceMetadata();
    testPlannerConstant();
    testPlannerDuplicatePinning();
    testPlannerThrowsOnEmpty();
    testFrameSource();
    testColorVuiRules();
    testParitySei();
    if (failures) {
        std::cerr << failures << " unit test(s) failed\n";
        return 1;
    }
    std::cout << "all unit tests passed\n";
    return 0;
}
