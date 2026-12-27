#ifndef VK264_CABAC_RD_GLSL
#define VK264_CABAC_RD_GLSL

// Size-only CABAC RD model for the constrained production RD shader.
// This is not the arithmetic encoder: each decision adds x264's fixed-point
// entropy estimate and updates (or deliberately does not update) a copied
// context state.  The final bitstream is still written by cabac.comp.
#include "cabac_tables.glsl"
#include "cabac_rd_entropy.glsl"

layout(std430, binding = 15) buffer CabacStates { uint cabacStates[]; };

shared uint cabacRdStates[460];
shared uint cabacRdInitial[460];
shared int cabacRdF8;
shared int cabacRdMb;
shared int cabacRdBlock;
shared int cabacRdSliceBase;
shared bool cabacRdHaveLeft;
shared bool cabacRdHaveTop;

// production natural position -> scratch scan index.  coeffScan4 in
// p16_rd.comp is the forward map; this is its inverse.
const int cabacRdInvZigzag[16] = int[16](
    0,1,5,6,2,4,7,12,3,8,11,13,9,10,14,15);
const int cabacRdZigzag[16] = int[16](
    0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15);
const int cabacRdCbfBase[5] = int[5](85,89,93,97,101);
const int cabacRdLevel1Ctx[8] = int[8](1,2,3,4,0,0,0,0);
const int cabacRdLevelGt1Ctx[8] = int[8](5,5,5,5,6,7,8,9);
const int cabacRdLevelTransition0[8] = int[8](1,2,3,3,4,5,6,7);
const int cabacRdLevelTransition1[8] = int[8](4,4,4,4,5,6,7,7);

void cabacRdDecision(int context, int bit) {
    int old = int(cabacRdStates[context]);
    cabacRdStates[context] = uint(cabacTransition[old * 2 + bit]);
    cabacRdF8 += cabacRdEntropy[old ^ bit];
}

void cabacRdDecisionNoUp(int context, int bit) {
    int old = int(cabacRdStates[context]);
    cabacRdF8 += cabacRdEntropy[old ^ bit];
}

void cabacRdTerminal() { cabacRdF8 += 7; }
void cabacRdBypass(int bit) { cabacRdF8 += 256; }

int cabacRdBsSizeUeBig(int value) {
    if (value < 255) return ueSizeTab[value + 1];
    uint next = uint(value) + 1u;
    return ueSizeTab[int(next >> 8)] + 16;
}

void cabacRdUeBypass(int expBits, int value) {
    int mapped = value + (1 << expBits) - 1;
    cabacRdF8 += (cabacRdBsSizeUeBig(mapped) - expBits) << 8;
}

void cabacRdInitContexts(int sliceIsI, int qp, int model) {
    for (int j = 0; j < 460; ++j) {
        int a, b;
        if (sliceIsI != 0) {
            a = cabaccabac_context_init_I[2 * j];
            b = cabaccabac_context_init_I[2 * j + 1];
        } else {
            a = cabaccabac_context_init_PB[2048 * model + 2 * j];
            b = cabaccabac_context_init_PB[2048 * model + 2 * j + 1];
        }
        int state = clamp(ashift(a * qp, 4) + b, 1, 126);
        cabacStates[cabacRdSliceBase + j] =
            uint(min(state, 127 - state) * 2 + (state >> 6));
    }
}

int cabacRdDcBlockNz(uint base) {
    for (int i = 0; i < 16; ++i)
        if (coefficients[base + 384u + uint(i)] != 0) return 1;
    return 0;
}

int cabacRdChromaDcNz(uint base, int channel) {
    for (int i = 0; i < 4; ++i)
        if (coefficients[base + 400u + uint(channel * 4 + i)] != 0) return 1;
    return 0;
}

