#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

// Parameters needed to reproduce x264 core 164's fixed-QP early-preset
// settings SEI.  The encoder enables this path for the constrained
// ultrafast/superfast/veryfast profiles; other rate-control and preset
// combinations have different option strings and are deliberately left unchanged.
struct ParitySeiOptions {
    bool cabac = false;
    bool superfast = false;
    bool veryfast = false;
    std::uint32_t references = 1;
    std::uint32_t deblock = 0;
    std::uint32_t subme = 0;
    std::uint32_t gop = 250;
    std::uint32_t fpsNumerator = 25;
    std::uint32_t fpsDenominator = 1;
    std::uint32_t initialQp = 30;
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
    std::ostringstream out;
    out << "cabac=" << (p.cabac ? 1 : 0)
        << " ref=" << p.references
        << " deblock=" << (p.deblock ? 1 : 0) << ":0:0"
        << " analyse=" << (p.veryfast ? "0x1:0x111" : (p.superfast ? "0x1:0x1" : "0:0"))
        << " me=" << (p.veryfast ? "hex" : "dia") << " subme=" << p.subme
        << " psy=1 psy_rd=0.00:0.00 mixed_ref=0 me_range=16 chroma_me=1"
        << " trellis=0 8x8dct=0 cqm=0 deadzone=21,11 fast_pskip=1"
        << " chroma_qp_offset=0 threads=1 lookahead_threads=1 sliced_threads=0"
        << " nr=0 decimate=1 interlaced=0 bluray_compat=0 constrained_intra=0"
        << " bframes=0 weightp=0"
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

// x264 does not write access unit delimiters in these parity streams.  The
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

inline std::vector<char> insertParitySei(const char* data, std::uint32_t size,
                                         const std::vector<char>& sei) {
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
    if (alreadyHasSei) return std::vector<char>(data, data + size);

    std::vector<char> output;
    std::size_t cursor = 0;
    bool inserted = false;
    for (const auto& record : records) {
        if (record.type != 8) continue; // PPS: x264 writes its version SEI next
        output.insert(output.end(), data + cursor, data + record.end);
        output.insert(output.end(), sei.begin(), sei.end());
        cursor = record.end;
        inserted = true;
    }
    if (!inserted) return std::vector<char>(data, data + size);
    output.insert(output.end(), data + cursor, data + size);
    return output;
}
