#ifndef VK264_LAYOUT_GLSL
#define VK264_LAYOUT_GLSL
// Shared CPU/GPU ABI. Buffers use packed little-endian bytes where indicated.
layout(push_constant) uniform Frame {
    uint width, height, mbWidth, mbHeight;
    uint slicesPerRow, sliceCount, slotWords, frameIndex;
    uint gop, fps, initialQp, targetBits;
    uint motionRadius, subpel, partitions, deblock;
    uint sliceRows, satdCandidates;
    uint references, levelIdc, referenceStrideWords, previousWords, deblockWave, flatIntra;
    uint aq;
    uint fpsNumerator, fpsDenominator, videoSignal;
    uint idrWave; // whole-frame IDR residual diagonal wave index
    uint smoothAbr; // opt-in smoothed rate controller
    uint plannedQp; // QP+1 chosen by the offline planner; 0 means unset
    uint twoPass;   // offline two-pass: no feedback rate-control updates
} pc;

layout(std430, binding=0) readonly buffer Source { uint source[]; };
layout(std430, binding=1) readonly buffer Previous { uint previous[]; };
#ifndef WX_RECONSTRUCTION_ACCESS
#define WX_RECONSTRUCTION_ACCESS
#endif
layout(std430, binding=2) WX_RECONSTRUCTION_ACCESS buffer Reconstruction { uint reconstructed[]; };
layout(std430, binding=3) buffer Residual { int coefficients[]; };
layout(std430, binding=4) buffer SliceStorage { uint scratchWords[]; };
layout(std430, binding=5) buffer SliceRecords { uvec2 slices[]; }; // words, offset
layout(std430, binding=6) buffer Output { uint outputWords[]; };  // 4 words of metadata, then Annex B
// SHADER-ABI: this is a storage buffer (not a push constant), so it can grow
// without touching the 128-byte FrameConfig ABI.  The extra words implement
// a model rate controller: QP-normalised complexity trackers for moving P,
// still/repeated P and I pictures, a still-share EMA, and the last P/still
// QPs (packed in qpState).  A 74/26 duplicate/new cadence cannot be
// controlled from a single per-frame rate ratio.
layout(std430, binding=7) buffer RateState {
    int interQpOffset, bitDebt, idrQpOffset;
    int cplxMoving, cplxStill, cplxI, stillShare;
    int qpState, dupMode; // qpState: low byte last moving P QP, high byte last still QP
} rc;
float loadCplx(int word) { return intBitsToFloat(word); }
int storeCplx(float value) { return floatBitsToInt(value); }
int lastMovingQp() { return rc.qpState & 255; }
int lastStillQp() { return (rc.qpState >> 8) & 255; }
layout(std430, binding=8) readonly buffer CodeTables { uint codes[]; };
struct MotionMatch { ivec2 mv; uint cost; uint mode; };
#ifndef WX_MOTION_ACCESS
#define WX_MOTION_ACCESS
#endif
layout(std430, binding=9) WX_MOTION_ACCESS buffer Motion { MotionMatch matches[]; };
layout(std430, binding=10) buffer HalfPel { uint halfPel[]; };
layout(std430, binding=11) buffer QuarterLuma { uint quarterLuma[]; };
layout(std430, binding=12) buffer MacroblockSyntax { uvec2 mbSyntax[]; }; // CBP/skip/QP, proposed QP then body bits
layout(std430, binding=13) buffer MacroblockBodies { uint mbBody[]; };
// B-picture side channel: 16 config words updated by the host per picture.
// [0] isB, [1] list0 word offset, [2] list1 word offset, [3] frame_num,
// [4] poc_lsb, [5] collocated slot, [6] mv scale (128 = 2:1 temporal direct),
// [7] motion-history slot, [8] history enable, [9] B-reference,
// [10] spatial-direct selection, [11] B wavefront, [12] scheduler IDR.
layout(std430, binding=14) buffer BAux { uint bWords[]; };
#include "reference_metadata.glsl"
// bit 17 marks a B picture, bit 19 marks a stream that uses B pictures.
// bit 18 is the host's per-frame parallel entropy path decision (see gpu.cpp).
bool bEnabled() { return (pc.aq & (1u << 19u)) != 0u; }
// bit 20: native CABAC entropy (vs CAVLC). Set by the host CLI (--cabac 1).
bool cabacMode() { return (pc.aq & (1u << 20u)) != 0u; }
bool transform8Mode() { return (pc.aq & (1u << 24u)) != 0u; } // x264 b_transform_8x8 (never set yet)
bool intra46Mode() { return (pc.aq & (1u << 25u)) != 0u; } // parity: x264 analyse I4x4/I8x8 flags set
uint paritySubme() { return (pc.aq >> 26u) & 15u; } // parity: x264 i_subpel_refine

