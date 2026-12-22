#ifndef VK264_VERYFAST_GLSL
#define VK264_VERYFAST_GLSL

// Veryfast P partition analysis.  This mirrors encoder/analyse.c and me.c for
// subme=2, one reference and no chroma ME.  The cache contains pre-final-qpel
// MVs while candidate partitions are searched; selected partitions are refined
// only after the partition choice is known.
int vfSad(ivec2 origin, ivec2 mvQ, int width, int height) {
    int total = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            ivec2 xy = origin + ivec2(x, y);
            total += abs(srcPixel(0, xy) - paritySubpelRef(xy, mvQ));
        }
    return total;
}

int vfSatd(ivec2 origin, ivec2 mvQ, int width, int height) {
    int total = 0;
    for (int y = 0; y < height; y += 4) {
        for (int x = 0; x < width; x += 8) {
            int pair = 0;
            for (int side = 0; side < 2; ++side) {
                ivec4 block[4];
                for (int yy = 0; yy < 4; ++yy) {
                    for (int xx = 0; xx < 4; ++xx) {
                        ivec2 xy = origin + ivec2(x + side * 4 + xx, y + yy);
                        block[yy][xx] = srcPixel(0, xy) - paritySubpelRef(xy, mvQ);
                    }
                }
                pair += paritySatd4(block);
            }
            total += pair >> 1;
        }
    }
    return total;
}

int vfMvCost(int qp, ivec2 mvp, ivec2 mv) {
    return costMv(qp, mv.x - mvp.x) + costMv(qp, mv.y - mvp.y);
}

