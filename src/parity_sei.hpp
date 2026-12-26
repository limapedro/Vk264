#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// Parameters needed to reproduce x264 core 164's fixed-QP early-preset
// settings SEI.  The encoder enables this path for the constrained
// ultrafast/superfast/veryfast profiles; other rate-control and preset
// combinations have different option strings and are deliberately left unchanged.
struct ParitySeiOptions {
    bool cabac = false;
    bool superfast = false;
    bool veryfast = false;
    bool pureUltrafast = false;
    std::uint32_t references = 1;
    std::uint32_t deblock = 0;
    std::uint32_t subme = 0;
    std::uint32_t gop = 250;
    std::uint32_t fpsNumerator = 25;
    std::uint32_t fpsDenominator = 1;
    std::uint32_t initialQp = 30;
    // Optional overrides for profiles whose option dump is not one of the
    // original ultrafast/superfast/veryfast presets.
    std::string_view analyse;
    std::string_view me;
    std::uint32_t trellis = 0;
    // Strict-profile overrides. Defaults preserve the existing constrained
    // ultrafast/superfast/veryfast/faster option strings byte-for-byte.
    bool psy = true;
    std::string_view psyRd; // empty selects pureUltrafast's legacy default
    std::uint32_t mixedRef = 0;
    std::uint32_t meRange = 16;
    bool chromaMe = true;
    bool fastPskip = true;
    bool decimate = true;
    std::uint32_t weightp = 0;
};