// x264 assigns analyse.i_mv_range from the selected x264_levels entry. Keep
// the level-dependent range in one place for both SPS VUI and motion limits.
int parityMvRange() {
    uint level = pc.levelIdc;
    if (level <= 10u) return 64;
    if (level <= 20u) return 128;
    if (level <= 30u) return 256;
    if (level <= 52u) return 512;
    return 8192;
}
int parityLog2MaxMvLength() {
    int value = parityMvRange() * 4 - 1;
    int log2Value = 0;
    while (value > 1) { value >>= 1; ++log2Value; }
    return log2Value + 1; // x264 set.c: (int)log2f(range*4-1) + 1
}
bool trellisMode() { return (pc.aq & (1u << 21u)) != 0u; }
bool bFrame() { return bWords[0] != 0u || (pc.aq & (1u << 17u)) != 0u; }
uint bList0() { return bWords[1]; }
uint bList1() { return bWords[2]; }
uint bFrameNum() { return bWords[3]; }
uint bPocLsb() { return bWords[4]; }
uint bDistScale() { return bWords[6] == 0u ? 128u : bWords[6]; }
// matches[] layout per MB (stride 9): slot0=16x16, 1-4=8x8 quadrants,
// 5-6=16x8 halves, 7-8=8x16 halves. Partition shape lives in mode bits
// 12-13 of slot0 (0=16x16, 1=8x8, 2=16x8, 3=8x16).
const uint MATCH_STRIDE = 9u;
uint partitionShape(uint mb) { return (matches[MATCH_STRIDE * mb].mode >> 12u) & 3u; }
// Slot (relative to MB base) of the partition MV covering 4x4 block
// (blockX,blockY) - luma coords 0..3, chroma coords 0..1 per plane.
uint partitionSlot(uint shape, int plane, int blockX, int blockY) {
    if (shape == 1u) return plane == 0 ? 1u + uint((blockX >> 1) + 2 * (blockY >> 1)) : 1u + uint(blockY * 2 + blockX);
    if (shape == 2u) return 5u + uint(plane == 0 ? (blockY >> 1) : blockY);
    if (shape == 3u) return 7u + uint(plane == 0 ? (blockX >> 1) : blockX);
    return 0u;
}
bool bIsSkip(uint mb) { return (matches[MATCH_STRIDE * mb].mode & (1u << 9u)) != 0u; }
bool bIsDirect(uint mb) { return (matches[MATCH_STRIDE * mb].mode & (1u << 8u)) != 0u; }
// Explicit B motion uses otherwise-free high mode bits.  The flags are
// repeated on each partition slot so B_8x8 and 16x8/8x16 records can describe
// different list usage in different regions.  They are never emitted for P/I.
const uint bList0Flag = 1u << 16u;
const uint bList1Flag = 1u << 17u;
const uint bExplicitFlag = 1u << 18u;
const uint bMotionNoRef = 1u << 19u;
bool bExplicitMotion(uint mb) { return (matches[MATCH_STRIDE * mb].mode & bExplicitFlag) != 0u; }

