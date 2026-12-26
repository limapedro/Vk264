// Shared P16 HEX search functions for subme=6/7.
// Requires layout/rdcost/faster helpers and the parity SAD/SATD helpers
// to be declared by the including translation unit.  No entry point or
// private test bindings are defined here.
#ifndef VK264_FAST_SEARCH_GLSL
#define VK264_FAST_SEARCH_GLSL

const int FAST_COST_MAX = 1 << 28;
const int FAST_SUBME6_FINAL_HPEL = 0;
const int FAST_SUBME6_FINAL_QPEL = 0;
const int FAST_SUBME6_IN_HPEL = 2;
const int FAST_SUBME6_IN_QPEL = 2;

const uint FAST_INPUT_WORDS = 160u;
const uint FAST_OUTPUT_WORDS = 64u;
const uint FAST_REF_INPUT_WORDS = 48u;
const uint FAST_REF_OUTPUT_WORDS = 12u;

// Radius-two HEX, including the repeated entries used by me.c's half walk.
const ivec2 FAST_HEX2[8] = ivec2[8](
    ivec2(-1, -2), ivec2(-2, 0), ivec2(-1, 2), ivec2(1, 2),
    ivec2(2, 0), ivec2(1, -2), ivec2(-1, -2), ivec2(-2, 0));

// square1[0] is the no-move entry.  The other entries preserve me.c order.
const ivec2 FAST_SQUARE1[9] = ivec2[9](
    ivec2(0, 0), ivec2(0, -1), ivec2(0, 1), ivec2(-1, 0), ivec2(1, 0),
    ivec2(-1, -1), ivec2(-1, 1), ivec2(1, -1), ivec2(1, 1));

// Diamond order: up, down, left, right.
const ivec2 FAST_DIAMOND[4] = ivec2[4](
    ivec2(0, -1), ivec2(0, 1), ivec2(-1, 0), ivec2(1, 0));

struct FastRef {
    int refIndex;
    ivec2 origin;
    int qp;
    uint address;
    ivec2 mvp;
    ivec2 predictors[8];
    int predictorCount;
    int refCost;
    bool useSatd;
    ivec2 minFull;
    ivec2 maxFull;
    ivec2 minQpel;
    ivec2 maxQpel;
};

struct FastState {
    ivec2 mv;
    int cost;
    int costMv;
};

struct FastFullChoice {
    ivec2 mv;
    int cost;
    int tag;
};

struct FastRefResult {
    int refIndex;
    ivec2 mv;
    int costExclRef;
    int costInclRef;
    int costMv;
    bool earlyExit;
};

bool fastNonzero(ivec2 value) {
    return value.x != 0 || value.y != 0;
}

// FPEL(mv) from me.c: quarter-pel to rounded full-pel.
ivec2 fastFpel(ivec2 value) {
    return (value + ivec2(2)) >> 2;
}

uint fastPackRange(ivec2 value) {
    return (uint(value.x) << 16u) | (uint(value.y) & 0x7fffu);
}

// CHECK_MVRANGE from me.c, including its packed unsigned boundary semantics.
bool fastInFullRange(ivec2 minFull, ivec2 maxFull, ivec2 value) {
    uint mvMin = fastPackRange(-minFull);
    uint mvMax = fastPackRange(maxFull) | 0x8000u;
    uint packed = fastPackRange(value);
    return (((packed + mvMin) | (mvMax - packed)) & 0x80004000u) == 0u;
}

// Real Vk264 cost callbacks.  fasterMvCost is costMv(qp, delta.x) +
// costMv(qp, delta.y), and fasterFullCost uses integer-reference SAD for the
// full-pel HEX candidates.  Subpel predictor/refinement costs use the real
// motion.comp SAD/SATD routines above.  Reference cost is kept separate.
int fastMotionCost(FastRef refInput, ivec2 mv) {
    return fasterMvCost(refInput.qp, refInput.mvp, mv);
}

int fastDistortion(FastRef refInput, ivec2 mv, bool satd) {
    if (satd)
        return paritySatdAt(refInput.origin, mv, refInput.address, 16, 16);
    return paritySadAt(refInput.origin, mv, refInput.address, 16, 16);
}

int fastCost(FastRef refInput, ivec2 mv, bool satd) {
    return fastDistortion(refInput, mv, satd) + fastMotionCost(refInput, mv);
}

