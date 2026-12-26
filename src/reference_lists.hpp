#pragma once

// Progressive x264 reference-list and temporal-direct metadata.
// This is host-side, fixed-size data: no Vulkan or encoder state is required.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace x264_reference {

inline constexpr std::uint32_t x264MaxReferenceCount = 16;
inline constexpr std::uint32_t x264InvalidReference = 0xffffffffu;

struct ReferenceListEntry {
    std::uint32_t display = x264InvalidReference;
    std::uint32_t slot = x264InvalidReference;
    std::int32_t poc = 0;
    std::uint32_t frameNum = 0;
};

struct ReferenceListInfo {
    std::array<ReferenceListEntry, x264MaxReferenceCount> entries{};
    std::uint32_t count = 0;
    // Number of sorted entries before the active-list limit.  x264 checks
    // reorder before limiting, but emits operations for the limited list.
    std::uint32_t availableCount = 0;
};

struct ReferencePicture {
    std::uint32_t display = 0;
    std::uint32_t slot = 0;
    std::int32_t poc = 0;
    std::uint32_t frameNum = 0;
};

struct PictureReferenceInfo {
    ReferenceListInfo list[2];
    // Indexed by collocated L0 ref + 2, covering -2..15.
    std::array<std::int32_t, 18> colToList0{};
    // dist_scale_factor[current L0 ref][collocated L1 ref 0].
    std::array<std::int32_t, 16> temporalScale{};
    // Implicit bipred weight for every current L0/L1 reference pair.
    // Indexed as list0 * 16 + list1; 32 is the unweighted average.
    std::array<std::int32_t, 256> bipredWeight{};
    std::array<std::int32_t, 16> colList0Poc{};
    std::uint32_t colList0Count = 0;
    bool directSpatial = true;
    // ref_pic_list_modification flags and packed (idc<<16)|arg operations.
    std::array<std::uint32_t, 2> reorderFlags{};
    std::array<std::array<std::uint32_t, x264MaxReferenceCount>, 2> reorderOps{};

    PictureReferenceInfo() {
        colToList0.fill(-2);
        colToList0[0] = -2; // ref -2
        colToList0[1] = -1; // ref -1
        temporalScale.fill(256);
        bipredWeight.fill(32);
    }
};

inline constexpr std::uint32_t x264ReferenceMetadataWords = 68 + 256 + 2 + 2 * 16;
inline constexpr std::uint32_t x264ReorderFlagsOffset = 324;
inline constexpr std::uint32_t x264ReorderOpsOffset = 326;

// BAux metadata relative words: counts, L0/L1 slots, colToList0, temporal
// scales, and the 16x16 implicit bipred-weight table.  The host places this
// array after the existing parity
// counter region; keeping the layout here makes it testable without Vulkan.
inline std::array<std::uint32_t, x264ReferenceMetadataWords>
packPictureReferenceInfo(const PictureReferenceInfo& info) {
    std::array<std::uint32_t, x264ReferenceMetadataWords> out{};
    out[0] = info.list[0].count;
    out[1] = info.list[1].count;
    for (std::uint32_t list = 0; list < 2; ++list) {
        for (std::uint32_t i = 0; i < info.list[list].count; ++i)
            out[2 + list * 16 + i] = info.list[list].entries[i].slot;
    }
    for (std::uint32_t i = 0; i < 18; ++i)
        out[34 + i] = static_cast<std::uint32_t>(info.colToList0[i]);
    for (std::uint32_t i = 0; i < 16; ++i)
        out[52 + i] = static_cast<std::uint32_t>(info.temporalScale[i]);
    for (std::uint32_t i = 0; i < 256; ++i)
        out[68 + i] = static_cast<std::uint32_t>(info.bipredWeight[i]);
    for (std::uint32_t list = 0; list < 2; ++list) {
        out[x264ReorderFlagsOffset + list] = info.reorderFlags[list];
        for (std::uint32_t i = 0; i < x264MaxReferenceCount; ++i)
            out[x264ReorderOpsOffset + list * x264MaxReferenceCount + i] = info.reorderOps[list][i];
    }
    return out;
}

