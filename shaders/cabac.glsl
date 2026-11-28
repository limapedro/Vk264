// GPU CABAC arithmetic coder, ported verbatim from x264 common/cabac.c.
// Requires the including shader to declare two std430 buffers:
//   uint cabacStates[]  - 1024 context states (one byte per uint)
//   uint cabacBytes[]   - RBSP payload (one byte per uint)
// and a uint uniform/constant `cabacFrameIndex` for the flush pattern.
#include "cabac_tables.glsl"

// The including shader supplies coefficient access:
//   int cabacCoeffAt(int address);  // 4-byte word index into the coefficient buffer
int cabacLow, cabacRange, cabacQueue, cabacOutstanding, cabacWriteIndex;
int cabacStateBase = 0, cabacByteBase = 0;

const int cabacLevel1Ctx[8] = int[8](1,2,3,4,0,0,0,0);
const int cabacLevelGt1Ctx[8] = int[8](5,5,5,5,6,7,8,9);
const int cabacLevelTransition0[8] = int[8](1,2,3,3,4,5,6,7);
const int cabacLevelTransition1[8] = int[8](4,4,4,4,5,6,7,7);

// x264 common/cabac.c:32-51.  Initialise the 460 contexts used by 4:2:0
// slices from the slice type, QP and cabac_init_idc (P/B model).
void cabacInitContexts(int sliceIsI, int qp, int model) {
    for (int j = 0; j < 460; ++j) {
        int a, b;
        if (sliceIsI != 0) {
            a = cabaccabac_context_init_I[2 * j];
            b = cabaccabac_context_init_I[2 * j + 1];
        } else {
            a = cabaccabac_context_init_PB[2048 * model + 2 * j];
            b = cabaccabac_context_init_PB[2048 * model + 2 * j + 1];
        }
        int state = clamp(((a * qp) >> 4) + b, 1, 126); // x264: ((a*qp)>>4)+b
        cabacStates[cabacStateBase + j] = uint(min(state, 127 - state) * 2 + (state >> 6));
    }
}

void cabacInit() {
    cabacLow = 0;
    cabacRange = 0x01FE;
    cabacQueue = -9;
    cabacOutstanding = 0;
}

int cabacReadByte(int index) {
    if (index < 0) return 0;
    int absolute = cabacByteBase + index;
    return int((cabacBytes[absolute >> 2u] >> (8u * (uint(absolute) & 3u))) & 255u);
}

void cabacWriteByte(int index, int value) {
    if (index < 0) return;
    int absolute = cabacByteBase + index;
    uint shift = 8u * (uint(absolute) & 3u);
    uint mask = ~(255u << shift);
    cabacBytes[absolute >> 2u] = (cabacBytes[absolute >> 2u] & mask) | ((uint(value) & 255u) << shift);
}

void cabacPutByte() {
    if (cabacQueue < 0) return;
    int byteOut = cabacLow >> (cabacQueue + 10);
    cabacLow &= (0x400 << cabacQueue) - 1;
    cabacQueue -= 8;
    if ((byteOut & 0xff) == 0xff) {
        ++cabacOutstanding;
    } else {
        int carry = byteOut >> 8;
        int pending = cabacOutstanding;
        cabacWriteByte(cabacWriteIndex - 1, cabacReadByte(cabacWriteIndex - 1) + carry);
        while (pending > 0) {
            cabacWriteByte(cabacWriteIndex++, carry - 1);
            --pending;
        }
        cabacWriteByte(cabacWriteIndex++, byteOut);
        cabacOutstanding = 0;
    }
}

void cabacRenorm() {
    int shift = cabacRenormShift[cabacRange >> 3];
    cabacRange <<= shift;
    cabacLow <<= shift;
    cabacQueue += shift;
    cabacPutByte();
}

void cabacDecision(int ctx, int b) {
    int state = int(cabacStates[cabacStateBase + ctx]);
    int lps = cabacRangeLps[(state >> 1) * 4 + ((cabacRange >> 6) - 4)];
    cabacRange -= lps;
    if (b != (state & 1)) {
        cabacLow += cabacRange;
        cabacRange = lps;
    }
    cabacStates[cabacStateBase + ctx] = uint(cabacTransition[state * 2 + b]);
    cabacRenorm();
}

void cabacBypass(int b) {
    cabacLow <<= 1;
    cabacLow += b & cabacRange;
    ++cabacQueue;
    cabacPutByte();
}

void cabacTerminal() {
    cabacRange -= 2;
    cabacRenorm();
}

// x264's Exp-Golomb bypass encoder for MVD and coefficient levels.
const int cabacBypassLut[16] = int[16](
    -1, 2, 20, 104, 464, 1952, 8000, 32384,
    129920, 522240, 2093056, 8386560, 33554432, 134152192, 536854528, 2145386496);

void cabacUeBypass(int expBits, int value) {
    uint v = uint(value + (1 << expBits));
    int k = 31 - int(findMSB(v));
    uint x = uint(cabacBypassLut[k - expBits] << expBits) + v;
    k = 2 * k + 1 - expBits;
    int i = ((k - 1) & 7) + 1;
    while (k > 0) {
        k -= i;
        cabacLow <<= i;
        cabacLow += int((x >> uint(k)) & 255u) * cabacRange;
        cabacQueue += i;
        cabacPutByte();
        i = 8;
    }
}