const uint sliceWidth = 64u;
const uint maxPairedSliceMbs = 512u; // up to four rows of 128 macroblocks (or two of 256)
const uint mbCoefficients = 432u; // 384 AC/ordinary, 16 Y DC, 8 UV DC, 24 nonzero counts
const uint mbBodyWords = 768u;
const uint mbSkipFlag = 64u;
const uint mbIntraMode = 32u;
// SHADER: the two low bits above mbIntraMode carry the H.264 I16x16
// intra prediction syntax value (V=0, H=1, DC=2, Plane=3).  x264 uses the
// same numbering (common/predict.h:53-60, common/tables.c x264_mb_pred_mode16x16_fix).
const uint mbIntraModeBits = 6u;
// Parity I4x4: matches mode bit 14 marks an I_4x4 MB; the 16 block pred
// modes (syntax values, scan8 order) are packed 4 bits each into the
// partition-1 match slot mv (x = modes 0..7, y = modes 8..15).
const uint mbI4x4Flag = 1u << 14;
bool isI4x4Mb(uint mb) { return (matches[MATCH_STRIDE * mb].mode & mbI4x4Flag) != 0u; }
int i4x4Mode(uint mb, int sidx) {
    ivec2 p = matches[MATCH_STRIDE * mb + 1u].mv;
    uint w = sidx < 8 ? uint(p.x) : uint(p.y);
    return int((w >> (4 * (sidx & 7))) & 15u);
}