// Full-pel HEX plus the in-search half-pel refinement.  The returned cost is
// SATD + MV cost, before the selected partition's final quarter-pel pass.
void vfSearch(ivec2 origin, int width, int height, ivec2 mvp,
              ivec2 candidates[8], int candidateCount, int qp,
              int mnx, int mxx, int mny, int mxy,
              int limX0, int limX1, int limY0, int limY1,
              out ivec2 preMv, out int preCost, out int preCostMv) {
    int startX = clamp((mvp.x + 2) >> 2, limX0, limX1);
    int startY = clamp((mvp.y + 2) >> 2, limY0, limY1);
    int bx = startX, by = startY;
    int bcost = vfSad(origin, ivec2(bx * 4, by * 4), width, height);
    // Use the integer reference for the full-pel search, not subpel filtering.
    bcost = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            ivec2 xy = origin + ivec2(x, y);
            bcost += abs(srcPixel(0, xy) - refPixelAt(0, xy + ivec2(bx, by), pc.previousWords));
        }

    ivec2 rounded[8];
    int valid = 0;
    for (int i = 0; i < candidateCount; ++i) {
        int cx = (candidates[i].x + 2) >> 2;
        int cy = (candidates[i].y + 2) >> 2;
        if ((cx == 0 && cy == 0) || (cx == startX && cy == startY)) continue;
        rounded[valid] = ivec2(clamp(cx, limX0, limX1), clamp(cy, limY0, limY1));
        ++valid;
    }
    if (valid > 0) {
        int packed = bcost << 4;
        for (int i = 0; i < valid; ++i) {
            int cost = vfMvCost(qp, mvp, 4 * rounded[i]);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    ivec2 xy = origin + ivec2(x, y);
                    cost += abs(srcPixel(0, xy) - refPixelAt(0, xy + rounded[i], pc.previousWords));
                }
            int candidate = (cost << 4) + i + 1;
            if (candidate < packed) packed = candidate;
        }
        int tag = packed & 15;
        if (tag == 0) { bx = startX; by = startY; }
        else { bx = rounded[tag - 1].x; by = rounded[tag - 1].y; }
        bcost = packed >> 4;
    }
    if (startX != 0 || startY != 0) {
        int cost = vfMvCost(qp, mvp, ivec2(0));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                ivec2 xy = origin + ivec2(x, y);
                cost += abs(srcPixel(0, xy) - refPixelAt(0, xy, pc.previousWords));
            }
        if (cost < bcost) { bcost = cost; bx = 0; by = 0; }
    }

    // x264_me_search_ref X264_ME_HEX, radius two.
    int hexX[8] = int[8](-1, -2, -1, 1, 2, 1, -1, -2);
    int hexY[8] = int[8](-2, 0, 2, 2, 0, -2, -2, 0);
    int mod6m1[8] = int[8](5, 0, 1, 2, 3, 4, 5, 0);
    int squareX[9] = int[9](0, 0, 0, -1, 1, -1, -1, 1, 1);
    int squareY[9] = int[9](0, -1, 1, 0, 0, -1, 1, -1, 1);
    int centerX = bx, centerY = by;
    int packed = bcost << 3;
    for (int d = 0; d < 6; ++d) {
        int cx = centerX + hexX[d + 1], cy = centerY + hexY[d + 1];
        int c = vfMvCost(qp, mvp, ivec2(4 * cx, 4 * cy));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                ivec2 xy = origin + ivec2(x, y);
                c += abs(srcPixel(0, xy) - refPixelAt(0, xy + ivec2(cx, cy), pc.previousWords));
            }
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
                int c = vfMvCost(qp, mvp, ivec2(4 * cx, 4 * cy));
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x) {
                        ivec2 xy = origin + ivec2(x, y);
                        c += abs(srcPixel(0, xy) - refPixelAt(0, xy + ivec2(cx, cy), pc.previousWords));
                    }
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
        int c = vfMvCost(qp, mvp, ivec2(4 * cx, 4 * cy));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                ivec2 xy = origin + ivec2(x, y);
                c += abs(srcPixel(0, xy) - refPixelAt(0, xy + ivec2(cx, cy), pc.previousWords));
            }
        int candidate = (c << 4) + d + 1;
        if (candidate < packed) packed = candidate;
    }
    for (int d = 0; d < 4; ++d) {
        int cx = sx + squareX[d + 5], cy = sy + squareY[d + 5];
        int c = vfMvCost(qp, mvp, ivec2(4 * cx, 4 * cy));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                ivec2 xy = origin + ivec2(x, y);
                c += abs(srcPixel(0, xy) - refPixelAt(0, xy + ivec2(cx, cy), pc.previousWords));
            }
        int candidate = (c << 4) + d + 5;
        if (candidate < packed) packed = candidate;
    }
    int square = packed & 15;
    bx = sx + squareX[square];
    by = sy + squareY[square];
    bcost = packed >> 4;
    if (bx == startX && by == startY)
        bcost += vfMvCost(qp, mvp, ivec2(4 * bx, 4 * by));

    int qx = bx * 4, qy = by * 4;
    int bc = bcost;
    // refine_subpel(hpel=1,qpel=0): predictor fraction, then a half-pel diamond.
    {
        int mx = clamp(mvp.x, mnx + 2, mxx - 2);
        int my = clamp(mvp.y, mny + 2, mxy - 2);
        if (((mx - qx) | (my - qy)) != 0) {
            int c = vfSad(origin, ivec2(mx, my), width, height) + vfMvCost(qp, mvp, ivec2(mx, my));
            if (c < bc) { bc = c; qx = mx; qy = my; }
        }
    }
    bc <<= 6;
    {
        int omx = qx, omy = qy;
        int ddx[4] = int[4](0, 0, -2, 2);
        int ddy[4] = int[4](-2, 2, 0, 0);
        int tags[4] = int[4](2, 6, 16, 48);
        for (int d = 0; d < 4; ++d) {
            int cx = omx + ddx[d], cy = omy + ddy[d];
            int c = vfSad(origin, ivec2(cx, cy), width, height) + vfMvCost(qp, mvp, ivec2(cx, cy));
            int candidate = (c << 6) + tags[d];
            if (candidate < bc) bc = candidate;
        }
        if ((bc & 63) != 0) {
            uint ub = uint(bc);
            qx -= int(ub << 26) >> 29;
            qy -= int(ub << 29) >> 29;
            bc &= ~63;
        }
    }
    bc >>= 6;
    // The full-pel search used SAD; reseed with SATD at the half-pel winner.
    preCost = vfSatd(origin, ivec2(qx, qy), width, height) + vfMvCost(qp, mvp, ivec2(qx, qy));
    preMv = ivec2(qx, qy);
    preCostMv = vfMvCost(qp, mvp, preMv);
}

