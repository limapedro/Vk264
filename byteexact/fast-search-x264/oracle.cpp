// Direct canonical-x264 oracle for the P16 HEX search translation.
//
// This file intentionally includes the existing upstream fixture translation
// unit.  It does not replace or modify the production Vulkan backend.  The
// oracle calls x264_me_search_ref on the same pixels and cost tables used by
// fast_search, then checks the ordered multi-reference loop from
// mb_analyse_inter_p16x16.

#include "../../x264-vulkan/vulkan/dct_parity.cpp"
#include "../fast-search/fast_search.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using motionSearchCorpus::Fixture;
constexpr int kStride = motionCorpus::stride;
constexpr int kPlaneSize = motionCorpus::planeSize;
constexpr int kOrigin = motionCorpus::referenceOrigin;
constexpr int kCostRadius = motionSearchCorpus::costRadius;
constexpr int kMaxPredictors = motionSearchCorpus::maxPredictors;

pixel* bytes(std::array<std::uint32_t, kPlaneSize>& values) {
    return reinterpret_cast<pixel*>(values.data());
}
pixel* bytes(std::array<std::uint32_t, 16*16>& values) {
    return reinterpret_cast<pixel*>(values.data());
}
const pixel* bytes(const std::array<std::uint32_t, kPlaneSize>& values) {
    return reinterpret_cast<const pixel*>(values.data());
}
const pixel* bytes(const std::array<std::uint32_t, 16*16>& values) {
    return reinterpret_cast<const pixel*>(values.data());
}

pixel* referencePixel(const Fixture& fixture, int plane) {
    return reinterpret_cast<pixel*>(const_cast<Fixture&>(fixture).reference.data()) +
           plane*kPlaneSize + kOrigin;
}

struct CaseData {
    Fixture parameters{};
    std::vector<Fixture> references;
};

Fixture makeParameters(int subme, int pattern) {
    Fixture input{};
    input.method = X264_ME_HEX;
    input.pixelSize = PIXEL_16x16;
    input.range = 4 + 4*pattern;
    input.subme = subme;
    input.minFpel = {-13, -14};
    input.maxFpel = {12, 11};
    input.minQpel = {-54, -58};
    input.maxQpel = {50, 46};
    input.mvp = {pattern*5 - 4, 3 - pattern*2};
    input.predictorCount = pattern == 0 ? 0 : (pattern*3) % (kMaxPredictors+1);
    input.useSatd = pattern % 2 == 0 ? 1 : 0;
    input.useThreshold = pattern % 2;
    input.threshold = pattern == 0 ? 500 : pattern == 1 ? 6000 : COST_MAX;
    input.weighted = 0;
    input.scale = 1;
    input.denom = 0;
    input.offset = 0;
    input.chromaMode = 0;
    input.interlaced = 0;
    input.fieldY = 0;
    input.refIndex = 0;
    input.operation = 0;
    input.refCost = 0;
    input.resultMvCost = -7931;
    input.resultCost = 0;
    input.resultX = 0;
    input.resultY = 0;

    std::mt19937 random(0x264f000u + static_cast<unsigned>(subme)*97u +
                        static_cast<unsigned>(pattern)*13u);
    for (int& value : input.predictors)
        value = static_cast<int>(random() % 193u) - 96;
    if (pattern == 3) {
        input.predictors[0] = input.mvp[0];
        input.predictors[1] = input.mvp[1];
        input.predictors[2] = input.predictors[3] = 0;
    }
    const int lambda = 1 + pattern;
    for (int d = -kCostRadius; d <= kCostRadius; ++d) {
        int magnitude = std::abs(d);
        int bits = 1;
        for (; magnitude != 0; magnitude >>= 1) bits += 2;
        input.motionCost[static_cast<std::size_t>(d+kCostRadius)] =
            static_cast<std::uint32_t>(lambda*bits);
    }
    return input;
}