bool idr() {
    // The scheduler can declare an IDR at a later GOP boundary.  The side
    // channel carries that decision because display index alone is insufficient
    // when B pictures reorder the encode schedule.
    return bEnabled() ? (bWords[12] != 0u || pc.frameIndex == 0u)
                      : (pc.frameIndex % pc.gop) == 0u;
}
// Parity mode (aq bit 22, --parity): byte-exact x264 stream construction.
// Header fields and IDR QP follow x264 set.c/ratecontrol.c exactly instead
// of Vk264 defaults. Default (bit clear) streams are unchanged.
bool parityMode() { return (pc.aq & (1u << 22u)) != 0u; }
// x264 uses SATD rather than SAD for intra metrics once subme exceeds 1.
// Keep this independent of the general spatial-subpel pipeline flag.
bool paritySatdMetric() { return parityMode() && paritySubme() >= 2u; }
// Bit 30 is free; bits 26..29 carry paritySubme(). The combined parity
// shader uses this flag and a shared MB index for true raster-order execution.
shared uint paritySerialMb;
bool paritySerialMode() { return (pc.aq & (1u << 30u)) != 0u; }
// The combined serial shader publishes its MB through shared memory.  The
// standalone Motion/Residual pipelines instead receive one MB per dispatch in
// pc.idrWave; keeping both entry points here avoids a second shader variant.
uint paritySerialIndex() {
#ifdef VK264_PARITY_SERIAL_INCLUDE
    return paritySerialMb;
#else
    return pc.idrWave;
#endif
}
// SHADER: IDR pictures use one entire-frame slice (gpu.cpp sets sliceCount=1)
// so that reconstructed above/above-left samples are in the same slice and can
// legally drive directional 16x16 prediction.  See x264 common/macroblock.c:
// i_neighbour_intra is only set for samples in the same slice.
// Exception: CABAC mode slices IDR pictures into paired rows (like P
// slices) so the serial CABAC chains run in parallel; prediction/context
// neighbours then follow the same slice boundaries as a decoder sees.
bool idrWholeFrame() { return idr() && (parityMode() || (pc.gop > 1u && !cabacMode())); }
// Partitioned parity P pictures are assembled as one whole-frame entropy slice.
// This keeps all neighbour lookups in the same slice, as in the x264 reference.
bool parityWholeFrame() { return parityMode() && !bFrame() && pc.partitions != 0u; }
bool parityCabacWholeFrame() { return parityWholeFrame() && cabacMode(); }
bool separateIdrBudget() { return idr() && pc.gop > 1u; }
int frameQp() {
    // SHADER-ABI: the offline planner pushes every frame's QP up front, so no
    // feedback between frames is needed (and the host ring may stay enabled).
    if (pc.twoPass != 0u && pc.plannedQp != 0u)
        return clamp(int(pc.plannedQp) - 1, 0, 51);
    if (pc.targetBits == 0u) {
        int q = int(pc.initialQp);
        // Parity (x264 ratecontrol.c:821-824, CQP): ip_offset =
        // 6*log2(f_ip_factor=1.4) = 2.907; IDR qp = clip(qp - ip_offset + 0.5)
        // truncates to qp-3 for every qp >= 0 (clamped at 0).
        if (parityMode() && idr()) q = max(q - 3, 0);
        return q;
    }
    int offset = separateIdrBudget() ? rc.idrQpOffset : rc.interQpOffset;
    return clamp(int(pc.initialQp) + offset, 0, 51);
}
uint residualWave() { return pc.idrWave; }
// Skewed wavefront shared by IDR/P parity and the B direct/residual path.
// For w=2*y+x, left/top/topleft/topright are all in earlier waves.
uint bWaveMb(uint index) {
    const uint wave = residualWave();
    const uint yMin = wave < pc.mbWidth ? 0u : (wave - pc.mbWidth + 2u) >> 1u;
    const uint y = yMin + index;
    if (y >= pc.mbHeight) return pc.mbWidth * pc.mbHeight;
    const uint x = wave - 2u * y;
    if (x >= pc.mbWidth) return pc.mbWidth * pc.mbHeight;
    return y * pc.mbWidth + x;
}
bool pairedRows() {
    // Parity collapses nonpartitioned P pictures to one whole-frame slice,
    // even when the override makes sliceRows equal to mbHeight (including 1).
    // Keep slot/body mapping on that same whole-frame layout.
    return (pc.sliceRows >= 2u || (parityMode() && pc.partitions == 0u)) &&
           (!idr() || cabacMode()) && pc.partitions == 0u;
}
// SHADER-ABI: bit 0 is the AQ toggle; bit 16 carries the host's causal
// duplicate-frame signal (see presets.hpp).  No new push-constant field.
bool pictureAq() { return (pc.aq & 1u) != 0u && pairedRows(); }
bool duplicateFrame() { return (pc.aq & (1u << 16)) != 0u; }
int mbQp(uint mb) { return int(mbSyntax[mb].x >> 14u); }
int mbQpDelta(uint flags) { return bitfieldExtract(int(flags), 7, 7); }
// master: encoder/set.c:147-180 SPS derivations (no pyramid in ours:
// reorder = bframe?1:0, pyramid factors are 1).
uint numRefFramesSps() {
    uint reorder = bEnabled() ? 1u : 0u;
    return min(16u, max(pc.references, 1u + reorder));
}
int log2MaxFrameNum() {
    int maxFrameNum = int(numRefFramesSps()) + 1;
    int l = 4;
    while ((1 << l) <= maxFrameNum) l++;
    return l;
}
int log2MaxPocLsb() { // bframe=1 in ours: max_delta_poc=(1+2)*1*2=6
    int maxDeltaPoc = 6;
    int l = 4;
    while ((1 << l) <= maxDeltaPoc * 2) l++;
    return l;
}
// master: encoder/set.c:494 pic_init_qp (CQP: qp_constant; ABR: 0 -> 26 here,
// x264 uses avg-qp heuristics we do not port yet).
int picInitQp() { return pc.targetBits == 0u ? int(pc.initialQp) : 26; }
uint firstMb(uint slice) {
    if (bWaveMode() || idrWholeFrame() || parityWholeFrame()) return 0u;
    if (pairedRows()) return slice * pc.sliceRows * pc.mbWidth;
    return (slice / pc.slicesPerRow) * pc.mbWidth + (slice % pc.slicesPerRow) * sliceWidth;
}
uint sliceLength(uint slice) {
    if (bWaveMode() || idrWholeFrame() || parityWholeFrame()) return pc.mbWidth * pc.mbHeight;
    if (pairedRows()) return pc.mbWidth * min(pc.sliceRows, pc.mbHeight - pc.sliceRows * slice);
    return min(sliceWidth, pc.mbWidth - (slice % pc.slicesPerRow) * sliceWidth);
}
bool leftAvailable(uint mb, uint inSlice) { return inSlice != 0u && mb % pc.mbWidth != 0u; }
// SHADER: CAVLC nC uses the above neighbour whenever it is in the same slice.
// IDR whole-frame slices make the row above available too.
bool topAvailable(uint inSlice) {
    return (bWaveMode() || pairedRows() || idrWholeFrame() || parityWholeFrame()) && inSlice >= pc.mbWidth;
}
uint offsetInPair(uint mb) { return bWaveMode() ? mb : mb % (pc.sliceRows * pc.mbWidth); }
ivec2 medianMv(ivec2 a, ivec2 b, ivec2 c) { return min(max(a, b), max(min(a, b), c)); }
bool spatialMotion() { return pc.partitions == 0u && pc.subpel != 0u && pc.motionRadius >= 4u; }
int hierarchicalMotionLimit() { return int(pc.motionRadius) * (pc.satdCandidates >= 4u ? 16 : 8); }
uint motionSeedCount() { return max(pc.references, 1u); }
uint motionSeedIndexForRef(uint ref, uint mb) {
    return MATCH_STRIDE * pc.mbWidth * pc.mbHeight + ref * pc.mbWidth * pc.mbHeight + mb;
}
uint parityPreviousMirrorIndex() {
    return (MATCH_STRIDE + motionSeedCount()) * pc.mbWidth * pc.mbHeight;
}
uint motionSeedIndex(uint mb) { return motionSeedIndexForRef(0u, mb); }
uint referenceIndex(uint mb) { return (matches[MATCH_STRIDE * mb].mode >> 1u) & 15u; }
// Slot zero owns the MB-level reference bits.  Partition slots use the same
// bit field in their otherwise-unused mode word so multi-reference analysis
// can retain a reference for every partition without changing the buffer ABI.
uint partitionReferenceIndex(uint mb, uint slot) {
    if (slot == 0u) return referenceIndex(mb);
    return (matches[MATCH_STRIDE * mb + slot].mode >> 1u) & 15u;
}
uint partitionPredictionReferenceIndex(uint mb, int index, int partitionKind) {
    uint slot = 0u;
    if (partitionKind == 1) slot = 1u + uint(index / 4);
    else if (partitionKind == 2) slot = 5u + uint(index / 8);
    else if (partitionKind == 3) slot = 7u + uint(index / 4);
    return partitionReferenceIndex(mb, slot);
}
bool isIntraMb(uint mb) { return (matches[MATCH_STRIDE * mb].mode & mbIntraMode) != 0u; }
// SHADER: H.264 table 7-11 / x264 encoder/cavlc.c:310-311 encode the I16x16
// prediction mode additively into mb_type; carry it out of the residual stage.
uint intra16Mode(uint mb) { return (matches[MATCH_STRIDE * mb].mode >> mbIntraModeBits) & 3u; }
uint intraModeBits(uint mode) { return mbIntraMode | (mode << mbIntraModeBits); }
// Chroma pred mode (joint U+V, DC=0/H=1/V=2/Plane=3) in matches.mode bits 10-11.
uint chromaPredMode(uint mb) { return (matches[MATCH_STRIDE * mb].mode >> 10u) & 3u; }
uint availableReferences() { return min(pc.references, pc.frameIndex % pc.gop); }