// Same cache representation as cabac.comp::packedNeighbourCbp.  In
// particular, I16 neighbours publish all four luma CBP bits and the DC
// presence bits used by the following MB's CABAC contexts.
int cabacRdPackedNeighbourCbp(uint nmb) {
    uint base = nmb * mbCoefficients;
    int packed = 0;
    for (int i = 0; i < 16; ++i)
        if (coefficients[base + 408u + uint(lumaOrder[i])] != 0)
            packed |= 1 << (i / 4);
    for (int i = 16; i < 24; ++i)
        if (coefficients[base + 408u + uint(i)] != 0) return packed | 32;
    for (int i = 400; i < 408; ++i)
        if (coefficients[base + uint(i)] != 0) return packed | 16;
    if (isIntraMb(nmb) && !isI4x4Mb(nmb))
        packed = (packed & ~15) | ((packed & 15) != 0 ? 15 : 0);
    if (isIntraMb(nmb) && !isI4x4Mb(nmb) && cabacRdDcBlockNz(base) != 0) packed |= 256;
    if (cabacRdChromaDcNz(base, 0) != 0) packed |= 512;
    if (cabacRdChromaDcNz(base, 1) != 0) packed |= 1024;
    return packed;
}

void cabacRdLoad(uint mb, bool haveLeft, bool haveTop) {
    uint rows = max(pc.sliceRows, 1u);
    uint sliceMbs = rows * pc.mbWidth;
    uint slice = mb / sliceMbs;
    cabacRdSliceBase = int(460u * slice);
    if (mb % sliceMbs == 0u)
        cabacRdInitContexts(idr() ? 1 : 0, int(frameQp()), 0);
    for (int j = 0; j < 460; ++j)
        cabacRdInitial[j] = cabacStates[cabacRdSliceBase + j];
    cabacRdMb = int(mb);
    cabacRdHaveLeft = haveLeft;
    cabacRdHaveTop = haveTop;
    rdCbpLeft = haveLeft ? cabacRdPackedNeighbourCbp(mb - 1u) : -1;
    rdCbpTop = haveTop ? cabacRdPackedNeighbourCbp(mb - pc.mbWidth) : -1;
}

void cabacRdReset() {
    cabacRdF8 = 0;
    for (int j = 0; j < 460; ++j) cabacRdStates[j] = cabacRdInitial[j];
}

void cabacRdCommit() {
    for (int j = 0; j < 460; ++j)
        cabacStates[cabacRdSliceBase + j] = cabacRdStates[j];
}

#ifdef VK264_CABAC_P_RD
bool cabacRdIsSkip(uint mb) {
    return (matches[MATCH_STRIDE * mb].mode & 0x80000000u) != 0u;
}

bool cabacRdTopAvailable(uint mb) {
    return (idrWholeFrame() || parityWholeFrame()) ? mb >= pc.mbWidth :
        (pairedRows() && offsetInPair(mb) >= pc.mbWidth);
}

void cabacRdSkipBin(bool skip) {
    uint mb = uint(cabacRdMb);
    int context = 11;
    if (cabacRdHaveLeft && !cabacRdIsSkip(mb - 1u)) ++context;
    if (cabacRdHaveTop && !cabacRdIsSkip(mb - pc.mbWidth)) ++context;
    cabacRdDecision(context, skip ? 1 : 0);
}

void cabacRdCommitSkip(uint mb, bool haveLeft, bool haveTop) {
    cabacRdLoad(mb, haveLeft, haveTop);
    cabacRdReset();
    cabacRdSkipBin(true);
    cabacRdCommit();
}

int cabacRdNeighbourRef(uint mb, bool available) {
    if (!available || isIntraMb(mb) || cabacRdIsSkip(mb)) return -1;
    return int(referenceIndex(mb));
}

void cabacRdNeighbourMvd(uint mb, bool available, out int mx, out int my) {
    mx = 0;
    my = 0;
    if (!available || isIntraMb(mb) || cabacRdIsSkip(mb)) return;
    bool left = mb % pc.mbWidth != 0u;
    bool top = cabacRdTopAvailable(mb);
    int ref = int(referenceIndex(mb));
    ivec2 predictor = p16Predictor(mb, ref, left, top);
    ivec2 delta = matches[MATCH_STRIDE * mb].mv - predictor;
    mx = min(abs(delta.x), 66);
    my = min(abs(delta.y), 66);
}

