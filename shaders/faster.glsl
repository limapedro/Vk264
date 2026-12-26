#ifndef VK264_FASTER_GLSL
#define VK264_FASTER_GLSL

// P16-only x264 faster profile: refs=2, HEX, subme=4.  The search is kept
// separate from the verified subme=0/1/2 paths so their behavior is unchanged.
// All MVs in this file are quarter-pel units unless a function name says full.

uint fasterAddress(int ref) {
    return ref == 0 ? pc.previousWords : referenceOffset(uint(ref));
}

int fasterMvCost(int qp, ivec2 mvp, ivec2 mv) {
    return costMv(qp, mv.x - mvp.x) + costMv(qp, mv.y - mvp.y);
}

int fasterFullCost(ivec2 origin, ivec2 mvp, ivec2 full, uint address, int qp) {
    int sad = 0;
    for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) {
        ivec2 xy = origin + ivec2(x, y);
        sad += abs(srcPixel(0, xy) - refPixelAt(0, xy + full, address));
    }
    return sad + fasterMvCost(qp, mvp, full * 4);
}

// Radius-two HEX full-pel search.  startCost includes the MV cost of start,
// as required by the subme>=3 epilogue in encoder/me.c.
void fasterHex(ivec2 origin, ivec2 mvp, ivec2 start, int startCost,
               uint address, int qp,
               int limX0, int limX1, int limY0, int limY1,
               out ivec2 result, out int resultCost) {
    int bx = start.x, by = start.y;
    int bcost = startCost;
    int hexX[8] = int[8](-1, -2, -1, 1, 2, 1, -1, -2);
    int hexY[8] = int[8](-2, 0, 2, 2, 0, -2, -2, 0);
    int mod6m1[8] = int[8](5, 0, 1, 2, 3, 4, 5, 0);
    int squareX[9] = int[9](0, 0, 0, -1, 1, -1, -1, 1, 1);
    int squareY[9] = int[9](0, -1, 1, 0, 0, -1, 1, -1, 1);

    int centerX = bx, centerY = by;
    int packed = bcost << 3;
    for (int d = 0; d < 6; ++d) {
        int cx = centerX + hexX[d + 1], cy = centerY + hexY[d + 1];
        int c = fasterFullCost(origin, mvp, ivec2(cx, cy), address, qp);
        int candidate = (c << 3) + d + 2;
        if (candidate < packed) packed = candidate;
    }
    if ((packed & 7) != 0) {
        int dir = (packed & 7) - 2;
        bx = centerX + hexX[dir + 1];
        by = centerY + hexY[dir + 1];
        for (int i = 7; i > 0 && bx >= limX0 && bx <= limX1 && by >= limY0 && by <= limY1; --i) {
            packed &= ~7;
            int ox = bx, oy = by;
            for (int d = 0; d < 3; ++d) {
                int cx = ox + hexX[dir + d], cy = oy + hexY[dir + d];
                int c = fasterFullCost(origin, mvp, ivec2(cx, cy), address, qp);
                int candidate = (c << 3) + d + 1;
                if (candidate < packed) packed = candidate;
            }
            if ((packed & 7) == 0) break;
            dir += (packed & 7) - 2;
            dir = mod6m1[dir + 1];
            bx += hexX[dir + 1];
            by += hexY[dir + 1];
        }
    }
    bcost = packed >> 3;
    int sx = bx, sy = by;
    packed = bcost << 4;
    for (int d = 0; d < 4; ++d) {
        int cx = sx + squareX[d + 1], cy = sy + squareY[d + 1];
        int c = fasterFullCost(origin, mvp, ivec2(cx, cy), address, qp);
        int candidate = (c << 4) + d + 1;
        if (candidate < packed) packed = candidate;
    }
    for (int d = 0; d < 4; ++d) {
        int cx = sx + squareX[d + 5], cy = sy + squareY[d + 5];
        int c = fasterFullCost(origin, mvp, ivec2(cx, cy), address, qp);
        int candidate = (c << 4) + d + 5;
        if (candidate < packed) packed = candidate;
    }
    int square = packed & 15;
    bx = sx + squareX[square];
    by = sy + squareY[square];
    bcost = packed >> 4;
    result = ivec2(bx, by);
    resultCost = bcost;
}

