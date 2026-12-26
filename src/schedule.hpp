#pragma once

#include "reference_lists.hpp"

// Pure encode-order scheduling: given a display-order frame count / GOP /
// reference budget, produce the sequence of pictures to encode, with the
// frame_num / POC / reference-slot metadata the GPU side channel needs.
// No Vulkan types here so the schedule is unit-testable on any machine.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <stdexcept>
#include <utility>
#include <vector>

enum class PicType : std::uint8_t {
    Auto,
    I,
    IDR,
    P,
    B,
    BRef,
};

struct Pic {
    std::uint32_t display;
    bool b;
    std::uint32_t frameNum, poc, l0, l1, col;
    PicType type = PicType::Auto;
    x264_reference::PictureReferenceInfo refInfo;
};

inline bool picTypeIsB(PicType type) {
    return type == PicType::B || type == PicType::BRef;
}

// x264's lookahead emits a minigop as its future anchor first, followed by
// any B-references and then the remaining B-pictures.  This is the reorder
// at the end of x264_slicetype_decide(), not the display-order GOP layout.
// requestedTypes is optional: when omitted, keyframes are IDRs and all other
// pictures are decided by the non-adaptive max-B rule.  Callers with an
// adaptive slice-type decision can supply the decided types explicitly.
inline std::vector<Pic> buildX264Schedule(
    std::uint32_t frameCount, std::uint32_t gop, std::uint32_t references,
    std::uint32_t maxBFrames, bool bPyramid,
    const std::vector<PicType>& requestedTypes = {}) {
    if (gop == 0u) throw std::invalid_argument("schedule GOP must be nonzero");
    if (references == 0u) throw std::invalid_argument("schedule needs a reference slot");
    if (frameCount == 0u) return {};
    if (!requestedTypes.empty() && requestedTypes.size() != frameCount)
        throw std::invalid_argument("schedule slice-type vector must match frame count");

    std::vector<PicType> types(frameCount, PicType::Auto);
    for (std::uint32_t d = 0; d < frameCount; ++d)
        if (d % gop == 0u) types[d] = PicType::IDR;
    if (!requestedTypes.empty()) types = requestedTypes;
    // The keyint limit closes a GOP with an IDR even if the adaptive decision
    // left an earlier picture marked as a B or P.
    for (std::uint32_t d = 0; d < frameCount; d += gop) types[d] = PicType::IDR;

    std::vector<std::pair<std::uint32_t, PicType>> resolved;
    resolved.reserve(frameCount);

    auto emitGroup = [&](std::uint32_t anchor, std::vector<std::uint32_t> bs) {
        if (anchor >= frameCount) return;
        for (const auto d : bs)
            if (types[d] == PicType::Auto) types[d] = PicType::B;
        if (!bPyramid) {
            for (const auto d : bs)
                if (types[d] == PicType::BRef) types[d] = PicType::B;
        } else if (bs.size() > 1u) {
            const bool haveBRef = std::any_of(bs.begin(), bs.end(), [&](std::uint32_t d) {
                return types[d] == PicType::BRef;
            });
            if (!haveBRef) {
                // x264 uses (bframes-1)/2, i.e. the lower middle B for an
                // even number of B-pictures.
                const auto middle = bs[(bs.size() - 1u) / 2u];
                types[middle] = PicType::BRef;
            }
        }
        if (types[anchor] == PicType::Auto || picTypeIsB(types[anchor]))
            types[anchor] = PicType::P;
        resolved.push_back({anchor, types[anchor]});
        // B-references precede ordinary Bs in decode order, while retaining
        // display order within each class.
        for (const auto d : bs)
            if (types[d] == PicType::BRef) resolved.push_back({d, types[d]});
        for (const auto d : bs)
            if (types[d] == PicType::B) resolved.push_back({d, types[d]});
    };

    std::size_t d = 0;
    while (d < frameCount) {
        if (types[d] == PicType::IDR) {
            resolved.push_back({static_cast<std::uint32_t>(d), PicType::IDR});
            ++d;
            continue;
        }

        std::vector<std::uint32_t> bs;
        while (d < frameCount && bs.size() < maxBFrames &&
               types[d] != PicType::IDR && types[d] != PicType::I &&
               types[d] != PicType::P) {
            bs.push_back(static_cast<std::uint32_t>(d));
            ++d;
        }

        if (d < frameCount && types[d] == PicType::IDR) {
            // An IDR closes the preceding minigop.  x264 changes the last B
            // before the IDR into the P anchor and emits the IDR separately.
            if (!bs.empty()) {
                const auto anchor = bs.back();
                bs.pop_back();
                types[anchor] = PicType::P;
                emitGroup(anchor, std::move(bs));
            }
            continue;
        }

        if (d < frameCount) {
            // A P/I picture, or the picture at the max-B boundary, is the
            // future anchor for the group just collected.
            const auto anchor = static_cast<std::uint32_t>(d++);
            if (types[anchor] == PicType::Auto || picTypeIsB(types[anchor]))
                types[anchor] = PicType::P;
            emitGroup(anchor, std::move(bs));
            continue;
        }

        if (!bs.empty()) {
            // At end of stream the final picture is forced to P rather than
            // leaving a B without a future reference anchor.
            const auto anchor = bs.back();
            bs.pop_back();
            types[anchor] = PicType::P;
            emitGroup(anchor, std::move(bs));
        }
    }

    // Assign decode-order metadata in the same order as the bitstream.  Only
    // reference pictures increment frame_num; ordinary B-pictures reuse the
    // current value.  POC restarts at each IDR.
    std::vector<Pic> order;
    order.reserve(resolved.size());
    std::deque<std::uint32_t> referencePool; // most recently decoded first
    std::vector<x264_reference::ReferencePicture> dpb; // decode-order DPB
    std::vector<x264_reference::PictureReferenceInfo> referenceHistory(frameCount);
    std::vector<std::uint32_t> referenceSlot(frameCount, 0u);
    const std::uint32_t slotCount = references + 1u;
    const std::uint32_t reorderFrames = bPyramid ? 2u : (maxBFrames ? 1u : 0u);
    const std::uint32_t maxList1References = std::min(reorderFrames, references);
    // encoder/set.c: num_ref_frames/max_dec_frame_buffering.  The scheduler
    // models normal (non-strict) B-pyramid operation; strict MMCO is a later
    // feature and must not be inferred from this boolean wrapper.
    const std::uint32_t dpbSize = gop == 1u ? 0u : std::min<std::uint32_t>(16u,
        std::max({references, 1u + reorderFrames, bPyramid ? 4u : 1u, 1u}));
    const std::uint32_t spsRefFrames = std::min<std::uint32_t>(16u, dpbSize);
    const std::uint32_t maxFrameNum = spsRefFrames * (bPyramid ? 2u : 1u) + 1u;
    int log2MaxFrameNum = 4;
    while ((1 << log2MaxFrameNum) <= static_cast<int>(maxFrameNum)) ++log2MaxFrameNum;
    std::uint32_t slotCounter = 0u;
    std::uint32_t nextFrameNum = 0u;
    std::uint32_t lastIdr = 0u;

    for (const auto& item : resolved) {
        const auto display = item.first;
        const auto type = item.second;
        Pic pic{};
        pic.display = display;
        pic.type = type;
        pic.b = picTypeIsB(type);
        if (type == PicType::IDR) {
            lastIdr = display;
            referencePool.clear();
            dpb.clear();
            nextFrameNum = 0u;
        }
        pic.poc = 2u * (display - lastIdr);
        pic.frameNum = nextFrameNum;
        pic.refInfo = x264_reference::buildPictureReferenceInfo(
            dpb, referenceHistory, display, static_cast<std::int32_t>(pic.poc),
            references, maxList1References, true);
        x264_reference::applyReferenceReorder(pic.refInfo, pic.frameNum, log2MaxFrameNum, pic.b);

        if (pic.b) {
            std::vector<std::uint32_t> past, future;
            for (const auto ref : referencePool) {
                if (ref < display) past.push_back(ref);
                else if (ref > display) future.push_back(ref);
            }
            const auto distance = [display](std::uint32_t ref) {
                return ref > display ? ref - display : display - ref;
            };
            std::stable_sort(past.begin(), past.end(),
                             [&](std::uint32_t a, std::uint32_t b) {
                                 return distance(a) < distance(b);
                             });
            std::stable_sort(future.begin(), future.end(),
                             [&](std::uint32_t a, std::uint32_t b) {
                                 return distance(a) < distance(b);
                             });
            if (!past.empty()) pic.l0 = referenceSlot[past.front()];
            if (!future.empty()) {
                pic.l1 = referenceSlot[future.front()];
                pic.col = pic.l1;
            }
        }

        order.push_back(pic);
        referenceHistory[display] = pic.refInfo;
        if (type == PicType::B) continue; // disposable B: no DPB entry

        const auto slot = slotCounter++ % slotCount;
        referenceSlot[display] = slot;
        referencePool.push_front(display);
        if (referencePool.size() > slotCount) referencePool.pop_back();
        dpb.push_back({display, slot, static_cast<std::int32_t>(pic.poc), pic.frameNum});
        if (dpb.size() > dpbSize) dpb.erase(dpb.begin());
        if (type == PicType::IDR) nextFrameNum = 1u;
        else ++nextFrameNum;
    }
    return order;
}

// Compatibility wrapper for the existing CLI.  Its boolean B mode is x264's
// one-B, no-pyramid case; the generalized entry point above is used for
// medium's multi-B and B-pyramid schedules.
inline std::vector<Pic> buildSchedule(std::uint32_t frameCount, std::uint32_t gop,
                                      std::uint32_t references, bool bFrames) {
    if (bFrames) return buildX264Schedule(frameCount, gop, references, 1u, false);

    std::vector<Pic> order;
    order.reserve(frameCount);
    for (std::uint32_t d = 0; d < frameCount; ++d) {
        Pic pic{};
        pic.display = d;
        pic.b = false;
        pic.frameNum = d % gop;
        pic.poc = 0u;
        pic.type = d % gop == 0u ? PicType::IDR : PicType::P;
        order.push_back(pic);
    }
    return order;
}