#include "parity_cache.glsl"

uint referenceOffset(uint index) {
    uint slots = pc.references + 1u;
    uint previousSlot = pc.previousWords / pc.referenceStrideWords;
    return ((previousSlot + slots - index) % slots) * pc.referenceStrideWords;
}

int planeOffset(int plane, ivec2 size) {
    return plane == 0 ? 0 : (plane + 3) * size.x * size.y;
}

int srcPixel(int plane, ivec2 xy) {
    ivec2 size = ivec2(pc.width, pc.height) >> int(plane != 0);
    xy = clamp(xy, ivec2(0), size - 1);
    int offset = planeOffset(plane, size) + xy.y * size.x + xy.x;
    return int((source[offset >> 2] >> (8 * (offset & 3))) & 255u);
}

int refPixelAt(int plane, ivec2 xy, uint address) {
    ivec2 size = ivec2(pc.mbWidth, pc.mbHeight) << (plane == 0 ? 4 : 3);
    xy = clamp(xy, ivec2(0), size - 1);
    int offset = planeOffset(plane, size) + xy.y * size.x + xy.x;
    return int((previous[address + uint(offset >> 2)] >> (8 * (offset & 3))) & 255u);
}

int refPixel(int plane, ivec2 xy) { return refPixelAt(plane, xy, pc.previousWords); }