// One reference's complete subme=4 search.  The threshold is the shared
// half-pel threshold with this reference's ref-cost already subtracted.
void fasterSearch16(ivec2 origin, ivec2 mvp, ivec2 candidates[8], int candidateCount,
                    int qp, int ref, uint address,
                    int mnx, int mxx, int mny, int mxy,
                    int limX0, int limX1, int limY0, int limY1,
                    bool thresholdEnabled, inout int threshold,
                    out ivec2 preMv, out int preCost, out int preCostMv) {
    // subme>=3: evaluate the clipped predictor and all candidates at subpel
    // precision before rounding the best predictor for the full-pel HEX search.
    ivec2 predictor = clamp(mvp, ivec2(limX0 * 4, limY0 * 4),
                            ivec2(limX1 * 4, limY1 * 4));
    int predictorCost = paritySad16At(origin, predictor, address) + fasterMvCost(qp, mvp, predictor);
    int originalPredictorCost = predictorCost;
    ivec2 valid[8];
    int validCount = 0;
    for (int i = 0; i < candidateCount; ++i) {
        ivec2 mv = candidates[i];
        if (mv == ivec2(0) || mv == predictor) continue;
        valid[validCount++] = clamp(mv, ivec2(limX0 * 4, limY0 * 4),
                                    ivec2(limX1 * 4, limY1 * 4));
    }
    ivec2 bestPredictor = predictor;
    int bestPredictorCost = predictorCost;
    int packed = bestPredictorCost << 4;
    for (int i = 0; i < validCount; ++i) {
        int cost = paritySad16At(origin, valid[i], address) + fasterMvCost(qp, mvp, valid[i]);
        int candidate = (cost << 4) + i + 1;
        if (candidate < packed) {
            packed = candidate;
            bestPredictor = valid[i];
            bestPredictorCost = cost;
        }
    }

    ivec2 full = (bestPredictor + 2) >> 2;
    int fullCost;
    if ((bestPredictor.x & 3) != 0 || (bestPredictor.y & 3) != 0)
        fullCost = fasterFullCost(origin, mvp, full, address, qp);
    else
        fullCost = bestPredictorCost;

    // Test zero using the original predictor, not the best candidate.
    if (predictor != ivec2(0)) {
        if (full != ivec2(0)) {
            int zeroCost = fasterFullCost(origin, mvp, ivec2(0), address, qp);
            if (zeroCost < fullCost) { fullCost = zeroCost; full = ivec2(0); }
        }
    } else if (originalPredictorCost < fullCost) {
        fullCost = originalPredictorCost;
        full = ivec2(0);
    }

    ivec2 searchMv;
    int searchCost;
    fasterHex(origin, mvp, full, fullCost, address, qp,
              limX0, limX1, limY0, limY1, searchMv, searchCost);
    if (bestPredictorCost < searchCost) {
        preMv = bestPredictor;
        preCost = bestPredictorCost;
    } else {
        preMv = searchMv * 4;
        preCost = searchCost;
    }

    // subme=4 in-search refine: one half-pel diamond using SAD.
    ivec2 best = preMv;
    int bcost = preCost;
    {
        int omx = best.x, omy = best.y;
        int ddx[4] = int[4](0, 0, -2, 2);
        int ddy[4] = int[4](-2, 2, 0, 0);
        int tags[4] = int[4](2, 6, 16, 48);
        packed = bcost << 6;
        for (int d = 0; d < 4; ++d) {
            int cx = omx + ddx[d], cy = omy + ddy[d];
            int c = paritySad16At(origin, ivec2(cx, cy), address) + fasterMvCost(qp, mvp, ivec2(cx, cy));
            int candidate = (c << 6) + tags[d];
            if (candidate < packed) packed = candidate;
        }
        if ((packed & 63) != 0) {
            uint ub = uint(packed);
            best.x -= int(ub << 26) >> 29;
            best.y -= int(ub << 29) >> 29;
            packed &= ~63;
        }
        bcost = packed >> 6;
    }

    // The full-pel search used SAD; subme>=2 reseeds at SATD before qpel.
    bcost = paritySatd16At(origin, best, address) + fasterMvCost(qp, mvp, best);
    bool early = false;
    if (thresholdEnabled) {
        if (((bcost * 7) >> 3) > threshold) early = true;
        else if (bcost < threshold) threshold = bcost;
    }

    // One in-search quarter-pel diamond.  b_refine_qpel is false, but with one
    // iteration the initial direction gate evaluates all four candidates.
    if (!early && best.y > mny && best.y < mxy && best.x > mnx && best.x < mxx) {
        int omx = best.x, omy = best.y;
        int ddx[4] = int[4](0, 0, -1, 1);
        int ddy[4] = int[4](-1, 1, 0, 0);
        for (int d = 0; d < 4; ++d) {
            int cx = omx + ddx[d], cy = omy + ddy[d];
            int c = paritySatd16At(origin, ivec2(cx, cy), address) + fasterMvCost(qp, mvp, ivec2(cx, cy));
            if (c < bcost) { bcost = c; best = ivec2(cx, cy); }
        }
    }
    preMv = best;
    preCost = bcost;
    preCostMv = fasterMvCost(qp, mvp, best);
}