inline std::string paritySeiHex(std::uint32_t value) {
    if (!value) return "0";
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

inline std::string parityOptionString(const ParitySeiOptions& p) {
    const std::uint32_t fps = p.fpsDenominator ? p.fpsNumerator / p.fpsDenominator : 0u;
    std::uint32_t keyintMin = std::min(p.gop / 10u, fps);
    keyintMin = std::max(1u, std::min(keyintMin, p.gop / 2u + 1u));
    const std::string analyse = !p.analyse.empty() ? std::string(p.analyse) :
        (p.veryfast ? "0x1:0x111" : (p.superfast ? "0x1:0x1" : "0:0"));
    const std::string me = !p.me.empty() ? std::string(p.me) : (p.veryfast ? "hex" : "dia");
    const std::string psyRd = !p.psyRd.empty() ? std::string(p.psyRd) :
        (p.pureUltrafast ? "1.00:0.00" : "0.00:0.00");
    std::ostringstream out;
    out << "cabac=" << (p.cabac ? 1 : 0)
        << " ref=" << p.references
        << " deblock=" << (p.deblock ? 1 : 0) << ":0:0"
        << " analyse=" << analyse
        << " me=" << me << " subme=" << p.subme
        << " psy=" << (p.psy ? 1 : 0);
    if (p.psy)
        out << " psy_rd=" << psyRd;
    out << " mixed_ref=" << p.mixedRef << " me_range=" << p.meRange
        << " chroma_me=" << (p.chromaMe ? 1 : 0)
        << " trellis=" << p.trellis << " 8x8dct=0 cqm=0 deadzone=21,11 fast_pskip="
        << (p.fastPskip ? 1 : 0)
        << " chroma_qp_offset=0 threads=1 lookahead_threads=1 sliced_threads=0"
        << " nr=0 decimate=" << (p.decimate ? 1 : 0)
        << " interlaced=0 bluray_compat=0 constrained_intra=0"
        << " bframes=0 weightp=" << p.weightp
        << " keyint=" << p.gop << " keyint_min=" << keyintMin
        << " scenecut=0 intra_refresh=0 rc=cqp mbtree=0 qp=" << p.initialQp
        << " ip_ratio=1.40 aq=0";
    return out.str();
}

inline std::vector<char> makeParitySeiNal(const ParitySeiOptions& p) {
    static constexpr unsigned char uuid[16] = {
        0xdc, 0x45, 0xe9, 0xbd, 0xe6, 0xd9, 0x48, 0xb7,
        0x96, 0x2c, 0xd8, 0x20, 0xd9, 0x23, 0xee, 0xef,
    };
    const std::string text = "x264 - core 164 - H.264/MPEG-4 AVC codec - Copyleft 2003-2024 - "
                             "http://www.videolan.org/x264.html - options: " + parityOptionString(p);
    std::vector<unsigned char> payload;
    payload.insert(payload.end(), std::begin(uuid), std::end(uuid));
    payload.insert(payload.end(), text.begin(), text.end());
    payload.push_back(0); // x264 includes the terminating NUL in the SEI payload

    std::vector<unsigned char> rbsp;
    rbsp.push_back(5); // SEI_USER_DATA_UNREGISTERED
    std::size_t remaining = payload.size();
    while (remaining >= 255) {
        rbsp.push_back(255);
        remaining -= 255;
    }
    rbsp.push_back(static_cast<unsigned char>(remaining));
    rbsp.insert(rbsp.end(), payload.begin(), payload.end());
    rbsp.push_back(0x80); // byte-aligned RBSP trailing bits

    std::vector<char> nal;
    auto byte = [&](unsigned value) { nal.push_back(static_cast<char>(value & 255u)); };
    // x264 uses a short start code for SEI following SPS/PPS.
    byte(0); byte(0); byte(1); byte(6);
    unsigned zeroBytes = 0;
    for (unsigned value : rbsp) {
        if (zeroBytes == 2 && value <= 3) {
            byte(3);
            zeroBytes = 0;
        }
        byte(value);
        zeroBytes = value == 0 ? zeroBytes + 1 : 0;
    }
    return nal;
}

// x264-default parity streams do not write access unit delimiters.  The
// GPU entropy writer still emits them because its word-aligned slots rely on
// the prefix bytes when choosing Annex-B start-code lengths.  Remove complete
// AUD records here, after assembly, rather than changing the shader's byte
// packing.  Record boundaries deliberately include any zero padding between
// slots, just like insertParitySei() below.
inline std::vector<char> stripParityAud(const char* data, std::uint32_t size) {
    if (!size) return {};
    struct Record { std::size_t start, payload, end; unsigned type; };
    std::vector<Record> records;
    std::size_t index = 0;
    while (index + 3 <= size) {
        std::size_t prefix = 0;
        if (index + 4 <= size && data[index] == 0 && data[index + 1] == 0 &&
            data[index + 2] == 0 && data[index + 3] == 1) prefix = 4;
        else if (data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1) prefix = 3;
        if (!prefix) { ++index; continue; }
        records.push_back({index, index + prefix, 0, 0});
        index += prefix;
    }
    for (std::size_t i = 0; i < records.size(); ++i) {
        records[i].end = i + 1 < records.size() ? records[i + 1].start : size;
        if (records[i].payload < records[i].end)
            records[i].type = static_cast<unsigned char>(data[records[i].payload]) & 31u;
    }
    std::vector<char> output;
    std::size_t cursor = 0;
    bool removed = false;
    for (const auto& record : records) {
        if (record.type != 9) continue;
        output.insert(output.end(), data + cursor, data + record.start);
        cursor = record.end;
        removed = true;
    }
    if (!removed) return std::vector<char>(data, data + size);
    output.insert(output.end(), data + cursor, data + size);
    return output;
}

// x264's default Annex-B writer uses a four-byte start code for the first NAL
// of each access unit and for SPS/PPS, and a three-byte code for later NALs.
// The caller supplies one access unit at a time, so record zero is that AU's
// first NAL. The GPU writer word-aligns slots, which can leave zero padding
// before the next prefix and can make a short prefix look like a longer one.
// Rebuild only the container framing here; NAL payload bytes (including
// emulation prevention) are copied verbatim. In CABAC mode the input uses the
// repacked path's short slice prefixes and payload zeros are preserved. The
// final NAL is left untouched because trailing zero bytes can be significant
// to some non-parity writers.
inline std::vector<char> normalizeParityStartCodes(const char* data, std::uint32_t size,
                                                     bool cabacGpuShortSlices = false) {
    if (!size) return {};
    struct Record { std::size_t start, payload, end; unsigned type, prefix; };
    std::vector<Record> records;
    std::size_t index = 0;
    while (index + 3 <= size) {
        std::size_t recordStart = index, payload = 0, prefix = 0;
        if (index + 4 <= size && data[index] == 0 && data[index + 1] == 0 &&
            data[index + 2] == 0 && data[index + 3] == 1) {
            if (cabacGpuShortSlices && index + 4 < size) {
                const unsigned nextType = static_cast<unsigned char>(data[index + 4]) & 31u;
                if (nextType != 7 && nextType != 8 && nextType != 9) {
                    // CABAC can leave a zero at the end of a slice payload.
                    // The GPU still emits short slice prefixes, so in
                    // 00 00 00 01 <slice> the first zero belongs to that
                    // payload and the short prefix starts at the next byte.
                    recordStart = index + 1;
                    payload = index + 4;
                    prefix = 3;
                } else {
                    payload = index + 4;
                    prefix = 4;
                }
            } else {
                payload = index + 4;
                prefix = 4;
            }
        } else if (data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1) {
            payload = index + 3;
            prefix = 3;
        }
        if (!prefix) { ++index; continue; }
        records.push_back({recordStart, payload, 0, 0, static_cast<unsigned>(prefix)});
        index = recordStart + prefix;
    }
    if (records.empty()) return std::vector<char>(data, data + size);
    for (std::size_t i = 0; i < records.size(); ++i) {
        records[i].end = i + 1 < records.size() ? records[i + 1].start : size;
        if (records[i].payload < records[i].end)
            records[i].type = static_cast<unsigned char>(data[records[i].payload]) & 31u;
    }
    std::vector<char> output;
    auto appendPrefix = [&](unsigned prefix) {
        if (prefix == 4) output.push_back(0);
        output.push_back(0);
        output.push_back(0);
        output.push_back(1);
    };
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& record = records[i];
        if (i == 0) output.insert(output.end(), data, data + record.start);
        std::size_t payloadEnd = record.end;
        if (!cabacGpuShortSlices && i + 1 < records.size()) {
            // CAVLC ends with rbsp_stop_one_bit, so zero bytes immediately
            // before the next start code are GPU slot padding. CABAC payload
            // is length-delimited by the repack path and may legitimately end
            // in zero; preserve every payload byte in that mode.
            while (payloadEnd > record.payload && data[payloadEnd - 1] == 0) --payloadEnd;
        }
        const unsigned prefix = (i == 0 || record.type == 7 || record.type == 8) ? 4u : 3u;
        appendPrefix(prefix);
        if (payloadEnd > record.payload)
            output.insert(output.end(), data + record.payload, data + payloadEnd);
    }
    return output;
}

