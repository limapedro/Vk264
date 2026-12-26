#include "fast_search.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace fast_search {
namespace {

int clip3(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

MV clip(MV value, MV low, MV high) {
    return {clip3(value.x, low.x, high.x), clip3(value.y, low.y, high.y)};
}

bool nonzero(MV value) { return value.x != 0 || value.y != 0; }

// FPEL(mv) in me.c: convert a quarter-pel MV to full-pel with rounding.
MV fpel(MV value) {
    return {(value.x + 2) >> 2, (value.y + 2) >> 2};
}

std::uint32_t packRange(MV value) {
    // pack16to32_mask2 from me.c; unsigned arithmetic is intentional.
    return (static_cast<std::uint32_t>(value.x) << 16) |
           (static_cast<std::uint32_t>(value.y) & 0x7fffU);
}

bool inFullRange(const RefInput& input, MV value) {
    // CHECK_MVRANGE from me.c, including its packed boundary semantics.
    const std::uint32_t mvMin = packRange({-input.minFull.x, -input.minFull.y});
    const std::uint32_t mvMax = packRange(input.maxFull) | 0x8000U;
    const std::uint32_t packed = packRange(value);
    return (((packed + mvMin) | (mvMax - packed)) & 0x80004000U) == 0;
}

// Radius-two hexagon, including the repeated entries used by me.c's
// half-hexagon indexing.  Index zero is the extra entry used by dir-1.
const MV kHex2[8] = {
    {-1, -2}, {-2, 0}, {-1, 2}, {1, 2},
    {2, 0}, {1, -2}, {-1, -2}, {-2, 0},
};

// square1[0] is the no-move entry; the remaining entries are the eight
// candidates in the exact order used by the two COST_MV_X4_DIR calls.
const MV kSquare1[9] = {
    {0, 0}, {0, -1}, {0, 1}, {-1, 0}, {1, 0},
    {-1, -1}, {-1, 1}, {1, -1}, {1, 1},
};

// The four diamond candidates in me.c order: up, down, left, right.
const MV kDiamond[4] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

class Engine {
public:
    Engine(const RefInput& input, CostModel& model, Trace* trace)
        : input(input), model(model), trace(trace) {}

    int distortion(MV mv, Metric metric, Phase phase, int direction) {
        if (trace)
            trace->push_back({input.ref, mv, metric, phase, direction});
        return model.distortion(input.ref, mv, metric);
    }

    int motionCost(MV mv) {
        return model.motionCost(input.ref, mv, input.mvp);
    }

    int cost(MV mv, Metric metric, Phase phase, int direction = -1) {
        return distortion(mv, metric, phase, direction) + motionCost(mv);
    }

    const RefInput& input;
    CostModel& model;
    Trace* trace;
};

struct FullChoice {
    MV mv;
    int cost = kCostMax;
    // A nonzero tag records that the current cost came from a candidate.
    // The direct strict-cost comparisons below have the same winner as
    // me.c's packed (cost<<n)+tag comparisons because tags are considered
    // in increasing order and the current center has tag zero.
    int tag = 0;
};

void considerFull(Engine& engine, FullChoice& best, MV candidate,
                  Phase phase, int tag, int direction = -1) {
    const int candidateCost = engine.cost(candidate * 4, Metric::Sad, phase, direction);
    if (candidateCost < best.cost) {
        best.cost = candidateCost;
        best.mv = candidate;
        best.tag = tag;
    }
}

// HEX full-pel search, translated from the X264_ME_HEX branch of me.c.
// Candidate evaluation is intentionally not range-clipped here: the C code
// only checks the center between half-hexagon iterations.  The square refine
// likewise evaluates all eight neighbors.
void fullHexSearch(Engine& engine, FullChoice& best, int range) {
    const MV initialCenter = best.mv;
    best.tag = 0;
    for (int d = 0; d < 6; ++d)
        considerFull(engine, best, initialCenter + kHex2[d + 1],
                     Phase::FullHex, d + 2, d);

    if (best.tag != 0) {
        int dir = best.tag - 2; // 0..5, index into kHex2[dir+1]
        for (int i = (range >> 1) - 1;
             i > 0 && inFullRange(engine.input, best.mv); --i) {
            const MV center = best.mv;
            best.tag = 0;
            for (int j = 0; j < 3; ++j)
                considerFull(engine, best, center + kHex2[dir + j],
                             Phase::FullHex, j + 1, j);
            if (best.tag == 0)
                break;

            // me.c updates dir and then moves the old center by
            // hex2[dir+1].  That destination is exactly the winning
            // candidate already stored in best.mv.
            dir += best.tag - 2; // tags 1,2,3 => -1,0,+1
            dir %= 6;
            if (dir < 0)
                dir += 6;
        }
    }

    // Square refine around the post-HEX center.  As in me.c, both groups
    // of four are evaluated before the winning offset is applied.
    best.tag = 0;
    const MV center = best.mv;
    for (int d = 0; d < 8; ++d)
        considerFull(engine, best, center + kSquare1[d + 1],
                     Phase::SquareRefine, d + 1, d);
}

struct RefineOutcome {
    MeState state;
    bool earlyExit = false;
};

RefResult makeRefResult(const RefInput& input, const RefineOutcome& outcome) {
    RefResult result;
    result.ref = input.ref;
    result.mv = outcome.state.mv;
    result.costExclRef = outcome.state.cost;
    result.costInclRef = outcome.state.cost + input.refCost;
    result.costMv = outcome.state.costMv;
    result.earlyExit = outcome.earlyExit;
    return result;
}

// refine_subpel restricted to the P16/subme=6 schedule.  finalRefine is
// true only for the standalone x264_me_refine_qpel equivalent, whose row is
// {0,0}; keeping the flag here documents why the SATD reseed/threshold path
// is absent there.
RefineOutcome refineImplWithModel(const RefInput& input, CostModel& model,
                                  MeState state, int hpelIters, int qpelIters,
                                  bool finalRefine, int* halfpelThreshold,
                                  Trace* trace) {
    Engine engine(input, model, trace);
    RefineOutcome outcome{state, false};

    // Half-pel diamond search.  For subme=6 the <3 predicted-subpel
    // special case in me.c is not entered.  The four candidates are SAD
    // evaluations, and a strict cost improvement moves to the next center.
    if (hpelIters > 0) {
        for (int iteration = 0; iteration < hpelIters; ++iteration) {
            const MV center = outcome.state.mv;
            int iterationCost = outcome.state.cost;
            MV iterationMv = center;
            int iterationTag = 0;
            for (int d = 0; d < 4; ++d) {
                const MV candidate = center + kDiamond[d] * 2;
                const int candidateCost =
                    engine.cost(candidate, Metric::Sad, Phase::HalfPel, d);
                if (candidateCost < iterationCost) {
                    iterationCost = candidateCost;
                    iterationMv = candidate;
                    iterationTag = d + 1;
                }
            }
            if (iterationTag == 0)
                break;
            outcome.state.mv = iterationMv;
            outcome.state.cost = iterationCost;
        }
    }

    // For HEX at subme>1, fpelcmp is SAD while mbcmp_unaligned is normally
    // SATD.  The standalone fixture can select SAD instead; in that case the
    // C condition for reseeding is false.  P16 4:2:0 has b_chroma_me false;
    // chroma and weighted prediction are outside this unit's cost-model
    // boundary.  finalRefine suppresses this reseed.
    const Metric subpelMetric = input.useSatd ? Metric::Satd : Metric::Sad;
    if (!finalRefine && input.useSatd) {
        outcome.state.cost = kCostMax;
        const int reseedCost =
            engine.cost(outcome.state.mv, Metric::Satd, Phase::SatdReseed, -1);
        if (reseedCost < outcome.state.cost)
            outcome.state.cost = reseedCost;
    }

    // Shared multi-reference half-pel threshold.  The comparison is strict
    // '>' for early exit and '<' for tightening, exactly as in me.c.
    if (halfpelThreshold) {
        const std::int64_t scaled =
            (static_cast<std::int64_t>(outcome.state.cost) * 7) >> 3;
        if (scaled > *halfpelThreshold) {
            outcome.earlyExit = true;
            // refine_subpel returns here without refreshing cost_mv.
            return outcome;
        }
        if (outcome.state.cost < *halfpelThreshold)
            *halfpelThreshold = outcome.state.cost;
    }

    // Quarter-pel diamond search.  The opposite-direction candidate is
    // skipped after the first iteration using (dir^1)==odir.  bdir records
    // the last strict improvement, which is the winning direction.
    if (qpelIters > 0) {
        int bdir = -1;
        for (int iteration = 0; iteration < qpelIters; ++iteration) {
            if (outcome.state.mv.y <= input.minQpel.y ||
                outcome.state.mv.y >= input.maxQpel.y ||
                outcome.state.mv.x <= input.minQpel.x ||
                outcome.state.mv.x >= input.maxQpel.x)
                break;

            const int odir = bdir;
            const MV center = outcome.state.mv;
            for (int d = 0; d < 4; ++d) {
                if (!finalRefine && ((d ^ 1) == odir))
                    continue;
                const MV candidate = center + kDiamond[d];
                const Phase phase = finalRefine ? Phase::FinalRefine : Phase::QuarterPel;
                const int candidateCost = engine.cost(candidate, subpelMetric, phase, d);
                if (candidateCost < outcome.state.cost) {
                    outcome.state.cost = candidateCost;
                    outcome.state.mv = candidate;
                    bdir = d;
                }
            }
            if (outcome.state.mv == center)
                break;
        }
    }

    // Normal refine_subpel epilogue.  This also runs for the {0,0} final
    // helper, refreshing cost_mv without evaluating any distortion.
    outcome.state.costMv = engine.motionCost(outcome.state.mv);
    return outcome;
}

RefineOutcome searchRefImpl(const RefInput& input, CostModel& model,
                            int* halfpelThreshold, Trace* trace, int meRange) {
    if (meRange < 4)
        throw std::invalid_argument("HEX meRange must be at least 4");

    Engine engine(input, model, trace);
    const MV qpelLow = input.minFull * 4;
    const MV qpelHigh = input.maxFull * 4;
    const MV clippedMvp = clip(input.mvp, qpelLow, qpelHigh);

    // subme>=3 predictor path: evaluate the clipped MVP and then the
    // clipped extra predictors at quarter-pel precision using SAD.
    int bestPredCost = engine.cost(clippedMvp, Metric::Sad, Phase::Predictor);
    const int pmvCost = bestPredCost;
    MV bestPred = clippedMvp;

    std::vector<MV> validPredictors;
    for (MV raw : input.predictors) {
        // x264_predictor_clip filters zero and the clipped MVP before
        // clipping each component of the remaining candidates.
        if (!nonzero(raw) || raw == clippedMvp)
            continue;
        validPredictors.push_back(clip(raw, qpelLow, qpelHigh));
    }
    for (MV candidate : validPredictors) {
        const int candidateCost =
            engine.cost(candidate, Metric::Sad, Phase::Predictor);
        if (candidateCost < bestPredCost) {
            bestPredCost = candidateCost;
            bestPred = candidate;
        }
    }

    // Round the best predictor to full-pel and establish the HEX start.
    FullChoice full;
    full.mv = fpel(bestPred);
    const bool predictorIsSubpel = (bestPred.x & 3) != 0 || (bestPred.y & 3) != 0;
    if (predictorIsSubpel) {
        considerFull(engine, full, full.mv, Phase::RoundedPredictor, 1);
    } else {
        // For an aligned predictor me.c reuses bpred_cost rather than
        // charging a second, potentially different rounded-MV cost.
        full.cost = bestPredCost;
    }

    // Test zero using the clipped MVP, not the best extra predictor.
    if (nonzero(clippedMvp)) {
        if (nonzero(full.mv))
            considerFull(engine, full, {0, 0}, Phase::Zero, 1);
    } else if (pmvCost < full.cost) {
        full.cost = pmvCost;
        full.mv = {0, 0};
        full.tag = 1;
    }

    fullHexSearch(engine, full, meRange);

    // -> qpel MV epilogue.  A strictly cheaper subpel predictor wins;
    // exact ties select the full-pel search result, as in me.c.
    MeState state;
    state.costMv = 0; // deterministic placeholder; early exit leaves it unchanged
    if (bestPredCost < full.cost) {
        state.mv = bestPred;
        state.cost = bestPredCost;
    } else {
        state.mv = full.mv * 4;
        state.cost = full.cost;
    }

    RefineOutcome refined = refineImplWithModel(
        input, model, state, kInSearchHpelIterations, kInSearchQpelIterations,
        false, halfpelThreshold, trace);
    return refined;
}

} // namespace

RefResult searchRefP16(const RefInput& input, CostModel& model,
                       int* halfpelThreshold, Trace* trace, int meRange) {
    return makeRefResult(input, searchRefImpl(input, model, halfpelThreshold, trace, meRange));
}

RefResult refineSubpelP16(const RefInput& input, MeState state, CostModel& model,
                          int* halfpelThreshold, Trace* trace) {
    return makeRefResult(input, refineImplWithModel(
        input, model, state, kInSearchHpelIterations, kInSearchQpelIterations,
        false, halfpelThreshold, trace));
}

MultiResult searchP16(const std::vector<RefInput>& inputs, CostModel& model,
                      const SearchOptions& options, Trace* trace) {
    if (inputs.empty() || inputs.size() > 3)
        throw std::invalid_argument("searchP16 supports one to three references");
    if (options.meRange < 4)
        throw std::invalid_argument("HEX meRange must be at least 4");

    MultiResult output;
    const bool useThreshold = options.earlyTerminate && inputs.size() > 1;
    int threshold = std::numeric_limits<int>::max();
    int bestCost = std::numeric_limits<int>::max();

    for (std::size_t refIndex = 0; refIndex < inputs.size(); ++refIndex) {
        const RefInput& input = inputs[refIndex];
        // mb_analyse_inter_p16x16 adjusts the local threshold for every
        // reference, even when the threshold pointer itself is null.
        int adjustedThreshold = threshold - input.refCost;
        int* thresholdPointer = useThreshold ? &adjustedThreshold : nullptr;
        RefResult current = makeRefResult(
            input, searchRefImpl(input, model, thresholdPointer, trace, options.meRange));
        threshold = adjustedThreshold + input.refCost;
        current.costInclRef = current.costExclRef + input.refCost;

        output.refs.push_back(current);
        if (current.costInclRef < bestCost) {
            bestCost = current.costInclRef;
            output.bestRef = static_cast<int>(refIndex);
            output.bestMv = current.mv;
            output.bestCostMv = current.costMv;
        }
    }

    output.bestCost = bestCost;
    output.threshold = threshold;
    return output;
}

MeState finalRefineQpelP16(const RefInput& input, MeState state, CostModel& model,
                           Trace* trace) {
    // PIXEL_16x16 is 0 and PIXEL_8x8 is 3, so x264_me_refine_qpel
    // subtracts i_ref_cost for P16 before calling refine_subpel.  The input
    // state is the winner cost including refCost.  The {0,0} row then leaves
    // the MV unchanged, and b_refine_qpel suppresses reseed/threshold work.
    state.cost -= input.refCost;
    RefineOutcome outcome = refineImplWithModel(
        input, model, state, kFinalHpelIterations, kFinalQpelIterations,
        true, nullptr, trace);
    return outcome.state;
}

} // namespace fast_search