ivec2 quarterSize() { return ivec2(pc.mbWidth, pc.mbHeight) * 4; }

uint quarterAt(ivec2 xy) {
    ivec2 size = quarterSize();
    xy = clamp(xy, ivec2(0), size - 1);
    return quarterLuma[xy.y * size.x + xy.x];
}

ivec2 halfPelSize() { return (ivec2(pc.mbWidth, pc.mbHeight) << 4) + 8; }

int lumaHalf(ivec2 xy, int plane) {
    if (plane == 0) return refPixel(0, xy);
    ivec2 size = halfPelSize();
    ivec2 ij = clamp(xy + 4, ivec2(0), size - 1);
    return int((halfPel[ij.y * size.x + ij.x] >> (8 * (plane - 1))) & 255u);
}

int lumaPrediction(ivec2 xy, ivec2 mv);

int sixTapFilter(int a, int b, int c, int d, int e, int f) {
    return (a + f) + 20 * (c + d) - 5 * (b + e);
}

// Half-pel sample at integer position xy from an arbitrary reference
// picture, computed on the fly with the same 6-tap filter and rounding as
// halfpel.comp's precomputed planes (plane 0=int, 1=h, 2=v, 3=diag).
int halfAtAddress(uint address, ivec2 xy, int plane) {
    if (plane == 0) return refPixelAt(0, xy, address);
    if (plane == 1) {
        int s = sixTapFilter(refPixelAt(0, xy + ivec2(-2, 0), address),
                             refPixelAt(0, xy + ivec2(-1, 0), address),
                             refPixelAt(0, xy, address),
                             refPixelAt(0, xy + ivec2(1, 0), address),
                             refPixelAt(0, xy + ivec2(2, 0), address),
                             refPixelAt(0, xy + ivec2(3, 0), address));
        return clamp((s + 16) >> 5, 0, 255);
    }
    if (plane == 2) {
        int s = sixTapFilter(refPixelAt(0, xy + ivec2(0, -2), address),
                             refPixelAt(0, xy + ivec2(0, -1), address),
                             refPixelAt(0, xy, address),
                             refPixelAt(0, xy + ivec2(0, 1), address),
                             refPixelAt(0, xy + ivec2(0, 2), address),
                             refPixelAt(0, xy + ivec2(0, 3), address));
        return clamp((s + 16) >> 5, 0, 255);
    }
    int rows[6];
    for (int r = 0; r < 6; ++r) {
        ivec2 y = xy + ivec2(0, r - 2);
        rows[r] = sixTapFilter(refPixelAt(0, y + ivec2(-2, 0), address),
                               refPixelAt(0, y + ivec2(-1, 0), address),
                               refPixelAt(0, y, address),
                               refPixelAt(0, y + ivec2(1, 0), address),
                               refPixelAt(0, y + ivec2(2, 0), address),
                               refPixelAt(0, y + ivec2(3, 0), address));
    }
    int d = sixTapFilter(rows[0], rows[1], rows[2], rows[3], rows[4], rows[5]);
    return clamp((d + 512) >> 10, 0, 255);
}