// Final x264_me_refine_qpel for subme=2: one SATD quarter-pel diamond.
void vfRefine(ivec2 origin, int width, int height, ivec2 mvp,
              ivec2 preMv, int startCost, int qp,
              int mnx, int mxx, int mny, int mxy,
              out ivec2 finalMv, out int finalCost, out int finalCostMv) {
    int qx = preMv.x, qy = preMv.y;
    int bc = startCost;
    if (qy > mny && qy < mxy && qx > mnx && qx < mxx) {
        int omx = qx, omy = qy;
        int ddx[4] = int[4](0, 0, -1, 1);
        int ddy[4] = int[4](-1, 1, 0, 0);
        for (int d = 0; d < 4; ++d) {
            int cx = omx + ddx[d], cy = omy + ddy[d];
            int c = vfSatd(origin, ivec2(cx, cy), width, height) + vfMvCost(qp, mvp, ivec2(cx, cy));
            if (c < bc) { bc = c; qx = cx; qy = cy; }
        }
    }
    finalMv = ivec2(qx, qy);
    finalCost = bc;
    finalCostMv = vfMvCost(qp, mvp, finalMv);
}

void vfP16Candidates(uint mb, out ivec2 candidates[8], out int count) {
    uint mbx = mb % pc.mbWidth, mby = mb / pc.mbWidth;
    bool hasL = mbx > 0u, hasT = mby > 0u;
    bool hasTR = hasT && mbx + 1u < pc.mbWidth;
    bool hasTL = hasT && hasL;
    candidates[0] = hasL ? matches[motionSeedIndex(mb - 1u)].mv : ivec2(0);
    candidates[1] = hasT ? matches[motionSeedIndex(mb - pc.mbWidth)].mv : ivec2(0);
    candidates[2] = hasTL ? matches[motionSeedIndex(mb - pc.mbWidth - 1u)].mv : ivec2(0);
    candidates[3] = hasTR ? matches[motionSeedIndex(mb - pc.mbWidth + 1u)].mv : ivec2(0);
    count = 4;
    if (pc.frameIndex >= 1u && pc.frameIndex % pc.gop != 1u) {
        ivec2 tof[3] = ivec2[3](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1));
        for (int ti = 0; ti < 3; ++ti) {
            if (ti == 1 && mbx + 1u >= pc.mbWidth) continue;
            if (ti == 2 && mby + 1u >= pc.mbHeight) continue;
            uint ridx = mb + uint(tof[ti].x) + uint(tof[ti].y) * pc.mbWidth;
            candidates[count++] = matches[10u * pc.mbWidth * pc.mbHeight + ridx].mv;
        }
    }
    for (int i = count; i < 8; ++i) candidates[i] = ivec2(0);
}

