#pragma once

// Pure encode-order scheduling: given a display-order frame count / GOP /
// reference budget, produce the sequence of pictures to encode, with the
// frame_num / POC / reference-slot metadata the GPU side channel needs.
// No Vulkan types here so the schedule is unit-testable on any machine.
// Extracted verbatim from the former main.cpp loop (behaviour-preserving).

#include <algorithm>
#include <cstdint>
#include <vector>

struct Pic {
    std::uint32_t display;
    bool b;
    std::uint32_t frameNum, poc, l0, l1, col;
};

// Without B frames: plain display order, frameNum = display % gop.
// With one B per pair: GOPs are emitted I,P,B,P,B... in *encode* order so a
// B can predict from its future anchor (its L1 reference).
inline std::vector<Pic> buildSchedule(std::uint32_t frameCount, std::uint32_t gop,
                                      std::uint32_t references, bool bFrames) {
    std::vector<Pic> order;
    if (!bFrames) {
        for (std::uint32_t d = 0; d < frameCount; ++d)
            order.push_back({d, false, d % gop, 0u, 0u, 0u, 0u});
        return order;
    }

    const std::uint32_t slotCount = references + 1u;
    std::uint32_t anchorCount = 0;
    std::uint32_t anchorSlot = 0; // GPU slot of the most recent anchor picture
    for (std::uint32_t base = 0; base < frameCount; base += gop) {
        const std::uint32_t end = std::min(frameCount, base + gop);
        for (std::uint32_t d = base; d < end; ++d) {
            const bool last = d + 1u >= end;
            const bool anchor = ((d - base) % 2u == 0u) || last;
            if (anchor) {
                order.push_back({d, false, anchorCount, 2u * d, 0u, 0u, 0u});
                ++anchorCount;
                anchorSlot = (anchorSlot + 1u) % slotCount;
            } else {
                // This B is displayed before the next anchor; that anchor
                // is its L1 reference and has not been encoded at schedule
                // build time, so its slot is the next one in the ring.
                // H.264 B list0 is ordered by POC, so the older (past)
                // anchor is list0[0] and the just-encoded future anchor
                // is list1[0].
                const std::uint32_t prevSlot = (anchorSlot + slotCount - 1u) % slotCount;
                // A non-reference B repeats the frame_num of the anchor
                // just decoded before it (the next anchor in display
                // order), which is anchorCount after that anchor's push.
                order.push_back({d, true, anchorCount, 2u * d,
                                 prevSlot, anchorSlot, anchorSlot});
            }
        }
    }
    // Reorder to encode order: a B displayed before an anchor must wait
    // for that anchor (its L1 reference) to be encoded first.
    std::vector<Pic> encodeOrder;
    encodeOrder.reserve(order.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        if (!order[i].b) {
            encodeOrder.push_back(order[i]);
            if (i > 0u && order[i - 1u].b) encodeOrder.push_back(order[i - 1u]);
        }
    return encodeOrder;
}
