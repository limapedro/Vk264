#pragma once

// Offline two-pass QP planner: pure math over per-frame probe bit counts.
// Extracted verbatim from the former main.cpp inline block so it can be
// unit-tested without a GPU. The probes themselves (fixed-QP encodes) stay
// in main.cpp; this module turns their results into a per-frame QP plan.
//
// Model summary (see docs/improvement_roadmap.md for measurements):
// complexity = frame size at calibration QP; the bit-vs-QP slope is fitted
// on the most complex quartile of the two probes; duplicate frames are
// pinned to the same QP; a per-frame two-point bit model predicts the
// total, which is rebalanced to target, then integer QPs are dithered to
// spend the fractional remainder where it saves the fewest bits.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numeric>
#include <stdexcept>
#include <vector>

struct TwoPassParams {
    double alpha = 1.0;      // complexity exponent (1.0 = pure rate model)
    double idrBoost = 1.0;   // extra bit share for GOP-leading frames
    double slope = 6.0;      // QP per doubling of bits (fallback fit)
    std::uint32_t smooth = 0;   // max QP change between consecutive frames
    std::uint32_t dither = 1;   // spend fractional QP budget by rounding
};

struct TwoPassResult {
    std::vector<std::uint32_t> plannedQp;
    double fittedSlope = 0.0;
    double predictedFinalBits = 0.0;
    double sumBitsA = 0.0; // probe totals (bits), for reporting
    double sumBitsB = 0.0;
};