// lumaPrediction generalised to an arbitrary reference address. The newest
// reference delegates to the precomputed half-pel planes (identical taps);
// older references compute the same samples on the fly so their motion
// vectors may use fractional precision exactly as the decoder predicts.
int lumaPredictionAt(uint address, ivec2 xy, ivec2 mv) {
    if (address == pc.previousWords) return lumaPrediction(xy, mv);
    ivec2 base = xy + (mv >> 2), frac = mv & 3;
    bool oddX = (frac.x & 1) != 0, oddY = (frac.y & 1) != 0;
    int horizontal = (frac.x >> 1), vertical = (frac.y >> 1) * 2;
    if (!oddX && !oddY) return halfAtAddress(address, base, horizontal + vertical);
    int a, b;
    if (oddX && oddY) {
        a = halfAtAddress(address, base + ivec2(0, int(frac.y == 3)), 1);
        b = halfAtAddress(address, base + ivec2(int(frac.x == 3), 0), 2);
    } else if (oddX) {
        a = halfAtAddress(address, base, horizontal + vertical);
        b = halfAtAddress(address, base + ivec2(horizontal, 0), (1 - horizontal) + vertical);
    } else {
        a = halfAtAddress(address, base, horizontal + vertical);
        b = halfAtAddress(address, base + ivec2(0, vertical / 2), horizontal + (2 - vertical));
    }
    return (a + b + 1) >> 1;
}

int lumaPrediction(ivec2 xy, ivec2 mv) {
    ivec2 base = xy + (mv >> 2), frac = mv & 3;
    bool oddX = (frac.x & 1) != 0, oddY = (frac.y & 1) != 0;
    int horizontal = (frac.x >> 1), vertical = (frac.y >> 1) * 2;
    if (!oddX && !oddY) return lumaHalf(base, horizontal + vertical);
    int a, b;
    if (oddX && oddY) {
        a = lumaHalf(base + ivec2(0, int(frac.y == 3)), 1);
        b = lumaHalf(base + ivec2(int(frac.x == 3), 0), 2);
    } else if (oddX) {
        a = lumaHalf(base, horizontal + vertical);
        b = lumaHalf(base + ivec2(horizontal, 0), (1 - horizontal) + vertical);
    } else {
        a = lumaHalf(base, horizontal + vertical);
        b = lumaHalf(base + ivec2(0, vertical / 2), horizontal + (2 - vertical));
    }
    return (a + b + 1) >> 1;
}

ivec2 mbOrigin(uint mb, int plane) {
    return ivec2(mb % pc.mbWidth, mb / pc.mbWidth) << (plane == 0 ? 4 : 3);
}

int reconPixel(int plane, ivec2 xy) {
    ivec2 size = ivec2(pc.mbWidth, pc.mbHeight) << (plane == 0 ? 4 : 3);
    uint offset = uint(planeOffset(plane, size) + xy.y * size.x + xy.x);
    return int((reconstructed[offset >> 2u] >> (8u * (offset & 3u))) & 255u);
}

// Both luma and chroma receive a vector expressed in quarter luma pixels.
int prediction(int plane, ivec2 xy, ivec2 mv, uint address) {
    if (plane == 0) return lumaPredictionAt(address, xy, mv);
    ivec2 base = xy + (mv >> 3);
    ivec2 frac = mv & 7;
    int a = refPixelAt(plane, base, address);
    if (all(equal(frac, ivec2(0)))) return a;
    int b = refPixelAt(plane, base + ivec2(1, 0), address);
    int c = refPixelAt(plane, base + ivec2(0, 1), address);
    int d = refPixelAt(plane, base + 1, address);
    return ((8 - frac.x) * ((8 - frac.y) * a + frac.y * c) +
            frac.x * ((8 - frac.y) * b + frac.y * d) + 32) >> 6;
}
#endif
