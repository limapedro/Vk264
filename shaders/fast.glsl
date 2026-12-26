// Compile-only subme=6/7 P16 HEX search using real Vk264 luma helpers.
//
// This translation unit includes layout.glsl, rdcost.glsl, and faster.glsl.
// The luma interpolation/SAD/SATD routines below are copied verbatim from
// motion.comp so this file can be compiled without pulling in motion.comp's
// encoder entry point.  They use the real Vk264 source/reference buffers;
// faster.glsl supplies the verified MV-cost, full-pel-cost, and reference-
// address helpers.  No synthetic cost model is used.
//
// subpel_iterations[6] and [7] are both {0, 0, 2, 2}: the final P16 helper
// uses {0, 0}, while each in-search reference uses two half-pel and two
// quarter-pel iterations.  The one-to-three-reference loop adjusts the shared
// threshold by each reference cost, selects winners with strict '<', and the
// final P16 helper subtracts refCost before its zero-iteration epilogue.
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
// Input binding 15: 160 uint32 words per case.  Signed fields are stored as
// their raw 32-bit patterns.  Header:
//   [0] reference count (clamped to 1..3)
//   [1] HEX meRange (clamped to at least 4)
//   [2] earlyTerminate (0 or 1)
//   [3] reserved
// Each reference r has a 48-word record at [4 + 48*r]:
//   +0 ref index, +1..2 MVP (quarter-pel), +3 predictor count (0..8)
//   +4..19 eight extra predictors (quarter-pel pairs)
//   +20 refCost, +21..22 minFull, +23..24 maxFull
//   +25..26 minQpel, +27..28 maxQpel
//   +29..30 luma origin, +31 QP, +32 useSatd (0=SAD, 1=SATD), +33..47 reserved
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

#include "fast_search.glsl"

void main() {
    uint caseIndex = gl_GlobalInvocationID.x;
    uint base = caseIndex * FAST_INPUT_WORDS;

    int refCount = clamp(int(fastInputWords[base + 0u]), 1, 3);
    int meRange = max(int(fastInputWords[base + 1u]), 4);
    bool earlyTerminate = int(fastInputWords[base + 2u]) != 0;

    FastRef refs[3];
    for (int r = 0; r < 3; ++r) {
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
        refs[r].useSatd = int(fastInputWords[rb + 32u]) != 0;
        refs[r].address = fasterAddress(refs[r].refIndex);
    }

    FastRefResult results[3];
    int threshold = 0x7fffffff;
    int bestCost = 0x7fffffff;
    int bestRef = 0;
    ivec2 bestMv = ivec2(0);
    int bestCostMv = 0;
    bool useThreshold = earlyTerminate && refCount > 1;

    // Ordered one-to-three-reference P16 loop.  The first result initializes
    // the winner; every later exact total tie keeps the earliest reference.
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

    // Standalone x264_me_refine_qpel equivalent for P16 at subme=6/7.  The
    // winner cost includes refCost, so subtract it before the {0,0} epilogue.
    // There are no half-pel/quarter-pel distortion evaluations and the MV is
    // unchanged; the normal epilogue still refreshes costMv.
    FastRef winnerRef = refs[0];
    if (bestRef == 1)
        winnerRef = refs[1];
    else if (bestRef == 2)
        winnerRef = refs[2];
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
