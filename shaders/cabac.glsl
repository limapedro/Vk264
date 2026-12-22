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
        cabacSharedStates[j] = uint(min(state, 127 - state) * 2 + (state >> 6));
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
    int state = int(cabacSharedStates[ctx]);
    int lps = cabacRangeLps[(state >> 1) * 4 + ((cabacRange >> 6) - 4)];
    cabacRange -= lps;
    if (b != (state & 1)) {
        cabacLow += cabacRange;
        cabacRange = lps;
    }
    cabacSharedStates[ctx] = uint(cabacTransition[state * 2 + b]);
    cabacRenorm();
}

void cabacBypass(int b) {
    // x264 convention: b is a sign-pattern mask (0 or -1), so b & range
    // selects the full range for bin 1. Passing plain 1 would add only 1.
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
    -1, 0x2, 0x14, 0x68, 0x1d0, 0x7a0, 0x1f40, 0x7e80,
    0x1fd00, 0x7fa00, 0x1ff400, 0x7fe800, 0x1ffd000, 0x7ffa000, 0x1fff4000, 0x7ffe8000);

void cabacUeBypass(int expBits, int value) {
    uint v = uint(value + (1 << expBits));
    int k = int(findMSB(v)); // GLSL findMSB returns the bit index; x264_clz counts leading zeros
    uint x = uint(cabacBypassLut[k - expBits] << expBits) + v;
    k = 2 * k + 1 - expBits;
    int i = ((k - 1) & 7) + 1;
    int it = 0;
    while (k > 0) {
        k -= i;
        cabacLow <<= i;
        cabacLow += int((x >> uint(k)) & 255u) * cabacRange;
        cabacQueue += i;
        cabacPutByte();
        ++it;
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
    // Coefficients are stored in raster layout order; CABAC significance
    // order is zigzag scan order (chroma DC is stored in scan order).
    int first = (cat == 1 || cat == 4) ? 1 : 0;
    int last = -1;
    for (int i = 0; i < count; ++i) {
        int pos = cat == 3 ? i : zigzag[first + i];
        if (cabacCoeffAt(base + pos) != 0) last = i;
    }
    int coeffs[64];
    int coeffIdx = -1, node = 0;
    // x264 WRITE_SIGMAP: sig/last bins for i < countM1 only; when the loop
    // reaches countM1 the final coefficient is implicit (no bins coded).
    for (int i = 0;; ++i) {
        int pos = cat == 3 ? i : zigzag[first + i];
        int value = cabacCoeffAt(base + pos);
        if (value != 0) {
            coeffs[++coeffIdx] = value;
            cabacDecision(ctxSig + i, 1);
            if (i == last) { cabacDecision(ctxLast + i, 1); break; }
            cabacDecision(ctxLast + i, 0);
        } else {
            cabacDecision(ctxSig + i, 0);
        }
        if (i + 1 == countM1) {
            int posM1 = cat == 3 ? countM1 : zigzag[first + countM1];
            coeffs[++coeffIdx] = cabacCoeffAt(base + posM1);
            break;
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
        cabacBypass(value < 0 ? -1 : 0);
    }
}

// x264 encoder/cabac.c:118-148 cabac_cbp_luma/chroma with neighbour packed
// CBP contexts (cbpL/cbpT are cache.i_cbp_left/top: bits0-3 luma, bits4-5
// chroma, -1 when the neighbour is outside the slice).
void cabacCbpLuma(int cbp, int cbpL, int cbpT) {
    cabacDecision(76 - ((cbpL >> 1) & 1) - ((cbpT >> 1) & 2), (cbp >> 0) & 1);
    cabacDecision(76 - ((cbp >> 0) & 1) - ((cbpT >> 2) & 2), (cbp >> 1) & 1);
    cabacDecision(76 - ((cbpL >> 3) & 1) - ((cbp << 1) & 2), (cbp >> 2) & 1);
    cabacDecision(76 - ((cbp >> 2) & 1) - ((cbp >> 0) & 2), (cbp >> 3) & 1);
}

void cabacCbpChroma(int cbp, int cbpL, int cbpT) {
    int a = cbpL & 48, b = cbpT & 48, ctx = 0;
    if (a != 0 && cbpL != -1) ctx++;
    if (b != 0 && cbpT != -1) ctx += 2;
    if (cbp == 0) {
        cabacDecision(77 + ctx, 0);
    } else {
        cabacDecision(77 + ctx, 1);
        ctx = 4;
        if (a == 32) ctx++;
        if (b == 32) ctx += 2;
        cabacDecision(77 + ctx, cbp >> 1);
    }
}

// x264 encoder/cabac.c:35-69 cabac_mb_type_intra for I_16x16. Contexts are
// (3+ctx,6,7,8,9,10) in I slices and (17,18,19,19,20,20) in P slices; the
// caller supplies them. predMode is the H.264 I16 pred mode (V=0,H=1,DC=2,
// Plane=3; x264's fix table is the identity on these).
void cabacMbTypeIntraI16(int c0, int c1, int c2, int c3, int c4, int c5,
                         int predMode, int cbpLuma, int cbpChroma,
                         int chromaMode, int chromaCtx) {
    cabacDecision(c0, 1);
    cabacTerminal();
    cabacDecision(c1, cbpLuma != 0 ? 1 : 0);
    if (cbpChroma == 0) {
        cabacDecision(c2, 0);
    } else {
        cabacDecision(c2, 1);
        cabacDecision(c3, cbpChroma >> 1);
    }
    cabacDecision(c4, predMode >> 1);
    cabacDecision(c5, predMode & 1);
    // master: encoder/cabac.c:98-116 cabac_intra_chroma_pred_mode
    // (decision_noup is an alias of decision on the write path).
    cabacDecision(chromaCtx, chromaMode > 0 ? 1 : 0);
    if (chromaMode > 0) {
        cabacDecision(67, chromaMode > 1 ? 1 : 0);
        if (chromaMode > 1) cabacDecision(67, chromaMode > 2 ? 1 : 0);
    }
}

// x264 encoder/cabac.c:82-96 cabac_intra4x4_pred_mode (ctx 68/69).
void cabacIntra4x4PredMode(int pred, int mode) {
    if (pred == mode) {
        cabacDecision(68, 1);
    } else {
        cabacDecision(68, 0);
        int m = mode > pred ? mode - 1 : mode;
        cabacDecision(69, m & 1);
        cabacDecision(69, (m >> 1) & 1);
        cabacDecision(69, (m >> 2) & 1);
    }
}

// cabac_intra_chroma_pred_mode (cabac.c:98-116); chromaCtx counts
// neighbours with chroma pred mode != DC.
void cabacIntraChromaPredMode(int chromaCtx, int chromaMode) {
    cabacDecision(chromaCtx, chromaMode > 0 ? 1 : 0);
    if (chromaMode > 0) {
        cabacDecision(67, chromaMode > 1 ? 1 : 0);
        if (chromaMode > 1) cabacDecision(67, chromaMode > 2 ? 1 : 0);
    }
}

// cabac_ref_internal for list 0 (x264 encoder/cabac.c): neighbour refs are
// -1 when unavailable or intra.
void cabacRefP(int ref, int refL, int refT) {
    int ctx = 0;
    if (refL > 0) ctx++;
    if (refT > 0) ctx += 2;
    for (int r = ref; r > 0; --r) {
        cabacDecision(54 + ctx, 1);
        ctx = (ctx >> 2) + 4;
    }
    cabacDecision(54 + ctx, 0);
}

// cabac_mvd_cpn for one component (list 0 base 40 / component offset 7).
void cabacMvdCpn(int comp, int mvd, int ctxCat) {
    const int ctxes[8] = int[8](3,4,5,6,6,6,6,6);
    int base = 40 + comp * 7;
    if (mvd == 0) { cabacDecision(base + ctxCat, 0); return; }
    int absMvd = abs(mvd);
    cabacDecision(base + ctxCat, 1);
    if (absMvd < 9) {
        for (int i = 1; i < absMvd; ++i) cabacDecision(base + ctxes[i - 1], 1);
        cabacDecision(base + ctxes[absMvd - 1], 0);
    } else {
        for (int i = 1; i < 9; ++i) cabacDecision(base + ctxes[i - 1], 1);
        cabacUeBypass(3, absMvd - 9);
    }
    cabacBypass(mvd < 0 ? -1 : 0);
}

// cabac_mvd for P_L0_16x16: context categories from neighbour MVD magnitude
// sums (x264_cabac_mvd_sum over left+top, per component: >2 and >32).
void cabacMvdPair(int mvdX, int mvdY, int sumX, int sumY) {
    cabacMvdCpn(0, mvdX, int(sumX > 2) + int(sumX > 32));
    cabacMvdCpn(1, mvdY, int(sumY > 2) + int(sumY > 32));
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
