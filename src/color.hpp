#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

// H.264 VUI colour signalling shared by raw inputs, containers and OBS.
// This is deliberately header-only and Vulkan-free so the mapping rules can
// be exercised by vk264_unit_tests on GPU-less machines.
namespace vk264 {

inline constexpr std::uint32_t unspecifiedColor = 2; // H.264 "unspecified"

inline constexpr std::uint32_t colorSignal(std::uint32_t primaries,
                                           std::uint32_t transfer,
                                           std::uint32_t matrix) {
    return (primaries << 8u) | (transfer << 16u) | (matrix << 24u);
}

inline constexpr std::uint32_t packColorSignal(std::uint32_t primaries,
                                                std::uint32_t transfer,
                                                std::uint32_t matrix,
                                                bool fullRange) {
    return colorSignal(primaries, transfer, matrix) | std::uint32_t(fullRange);
}

inline bool colorDescriptionPresent(std::uint32_t videoSignal) {
    const auto primaries = (videoSignal >> 8u) & 255u;
    const auto transfer = (videoSignal >> 16u) & 255u;
    const auto matrix = (videoSignal >> 24u) & 255u;
    return primaries != unspecifiedColor || transfer != unspecifiedColor ||
           matrix != unspecifiedColor;
}

// An explicit "--range limited" value is represented as (2,2,2) with the
// range bit clear. x264 omits the whole video_signal_type block in that case
// (range is not full and none of the colour description fields is set), so
// keep the same rule here.
inline bool videoSignalTypePresent(std::uint32_t videoSignal) {
    if (videoSignal == 0u) return false;
    return (videoSignal & 1u) != 0u || colorDescriptionPresent(videoSignal);
}

inline std::uint32_t colorPrimariesCode(std::string_view name) {
    if (name.empty() || name == "unknown" || name == "unspecified" || name == "reserved")
        return unspecifiedColor;
    if (name == "bt709") return 1;
    if (name == "bt470m") return 4;
    if (name == "bt470bg") return 5;
    if (name == "smpte170m") return 6;
    if (name == "smpte240m") return 7;
    if (name == "film") return 8;
    if (name == "bt2020") return 9;
    if (name == "smpte428") return 10;
    if (name == "smpte431") return 11;
    if (name == "smpte432") return 12;
    if (name == "jedec-p22") return 22;
    if (name == "ebu3213-e") return 22;
    throw std::runtime_error("Unsupported container colour primaries: " + std::string(name));
}

inline std::uint32_t colorTransferCode(std::string_view name) {
    if (name.empty() || name == "unknown" || name == "unspecified" || name == "reserved")
        return unspecifiedColor;
    if (name == "bt709") return 1;
    if (name == "gamma22") return 4;
    if (name == "gamma28") return 5;
    if (name == "smpte170m") return 6;
    if (name == "smpte240m") return 7;
    if (name == "linear") return 8;
    if (name == "log") return 9;
    if (name == "log_sqrt") return 10;
    if (name == "iec61966-2-4") return 11;
    if (name == "bt1361e") return 12;
    if (name == "iec61966-2-1") return 13;
    if (name == "bt2020-10") return 14;
    if (name == "bt2020-12") return 15;
    if (name == "smpte2084") return 16;
    if (name == "smpte428") return 17;
    if (name == "arib-std-b67") return 18;
    throw std::runtime_error("Unsupported container transfer characteristic: " + std::string(name));
}

inline std::uint32_t colorMatrixCode(std::string_view name) {
    if (name.empty() || name == "unknown" || name == "unspecified" || name == "reserved")
        return unspecifiedColor;
    if (name == "gbr" || name == "rgb") return 0;
    if (name == "bt709") return 1;
    if (name == "fcc") return 4;
    if (name == "bt470bg") return 5;
    if (name == "smpte170m") return 6;
    if (name == "smpte240m") return 7;
    if (name == "ycgco") return 8;
    if (name == "bt2020nc") return 9;
    if (name == "bt2020c") return 10;
    if (name == "smpte2085") return 11;
    throw std::runtime_error("Unsupported container colour matrix: " + std::string(name));
}

inline std::uint32_t colorRangeFull(std::string_view name, bool jpegPixelFormat = false) {
    if (name == "pc" || name == "jpeg" || name == "full") return 1;
    if (name == "tv" || name == "mpeg" || name == "limited") return 0;
    if (name.empty() || name == "unknown" || name == "unspecified") return jpegPixelFormat ? 1u : 0u;
    throw std::runtime_error("Unsupported container colour range: " + std::string(name));
}

inline std::uint32_t containerVideoSignal(std::string_view range,
                                          std::string_view matrix,
                                          std::string_view transfer,
                                          std::string_view primaries,
                                          bool jpegPixelFormat = false) {
    const auto p = colorPrimariesCode(primaries);
    const auto t = colorTransferCode(transfer);
    const auto m = colorMatrixCode(matrix);
    const bool full = colorRangeFull(range, jpegPixelFormat) != 0u;
    // HDR and 10/12-bit transfer curves cannot be represented by this 8-bit
    // SDR encoder. Refuse instead of silently tagging the stream as SDR.
    if (t == 14 || t == 15 || t == 16 || t == 17 || t == 18)
        throw std::runtime_error("Container uses an HDR/wide-transfer colour curve; "
                                 "Vk264 is an 8-bit SDR 4:2:0 encoder. Transcode to SDR first.");
    // x264 derives video_signal_type_present from (format != 5 || full ||
    // colour_description_present). video_format is always 5 here.
    if (!full && p == unspecifiedColor && t == unspecifiedColor && m == unspecifiedColor)
        return 0u;
    return packColorSignal(p, t, m, full);
}

struct EffectiveColor {
    std::uint32_t primaries = unspecifiedColor;
    std::uint32_t transfer = unspecifiedColor;
    std::uint32_t matrix = unspecifiedColor;
    bool fullRange = false;
};

inline EffectiveColor effectiveColor(std::uint32_t videoSignal) {
    if (videoSignal == 0u || !videoSignalTypePresent(videoSignal)) return {};
    if (!colorDescriptionPresent(videoSignal)) {
        return {unspecifiedColor, unspecifiedColor, unspecifiedColor,
                (videoSignal & 1u) != 0u};
    }
    return {(videoSignal >> 8u) & 255u, (videoSignal >> 16u) & 255u,
            (videoSignal >> 24u) & 255u, (videoSignal & 1u) != 0u};
}

} // namespace vk264