inline std::vector<char> insertParitySei(const char* data, std::uint32_t size,
                                         const std::vector<char>& sei,
                                         bool* insertedOut = nullptr, bool* presentOut = nullptr) {
    if (insertedOut) *insertedOut = false;
    if (presentOut) *presentOut = false;
    if (!size || sei.empty()) return {};
    struct Record { std::size_t start, payload, end; unsigned type; };
    std::vector<Record> records;
    std::size_t index = 0;
    while (index + 3 <= size) {
        std::size_t prefix = 0;
        if (index + 4 <= size && data[index] == 0 && data[index + 1] == 0 &&
            data[index + 2] == 0 && data[index + 3] == 1) prefix = 4;
        else if (data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1) prefix = 3;
        if (!prefix) { ++index; continue; }
        records.push_back({index, index + prefix, 0, 0});
        index += prefix;
    }
    for (std::size_t i = 0; i < records.size(); ++i) {
        records[i].end = i + 1 < records.size() ? records[i + 1].start : size;
        if (records[i].payload < records[i].end)
            records[i].type = static_cast<unsigned char>(data[records[i].payload]) & 31u;
    }
    bool alreadyHasSei = false;
    for (const auto& record : records) alreadyHasSei = alreadyHasSei || record.type == 6;
    if (presentOut) *presentOut = alreadyHasSei;
    if (alreadyHasSei) return std::vector<char>(data, data + size);

    std::vector<char> output;
    std::size_t cursor = 0;
    bool inserted = false;
    for (const auto& record : records) {
        // x264 writes its version SEI after the first PPS only, even when
        // later IDRs repeat SPS/PPS.
        if (record.type != 8 || inserted) continue;
        output.insert(output.end(), data + cursor, data + record.end);
        output.insert(output.end(), sei.begin(), sei.end());
        cursor = record.end;
        inserted = true;
    }
    if (!inserted) return std::vector<char>(data, data + size);
    if (insertedOut) *insertedOut = true;
    output.insert(output.end(), data + cursor, data + size);
    return output;
}