CaseData makeCase(int subme, int pattern) {
    CaseData data;
    data.parameters = makeParameters(subme, pattern);
    data.references.resize(3);

    for (int r = 0; r < 3; ++r) {
        Fixture& reference = data.references[static_cast<std::size_t>(r)];
        reference = data.parameters;
        reference.refIndex = r;
        std::mt19937 random(0x264f100u + static_cast<unsigned>(subme)*101u +
                            static_cast<unsigned>(pattern)*17u +
                            static_cast<unsigned>(r)*1009u);
        pixel planes[4][kPlaneSize]{};
        for (int p = 0; p < kPlaneSize; ++p) {
            const int x = p % kStride, y = p / kStride;
            planes[0][p] = static_cast<pixel>(
                pattern == 0 ? (x*3 + y*2 + r*29) & 255 :
                pattern == 1 ? random() & 255 :
                (x*7 + y*13 + ((x/8) ^ (y/8))*11 + random()%9 + r*31) & 255);
        }
        std::int16_t temporary[motionCorpus::filterWidth+5]{};
        hpel_filter(planes[1] + motionCorpus::filterOrigin,
                    planes[2] + motionCorpus::filterOrigin,
                    planes[3] + motionCorpus::filterOrigin,
                    planes[0] + motionCorpus::filterOrigin,
                    kStride, motionCorpus::filterWidth,
                    motionCorpus::filterHeight, temporary);
        for (int plane = 0; plane < 4; ++plane)
            for (int p = 0; p < kPlaneSize; ++p)
                reference.reference[static_cast<std::size_t>(plane*kPlaneSize+p)] = planes[plane][p];

        if (r == 0) {
            pixel* planePointers[4];
            for (int plane = 0; plane < 4; ++plane)
                planePointers[plane] = referencePixel(reference, plane);
            pixel block[FENC_STRIDE*16]{};
            x264_weight_t weight{};
            weight.i_scale = 1;
            const int mx = 4*(pattern-1) + 3;
            const int my = 2 - pattern*3;
            mc_luma(block, FENC_STRIDE, planePointers, kStride, mx, my, 16, 16, &weight);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    data.parameters.source[static_cast<std::size_t>(y*FENC_STRIDE+x)] = block[y*FENC_STRIDE+x];
        }
        reference.source = data.parameters.source;
    }
    return data;
}

class OracleCostModel final : public fast_search::CostModel {
public:
    OracleCostModel(const CaseData& data) : data_(data) {}

    int distortion(int ref, fast_search::MV mv, fast_search::Metric metric) override {
        const Fixture& reference = data_.references[static_cast<std::size_t>(ref)];
        pixel* planes[4];
        for (int plane = 0; plane < 4; ++plane)
            planes[plane] = referencePixel(reference, plane);
        pixel block[FENC_STRIDE*16]{};
        x264_weight_t weight{};
        weight.i_scale = 1;
        mc_luma(block, FENC_STRIDE, planes, kStride, mv.x, mv.y, 16, 16, &weight);
        pixel* source = const_cast<pixel*>(bytes(data_.parameters.source));
        if (metric == fast_search::Metric::Sad)
            return x264_pixel_sad_16x16(source, FENC_STRIDE, block, FENC_STRIDE);
        return x264_pixel_satd_16x16(source, FENC_STRIDE, block, FENC_STRIDE);
    }

    int motionCost(int, fast_search::MV mv, fast_search::MV mvp) override {
        const int dx = mv.x - mvp.x, dy = mv.y - mvp.y;
        if (dx < -kCostRadius || dx > kCostRadius || dy < -kCostRadius || dy > kCostRadius)
            throw std::runtime_error("oracle MV is outside the supplied cost table");
        return static_cast<int>(data_.parameters.motionCost[static_cast<std::size_t>(dx+kCostRadius)] +
                                data_.parameters.motionCost[static_cast<std::size_t>(dy+kCostRadius)]);
    }

private:
    const CaseData& data_;
};

struct CanonicalResult {
    int x = 0, y = 0, cost = 0, costMv = 0, threshold = 0;
};