// Direct strict-cost comparisons have the same winner as me.c's packed
// (cost << n) + tag comparisons: the current center has tag zero and candidate
// tags are considered in increasing order.
void fastConsiderFull(FastRef refInput, inout FastFullChoice best,
                      ivec2 candidate, int tag) {
    int candidateCost = fasterFullCost(refInput.origin, refInput.mvp, candidate,
                                       refInput.address, refInput.qp, 16, 16);
    if (candidateCost < best.cost) {
        best.cost = candidateCost;
        best.mv = candidate;
        best.tag = tag;
    }
}

// Radius-two HEX full-pel search.  Candidate evaluation is intentionally not
// range-clipped; me.c checks the center between half-hexagon iterations and
// evaluates all eight square-refine neighbors.
void fastFullHexSearch(FastRef refInput, int meRange, inout FastFullChoice best) {
    ivec2 initialCenter = best.mv;
    best.tag = 0;
    for (int d = 0; d < 6; ++d) {
        fastConsiderFull(refInput, best,
                         initialCenter + FAST_HEX2[d + 1], d + 2);
    }

    if (best.tag != 0) {
        int dir = best.tag - 2;
        for (int i = (meRange >> 1) - 1;
             i > 0 && fastInFullRange(refInput.minFull, refInput.maxFull, best.mv); --i) {
            ivec2 center = best.mv;
            best.tag = 0;
            for (int j = 0; j < 3; ++j) {
                fastConsiderFull(refInput, best,
                                 center + FAST_HEX2[dir + j], j + 1);
            }
            if (best.tag == 0)
                break;
            dir += best.tag - 2;
            dir = (dir + 6) % 6;
        }
    }

    // Both groups of four are evaluated before the winning offset is kept.
    best.tag = 0;
    ivec2 center = best.mv;
    for (int d = 0; d < 8; ++d) {
        fastConsiderFull(refInput, best,
                         center + FAST_SQUARE1[d + 1], d + 1);
    }
}

// refine_subpel restricted to the P16/subme=6/7 schedule.  In-search calls use
// {2,2}, finalRefine=false.  The final P16 helper uses {0,0}, finalRefine=true,
// and therefore performs no distortion evaluations.
void fastRefineP16(FastRef refInput, inout FastState state,
                   int hpelIters, int qpelIters, bool finalRefine,
                   bool thresholdEnabled, inout int threshold, out bool earlyExit) {
    earlyExit = false;

    // Two SAD half-pel diamonds for the in-search {2,2} row.
    for (int iteration = 0; iteration < hpelIters; ++iteration) {
        ivec2 center = state.mv;
        int iterationCost = state.cost;
        ivec2 iterationMv = center;
        int iterationTag = 0;
        for (int d = 0; d < 4; ++d) {
            ivec2 candidate = center + FAST_DIAMOND[d] * 2;
            int candidateCost = fastCost(refInput, candidate, false);
            if (candidateCost < iterationCost) {
                iterationCost = candidateCost;
                iterationMv = candidate;
                iterationTag = d + 1;
            }
        }
        if (iterationTag == 0)
            break;
        state.mv = iterationMv;
        state.cost = iterationCost;
    }

    // HEX/subme>1 normally reseeds at SATD.  The canonical SAD fixture mode
    // has mbcmp_unaligned == fpelcmp and therefore does not reseed.  The final
    // b_refine_qpel path suppresses this reseed in either mode.
    if (!finalRefine && refInput.useSatd) {
        state.cost = FAST_COST_MAX;
        int reseedCost = fastCost(refInput, state.mv, true);
        if (reseedCost < state.cost)
            state.cost = reseedCost;
    }

    // Shared multi-reference half-pel threshold.  The threshold supplied by
    // the caller already has this reference's refCost subtracted.
    if (thresholdEnabled) {
        int scaled = (state.cost * 7) >> 3;
        if (scaled > threshold) {
            earlyExit = true;
            return; // costMv is intentionally not refreshed on early return
        } else if (state.cost < threshold) {
            threshold = state.cost;
        }
    }

    // Two subpel quarter-pel diamonds with me.c's opposite-direction gate.
    if (qpelIters > 0) {
        int bdir = -1;
        for (int iteration = 0; iteration < qpelIters; ++iteration) {
            if (state.mv.y <= refInput.minQpel.y || state.mv.y >= refInput.maxQpel.y ||
                state.mv.x <= refInput.minQpel.x || state.mv.x >= refInput.maxQpel.x)
                break;
            int odir = bdir;
            ivec2 center = state.mv;
            for (int d = 0; d < 4; ++d) {
                if (!finalRefine && ((d ^ 1) == odir))
                    continue;
                ivec2 candidate = center + FAST_DIAMOND[d];
                int candidateCost = fastCost(refInput, candidate, refInput.useSatd);
                if (candidateCost < state.cost) {
                    state.cost = candidateCost;
                    state.mv = candidate;
                    bdir = d;
                }
            }
            if (state.mv == center)
                break;
        }
    }

    // Normal refine_subpel epilogue, including the {0,0} final helper.
    state.costMv = fastMotionCost(refInput, state.mv);
}

