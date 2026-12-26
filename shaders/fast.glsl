// Compile-only subme=6 P16 HEX search using real Vk264 luma helpers.
//
// This translation unit includes layout.glsl, rdcost.glsl, and faster.glsl.
// The luma interpolation/SAD/SATD routines below are copied verbatim from
// motion.comp so this file can be compiled without pulling in motion.comp's
// encoder entry point.  They use the real Vk264 source/reference buffers;
// faster.glsl supplies the verified MV-cost, full-pel-cost, and reference-
// address helpers.  No synthetic cost model is used.
//
// subpel_iterations[6] is {0, 0, 2, 2}: the final P16 helper uses {0, 0},
// while each in-search reference uses two half-pel and two quarter-pel
// iterations.  The one-/two-reference loop adjusts the shared threshold by
// each reference cost, selects winners with strict '<', and the final P16
// helper subtracts refCost before its zero-iteration epilogue.
//
// This is a compile-only motion-search translation, not an enabled encoder
// profile and not a fast-preset parity claim.  Macroblock RD, partitions,
// intra analysis, chroma/weighted prediction, SSD/residual RD, and full
// encoder integration remain unimplemented.  No Vulkan dispatch or GPU job
// is required or performed.  The test ABI supplies MVP/predictors, MV limits,
// QP, and refCost; it does not derive them from the encoder cache.  Search
// SAD/SATD is not pixel-derived SSD and is not a substitute for RD encoding.
//
// Compile-only test entry point:
//   glslc --target-env=vulkan1.1 -O -fshader-stage=compute shaders/fast.glsl
//
// Vk264 ABI: layout.glsl bindings 0..14 and its push constant are required.
// Private compile-only test ABI: binding 15 is input and binding 16 is output.
// Input binding 15: 128 uint32 words per case.  Signed fields are stored as
// their raw 32-bit patterns.  Header:
//   [0] reference count (clamped to 1..2)
//   [1] HEX meRange (clamped to at least 4)
//   [2] earlyTerminate (0 or 1)
//   [3] reserved
// Each reference r has a 48-word record at [4 + 48*r]:
//   +0 ref index, +1..2 MVP (quarter-pel), +3 predictor count (0..8)
//   +4..19 eight extra predictors (quarter-pel pairs)
//   +20 refCost, +21..22 minFull, +23..24 maxFull
//   +25..26 minQpel, +27..28 maxQpel
//   +29..30 luma origin, +31 QP, +32..47 reserved
// The reference address is obtained with fasterAddress(refIndex).  Full-pel
// limits are in full-pel units; all MVs passed to the cost helpers are
// quarter-pel MVs.  The HEX search internally evaluates full_pel*4.
//
// Output binding 16: 64 uint32 words per case.  Header:
//   [0] reference count, [1] bestRef, [2..3] best/final MV,
//   [4] winner cost including refCost before the final helper,
//   [5] final cost excluding refCost, [6] final costMv,
//   [7] shared threshold, [8] winning refCost, [9] final earlyExit (false)
// Each reference r has a 12-word record at [16 + 12*r]:
//   +0 ref, +1..2 MV, +3 costExclRef, +4 costInclRef,
//   +5 costMv, +6 earlyExit, +7..11 reserved.
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.glsl"
#include "rdcost.glsl"

layout(local_size_x = 1) in;

layout(std430, binding = 15) readonly buffer FastInputWords {
    uint fastInputWords[];
};
layout(std430, binding = 16) writeonly buffer FastOutputWords {
    uint fastOutputWords[];
};

// Real Vk264 luma MC/SAD/SATD helpers, verbatim from motion.comp.  Keeping
// these local avoids including motion.comp's main and its encoder dispatch
// path.  layout.glsl supplies srcPixel/refPixelAt and the Vk264 buffers.
int parityHalfRefAt(ivec2 xy, int htype, uint address) {
    if (htype == 0) return refPixelAt(0, xy, address);
    const int tap[6] = int[6](1, -5, 20, 20, -5, 1);
    if (htype == 1 || htype == 2) {
        int s = 0;
        for (int i = 0; i < 6; ++i)
            s += tap[i] * refPixelAt(0, xy + (htype == 1 ? ivec2(i - 2, 0) : ivec2(0, i - 2)), address);
        return clamp((s + 16) >> 5, 0, 255);
    }
    int s = 0;
    for (int j = 0; j < 6; ++j) {
        int row = 0;
        for (int i = 0; i < 6; ++i) row += tap[i] * refPixelAt(0, xy + ivec2(i - 2, j - 2), address);
        s += tap[j] * row;
    }
    return clamp((s + 512) >> 10, 0, 255);
}