void cabacRdRefP(int ref, int refLeft, int refTop) {
    int context = (refLeft > 0 ? 1 : 0) + (refTop > 0 ? 2 : 0);
    for (int r = ref; r > 0; --r) {
        cabacRdDecision(54 + context, 1);
        context = (context >> 2) + 4;
    }
    cabacRdDecision(54 + context, 0);
}

void cabacRdUnary(int prefix, int context) {
    for (int i = 1; i < prefix; ++i) cabacRdDecision(context, 1);
    if (prefix > 0 && prefix < 14) cabacRdDecision(context, 0);
    cabacRdBypass(0);
}

void cabacRdUnary5(int context) {
    for (int i = 0; i < 5; ++i) cabacRdDecision(context, 1);
    cabacRdBypass(0);
}

void cabacRdMvdCpn(int component, int mvd, int context) {
    int base = component == 0 ? 40 : 47;
    if (mvd == 0) {
        cabacRdDecision(base + context, 0);
        return;
    }
    int absolute = abs(mvd);
    cabacRdDecision(base + context, 1);
    if (absolute <= 3) {
        for (int i = 1; i < absolute; ++i) cabacRdDecision(base + i + 2, 1);
        cabacRdDecision(base + absolute + 2, 0);
        cabacRdBypass(mvd < 0 ? -1 : 0);
    } else {
        cabacRdDecision(base + 3, 1);
        cabacRdDecision(base + 4, 1);
        cabacRdDecision(base + 5, 1);
        if (absolute < 9) {
            cabacRdUnary(absolute - 3, base + 6);
        } else {
            cabacRdUnary5(base + 6);
            cabacRdUeBypass(3, absolute - 9);
        }
    }
}
#endif

int cabacRdCoeff(int pos) {
    if (cabacRdBlock == 48)
        return int(rdOutputWords[OUT_LUMA16_DC + cabacRdInvZigzag[pos]]);
    if (cabacRdBlock >= 49)
        return rdChromaDc(cabacRdBlock - 49, pos);
    return coefficient(cabacRdBlock, cabacRdInvZigzag[pos]);
}

int cabacRdNnz(int scan) { return int(rdOutputWords[OUT_NNZ + scan]); }

// Size-mode counterpart of cabacResidualBlock.  The coefficient accessor
// translates the writer's natural/zigzag position back to scratch scan order.
void cabacRdResidualBlock(int cat, int block, int count) {
    cabacRdBlock = block;
    int ctxSig = cabacsignificant_coeff_flag_offset[cat];
    int ctxLast = cabaclast_coeff_flag_offset[cat];
    int ctxLevel = cabaccoeff_abs_level_m1_offset[cat];
    int countM1 = cabaccount_cat_m1[cat];
    int first = (cat == 1 || cat == 4) ? 1 : 0;
    int last = -1;
    for (int i = 0; i < count; ++i) {
        int pos = cat == 3 ? i : cabacRdZigzag[first + i];
        if (cabacRdCoeff(pos) != 0) last = i;
    }
    int coeffs[64];
    int coeffIdx = -1;
    int node = 0;
    for (int i = 0;; ++i) {
        int pos = cat == 3 ? i : cabacRdZigzag[first + i];
        int value = cabacRdCoeff(pos);
        if (value != 0) {
            coeffs[++coeffIdx] = value;
            cabacRdDecision(ctxSig + i, 1);
            if (i == last) {
                cabacRdDecision(ctxLast + i, 1);
                break;
            }
            cabacRdDecision(ctxLast + i, 0);
        } else {
            cabacRdDecision(ctxSig + i, 0);
        }
        if (i + 1 == countM1) {
            int posM1 = cat == 3 ? countM1 : cabacRdZigzag[first + countM1];
            coeffs[++coeffIdx] = cabacRdCoeff(posM1);
            break;
        }
    }
    for (int i = coeffIdx; i >= 0; --i) {
        int value = coeffs[i];
        int magnitude = abs(value);
        int ctx = cabacRdLevel1Ctx[node] + ctxLevel;
        if (magnitude > 1) {
            cabacRdDecision(ctx, 1);
            ctx = cabacRdLevelGt1Ctx[node] + ctxLevel;
            for (int k = min(magnitude, 15) - 2; k > 0; --k)
                cabacRdDecision(ctx, 1);
            if (magnitude < 15) cabacRdDecision(ctx, 0);
            else cabacRdUeBypass(0, magnitude - 15);
            node = cabacRdLevelTransition1[node];
        } else {
            cabacRdDecision(ctx, 0);
            node = cabacRdLevelTransition0[node];
        }
        cabacRdBypass(value < 0 ? -1 : 0);
    }
}