void vfPartitions(uint mb, ivec2 origin, ivec2 p16Mvp, int qp,
                   int mnx, int mxx, int mny, int mxy,
                   int limX0, int limX1, int limY0, int limY1) {
    paritySerialMb = mb;
    ivec2 preMv[9], finalMv[9], mvp[9];
    int preCost[9], preCostMv[9], finalCost[9], finalCostMv[9];
    for (int i = 0; i < 9; ++i) {
        preMv[i] = ivec2(0); finalMv[i] = ivec2(0); mvp[i] = ivec2(0);
        preCost[i] = 0x3fffffff; preCostMv[i] = 0;
        finalCost[i] = 0x3fffffff; finalCostMv[i] = 0;
        vfCacheMv[i & 3] = ivec2(0);
        vfCacheRef[i & 3] = -2;
    }
    for (int i = 4; i < 16; ++i) { vfCacheMv[i] = ivec2(0); vfCacheRef[i] = -2; }

    ivec2 candidates[8];
    int count;
    vfP16Candidates(mb, candidates, count);
    mvp[0] = p16Mvp;
    ivec2 pm; int pcost, pcmv;
    vfSearch(origin, 16, 16, mvp[0], candidates, count, qp,
             mnx, mxx, mny, mxy, limX0, limX1, limY0, limY1, pm, pcost, pcmv);
    preMv[0] = pm; preCost[0] = pcost; preCostMv[0] = pcmv;
    // P16 search_ref sets the reference cache but not its final MV cache.
    for (int i = 0; i < 16; ++i) vfCacheRef[i] = 0;

    // Four raster-order 8x8 searches.  Each new candidate list uses the
    // pre-final P16 and earlier 8x8 MVs, exactly as a->l0.mvc does.
    for (int i = 0; i < 4; ++i) {
        int slot = 1 + i;
        int x8 = i & 1, y8 = i >> 1;
        vfPredict(mb, 4 * i, 2, 1, mvp[slot]);
        for (int j = 0; j < 8; ++j) candidates[j] = ivec2(0);
        candidates[0] = preMv[0];
        for (int j = 0; j < i; ++j) candidates[j + 1] = preMv[1 + j];
        count = i + 1;
        vfSearch(origin + 8 * ivec2(x8, y8), 8, 8, mvp[slot], candidates, count, qp,
                 mnx, mxx, mny, mxy, limX0, limX1, limY0, limY1, pm, pcost, pcmv);
        preMv[slot] = pm; preCost[slot] = pcost; preCostMv[slot] = pcmv;
        vfCacheSet(2 * x8, 2 * y8, 2, 2, pm);
    }

    int lambda = lambdaQp(qp);
    // i_sub_mb_p_cost_table[D_L0_8x8] == 1 in x264 analyse.c.
    int penalty = cabacMode() ? 0 : lambda;
    int cost8[4], satd8[4];
    for (int i = 0; i < 4; ++i) {
        satd8[i] = preCost[1 + i] - preCostMv[1 + i];
        cost8[i] = preCost[1 + i] + penalty;
    }
    int cost8x8 = cost8[0] + cost8[1] + cost8[2] + cost8[3];
    int bestCost = preCost[0];
    int shape = 0;
    if (cost8x8 < bestCost) { bestCost = cost8x8; shape = 1; }
    int threshold = preCostMv[2] + preCostMv[3];
    int cost16x8 = 0x3fffffff, cost8x16 = 0x3fffffff;
    if (cost8x8 < preCost[0] + threshold) {
        // P16x8, top then bottom.  An early return leaves the cache at the
        // preceding P8x8 state, which is intentional in x264.
        bool valid16x8 = true;
        for (int i = 0; i < 2; ++i) {
            int slot = 5 + i;
            vfPredict(mb, 8 * i, 4, 2, mvp[slot]);
            for (int j = 0; j < 8; ++j) candidates[j] = ivec2(0);
            candidates[0] = preMv[0];
            candidates[1] = preMv[1 + 2 * i];
            candidates[2] = preMv[1 + 2 * i + 1];
            count = 3;
            vfSearch(origin + ivec2(0, 8 * i), 16, 8, mvp[slot], candidates, count, qp,
                     mnx, mxx, mny, mxy, limX0, limX1, limY0, limY1, pm, pcost, pcmv);
            preMv[slot] = pm; preCost[slot] = pcost; preCostMv[slot] = pcmv;
            if (i == 0) {
                int estimate = satd8[2] + satd8[3] + ((preCostMv[3] + preCostMv[4] + 1) >> 1);
                if (pcost + estimate > bestCost) { valid16x8 = false; break; }
            }
            vfCacheSet(0, 2 * i, 4, 2, pm);
        }
        if (valid16x8) cost16x8 = preCost[5] + preCost[6];
        if (cost16x8 < bestCost) { bestCost = cost16x8; shape = 2; }

        // P8x16 uses the updated best cost for its own early gate.
        bool valid8x16 = true;
        for (int i = 0; i < 2; ++i) {
            int slot = 7 + i;
            vfPredict(mb, 4 * i, 2, 3, mvp[slot]);
            for (int j = 0; j < 8; ++j) candidates[j] = ivec2(0);
            candidates[0] = preMv[0];
            candidates[1] = preMv[1 + i];
            candidates[2] = preMv[1 + i + 2];
            count = 3;
            vfSearch(origin + ivec2(8 * i, 0), 8, 16, mvp[slot], candidates, count, qp,
                     mnx, mxx, mny, mxy, limX0, limX1, limY0, limY1, pm, pcost, pcmv);
            preMv[slot] = pm; preCost[slot] = pcost; preCostMv[slot] = pcmv;
            if (i == 0) {
                int estimate = satd8[1] + satd8[3] + ((preCostMv[2] + preCostMv[4] + 1) >> 1);
                if (pcost + estimate > bestCost) { valid8x16 = false; break; }
            }
            vfCacheSet(2 * i, 0, 2, 4, pm);
        }
        if (valid8x16) cost8x16 = preCost[7] + preCost[8];
        if (cost8x16 < bestCost) { bestCost = cost8x16; shape = 3; }
    }

    // Final qpel is applied only to the selected partition.  P8x8 starts with
    // its mb-type penalty already in cost, matching x264's refine_subpel.
    for (int slot = 0; slot < 9; ++slot) {
        int width = 16, height = 16;
        ivec2 o = origin;
        if (slot >= 1 && slot <= 4) {
            width = height = 8;
            o += 8 * ivec2((slot - 1) & 1, (slot - 1) >> 1);
        } else if (slot == 5 || slot == 6) {
            width = 16; height = 8; o += ivec2(0, slot == 6 ? 8 : 0);
        } else if (slot == 7 || slot == 8) {
            width = 8; height = 16; o += ivec2(slot == 8 ? 8 : 0, 0);
        }
        bool selected = (shape == 0 && slot == 0) ||
                        (shape == 1 && slot >= 1 && slot <= 4) ||
                        (shape == 2 && (slot == 5 || slot == 6)) ||
                        (shape == 3 && (slot == 7 || slot == 8));
        int start = preCost[slot] + ((slot >= 1 && slot <= 4) ? penalty : 0);
        if (selected) {
            vfRefine(o, width, height, mvp[slot], preMv[slot], start, qp,
                     mnx, mxx, mny, mxy, finalMv[slot], finalCost[slot], finalCostMv[slot]);
        } else {
            finalMv[slot] = preMv[slot];
            finalCost[slot] = start;
            finalCostMv[slot] = preCostMv[slot];
        }
    }

    int selectedCost = 0;
    if (shape == 0) selectedCost = finalCost[0];
    else if (shape == 1) {
        for (int i = 0; i < 4; ++i) selectedCost += finalCost[1 + i];
    } else if (shape == 2) selectedCost = finalCost[5] + finalCost[6];
    else selectedCost = finalCost[7] + finalCost[8];

    uint base = MATCH_STRIDE * mb;
    for (int i = 0; i < 9; ++i)
        matches[base + uint(i)] = MotionMatch(finalMv[i], uint(finalCost[i]), 0u);
    matches[base].mode = (uint(shape) << 12u) | uint(shape != 0);
    matches[base].cost = uint(selectedCost);
    // mvr[] is the pre-final-qpel P16 MV used by subsequent neighbour searches.
    matches[motionSeedIndex(mb)] = MotionMatch(preMv[0], uint(preCost[0]), 0u);
}

#endif