// Complete subme=6/7 P16 search for one reference.  The returned costs exclude
// refCost until costInclRef is formed; threshold, when enabled, is adjusted by
// the caller just as in mb_analyse_inter_p16x16.
void fastSearchRefP16(FastRef refInput, int meRange, bool thresholdEnabled,
                      inout int threshold, out FastRefResult result) {
    ivec2 qpelLow = refInput.minFull * 4;
    ivec2 qpelHigh = refInput.maxFull * 4;
    ivec2 clippedMvp = clamp(refInput.mvp, qpelLow, qpelHigh);

    // subme>=3 predictor path: evaluate the clipped MVP and then the clipped
    // extra predictors at quarter-pel precision using real Vk264 SAD.
    int bestPredCost = fastCost(refInput, clippedMvp, false);
    int pmvCost = bestPredCost;
    ivec2 bestPred = clippedMvp;

    ivec2 valid[8];
    int validCount = 0;
    int predictorCount = clamp(refInput.predictorCount, 0, 8);
    for (int i = 0; i < predictorCount; ++i) {
        ivec2 raw = refInput.predictors[i];
        // x264_predictor_clip filters zero and the clipped MVP before
        // clipping each component of the remaining candidates.
        if (!fastNonzero(raw) || raw == clippedMvp)
            continue;
        valid[validCount++] = clamp(raw, qpelLow, qpelHigh);
    }
    for (int i = 0; i < validCount; ++i) {
        int candidateCost = fastCost(refInput, valid[i], false);
        if (candidateCost < bestPredCost) {
            bestPredCost = candidateCost;
            bestPred = valid[i];
        }
    }

    // Round the best predictor to full-pel and establish the HEX start.
    FastFullChoice full;
    ivec2 rounded = fastFpel(bestPred);
    full.mv = rounded;
    full.cost = FAST_COST_MAX;
    full.tag = 0;
    bool predictorIsSubpel = (bestPred.x & 3) != 0 || (bestPred.y & 3) != 0;
    if (predictorIsSubpel) {
        fastConsiderFull(refInput, full, rounded, 1);
    } else {
        // For an aligned predictor me.c reuses bpred_cost rather than charging
        // a second, potentially different rounded-MV cost.
        full.cost = bestPredCost;
    }

    // Test zero using the original clipped MVP, not the best extra predictor.
    if (fastNonzero(clippedMvp)) {
        if (fastNonzero(full.mv))
            fastConsiderFull(refInput, full, ivec2(0), 1);
    } else if (pmvCost < full.cost) {
        full.cost = pmvCost;
        full.mv = ivec2(0);
        full.tag = 1;
    }

    fastFullHexSearch(refInput, meRange, full);

    // -> qpel MV epilogue.  A strictly cheaper subpel predictor wins; exact
    // ties select the full-pel search result, as in me.c.
    FastState state;
    state.costMv = 0; // deterministic placeholder; early exit leaves it unchanged
    if (bestPredCost < full.cost) {
        state.mv = bestPred;
        state.cost = bestPredCost;
    } else {
        state.mv = full.mv * 4;
        state.cost = full.cost;
    }

    bool earlyExit = false;
    fastRefineP16(refInput, state,
                  FAST_SUBME6_IN_HPEL, FAST_SUBME6_IN_QPEL,
                  false, thresholdEnabled, threshold, earlyExit);

    result.refIndex = refInput.refIndex;
    result.mv = state.mv;
    result.costExclRef = state.cost;
    result.costInclRef = state.cost + refInput.refCost;
    result.costMv = state.costMv;
    result.earlyExit = earlyExit;
}


#endif // VK264_FAST_SEARCH_GLSL