int paritySubpelRefAt(ivec2 xy, ivec2 mv, uint address) {
    ivec2 base = xy + (mv >> 2), frac = mv & 3;
    bool oddX = (frac.x & 1) != 0, oddY = (frac.y & 1) != 0;
    int horizontal = frac.x >> 1, vertical = (frac.y >> 1) * 2;
    if (!oddX && !oddY) return parityHalfRefAt(base, horizontal + vertical, address);
    int a, b;
    if (oddX && oddY) {
        a = parityHalfRefAt(base + ivec2(0, frac.y == 3 ? 1 : 0), 1, address);
        b = parityHalfRefAt(base + ivec2(frac.x == 3 ? 1 : 0, 0), 2, address);
    } else if (oddX) {
        a = parityHalfRefAt(base, horizontal + vertical, address);
        b = parityHalfRefAt(base + ivec2(horizontal, 0), (1 - horizontal) + vertical, address);
    } else {
        a = parityHalfRefAt(base, horizontal + vertical, address);
        b = parityHalfRefAt(base + ivec2(0, vertical / 2), horizontal + (2 - vertical), address);
    }
    return (a + b + 1) >> 1;
}

int paritySadAt(ivec2 origin, ivec2 mvQ, uint address, int width, int height) {
    int s = 0;
    for (int yy = 0; yy < height; ++yy) for (int xx = 0; xx < width; ++xx) {
        ivec2 xy = origin + ivec2(xx, yy);
        s += abs(srcPixel(0, xy) - paritySubpelRefAt(xy, mvQ, address));
    }
    return s;
}

ivec4 parityHad4(ivec4 v) {
    int a = v.x + v.w, b = v.y + v.z;
    int c = v.y - v.z, d = v.x - v.w;
    return ivec4(a + b, d + c, a - b, d - c);
}

int paritySatd4(ivec4 block[4]) {
    for (int y = 0; y < 4; ++y) block[y] = parityHad4(block[y]);
    int total = 0;
    for (int x = 0; x < 4; ++x) {
        ivec4 column = parityHad4(ivec4(block[0][x], block[1][x], block[2][x], block[3][x]));
        total += abs(column.x) + abs(column.y) + abs(column.z) + abs(column.w);
    }
    return total;
}

int paritySatdAt(ivec2 origin, ivec2 mvQ, uint address, int width, int height) {
    int total = 0;
    for (int by = 0; by < height; by += 4) {
        for (int bx = 0; bx < width; bx += 8) {
            int pair = 0;
            for (int side = 0; side < 2; ++side) {
                ivec4 block[4];
                for (int y = 0; y < 4; ++y) {
                    for (int x = 0; x < 4; ++x) {
                        ivec2 xy = origin + ivec2(bx + side * 4 + x, by + y);
                        block[y][x] = srcPixel(0, xy) - paritySubpelRefAt(xy, mvQ, address);
                    }
                }
                pair += paritySatd4(block);
            }
            total += pair >> 1;
        }
    }
    return total;
}

// Reuse the verified faster-profile helpers.  Including this file does not
// call fasterP16/fasterPartitions or enable their subme=4 profile.
#include "faster.glsl"

const int FAST_COST_MAX = 1 << 28;
const int FAST_SUBME6_FINAL_HPEL = 0;
const int FAST_SUBME6_FINAL_QPEL = 0;
const int FAST_SUBME6_IN_HPEL = 2;
const int FAST_SUBME6_IN_QPEL = 2;

const uint FAST_INPUT_WORDS = 128u;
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