int cabacRdCbfContext(int category, int idx, bool intra, bool dc) {
    if (dc) {
        int index = idx - 48;
        if (category == 3) {
            int left = rdCbpLeft != -1 ? (ashift(rdCbpLeft, 8 + index) & 1) : int(intra);
            int top = rdCbpTop != -1 ? (ashift(rdCbpTop, 8 + index) & 1) : int(intra);
            return cabacRdCbfBase[category] + 2 * top + left;
        }
        int left = ashift(rdCbpLeft, 8 + index) & 1;
        int top = ashift(rdCbpTop, 8 + index) & 1;
        return cabacRdCbfBase[category] + 2 * top + left;
    }
    int scan = scan8Table[idx];
    int left = cabacRdNnz(scan - 1);
    int top = cabacRdNnz(scan - 8);
    left &= 0x7f + (int(intra) << 7);
    top &= 0x7f + (int(intra) << 7);
    return cabacRdCbfBase[category] +
        2 * (top != 0 ? 1 : 0) + (left != 0 ? 1 : 0);
}

void cabacRdResidualCbf(int category, int idx, int block, bool intra, bool dc) {
    int context = cabacRdCbfContext(category, idx, intra, dc);
    if (cabacRdNnz(scan8Table[idx]) != 0) {
        cabacRdDecision(context, 1);
        int count = (category == 1 || category == 4) ? 15 : (category == 3 ? 4 : 16);
        cabacRdResidualBlock(category, block, count);
    } else {
        cabacRdDecision(context, 0);
    }
}

void cabacRdIntra4x4PredMode(int predicted, int mode) {
    if (predicted == mode) {
        cabacRdDecision(68, 1);
    } else {
        cabacRdDecision(68, 0);
        int m = mode > predicted ? mode - 1 : mode;
        cabacRdDecision(69, m & 1);
        cabacRdDecision(69, (m >> 1) & 1);
        cabacRdDecision(69, (m >> 2) & 1);
    }
}

void cabacRdIntraChromaPredMode(int chromaCtx, int mode) {
    cabacRdDecisionNoUp(chromaCtx, mode > 0 ? 1 : 0);
    if (mode > 0) {
        cabacRdDecision(67, mode > 1 ? 1 : 0);
        if (mode > 1) cabacRdDecisionNoUp(67, mode > 2 ? 1 : 0);
    }
}

void cabacRdMbTypeIntraI16(int c0, int c1, int c2, int c3, int c4, int c5,
                           int predMode, int cbpLuma, int cbpChroma) {
    cabacRdDecisionNoUp(c0, 1);
    cabacRdTerminal();
    cabacRdDecisionNoUp(c1, cbpLuma != 0 ? 1 : 0);
    if (cbpChroma == 0) {
        cabacRdDecisionNoUp(c2, 0);
    } else {
        cabacRdDecision(c2, 1);
        cabacRdDecisionNoUp(c3, cbpChroma >> 1);
    }
    cabacRdDecision(c4, predMode >> 1);
    cabacRdDecisionNoUp(c5, predMode & 1);
}

void cabacRdCbpLuma(int cbp, int cbpL, int cbpT) {
    cabacRdDecision(76 - (ashift(cbpL, 1) & 1) - (ashift(cbpT, 1) & 2), cbp & 1);
    cabacRdDecision(76 - (cbp & 1) - (ashift(cbpT, 2) & 2), (cbp >> 1) & 1);
    cabacRdDecision(76 - (ashift(cbpL, 3) & 1) - ((cbp << 1) & 2), (cbp >> 2) & 1);
    cabacRdDecisionNoUp(76 - ((cbp >> 2) & 1) - (cbp & 2), (cbp >> 3) & 1);
}

