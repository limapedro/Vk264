#ifndef VK264_FAST_PRODUCTION_GLSL
#define VK264_FAST_PRODUCTION_GLSL

// Production adapter for the verified subme=6/7 P16 HEX search.  This file is
// included only by motion.comp after layout/rdcost/veryfast/faster and
// fast_search.glsl.  It is deliberately a constrained P16 component: the
// residual stage must still perform the x264 macroblock RD and partition
// decisions, and chroma ME/weighted prediction are not implemented here.

void fastP16(uint mb, ivec2 origin, int qp,
             int mnx, int mxx, int mny, int mxy,
             int limX0, int limX1, int limY0, int limY1) {
    paritySerialMb = mb;
    const uint mbx = mb % pc.mbWidth;
    const uint mby = mb / pc.mbWidth;
    const bool hasL = mbx > 0u;
    const bool hasT = mby > 0u;
    const bool hasTR = hasT && mbx + 1u < pc.mbWidth;
    const bool hasTL = hasT && hasL;
    const uint activeRefs = availableReferences();
    int threshold = 0x7fffffff;
    const bool thresholdEnabled = activeRefs > 1u;

    int bestRef = 0;
    int bestTotal = 0x7fffffff;
    int bestPreCost = 0;
    ivec2 bestPreMv = ivec2(0);

    for (int ref = 0; ref < int(activeRefs); ++ref) {
        FastRef refInput;
        refInput.refIndex = ref;
        refInput.origin = origin;
        refInput.qp = qp;
        refInput.address = fasterAddress(ref);
        fasterPredict16(mb, ref, refInput.mvp);
        refInput.predictorCount = 0;
        for (int p = 0; p < 8; ++p) refInput.predictors[p] = ivec2(0);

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
                const uint ridx = mb + uint(tof[ti].x) + uint(tof[ti].y) * pc.mbWidth;
                const ivec2 q = matches[parityPreviousMirrorIndex() + ridx].mv;
                const int scale = 256 * (ref + 1);
                candidates[count++] = ivec2((q.x * scale + 128) >> 8,
                                            (q.y * scale + 128) >> 8);
            }
        }
        for (int p = 0; p < count; ++p) refInput.predictors[p] = candidates[p];
        refInput.predictorCount = count;
        refInput.refCost = costRef(qp, int(activeRefs) - 1, ref);
        refInput.useSatd = true; // mbcmp_init: SATD for subme>1, no chroma ME yet
        refInput.minFull = ivec2(limX0, limY0);
        refInput.maxFull = ivec2(limX1, limY1);
        refInput.minQpel = ivec2(mnx, mny);
        refInput.maxQpel = ivec2(mxx, mxy);

        int adjustedThreshold = threshold - refInput.refCost;
        FastRefResult current;
        fastSearchRefP16(refInput, 16, thresholdEnabled, adjustedThreshold, current);
        threshold = adjustedThreshold + refInput.refCost;
        matches[motionSeedIndexForRef(uint(ref), mb)] =
            MotionMatch(current.mv, uint(current.costExclRef), 0u);

        // mb_analyse_inter_p16x16 compares cost including refCost and keeps
        // the earliest reference on an exact total tie.
        if (ref == 0 || current.costInclRef < bestTotal) {
            bestTotal = current.costInclRef;
            bestRef = ref;
            bestPreCost = current.costExclRef;
            bestPreMv = current.mv;
        }
    }

    // subme=6/7 has i_mbrd=1.  Do not call the old subme=4 final qpel
    // refinement here: x264 proceeds to macroblock RD with this ME winner.
    // The residual stage owns that RD and all partition decisions.
    matches[MATCH_STRIDE * mb] =
        MotionMatch(bestPreMv, uint(bestPreCost), uint(bestRef << 1));
    for (int i = 0; i < 16; ++i) {
        vfCacheMv[i] = bestPreMv;
        vfCacheRef[i] = bestRef;
    }
}

#endif // VK264_FAST_PRODUCTION_GLSL