inline std::int32_t x264ClipInt(std::int32_t value, std::int32_t low,
                                std::int32_t high) {
    return value < low ? low : (value > high ? high : value);
}

// Arithmetic right shift, including negative values, as used by x264 C on
// its supported compilers.  The wide intermediate keeps the helper total for
// all metadata inputs.
inline std::int32_t x264ShiftRightFloor(std::int64_t value, unsigned bits) {
    const std::int64_t divisor = std::int64_t(1) << bits;
    if (value >= 0) return static_cast<std::int32_t>(value / divisor);
    return static_cast<std::int32_t>(-((-value + divisor - 1) / divisor));
}

// x264_macroblock_bipred_init for progressive frames, with list1 ref 0.
inline std::int32_t x264TemporalDistanceScale(std::int32_t currentPoc,
                                               std::int32_t poc0,
                                               std::int32_t poc1) {
    const std::int32_t td = x264ClipInt(poc1 - poc0, -128, 127);
    if (td == 0) return 256;
    const std::int32_t tb = x264ClipInt(currentPoc - poc0, -128, 127);
    const std::int32_t tx = (16384 + (td < 0 ? -td : td) / 2) / td;
    return x264ClipInt(x264ShiftRightFloor(std::int64_t(tb) * tx + 32, 6),
                       -1024, 1023);
}

// x264_macroblock_bipred_init for progressive frames.  The returned value is
// the weight applied to list0; list1 receives 64-weight.  This is separate
// from temporal direct's dist_scale_factor, although both use the same POC
// ratio calculation.
inline std::int32_t x264BipredWeight(std::int32_t currentPoc,
                                     std::int32_t poc0, std::int32_t poc1,
                                     bool weightedBipred = true) {
    const std::int32_t td = x264ClipInt(poc1 - poc0, -128, 127);
    if (td == 0) return 32;
    const std::int32_t tb = x264ClipInt(currentPoc - poc0, -128, 127);
    const std::int32_t tx = (16384 + (td < 0 ? -td : td) / 2) / td;
    const std::int32_t scale = x264ClipInt(
        x264ShiftRightFloor(std::int64_t(tb) * tx + 32, 6), -1024, 1023);
    const std::int32_t scaled = x264ShiftRightFloor(scale, 2);
    if (weightedBipred && scaled >= -64 && scaled <= 128)
        return 64 - scaled;
    return 32;
}