// Final x264_me_refine_qpel for subme=4: two SATD quarter-pel iterations.
void fasterFinalRefine(ivec2 origin, ivec2 mvp, ivec2 initialMv, int initialCost,
                       uint address, int qp,
                       int mnx, int mxx, int mny, int mxy,
                       out ivec2 finalMv, out int finalCost, out int finalCostMv) {
    ivec2 best = initialMv;
    int bcost = initialCost;
    int direction = -1;
    for (int iteration = 0; iteration < 2; ++iteration) {
        if (best.y <= mny || best.y >= mxy || best.x <= mnx || best.x >= mxx) break;
        ivec2 center = best;
        int ddx[4] = int[4](0, 0, -1, 1);
        int ddy[4] = int[4](-1, 1, 0, 0);
        for (int d = 0; d < 4; ++d) {
            // b_refine_qpel=1: the opposite-direction gate is disabled.
            int cx = center.x + ddx[d], cy = center.y + ddy[d];
            int c = paritySatd16At(origin, ivec2(cx, cy), address) + fasterMvCost(qp, mvp, ivec2(cx, cy));
            if (c < bcost) { bcost = c; best = ivec2(cx, cy); direction = d; }
        }
        if (best == center) break;
    }
    finalMv = best;
    finalCost = bcost;
    finalCostMv = fasterMvCost(qp, mvp, best);
}

void fasterPredict16(uint mb, int ref, out ivec2 mvp) {
    uint mbx = mb % pc.mbWidth, mby = mb / pc.mbWidth;
    bool hasL = mbx > 0u, hasT = mby > 0u;
    bool hasTR = hasT && mbx + 1u < pc.mbWidth;
    bool hasTL = hasT && hasL;
    ivec2 mvL, mvT, mvTR, mvTL;
    int refL, refT, refTR, refTL;
    vfFinalValue(mb, -1, 0, mvL, refL);
    vfFinalValue(mb, 0, -1, mvT, refT);
    vfFinalValue(mb, 4, -1, mvTR, refTR);
    vfFinalValue(mb, -1, -1, mvTL, refTL);
    if (refTR == -2) { refTR = refTL; mvTR = mvTL; }
    int count = int(refL == ref) + int(refT == ref) + int(refTR == ref);
    if (count > 1) mvp = medianMv(mvL, mvT, mvTR);
    else if (count == 1) mvp = refL == ref ? mvL : (refT == ref ? mvT : mvTR);
    else if (refT == -2 && refTR == -2 && refL != -2) mvp = mvL;
    else mvp = medianMv(mvL, mvT, mvTR);
}