// CABAC residual block (x264 encoder/cabac.c:665-748). `cat` is the
// x264 DCT category (0 luma DC, 1 luma AC, 2 luma 4x4, 3 chroma DC,
// 4 chroma AC); `base` addresses the first coefficient.
void cabacResidualBlock(int cat, int base, int count) {
    int ctxSig = cabacsignificant_coeff_flag_offset[cat];
    int ctxLast = cabaclast_coeff_flag_offset[cat];
    int ctxLevel = cabaccoeff_abs_level_m1_offset[cat];
    int countM1 = cabaccount_cat_m1[cat];
    int last = -1;
    for (int i = 0; i < count; ++i)
        if (cabacCoeffAt(base + i) != 0) last = i;
    int coeffs[64];
    int coeffIdx = -1, node = 0;
    for (int i = 0; i <= countM1; ++i) {
        int value = i < count ? cabacCoeffAt(base + i) : 0;
        if (value != 0) {
            coeffs[++coeffIdx] = value;
            cabacDecision(ctxSig + i, 1);
            if (i == last) { cabacDecision(ctxLast + i, 1); break; }
            cabacDecision(ctxLast + i, 0);
        } else {
            cabacDecision(ctxSig + i, 0);
        }
    }
    for (int i = coeffIdx; i >= 0; --i) {
        int value = coeffs[i];
        int magnitude = abs(value);
        int ctx = cabacLevel1Ctx[node] + ctxLevel;
        if (magnitude > 1) {
            cabacDecision(ctx, 1);
            ctx = cabacLevelGt1Ctx[node] + ctxLevel;
            for (int k = min(magnitude, 15) - 2; k > 0; --k) cabacDecision(ctx, 1);
            if (magnitude < 15) cabacDecision(ctx, 0);
            else cabacUeBypass(0, magnitude - 15);
            node = cabacLevelTransition1[node];
        } else {
            cabacDecision(ctx, 0);
            node = cabacLevelTransition0[node];
        }
        cabacBypass(value < 0 ? 1 : 0);
    }
}

// x264 encoder/cabac.c:118-148, with zero-valued neighbour contexts.
void cabacCbpLuma(int cbp) {
    cabacDecision(76 - ((cbp >> 0) & 1), (cbp >> 0) & 1);
    cabacDecision(76 - ((cbp >> 0) & 1), (cbp >> 1) & 1);
    cabacDecision(76 - ((cbp << 1) & 2), (cbp >> 2) & 1);
    cabacDecision(76 - ((cbp >> 2) & 1) - ((cbp >> 0) & 2), (cbp >> 3) & 1);
}

void cabacCbpChroma(int cbp) {
    if (cbp == 0) cabacDecision(77, 0);
    else {
        cabacDecision(77, 1);
        cabacDecision(81, cbp >> 1);
    }
}

// x264 encoder/cabac.c:35-69 and 381-391 for I16x16 in an I slice.
void cabacMbHeaderI16(int ctx0, int predMode, int cbpLuma, int cbpChroma) {
    cabacDecision(ctx0, 1);
    cabacTerminal();
    cabacDecision(6, cbpLuma != 0 ? 1 : 0);
    if (cbpChroma == 0) cabacDecision(7, 0);
    else {
        cabacDecision(7, 1);
        cabacDecision(8, cbpChroma >> 1);
    }
    cabacDecision(9, predMode >> 1);
    cabacDecision(10, predMode & 1);
}

// P_L0_16x16 macroblock header (x264 encoder/cabac.c:435-447).
// `ref` is ref_idx_l0, mvdX/mvdY are the motion-vector differences.
void cabacMbHeaderP(int ref, int mvdX, int mvdY) {
    cabacDecision(14, 0);
    cabacDecision(15, 0);
    cabacDecision(16, 0);
    if (ref > 0) {
        // cabac_ref_internal with no available neighbours: ctx starts at 0.
        int refCtx = 0;
        for (int i = 0; i < ref; ++i) {
            cabacDecision(54 + refCtx, 1);
            refCtx = (refCtx >> 2) + 4;
        }
        cabacDecision(54 + refCtx, 0);
    }
    // cabac_mvd with zero neighbouring MVD sums (ctx 0 for both components).
    const int ctxes[8] = int[8](3,4,5,6,6,6,6,6);
    int mvds[2] = int[2](mvdX, mvdY);
    for (int c = 0; c < 2; ++c) {
        int absMvd = abs(mvds[c]);
        if (absMvd == 0) { cabacDecision(40 + c * 7, 0); continue; }
        cabacDecision(40 + c * 7, 1);
        if (absMvd < 9) {
            for (int i = 1; i < absMvd; ++i) cabacDecision(40 + c * 7 + ctxes[i - 1], 1);
            cabacDecision(40 + c * 7 + ctxes[absMvd - 1], 0);
        } else {
            for (int i = 1; i < 9; ++i) cabacDecision(40 + c * 7 + ctxes[i - 1], 1);
            cabacUeBypass(3, absMvd - 9);
        }
        cabacBypass(mvds[c] < 0 ? 1 : 0);
    }
}

void cabacFlush(int frameIndex) {
    cabacLow += cabacRange - 2;
    cabacLow |= 1;
    cabacLow <<= 9;
    cabacQueue += 9;
    cabacPutByte();
    cabacPutByte();
    cabacLow <<= -cabacQueue;
    cabacLow |= int(((0x35a4e4f5u >> uint(frameIndex & 31)) & 1u) << 10);
    cabacQueue = 0;
    cabacPutByte();
    while (cabacOutstanding > 0) {
        cabacWriteByte(cabacWriteIndex++, 0xff);
        --cabacOutstanding;
    }
}
