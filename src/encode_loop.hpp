#pragma once

// Shared encode-loop driver for the probe passes and the final pass.
//
// Both passes previously open-coded the same ring bookkeeping (beginFrame /
// copy input / encode / record the deferred frame / drain), which is how a
// tiny-clip bug crept into the probe copy. Here the loop owns sequencing:
//
//   prepare(pic)  -> FrameConfig   (beginFrame if ringed, copy pixels in,
//                                   set frameIndex/planned QP; may throw)
//   encode(config, pictureInfo)
//   consume(frame, completedPic)   (write bytes out, account, profile)
//
// In ring mode encode() returns the frame submitted `ringDepth` pictures
// ago (the deferred slot), and the trailing frames arrive via drainAll().
// In non-ring mode it returns the current picture. Either way consume()
// fires exactly once per picture, in encode order, while the frame's
// host-visible bytes are still valid — callbacks must copy/write out
// anything they retain before returning.

#include "gpu.hpp"
#include "schedule.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <stdexcept>
#include <vector>

struct EncodeHooks {
    std::function<FrameConfig(const Pic&)> prepare;
    std::function<PictureInfo(const Pic&)> pictureInfo; // optional; {} = I/P
    std::function<void(const EncodedFrame&, const Pic&)> consume;
};

inline void runEncodeLoop(EncoderGpu& gpu, const std::vector<Pic>& order,
                          const EncodeHooks& hooks, std::uint32_t totalPictures) {
#ifdef WX_RING
    const bool ring = gpu.ringEnabled();
    const std::uint32_t ringDepth = ring ? gpu.ringDepth() : 0u;
#else
    const bool ring = false;
    constexpr std::uint32_t ringDepth = 0u;
#endif
    std::deque<Pic> inFlight;
    for (const Pic& pic : order) {
        FrameConfig cfg = hooks.prepare(pic);
        const PictureInfo info = hooks.pictureInfo ? hooks.pictureInfo(pic) : PictureInfo{};
        EncodedFrame frame = gpu.encode(cfg, info);
        if (ring) {
            if (inFlight.size() == ringDepth) {
                hooks.consume(frame, inFlight.front());
                inFlight.pop_front();
            }
            inFlight.push_back(pic);
        } else {
            hooks.consume(frame, pic);
        }
    }
#ifdef WX_RING
    if (ring) {
        auto drained = gpu.drainAll(totalPictures);
        if (drained.size() != inFlight.size())
            throw std::runtime_error("Unexpected ring drain size");
        for (std::size_t i = 0; i < drained.size(); ++i)
            hooks.consume(drained[i], inFlight[i]);
    }
#endif
}