void cabacRdCbpChroma(int cbp, int cbpL, int cbpT) {
    int left = cbpL & 0x30;
    int top = cbpT & 0x30;
    int context = 0;
    if (left != 0 && cbpL != -1) ++context;
    if (top != 0 && cbpT != -1) context += 2;
    if (cbp == 0) {
        cabacRdDecisionNoUp(77 + context, 0);
    } else {
        cabacRdDecisionNoUp(77 + context, 1);
        context = 4;
        if (left == 0x20) ++context;
        if (top == 0x20) context += 2;
        cabacRdDecisionNoUp(77 + context, cbp >> 1);
    }
}

void cabacRdWriteChromaResidual(bool intra) {
    if (gCbpChroma == 0) return;
    cabacRdResidualCbf(3, 49, 49, intra, true);
    cabacRdResidualCbf(3, 50, 50, intra, true);
    if (gCbpChroma == 2) {
        for (int channel = 0; channel < 2; ++channel) {
            for (int local = 0; local < 4; ++local) {
                int block = (channel == 0 ? 16 : 32) + local;
                cabacRdResidualCbf(4, block, block, intra, false);
            }
        }
    }
}

#ifndef VK264_CABAC_P_RD
int cabacRdIntraContext() {
    uint mb = uint(cabacRdMb);
    int context = 0;
    if (cabacRdHaveLeft && isIntraMb(mb - 1u) && !isI4x4Mb(mb - 1u)) ++context;
    if (cabacRdHaveTop && isIntraMb(mb - pc.mbWidth) && !isI4x4Mb(mb - pc.mbWidth)) ++context;
    return context;
}
#endif

int cabacRdChromaContext() {
    uint mb = uint(cabacRdMb);
    int context = 64;
    if (cabacRdHaveLeft && chromaPredMode(mb - 1u) != 0u) ++context;
    if (cabacRdHaveTop && chromaPredMode(mb - pc.mbWidth) != 0u) ++context;
    return context;
}

void cabacRdQpDeltaFixed() {
    // The constrained fixture uses fixed QP, so last_dqp is zero and the
    // residual-gated delta bin is a no-update zero decision.
    cabacRdDecisionNoUp(60, 0);
}

void cabacRdWriteIntra16() {
#ifdef VK264_CABAC_P_RD
    cabacRdDecisionNoUp(14, 1);
    cabacRdMbTypeIntraI16(17, 18, 19, 19, 20, 20,
                          rdI16Mode, gCbpLuma, gCbpChroma);
#else
    if (idr()) {
        int context = cabacRdIntraContext();
        cabacRdMbTypeIntraI16(3 + context, 6, 7, 8, 9, 10,
                              rdI16Mode, gCbpLuma, gCbpChroma);
    }
#endif
    cabacRdIntraChromaPredMode(cabacRdChromaContext(), rdChromaMode);
    cabacRdQpDeltaFixed();
    cabacRdResidualCbf(0, 48, 48, true, true);
    if (gCbpLuma != 0)
        for (int block = 0; block < 16; ++block)
            cabacRdResidualCbf(1, block, block, true, false);
    cabacRdWriteChromaResidual(true);
}

void cabacRdWriteIntra4() {
#ifdef VK264_CABAC_P_RD
    cabacRdDecisionNoUp(14, 1);
    cabacRdDecisionNoUp(17, 0);
#else
    if (idr()) {
        int context = cabacRdIntraContext();
        cabacRdDecisionNoUp(3 + context, 0);
    }
#endif
    for (int i = 0; i < 16; ++i)
        cabacRdIntra4x4PredMode(rdI4Predicted[i], rdI4Actual[i]);
    cabacRdIntraChromaPredMode(cabacRdChromaContext(), rdChromaMode);
    cabacRdCbpLuma(gCbpLuma, rdCbpLeft, rdCbpTop);
    cabacRdCbpChroma(gCbpChroma, rdCbpLeft, rdCbpTop);
    if (gCbpLuma == 0 && gCbpChroma == 0) return;
    cabacRdQpDeltaFixed();
    if (gCbpLuma != 0) {
        for (int group = 0; group < 4; ++group) {
            if ((gCbpLuma & (1 << group)) == 0) continue;
            for (int local = 0; local < 4; ++local) {
                int block = group * 4 + local;
                cabacRdResidualCbf(2, block, block, true, false);
            }
        }
    }
    cabacRdWriteChromaResidual(true);
}