CanonicalResult canonicalSearch(const CaseData& data, int ref, int refCost,
                                bool thresholdEnabled, int& threshold) {
    const Fixture& input = data.parameters;
    const Fixture& reference = data.references[static_cast<std::size_t>(ref)];
    x264_t encoder{};
    encoder.mc.get_ref = get_ref;
    encoder.mc.mc_luma = mc_luma;
    encoder.mc.mc_chroma = mc_chroma;
    ReferenceFrameLines frameLines{{kStride}};
    encoder.fenc = &frameLines;
    std::int16_t scratch[2*kPlaneSize+64]{};
    encoder.scratch_buffer = scratch;

    encoder.param.analyse.i_me_range = input.range;
    encoder.mb.i_me_method = input.method;
    encoder.mb.i_subpel_refine = input.subme;
    encoder.mb.b_chroma_me = false;
    encoder.chroma444 = false;
    encoder.chromaVShift = 1;
    encoder.interlaced = 0;
    encoder.mb.i_mb_x = encoder.mb.i_mb_y = encoder.mb.i_mb_xy = 0;

    encoder.pixf.sad[0] = x264_pixel_sad_16x16;
    encoder.pixf.sad_x3[0] = x264_pixel_sad_x3_16x16;
    encoder.pixf.sad_x4[0] = x264_pixel_sad_x4_16x16;
    encoder.pixf.fpelcmp[0] = x264_pixel_sad_16x16;
    encoder.pixf.fpelcmp_x3[0] = x264_pixel_sad_x3_16x16;
    encoder.pixf.fpelcmp_x4[0] = x264_pixel_sad_x4_16x16;
    encoder.pixf.mbcmp_unaligned[0] = input.useSatd ? x264_pixel_satd_16x16 : x264_pixel_sad_16x16;
    encoder.pixf.mbcmp[0] = encoder.pixf.mbcmp_unaligned[0];

    for (int component = 0; component < 2; ++component) {
        encoder.mb.mv_limit_fpel[0][component] = static_cast<std::int16_t>(input.minFpel[component]);
        encoder.mb.mv_limit_fpel[1][component] = static_cast<std::int16_t>(input.maxFpel[component]);
        encoder.mb.mv_min_spel[component] = static_cast<std::int16_t>(input.minQpel[component]);
        encoder.mb.mv_max_spel[component] = static_cast<std::int16_t>(input.maxQpel[component]);
    }

    x264_me_t me{};
    me.i_pixel = PIXEL_16x16;
    me.i_stride[0] = me.i_stride[1] = me.i_stride[2] = kStride;
    me.i_ref = ref;
    me.i_ref_cost = refCost;
    me.cost_mv = input.resultMvCost;
    me.cost = input.resultCost;
    me.mv[0] = static_cast<std::int16_t>(input.resultX);
    me.mv[1] = static_cast<std::int16_t>(input.resultY);
    me.mvp[0] = static_cast<std::int16_t>(input.mvp[0]);
    me.mvp[1] = static_cast<std::int16_t>(input.mvp[1]);

    std::uint16_t motionCost[2*kCostRadius+1]{};
    for (int i = 0; i < 2*kCostRadius+1; ++i)
        motionCost[i] = static_cast<std::uint16_t>(input.motionCost[static_cast<std::size_t>(i)]);
    me.p_cost_mv = motionCost + kCostRadius;

    pixel source[FENC_STRIDE*16]{};
    std::copy(bytes(input.source), bytes(input.source)+FENC_STRIDE*16, source);
    me.p_fenc[0] = source;
    for (int plane = 0; plane < 4; ++plane)
        me.p_fref[plane] = referencePixel(reference, plane);
    x264_weight_t weight{};
    weight.i_scale = 1;
    me.weight = &weight;
    me.p_fref_w = referencePixel(reference, 0);

    std::int16_t predictors[kMaxPredictors][2]{};
    for (int p = 0; p < kMaxPredictors; ++p) {
        predictors[p][0] = static_cast<std::int16_t>(input.predictors[2*p]);
        predictors[p][1] = static_cast<std::int16_t>(input.predictors[2*p+1]);
    }

    int adjustedThreshold = threshold - refCost;
    int* thresholdPointer = thresholdEnabled ? &adjustedThreshold : nullptr;
    x264_me_search_ref(&encoder, &me, predictors, input.predictorCount, thresholdPointer);
    threshold = adjustedThreshold + refCost;
    return {me.mv[0], me.mv[1], me.cost, me.cost_mv, threshold};
}

fast_search::RefInput makeFastInput(const CaseData& data, int ref, int refCost) {
    const Fixture& input = data.parameters;
    fast_search::RefInput result;
    result.ref = ref;
    result.mvp = {input.mvp[0], input.mvp[1]};
    result.refCost = refCost;
    result.useSatd = input.useSatd != 0;
    result.minFull = {input.minFpel[0], input.minFpel[1]};
    result.maxFull = {input.maxFpel[0], input.maxFpel[1]};
    result.minQpel = {input.minQpel[0], input.minQpel[1]};
    result.maxQpel = {input.maxQpel[0], input.maxQpel[1]};
    for (int p = 0; p < input.predictorCount; ++p)
        result.predictors.push_back({input.predictors[2*p], input.predictors[2*p+1]});
    return result;
}

[[noreturn]] void mismatch(const std::string& message) {
    throw std::runtime_error(message);
}

void check(bool condition, const std::string& message) {
    if (!condition) mismatch(message);
}

void compareSearch(const CaseData& data, int ref, int refCost,
                   bool thresholdEnabled, int& canonicalThreshold, int& fastThreshold,
                   CanonicalResult& canonical, fast_search::RefResult& fast) {
    canonical = canonicalSearch(data, ref, refCost, thresholdEnabled, canonicalThreshold);
    OracleCostModel model(data);
    fast_search::RefInput input = makeFastInput(data, ref, refCost);
    int adjustedThreshold = fastThreshold - refCost;
    int* thresholdPointer = thresholdEnabled ? &adjustedThreshold : nullptr;
    fast = fast_search::searchRefP16(input, model, thresholdPointer, nullptr, data.parameters.range);
    fastThreshold = adjustedThreshold + refCost;

    const std::string prefix = "subme=" + std::to_string(data.parameters.subme) +
        " pattern=" + std::to_string(data.parameters.range/4-1) +
        " ref=" + std::to_string(ref);
    check(canonical.x == fast.mv.x && canonical.y == fast.mv.y,
          prefix + ": MV mismatch canonical=" + std::to_string(canonical.x) + "," +
          std::to_string(canonical.y) + " fast=" + std::to_string(fast.mv.x) + "," +
          std::to_string(fast.mv.y));
    check(canonical.cost == fast.costExclRef,
          prefix + ": cost mismatch canonical=" + std::to_string(canonical.cost) +
          " fast=" + std::to_string(fast.costExclRef));
    check(canonical.threshold == fastThreshold,
          prefix + ": threshold mismatch canonical=" + std::to_string(canonical.threshold) +
          " fast=" + std::to_string(fastThreshold));
    if (!fast.earlyExit)
        check(canonical.costMv == fast.costMv,
              prefix + ": costMv mismatch canonical=" + std::to_string(canonical.costMv) +
              " fast=" + std::to_string(fast.costMv));
}