// Build the two progressive reference lists from the DPB in decode order.
// x264 splits by POC, stable-sorts by display distance, and only then applies
// the list limits.  history is indexed by display and contains the metadata
// captured when each earlier picture was encoded.
inline PictureReferenceInfo buildPictureReferenceInfo(
    const std::vector<ReferencePicture>& dpb,
    const std::vector<PictureReferenceInfo>& history,
    std::uint32_t currentDisplay, std::int32_t currentPoc,
    std::uint32_t frameReferences, std::uint32_t maxList1References,
    bool requestedDirectSpatial = true, bool weightedBipred = true) {
    PictureReferenceInfo result;
    result.directSpatial = requestedDirectSpatial;

    for (int list = 0; list < 2; ++list) {
        std::vector<ReferencePicture> selected;
        selected.reserve(dpb.size());
        for (const auto& ref : dpb) {
            if ((list == 0 && ref.poc < currentPoc) ||
                (list == 1 && ref.poc > currentPoc))
                selected.push_back(ref);
        }
        const auto distance = [currentDisplay](const ReferencePicture& ref) {
            return ref.display > currentDisplay ? ref.display - currentDisplay
                                                : currentDisplay - ref.display;
        };
        std::stable_sort(selected.begin(), selected.end(),
                         [&](const ReferencePicture& a, const ReferencePicture& b) {
                             return distance(a) < distance(b);
                         });
        const std::uint32_t limit = std::min<std::uint32_t>(
            list == 0 ? frameReferences : maxList1References,
            x264MaxReferenceCount);
        auto& output = result.list[list];
        output.availableCount = static_cast<std::uint32_t>(std::min<std::size_t>(
            selected.size(), x264MaxReferenceCount));
        output.count = std::min(limit, output.availableCount);
        for (std::uint32_t i = 0; i < output.availableCount; ++i) {
            output.entries[i].display = selected[i].display;
            output.entries[i].slot = selected[i].slot;
            output.entries[i].poc = selected[i].poc;
            output.entries[i].frameNum = selected[i].frameNum;
        }
    }

    if (result.list[1].count == 0) return result;
    const std::uint32_t colDisplay = result.list[1].entries[0].display;
    if (colDisplay >= history.size()) return result;
    const auto& col = history[colDisplay];

    result.colList0Count = std::min(col.list[0].count, x264MaxReferenceCount);
    for (std::uint32_t i = 0; i < result.colList0Count; ++i) {
        const std::int32_t poc = col.list[0].entries[i].poc;
        result.colList0Poc[i] = poc;
        std::int32_t mapped = -2;
        for (std::uint32_t j = 0; j < result.list[0].count; ++j) {
            if (result.list[0].entries[j].poc == poc) {
                mapped = static_cast<std::int32_t>(j);
                break; // first POC match wins
            }
        }
        result.colToList0[i + 2] = mapped;
    }

    // x264 forces spatial direct when the collocated picture's first L0 POC
    // differs from the current picture's first L0 POC.
    if (col.list[0].count != 0 && result.list[0].count != 0 &&
        col.list[0].entries[0].poc != result.list[0].entries[0].poc)
        result.directSpatial = true;

    const std::int32_t poc1 = result.list[1].entries[0].poc;
    for (std::uint32_t i = 0; i < result.list[0].count; ++i)
        result.temporalScale[i] = x264TemporalDistanceScale(
            currentPoc, result.list[0].entries[i].poc, poc1);
    for (std::uint32_t i = 0; i < result.list[0].count; ++i) {
        for (std::uint32_t j = 0; j < result.list[1].count; ++j) {
            result.bipredWeight[i * 16 + j] = x264BipredWeight(
                currentPoc, result.list[0].entries[i].poc,
                result.list[1].entries[j].poc, weightedBipred);
        }
    }
    return result;
}

// Match encoder.c reference_check_reorder() followed by slice_header_init()'s
// ref_pic_list_order construction.  The sorted list is checked before active
// list limits; operations are emitted only for the limited active entries.
inline void applyReferenceReorder(PictureReferenceInfo& info,
                                  std::uint32_t currentFrameNum,
                                  int log2MaxFrameNum, bool isB) {
    info.reorderFlags.fill(0);
    for (auto& operations : info.reorderOps) operations.fill(0);
    if (log2MaxFrameNum < 1 || log2MaxFrameNum > 31) return;
    const std::uint32_t mask = (std::uint32_t(1) << log2MaxFrameNum) - 1u;
    const int listCount = isB ? 2 : 1;
    for (int list = 0; list < listCount; ++list) {
        const auto& listInfo = info.list[list];
        const std::uint32_t available = listInfo.availableCount ? listInfo.availableCount : listInfo.count;
        bool reorder = false;
        for (std::uint32_t i = 0; i + 1 < available; ++i) {
            const int frameDifference = static_cast<int>(listInfo.entries[i + 1].frameNum) -
                                        static_cast<int>(listInfo.entries[i].frameNum);
            const int pocDifference = listInfo.entries[i + 1].poc - listInfo.entries[i].poc;
            if ((!isB && frameDifference > 0) ||
                (isB && ((list == 0 && pocDifference > 0) || (list == 1 && pocDifference < 0)))) {
                reorder = true;
                break;
            }
        }
        info.reorderFlags[list] = reorder ? 1u : 0u;
        if (!reorder) continue;
        std::uint32_t predictedFrameNum = currentFrameNum;
        for (std::uint32_t i = 0; i < listInfo.count; ++i) {
            const int difference = static_cast<int>(listInfo.entries[i].frameNum) -
                                   static_cast<int>(predictedFrameNum);
            const int argument = std::abs(difference) - 1;
            info.reorderOps[list][i] = (difference > 0 ? 0x10000u : 0u) |
                                       (static_cast<std::uint32_t>(argument) & mask);
            predictedFrameNum = listInfo.entries[i].frameNum;
        }
    }
}

} // namespace x264_reference