#ifdef VK264_CABAC_P_RD
void cabacRdWriteInterP16() {
    uint mb = uint(cabacRdMb);
    cabacRdDecisionNoUp(14, 0);
    cabacRdDecisionNoUp(15, 0);
    cabacRdDecisionNoUp(16, 0);
    if (rdRefCount > 1) {
        int refLeft = cabacRdNeighbourRef(mb - 1u, cabacRdHaveLeft);
        int refTop = cabacRdNeighbourRef(mb - pc.mbWidth, cabacRdHaveTop);
        cabacRdRefP(rdReference, refLeft, refTop);
    }
    int leftX, leftY, topX, topY;
    cabacRdNeighbourMvd(mb - 1u, cabacRdHaveLeft, leftX, leftY);
    cabacRdNeighbourMvd(mb - pc.mbWidth, cabacRdHaveTop, topX, topY);
    int sumX = leftX + topX, sumY = leftY + topY;
    int contextX = (sumX > 2 ? 1 : 0) + (sumX > 32 ? 1 : 0);
    int contextY = (sumY > 2 ? 1 : 0) + (sumY > 32 ? 1 : 0);
    cabacRdMvdCpn(0, rdMvdX, contextX);
    cabacRdMvdCpn(1, rdMvdY, contextY);
    cabacRdCbpLuma(gCbpLuma, rdCbpLeft, rdCbpTop);
    cabacRdCbpChroma(gCbpChroma, rdCbpLeft, rdCbpTop);
    if ((gCbpLuma | gCbpChroma) == 0) return;
    cabacRdQpDeltaFixed();
    if (gCbpLuma != 0) {
        for (int group = 0; group < 4; ++group) {
            if ((gCbpLuma & (1 << group)) == 0) continue;
            for (int local = 0; local < 4; ++local) {
                int block = group * 4 + local;
                cabacRdResidualCbf(2, block, block, false, false);
            }
        }
    }
    cabacRdWriteChromaResidual(false);
}
#endif

void cabacRdWriteCurrent() {
#ifdef VK264_CABAC_P_RD
    cabacRdSkipBin(false);
    if (rdIntraType == 0) cabacRdWriteInterP16();
    else if (rdIntraType == 1) cabacRdWriteIntra16();
    else if (rdIntraType == 2) cabacRdWriteIntra4();
#else
    if (rdIntraType == 1) cabacRdWriteIntra16();
    else if (rdIntraType == 2) cabacRdWriteIntra4();
#endif
}

void cabacRdFinishCandidate(int qp) {
    int sy = ssdLuma(), su = ssdChroma(0), sv = ssdChroma(1);
    rdCandidateSsd = sy + (((su + sv) * 256 + 128) >> 8);
#ifndef VK264_CABAC_P_RD
    if (rdIntraType == 0) {
        rdCandidateBits = 0;
        rdCandidateCost = 0x7fffffff;
        return;
    }
#endif
    cabacRdWriteCurrent();
    rdCandidateBits = cabacRdF8;
    uint scaled = (uint(rdCandidateBits) * uint(lambda2Qp(qp)) + 32768u) >> 16;
    rdCandidateCost = rdCandidateSsd + int(scaled);
}

void rdRunCandidateCabac(int type, int qp) {
    cabacRdReset();
    rdIntraType = type;
    rdClearCandidate();
    if (type == 0) encodeLuma(qp);
    else if (type == 1) encodeIntraI16(qp);
    else encodeIntraI4(qp);
    encodeChroma(qp);
    cabacRdFinishCandidate(qp);
}

#endif