void runCase(int subme, int pattern) {
    CaseData data = makeCase(subme, pattern);
    OracleCostModel model(data);
    const bool thresholdEnabled = data.parameters.useThreshold != 0;
    int canonicalThreshold = std::numeric_limits<int>::max();
    int fastThreshold = std::numeric_limits<int>::max();
    int canonicalBest = std::numeric_limits<int>::max();
    int fastBest = std::numeric_limits<int>::max();
    int canonicalBestRef = -1, fastBestRef = -1;
    fast_search::MV canonicalBestMv{}, fastBestMv{};
    std::vector<fast_search::RefResult> fastResults;
    std::vector<fast_search::RefInput> fastInputs;

    for (int ref = 0; ref < 3; ++ref) {
        const int refCost = 3 + 5*ref;
        CanonicalResult canonical;
        fast_search::RefResult fast;
        compareSearch(data, ref, refCost, thresholdEnabled,
                      canonicalThreshold, fastThreshold, canonical, fast);
        fastResults.push_back(fast);
        fastInputs.push_back(makeFastInput(data, ref, refCost));

        const int canonicalTotal = canonical.cost + refCost;
        const int fastTotal = fast.costExclRef + refCost;
        if (ref == 0 || canonicalTotal < canonicalBest) {
            canonicalBest = canonicalTotal;
            canonicalBestRef = ref;
            canonicalBestMv = {canonical.x, canonical.y};
        }
        if (ref == 0 || fastTotal < fastBest) {
            fastBest = fastTotal;
            fastBestRef = ref;
            fastBestMv = fast.mv;
        }
    }

    fast_search::SearchOptions options;
    options.meRange = data.parameters.range;
    options.earlyTerminate = thresholdEnabled;
    const fast_search::MultiResult multi =
        fast_search::searchP16(fastInputs, model, options);
    check(multi.refs.size() == fastResults.size(), "searchP16 reference count mismatch");
    for (std::size_t ref = 0; ref < multi.refs.size() && ref < fastResults.size(); ++ref) {
        check(multi.refs[ref].mv.x == fastResults[ref].mv.x &&
              multi.refs[ref].mv.y == fastResults[ref].mv.y,
              "searchP16 per-reference MV mismatch");
        check(multi.refs[ref].costExclRef == fastResults[ref].costExclRef &&
              multi.refs[ref].costInclRef == fastResults[ref].costInclRef,
              "searchP16 per-reference cost mismatch");
        check(multi.refs[ref].earlyExit == fastResults[ref].earlyExit,
              "searchP16 early-exit mismatch");
    }
    check(multi.bestRef == fastBestRef, "searchP16 winner mismatch");
    check(multi.bestMv.x == fastBestMv.x && multi.bestMv.y == fastBestMv.y,
          "searchP16 winner MV mismatch");
    check(multi.bestCost == fastBest, "searchP16 winner cost mismatch");
    check(multi.threshold == fastThreshold, "searchP16 threshold mismatch");

    check(canonicalBestRef == fastBestRef,
          "three-reference winner mismatch");
    check(canonicalBestMv.x == fastBestMv.x && canonicalBestMv.y == fastBestMv.y,
          "three-reference winner MV mismatch");
    check(canonicalBest == fastBest, "three-reference winner cost mismatch");
    check(canonicalThreshold == fastThreshold, "three-reference threshold mismatch");
    std::cout << "subme=" << subme << " pattern=" << pattern
              << " refs=3 winner=" << fastBestRef
              << " mv=" << fastBestMv.x << "," << fastBestMv.y
              << " cost=" << fastBest << '\n';
}

} // namespace

int main() {
    try {
        int cases = 0;
        for (int subme : {6, 7}) {
            for (int pattern = 0; pattern < 4; ++pattern) {
                runCase(subme, pattern);
                ++cases;
            }
        }
        std::cout << "fast_search_x264_oracle: " << cases
                  << " cases, 3 references each, all comparisons passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "fast_search_x264_oracle: " << error.what() << '\n';
        return 1;
    }
}