// refine_subpel restricted to the P16/subme=6 schedule.  In-search calls use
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

    // HEX/subme>1 reseeds the current MV at SATD.  The final b_refine_qpel
    // path suppresses this reseed.
    if (!finalRefine) {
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

    // Two SATD quarter-pel diamonds with me.c's opposite-direction gate.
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
                int candidateCost = fastCost(refInput, candidate, true);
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

// Complete subme=6 P16 search for one reference.  The returned costs exclude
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

void main() {
    uint caseIndex = gl_GlobalInvocationID.x;
    uint base = caseIndex * FAST_INPUT_WORDS;

    int refCount = clamp(int(fastInputWords[base + 0u]), 1, 2);
    int meRange = max(int(fastInputWords[base + 1u]), 4);
    bool earlyTerminate = int(fastInputWords[base + 2u]) != 0;

    FastRef refs[2];
    for (int r = 0; r < 2; ++r) {
        uint rb = base + 4u + uint(r) * FAST_REF_INPUT_WORDS;
        refs[r].refIndex = int(fastInputWords[rb + 0u]);
        refs[r].mvp = ivec2(int(fastInputWords[rb + 1u]), int(fastInputWords[rb + 2u]));
        refs[r].predictorCount = clamp(int(fastInputWords[rb + 3u]), 0, 8);
        for (int p = 0; p < 8; ++p) {
            refs[r].predictors[p] = ivec2(
                int(fastInputWords[rb + 4u + uint(p) * 2u]),
                int(fastInputWords[rb + 5u + uint(p) * 2u]));
        }
        refs[r].refCost = int(fastInputWords[rb + 20u]);
        refs[r].minFull = ivec2(int(fastInputWords[rb + 21u]), int(fastInputWords[rb + 22u]));
        refs[r].maxFull = ivec2(int(fastInputWords[rb + 23u]), int(fastInputWords[rb + 24u]));
        refs[r].minQpel = ivec2(int(fastInputWords[rb + 25u]), int(fastInputWords[rb + 26u]));
        refs[r].maxQpel = ivec2(int(fastInputWords[rb + 27u]), int(fastInputWords[rb + 28u]));
        refs[r].origin = ivec2(int(fastInputWords[rb + 29u]), int(fastInputWords[rb + 30u]));
        refs[r].qp = int(fastInputWords[rb + 31u]);
        refs[r].address = fasterAddress(refs[r].refIndex);
    }

    FastRefResult results[2];
    int threshold = 0x7fffffff;
    int bestCost = 0x7fffffff;
    int bestRef = 0;
    ivec2 bestMv = ivec2(0);
    int bestCostMv = 0;
    bool useThreshold = earlyTerminate && refCount > 1;

    // Ordered one-/two-reference P16 loop.  The first result initializes the
    // winner; every later exact total tie keeps the earliest reference.
    for (int r = 0; r < refCount; ++r) {
        int adjustedThreshold = threshold - refs[r].refCost;
        FastRefResult current;
        fastSearchRefP16(refs[r], meRange, useThreshold,
                         adjustedThreshold, current);
        threshold = adjustedThreshold + refs[r].refCost;
        current.costInclRef = current.costExclRef + refs[r].refCost;
        results[r] = current;
        if (r == 0 || current.costInclRef < bestCost) {
            bestCost = current.costInclRef;
            bestRef = r;
            bestMv = current.mv;
            bestCostMv = current.costMv;
        }
    }

    // Standalone x264_me_refine_qpel equivalent for P16 at subme=6.  The
    // winner cost includes refCost, so subtract it before the {0,0} epilogue.
    // There are no half-pel/quarter-pel distortion evaluations and the MV is
    // unchanged; the normal epilogue still refreshes costMv.
    FastRef winnerRef = refs[0];
    if (bestRef == 1)
        winnerRef = refs[1];
    FastState finalState;
    finalState.mv = bestMv;
    finalState.cost = bestCost - winnerRef.refCost;
    finalState.costMv = bestCostMv;
    int finalThreshold = threshold;
    bool finalEarlyExit = false;
    fastRefineP16(winnerRef, finalState,
                  FAST_SUBME6_FINAL_HPEL, FAST_SUBME6_FINAL_QPEL,
                  true, false, finalThreshold, finalEarlyExit);

    uint outBase = caseIndex * FAST_OUTPUT_WORDS;
    fastOutputWords[outBase + 0u] = uint(refCount);
    fastOutputWords[outBase + 1u] = uint(bestRef);
    fastOutputWords[outBase + 2u] = uint(finalState.mv.x);
    fastOutputWords[outBase + 3u] = uint(finalState.mv.y);
    fastOutputWords[outBase + 4u] = uint(bestCost);
    fastOutputWords[outBase + 5u] = uint(finalState.cost);
    fastOutputWords[outBase + 6u] = uint(finalState.costMv);
    fastOutputWords[outBase + 7u] = uint(threshold);
    fastOutputWords[outBase + 8u] = uint(winnerRef.refCost);
    fastOutputWords[outBase + 9u] = uint(finalEarlyExit ? 1u : 0u);

    for (int r = 0; r < refCount; ++r) {
        uint rb = outBase + 16u + uint(r) * FAST_REF_OUTPUT_WORDS;
        fastOutputWords[rb + 0u] = uint(results[r].refIndex);
        fastOutputWords[rb + 1u] = uint(results[r].mv.x);
        fastOutputWords[rb + 2u] = uint(results[r].mv.y);
        fastOutputWords[rb + 3u] = uint(results[r].costExclRef);
        fastOutputWords[rb + 4u] = uint(results[r].costInclRef);
        fastOutputWords[rb + 5u] = uint(results[r].costMv);
        fastOutputWords[rb + 6u] = uint(results[r].earlyExit ? 1u : 0u);
    }
}