// lumaFrame(i) must return the first (luma) plane of display frame i; it is
// only consulted for duplicate pinning, in strictly increasing i order.
// width/height are the visible luma dimensions.
inline TwoPassResult planTwoPass(const std::vector<std::uint32_t>& bitsA,
                                 const std::vector<std::uint32_t>& bitsB,
                                 std::uint32_t baseQp, std::uint32_t calibrationQp,
                                 double targetTotalBits, std::uint32_t gop,
                                 std::uint32_t width, std::uint32_t height,
                                 const TwoPassParams& params,
                                 const std::function<const unsigned char*(std::uint32_t)>& lumaFrame) {
    const std::uint32_t frameCount = static_cast<std::uint32_t>(bitsA.size());
    if (bitsB.size() != frameCount || frameCount == 0)
        throw std::runtime_error("Two-pass probe bit counts are inconsistent");

    TwoPassResult result;
    double& sumA = result.sumBitsA;
    double& sumB = result.sumBitsB;
    for (std::uint32_t v : bitsA) sumA += double(std::max(v, 1u));
    for (std::uint32_t v : bitsB) sumB += double(std::max(v, 1u));
    if (!(sumA > 0.0)) throw std::runtime_error("QP34 probe produced no measurable complexity");

    // Fit the slope on the most complex quartile only (see header).
    double fittedSlope = params.slope;
    if (calibrationQp != baseQp && sumB > 0.0) {
        std::vector<std::uint32_t> order(frameCount);
        std::iota(order.begin(), order.end(), 0u);
        std::partial_sort(order.begin(), order.begin() + std::max<std::size_t>(1, frameCount / 4),
                          order.end(),
                          [&](std::uint32_t a, std::uint32_t b) { return bitsA[a] > bitsA[b]; });
        double signalA = 0.0, signalB = 0.0;
        for (std::size_t k = 0; k < std::max<std::size_t>(1, frameCount / 4); ++k) {
            signalA += double(std::max(bitsA[order[k]], 1u));
            signalB += double(std::max(bitsB[order[k]], 1u));
        }
        const double ratio = std::log2(signalB / signalA);
        if (std::abs(ratio) > 0.01) {
            const double measured =
                std::abs(double(int(calibrationQp) - int(baseQp))) / std::abs(ratio);
            if (measured >= 3.0 && measured <= 12.0) fittedSlope = measured;
        }
    }
    result.fittedSlope = fittedSlope;

    std::vector<double> weight(frameCount), qp(frameCount);
    double totalWeight = 0.0;
    for (std::uint32_t i = 0; i < frameCount; ++i) {
        // x264 2pass uses complexity^0.6; the pure rate model is ^1.0.
        // IDR frames get an optional extra share, paid for by P frames
        // through the global scale.
        weight[i] = std::pow(double(bitsB[i]), params.alpha) *
                    ((i % gop == 0u) ? params.idrBoost : 1.0);
        totalWeight += weight[i];
    }
    if (!(totalWeight > 0.0) || !std::isfinite(totalWeight))
        throw std::runtime_error("Two-pass probe produced no measurable complexity");
    const double scale = targetTotalBits / totalWeight;
    for (std::uint32_t i = 0; i < frameCount; ++i) {
        const double bits = double(std::max(bitsB[i], 1u));
        qp[i] = std::clamp(double(calibrationQp) -
                               fittedSlope * std::log2(scale * weight[i] / bits),
                           0.0, 51.0);
    }

    // Duplicate-cadence pinning (see header). 16x16 luma grid; exact
    // duplicates average 0. Eviction-safe: frames are consumed in order,
    // one at a time, and only the previous frame's samples are retained
    // by the caller-side cache between iterations here.
    if (frameCount > 1) {
        constexpr int grid = 16;
        const unsigned char* prev = lumaFrame(0);
        // Copy the (few) sampled positions: the source cache may evict
        // frame 0 before frame 1 is fetched on a tiny cache.
        unsigned char prevSamples[grid * grid];
        auto sample = [&](const unsigned char* luma, unsigned char* out) {
            int n = 0;
            for (int gy = 0; gy < grid; ++gy) {
                const std::size_t y = std::size_t((2 * gy + 1) * height / (2 * grid));
                for (int gx = 0; gx < grid; ++gx) {
                    const std::size_t x = std::size_t((2 * gx + 1) * width / (2 * grid));
                    out[n++] = luma[y * width + x];
                }
            }
        };
        sample(prev, prevSamples);
        for (std::uint32_t i = 1; i < frameCount; ++i) {
            const unsigned char* cur = lumaFrame(i);
            unsigned char curSamples[grid * grid];
            sample(cur, curSamples);
            double diff = 0.0;
            for (int n = 0; n < grid * grid; ++n)
                diff += std::abs(int(prevSamples[n]) - int(curSamples[n]));
            if (diff <= 2.0 * grid * grid) qp[i] = qp[i - 1];
            for (int n = 0; n < grid * grid; ++n) prevSamples[n] = curSamples[n];
        }
    }

    if (params.smooth) {
        const double step = double(params.smooth);
        for (std::uint32_t i = 1; i < frameCount; ++i)
            qp[i] = std::clamp(qp[i], std::max(0.0, qp[i - 1] - step),
                               std::min(51.0, qp[i - 1] + step));
    }

    // Per-frame bit model from the two probes (see header).
    const double qa = double(std::min(baseQp, calibrationQp));
    const double qb = double(std::max(baseQp, calibrationQp));
    auto bitsAt = [&](std::uint32_t i, double q) {
        const double lowProbe = calibrationQp < baseQp
            ? std::log2(double(std::max(bitsB[i], 1u)))
            : std::log2(double(std::max(bitsA[i], 1u)));
        const double highProbe = calibrationQp < baseQp
            ? std::log2(double(std::max(bitsA[i], 1u)))
            : std::log2(double(std::max(bitsB[i], 1u)));
        double slope = qb > qa && std::abs(highProbe - lowProbe) > 0.02
            ? (highProbe - lowProbe) / (qb - qa) : -1.0 / fittedSlope;
        slope = std::clamp(slope, -1.0 / 4.0, -1.0 / 14.0);
        return std::exp2(lowProbe + slope * (q - qa));
    };

    // Clamping/smoothing distort the predicted sum; rebalance uniformly.
    for (int pass = 0; pass < 2; ++pass) {
        double predicted = 0.0;
        for (std::uint32_t i = 0; i < frameCount; ++i) predicted += bitsAt(i, qp[i]);
        if (!(predicted > 0.0) || !std::isfinite(predicted)) break;
        const double correction = -fittedSlope * std::log2(targetTotalBits / predicted);
        for (std::uint32_t i = 0; i < frameCount; ++i)
            qp[i] = std::clamp(qp[i] + correction, 0.0, 51.0);
    }
    result.predictedFinalBits = 0.0;
    for (std::uint32_t i = 0; i < frameCount; ++i)
        result.predictedFinalBits += bitsAt(i, qp[i]);

    result.plannedQp.resize(frameCount);
    if (!params.dither) {
        for (std::uint32_t i = 0; i < frameCount; ++i)
            result.plannedQp[i] = static_cast<std::uint32_t>(std::lround(qp[i]));
        return result;
    }

    // Integer-QP dithering (see header).
    std::vector<double> lowBits(frameCount), saving(frameCount), gain(frameCount);
    std::vector<std::uint32_t> qpFloor(frameCount);
    double lowTotal = 0.0, totalSaving = 0.0, totalGain = 0.0;
    for (std::uint32_t i = 0; i < frameCount; ++i) {
        // A frame clamped to the H.264 QP ceiling must stay there.
        qpFloor[i] = qp[i] >= 51.0 ? 51u
                     : static_cast<std::uint32_t>(std::clamp(std::floor(qp[i]), 0.0, 50.0));
        lowBits[i] = bitsAt(i, double(qpFloor[i]));
        saving[i] = qpFloor[i] >= 51u ? 0.0 : lowBits[i] - bitsAt(i, double(qpFloor[i]) + 1.0);
        gain[i] = qpFloor[i] <= 0u ? 0.0 : bitsAt(i, double(qpFloor[i]) - 1.0) - lowBits[i];
        lowTotal += lowBits[i];
        totalSaving += saving[i];
        totalGain += gain[i];
    }
    std::vector<std::uint32_t> chosen(qpFloor);
    std::vector<std::uint32_t> order(frameCount);
    std::iota(order.begin(), order.end(), 0u);
    if (lowTotal > targetTotalBits) {
        double remove = std::clamp(lowTotal - targetTotalBits, 0.0, totalSaving);
        std::stable_sort(order.begin(), order.end(),
                         [&](std::uint32_t a, std::uint32_t b) { return saving[a] < saving[b]; });
        for (std::uint32_t index : order) {
            if (remove <= 0.0) break;
            if (saving[index] <= 0.0) continue;
            chosen[index] += 1u;
            remove -= saving[index];
        }
    } else if (lowTotal < targetTotalBits) {
        double add = std::clamp(targetTotalBits - lowTotal, 0.0, totalGain);
        std::stable_sort(order.begin(), order.end(),
                         [&](std::uint32_t a, std::uint32_t b) { return gain[a] < gain[b]; });
        for (std::uint32_t index : order) {
            if (add <= 0.0) break;
            if (gain[index] <= 0.0) continue;
            chosen[index] -= 1u;
            add -= gain[index];
        }
    }
    result.plannedQp.swap(chosen);
    return result;
}