void fasterP16(uint mb, ivec2 origin, int qp,
               int mnx, int mxx, int mny, int mxy,
               int limX0, int limX1, int limY0, int limY1) {
    uint mbx = mb % pc.mbWidth, mby = mb / pc.mbWidth;
    bool hasL = mbx > 0u, hasT = mby > 0u;
    bool hasTR = hasT && mbx + 1u < pc.mbWidth;
    bool hasTL = hasT && hasL;
    uint activeRefs = availableReferences();
    int threshold = 0x7fffffff;
    bool thresholdEnabled = activeRefs > 1u;
    ivec2 preMv[2], bestMvp[2];
    int preCost[2], preCostMv[2], refCost[2];
    int bestRef = 0, bestTotal = 0x3fffffff;
    ivec2 bestPreMv = ivec2(0);
    int bestPreCost = 0;

    for (int ref = 0; ref < int(activeRefs); ++ref) {
        ivec2 mvp;
        fasterPredict16(mb, ref, mvp);
        bestMvp[ref] = mvp;
        ivec2 candidates[8];
        candidates[0] = hasL ? matches[motionSeedIndexForRef(uint(ref), mb - 1u)].mv : ivec2(0);
        candidates[1] = hasT ? matches[motionSeedIndexForRef(uint(ref), mb - pc.mbWidth)].mv : ivec2(0);
        candidates[2] = hasTL ? matches[motionSeedIndexForRef(uint(ref), mb - pc.mbWidth - 1u)].mv : ivec2(0);
        candidates[3] = hasTR ? matches[motionSeedIndexForRef(uint(ref), mb - pc.mbWidth + 1u)].mv : ivec2(0);
        int count = 4;
        if (pc.frameIndex >= 1u && pc.frameIndex % pc.gop != 1u) {
            ivec2 tof[3] = ivec2[3](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1));
            for (int ti = 0; ti < 3; ++ti) {
                if (ti == 1 && mbx + 1u >= pc.mbWidth) continue;
                if (ti == 2 && mby + 1u >= pc.mbHeight) continue;
                uint ridx = mb + uint(tof[ti].x) + uint(tof[ti].y) * pc.mbWidth;
                ivec2 q = matches[parityPreviousMirrorIndex() + ridx].mv;
                int scale = 256 * (ref + 1);
                candidates[count++] = ivec2((q.x * scale + 128) >> 8, (q.y * scale + 128) >> 8);
            }
        }
        // cost_table->ref[qp][activeRefs-1][ref]: the row is the
        // active-reference count minus one, not the selected ref index.
        // With two active refs both indices pay lambda (bs_size_te(1, *) = 1).
        refCost[ref] = costRef(qp, int(activeRefs) - 1, ref);
        int adjustedThreshold = threshold - refCost[ref];
        fasterSearch16(origin, mvp, candidates, count, qp, ref, fasterAddress(ref),
                       mnx, mxx, mny, mxy, limX0, limX1, limY0, limY1,
                       thresholdEnabled, adjustedThreshold, preMv[ref], preCost[ref], preCostMv[ref]);
        threshold = adjustedThreshold + refCost[ref];
        matches[motionSeedIndexForRef(uint(ref), mb)] = MotionMatch(preMv[ref], uint(preCost[ref]), 0u);
        int total = preCost[ref] + refCost[ref];
        if (total < bestTotal) {
            bestTotal = total;
            bestRef = ref;
            bestPreMv = preMv[ref];
            bestPreCost = preCost[ref];
        }
    }

    ivec2 finalMv;
    int finalCost, finalCostMv;
    // x264_me_refine_qpel subtracts i_ref_cost for every P partition,
    // including PIXEL_16x16, before the final SATD qpel refinement.
    fasterFinalRefine(origin, bestMvp[bestRef], bestPreMv, bestPreCost, fasterAddress(bestRef), qp,
                      mnx, mxx, mny, mxy, finalMv, finalCost, finalCostMv);
    matches[MATCH_STRIDE * mb] = MotionMatch(finalMv, uint(finalCost), uint(bestRef << 1));
    for (int i = 0; i < 16; ++i) {
        vfCacheMv[i] = finalMv;
        vfCacheRef[i] = bestRef;
    }
}

#endif
