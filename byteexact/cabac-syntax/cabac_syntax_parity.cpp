// Byte-exact parity driver for inter/B CABAC syntax (unit U08).
// C reference below is transcribed verbatim (logic/order) from
// x264-vulkan/encoder/cabac.c + common/cabac.c arithmetic; constants in
// cabac_tables.hpp are values copied from common/tables.c.
// Usage: cabac_syntax_parity <cabac_syntax.spv>
#include "../harness/parity_harness.hpp"
#include "cabac_tables.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

static const int SLICE_P = 1, SLICE_B = 2;
static const int P_L0 = 4, P_8x8T = 5, P_SKIP = 6;
static const int B_DIRECT = 7, B_L0_L0 = 8, B_BI_BI = 16, B_8x8T = 17, B_SKIP = 18;
static const int D_16x8 = 14, D_8x16 = 15, D_16x16 = 16;
static const int SIG_OFF[16] = {105,120,134,149,152,402,484,499,513,660,528,543,557,718,0,0};
static const int LAST_OFF[16] = {166,181,195,210,213,417,572,587,601,690,616,631,645,748,0,0};
static const int LEVEL_OFF[16] = {227,237,247,257,266,426,952,962,972,708,982,992,1002,766,0,0};
static const int COUNT_M1[14] = {15,14,15,3,14,63,15,14,15,63,15,14,15,63};
static const int CBF_BASE[14] = {85,89,93,97,101,1012,460,464,468,1016,472,476,480,1020};
static const int L1_CTX[8] = {1,2,3,4,0,0,0,0};
static const int GT1_CTX[8] = {5,5,5,5,6,7,8,9};
static const int L1_TR[8] = {1,2,3,3,4,5,6,7};
static const int GT1_TR[8] = {4,4,4,4,5,6,7,7};
static const int TYPE_LIST[19][2][2] = {
 {{0,0},{0,0}},{{0,0},{0,0}},{{0,0},{0,0}},{{0,0},{0,0}},
 {{1,1},{0,0}},{{0,0},{0,0}},{{1,1},{0,0}},{{0,0},{0,0}},
 {{1,1},{0,0}},{{1,0},{0,1}},{{1,1},{0,1}},{{0,1},{1,0}},
 {{0,0},{1,1}},{{0,1},{1,1}},{{1,1},{1,0}},{{1,0},{1,1}},
 {{1,1},{1,1}},{{0,0},{0,0}},{{0,0},{0,0}}};
static const int PART_LISTX[2][17] = {{1,1,1,1,0,0,0,0,1,1,1,1,0,0,0,0,0},
                                     {0,0,0,0,1,1,1,1,1,1,1,1,0,0,0,0,0}};
static const int CTXES_MVD[8] = {3,4,5,6,6,6,6,6};

// ============================ verbatim arithmetic (common/cabac.c) =======
struct Cabac {
    int i_low = 0, i_range = 0x1fe, i_queue = -9, i_bytes_outstanding = 0;
    std::vector<uint8_t> buf; // buf[0] = preceding slice-header byte slot
    int pos = 1;
    uint8_t state[460];
    Cabac() { buf.assign(2048, 0); }
};
static void cabac_putbyte(Cabac &cb) {
    if (cb.i_queue < 0) return;
    int out = cb.i_low >> (cb.i_queue + 10);
    cb.i_low &= (0x400 << cb.i_queue) - 1;
    cb.i_queue -= 8;
    if ((out & 0xff) == 0xff) cb.i_bytes_outstanding++;
    else {
        int carry = out >> 8;
        cb.buf[cb.pos - 1] = (uint8_t)(cb.buf[cb.pos - 1] + carry);
        while (cb.i_bytes_outstanding > 0) { cb.buf[cb.pos++] = (uint8_t)(carry - 1); cb.i_bytes_outstanding--; }
        cb.buf[cb.pos++] = (uint8_t)out;
    }
}
static void cabac_renorm(Cabac &cb) {
    int shift = T_RENORM[cb.i_range >> 3];
    cb.i_range <<= shift; cb.i_low <<= shift; cb.i_queue += shift; cabac_putbyte(cb);
}
static void enc_decision(Cabac &cb, int i_ctx, int b) {
    int i_state = cb.state[i_ctx];
    int i_range_lps = T_RANGE_LPS[i_state >> 1][(cb.i_range >> 6) - 4];
    cb.i_range -= i_range_lps;
    if (b != (i_state & 1)) { cb.i_low += cb.i_range; cb.i_range = i_range_lps; }
    cb.state[i_ctx] = T_TRANSITION[i_state][b];
    cabac_renorm(cb);
}
static void enc_bypass(Cabac &cb, int b) {
    cb.i_low <<= 1; cb.i_low += b & cb.i_range; cb.i_queue += 1; cabac_putbyte(cb);
}
static const int bypass_lut[16] = {-1,0x2,0x14,0x68,0x1d0,0x7a0,0x1f40,0x7e80,0x1fd00,0x7fa00,0x1ff400,0x7fe800,0x1ffd000,0x7ffa000,0x1fff4000,0x7ffe8000};
static void enc_ue_bypass(Cabac &cb, int exp_bits, int val) {
    uint32_t v = val + (1 << exp_bits); int k = 0; { uint32_t t=v; while (t>>=1) k++; }
    uint32_t x = ((uint32_t)bypass_lut[k - exp_bits] << exp_bits) + v;
    k = 2 * k + 1 - exp_bits; int i = ((k - 1) & 7) + 1;
    do { k -= i; cb.i_low <<= i; cb.i_low += ((x >> k) & 0xff) * cb.i_range; cb.i_queue += i; cabac_putbyte(cb); i = 8; } while (k > 0);
}
static void enc_terminal(Cabac &cb) { cb.i_range -= 2; cabac_renorm(cb); }
static int g_frame;
static void enc_flush(Cabac &cb) {
    cb.i_low += cb.i_range - 2; cb.i_low |= 1; cb.i_low <<= 9; cb.i_queue += 9;
    cabac_putbyte(cb); cabac_putbyte(cb);
    cb.i_low <<= -cb.i_queue;
    cb.i_low |= (0x35a4e4f5 >> (g_frame & 31) & 1) << 10;
    cb.i_queue = 0; cabac_putbyte(cb);
    while (cb.i_bytes_outstanding > 0) { cb.buf[cb.pos++] = 0xff; cb.i_bytes_outstanding--; }
}
static void context_init(Cabac &cb, int qp, int model) {
    for (int j = 0; j < 460; j++) {
        int s = ((T_CTXINIT_PB0[model][j][0] * qp) >> 4) + T_CTXINIT_PB0[model][j][1];
        s = std::max(1, std::min(126, s));
        cb.state[j] = (uint8_t)((std::min(s, 127 - s) << 1) | (s >> 6));
    }
}

// ============================ fixture structures =========================
struct MbF {
    int type = 0, part = 16, sub[4] = {3,3,3,3};
    int cbpL = 0, cbpC = 0, qp = 26, lastqp = 26, qpCtx = 0, neighSkip = 0;
    int hasL = 0, hasT = 0, leftType = 0, topType = 0, cbpLeft = -1, cbpTop = -1;
    int neighTrans = 0, bTrans = 0, transAllow = 0, fref0 = 1, fref1 = 1;
    int refCur[2][16] = {}, refA[2][16] = {}, refB[2][16] = {};
    int skipA[16] = {}, skipB[16] = {};
    int dx[2][16] = {}, dy[2][16] = {}, mvdL[2][16] = {}, mvdT[2][16] = {};
    int nnzCur[64] = {}, nnzL[64] = {}, nnzT[64] = {};
    std::vector<int> coef; // 640
};
struct CaseF {
    int slice = SLICE_P, qp = 26, model = 0, frame = 0, finish = 1;
    std::vector<MbF> mbs;
};

// ============================ verbatim syntax (encoder/cabac.c) ==========
static void cabac_ref_internal(Cabac &cb, const MbF &m, int i_list, int idx, int bframe) {
    int ctx = 0;
    if (m.refA[i_list][idx] > 0 && (!bframe || !m.skipA[idx])) ctx++;
    if (m.refB[i_list][idx] > 0 && (!bframe || !m.skipB[idx])) ctx += 2;
    for (int i_ref = m.refCur[i_list][idx]; i_ref > 0; i_ref--) { enc_decision(cb, 54 + ctx, 1); ctx = (ctx >> 2) + 4; }
    enc_decision(cb, 54 + ctx, 0);
}
static int cabac_mvd_cpn(Cabac &cb, int l, int mvd, int ctx) {
    int ctxbase = l ? 47 : 40;
    if (mvd == 0) { enc_decision(cb, ctxbase + ctx, 0); return 0; }
    int i_abs = abs(mvd);
    enc_decision(cb, ctxbase + ctx, 1);
    if (i_abs < 9) {
        for (int i = 1; i < i_abs; i++) enc_decision(cb, ctxbase + CTXES_MVD[i-1], 1);
        enc_decision(cb, ctxbase + CTXES_MVD[i_abs-1], 0);
    } else {
        for (int i = 1; i < 9; i++) enc_decision(cb, ctxbase + CTXES_MVD[i-1], 1);
        enc_ue_bypass(cb, 3, i_abs - 9);
    }
    enc_bypass(cb, mvd >> 31);
    return std::min(i_abs, 66);
}
static void cabac_mvd(Cabac &cb, const MbF &m, int i_list, int idx) {
    int a0 = (m.mvdL[i_list][idx] & 255) + (m.mvdT[i_list][idx] & 255);
    int a1 = ((m.mvdL[i_list][idx] >> 8) & 255) + ((m.mvdT[i_list][idx] >> 8) & 255);
    int amvd = ((a0 > 2) + (a0 > 32)) + (((a1 > 2) + (a1 > 32)) << 8); // x264_cabac_mvd_sum
    cabac_mvd_cpn(cb, 0, m.dx[i_list][idx], amvd & 0xff);
    cabac_mvd_cpn(cb, 1, m.dy[i_list][idx], amvd >> 8);
}
static void cabac_subpartition_p(Cabac &cb, int i_sub) {
    if (i_sub == 3) { enc_decision(cb, 21, 1); return; }
    enc_decision(cb, 21, 0);
    if (i_sub == 1) enc_decision(cb, 22, 0);
    else { enc_decision(cb, 22, 1); enc_decision(cb, 23, i_sub == 2); }
}
static void cabac_subpartition_b(Cabac &cb, int i_sub) {
    if (i_sub == 12) { enc_decision(cb, 36, 0); return; }
    enc_decision(cb, 36, 1);
    if (i_sub == 11) { enc_decision(cb, 37, 1); enc_decision(cb, 38, 0); enc_decision(cb, 39, 0); enc_decision(cb, 39, 0); return; }
    enc_decision(cb, 37, 0); enc_decision(cb, 39, i_sub == 7);
}
static void cabac_8x8_mvd(Cabac &cb, const MbF &m, int i) {
    switch (m.sub[i]) {
        case 3: cabac_mvd(cb, m, 0, 4*i); break;
        case 1: cabac_mvd(cb, m, 0, 4*i+0); cabac_mvd(cb, m, 0, 4*i+2); break;
        case 2: cabac_mvd(cb, m, 0, 4*i+0); cabac_mvd(cb, m, 0, 4*i+1); break;
        case 0: cabac_mvd(cb, m, 0, 4*i+0); cabac_mvd(cb, m, 0, 4*i+1); cabac_mvd(cb, m, 0, 4*i+2); cabac_mvd(cb, m, 0, 4*i+3); break;
        default: break;
    }
}
static void header_p(Cabac &cb, const MbF &m) {
    if (m.type == P_L0) {
        enc_decision(cb, 14, 0);
        if (m.part == D_16x16) {
            enc_decision(cb, 15, 0); enc_decision(cb, 16, 0);
            if (m.fref0 > 1) cabac_ref_internal(cb, m, 0, 0, 0);
            cabac_mvd(cb, m, 0, 0);
        } else if (m.part == 14) {
            enc_decision(cb, 15, 1); enc_decision(cb, 17, 1);
            if (m.fref0 > 1) { cabac_ref_internal(cb, m, 0, 0, 0); cabac_ref_internal(cb, m, 0, 8, 0); }
            cabac_mvd(cb, m, 0, 0); cabac_mvd(cb, m, 0, 8);
        } else {
            enc_decision(cb, 15, 1); enc_decision(cb, 17, 0);
            if (m.fref0 > 1) { cabac_ref_internal(cb, m, 0, 0, 0); cabac_ref_internal(cb, m, 0, 4, 0); }
            cabac_mvd(cb, m, 0, 0); cabac_mvd(cb, m, 0, 4);
        }
    } else if (m.type == P_8x8T) {
        enc_decision(cb, 14, 0); enc_decision(cb, 15, 0); enc_decision(cb, 16, 1);
        for (int i = 0; i < 4; i++) cabac_subpartition_p(cb, m.sub[i]);
        if (m.fref0 > 1) { cabac_ref_internal(cb,m,0,0,0); cabac_ref_internal(cb,m,0,4,0); cabac_ref_internal(cb,m,0,8,0); cabac_ref_internal(cb,m,0,12,0); }
        for (int i = 0; i < 4; i++) cabac_8x8_mvd(cb, m, i);
    }
}
static void header_b(Cabac &cb, const MbF &m) {
    int ctx = 0;
    if (m.hasL && m.leftType != B_SKIP && m.leftType != B_DIRECT) ctx++;
    if (m.hasT && m.topType != B_SKIP && m.topType != B_DIRECT) ctx += 2;
    if (m.type == B_DIRECT) { enc_decision(cb, 27 + ctx, 0); return; }
    enc_decision(cb, 27 + ctx, 1);
    if (m.type == B_8x8T) {
        enc_decision(cb, 30, 1); enc_decision(cb, 31, 1); enc_decision(cb, 32, 1); enc_decision(cb, 32, 1); enc_decision(cb, 32, 1);
        for (int i = 0; i < 4; i++) cabac_subpartition_b(cb, m.sub[i]);
        if (m.fref0 > 1) for (int i = 0; i < 4; i++) if (PART_LISTX[0][m.sub[i]]) cabac_ref_internal(cb, m, 0, 4*i, 1);
        if (m.fref1 > 1) for (int i = 0; i < 4; i++) if (PART_LISTX[1][m.sub[i]]) cabac_ref_internal(cb, m, 1, 4*i, 1);
        for (int i = 0; i < 4; i++) if (PART_LISTX[0][m.sub[i]]) cabac_mvd(cb, m, 0, 4*i);
        for (int i = 0; i < 4; i++) if (PART_LISTX[1][m.sub[i]]) cabac_mvd(cb, m, 1, 4*i);
    } else if (m.type >= B_L0_L0 && m.type <= B_BI_BI) {
        static const uint8_t i_mb_bits[27] = {0x31,0x29,0x4, 0x35,0x2d,0, 0x43,0x63,0, 0x3d,0x2f,0, 0x39,0x25,0x6, 0x53,0x73,0, 0x4b,0x6b,0, 0x5b,0x7b,0, 0x47,0x67,0x21};
        int bits = i_mb_bits[(m.type - B_L0_L0) * 3 + (m.part - D_16x8)];
        enc_decision(cb, 30, bits & 1);
        enc_decision(cb, 32 - (bits & 1), (bits >> 1) & 1); bits >>= 2;
        if (bits != 1) {
            enc_decision(cb, 32, bits & 1); bits >>= 1;
            enc_decision(cb, 32, bits & 1); bits >>= 1;
            enc_decision(cb, 32, bits & 1); bits >>= 1;
            if (bits != 1) enc_decision(cb, 32, bits & 1);
        }
        if (m.fref0 > 1) {
            if (TYPE_LIST[m.type][0][0]) cabac_ref_internal(cb, m, 0, 0, 1);
            if (TYPE_LIST[m.type][0][1] && m.part != D_16x16) cabac_ref_internal(cb, m, 0, 8 >> (m.part == D_8x16), 1);
        }
        if (m.fref1 > 1) {
            if (TYPE_LIST[m.type][1][0]) cabac_ref_internal(cb, m, 1, 0, 1);
            if (TYPE_LIST[m.type][1][1] && m.part != D_16x16) cabac_ref_internal(cb, m, 1, 8 >> (m.part == D_8x16), 1);
        }
        for (int i_list = 0; i_list < 2; i_list++) {
            if (m.part == D_16x16) { if (TYPE_LIST[m.type][i_list][0]) cabac_mvd(cb, m, i_list, 0); }
            else if (m.part == 14) {
                if (TYPE_LIST[m.type][i_list][0]) cabac_mvd(cb, m, i_list, 0);
                if (TYPE_LIST[m.type][i_list][1]) cabac_mvd(cb, m, i_list, 8);
            } else {
                if (TYPE_LIST[m.type][i_list][0]) cabac_mvd(cb, m, i_list, 0);
                if (TYPE_LIST[m.type][i_list][1]) cabac_mvd(cb, m, i_list, 4);
            }
        }
    }
}
static void cbp_luma(Cabac &cb, const MbF &m) {
    int cbp = m.cbpL, l = m.cbpLeft, t = m.cbpTop;
    enc_decision(cb, 76 - ((l >> 1) & 1) - ((t >> 1) & 2), cbp & 1);
    enc_decision(cb, 76 - (cbp & 1) - ((t >> 2) & 2), (cbp >> 1) & 1);
    enc_decision(cb, 76 - ((l >> 3) & 1) - ((cbp << 1) & 2), (cbp >> 2) & 1);
    enc_decision(cb, 76 - ((cbp >> 2) & 1) - (cbp & 2), (cbp >> 3) & 1);
}
static void cbp_chroma(Cabac &cb, const MbF &m) {
    int a = m.cbpLeft & 0x30, b = m.cbpTop & 0x30, ctx = 0;
    if (a && m.cbpLeft != -1) ctx++;
    if (b && m.cbpTop != -1) ctx += 2;
    if (m.cbpC == 0) enc_decision(cb, 77 + ctx, 0);
    else {
        enc_decision(cb, 77 + ctx, 1);
        ctx = 4; if (a == 0x20) ctx++; if (b == 0x20) ctx += 2;
        enc_decision(cb, 77 + ctx, m.cbpC >> 1);
    }
}
static void qp_delta_ref(Cabac &cb, const MbF &m) {
    int i_dqp = m.qp - m.lastqp, ctx = m.qpCtx;
    if (i_dqp != 0) {
        i_dqp *= 2; int val = 1 - i_dqp; if (val < 0) val = i_dqp; val--;
        if (val >= 51 && val != 52) val = 2*51+1 - val;
        do { enc_decision(cb, 60 + ctx, 1); ctx = 2 + (ctx >> 1); } while (--val);
    }
    enc_decision(cb, 60 + ctx, 0);
}
static int coeff_last_ref(const int *l, int count_m1) { int last = count_m1; while (last >= 0 && !l[last]) --last; return last; }
static void block_residual_ref(Cabac &cb, int cat, const int *l) {
    int count_m1 = COUNT_M1[cat];
    int ctx_sig = SIG_OFF[cat], ctx_last = LAST_OFF[cat], ctx_level = LEVEL_OFF[cat];
    int last = coeff_last_ref(l, count_m1);
    int coeffs[64]; int coeff_idx = -1, i = 0;
    while (1) {
        int sig_off = count_m1 == 63 ? T_SIG8_FRAME[i] : i;
        int last_off = count_m1 == 63 ? T_LAST8[i] : i;
        if (l[i]) {
            coeffs[++coeff_idx] = l[i];
            enc_decision(cb, ctx_sig + sig_off, 1);
            if (i == last) { enc_decision(cb, ctx_last + last_off, 1); break; }
            enc_decision(cb, ctx_last + last_off, 0);
        } else enc_decision(cb, ctx_sig + sig_off, 0);
        if (++i == count_m1) { coeffs[++coeff_idx] = l[i]; break; }
    }
    int node_ctx = 0;
    do {
        int coeff = coeffs[coeff_idx]; int mag = abs(coeff);
        int ctx = L1_CTX[node_ctx] + ctx_level;
        if (mag > 1) {
            enc_decision(cb, ctx, 1);
            ctx = GT1_CTX[node_ctx] + ctx_level;
            for (int r = std::min(mag, 15) - 2; r > 0; --r) enc_decision(cb, ctx, 1);
            if (mag < 15) enc_decision(cb, ctx, 0); else enc_ue_bypass(cb, 0, mag - 15);
            node_ctx = GT1_TR[node_ctx];
        } else { enc_decision(cb, ctx, 0); node_ctx = L1_TR[node_ctx]; }
        enc_bypass(cb, coeff >> 31);
    } while (--coeff_idx >= 0);
}
static int cbf_ctx_ref(const MbF &m, int cat, int idx, int b_dc) {
    static const int base_ctx[14] = {85,89,93,97,101,1012,460,464,468,1016,472,476,480,1020};
    if (b_dc) {
        int j = idx - 48; int nza, nzb;
        if (cat == 3) {
            nza = m.cbpLeft != -1 ? ((m.cbpLeft >> (8+j)) & 1) : 0;
            nzb = m.cbpTop != -1 ? ((m.cbpTop >> (8+j)) & 1) : 0;
        } else { nza = (m.cbpLeft >> (8+j)) & 1; nzb = (m.cbpTop >> (8+j)) & 1; }
        return base_ctx[cat] + 2*nzb + nza;
    }
    int nza = m.nnzL[idx], nzb = m.nnzT[idx];
    return base_ctx[cat] + ((2*nzb + nza) & 0x7f); // inter: b_intra==0 constant branch
}
static void block_cbf_ref(Cabac &cb, const MbF &m, int cat, int idx, const int *l, int b_dc) {
    int ctx = cbf_ctx_ref(m, cat, idx, b_dc);
    if (m.nnzCur[idx]) { enc_decision(cb, ctx, 1); block_residual_ref(cb, cat, l); }
    else enc_decision(cb, ctx, 0);
}
static void write_mb_ref(Cabac &cb, const CaseF &c, const MbF &m) {
    if (c.slice == SLICE_P) header_p(cb, m); else header_b(cb, m);
    cbp_luma(cb, m); cbp_chroma(cb, m);
    if (m.transAllow && m.cbpL) enc_decision(cb, 399 + m.neighTrans, m.bTrans);
    if (m.cbpL || m.cbpC) {
        qp_delta_ref(cb, m);
        const int *cf = m.coef.data();
        if (m.bTrans) {
            for (int i = 0; i < 4; i++) if (m.cbpL & (1<<i)) block_residual_ref(cb, 5, cf + 256 + i*64);
        } else {
            for (int i8 = 0; i8 < 4; i8++) if (m.cbpL & (1<<i8))
                for (int i = 0; i < 4; i++) { int idx = i + i8*4; block_cbf_ref(cb, m, 2, idx, cf + idx*16, 0); }
        }
        if (m.cbpC) {
            block_cbf_ref(cb, m, 3, 49, cf + 512, 1);
            block_cbf_ref(cb, m, 3, 50, cf + 516, 1);
            if (m.cbpC == 2) {
                int order = 0;
                for (int i = 16; i < 48; i += 16) for (int j = i; j < i+4; j++, order++)
                    block_cbf_ref(cb, m, 4, j, cf + 520 + order*15, 0);
            }
        }
    }
}
static Cabac run_ref(const CaseF &c, int &effQp) {
    Cabac cb; g_frame = c.frame; context_init(cb, c.qp, c.model);
    for (size_t k = 0; k < c.mbs.size(); k++) {
        const MbF &m = c.mbs[k];
        if (k > 0) enc_terminal(cb); // encoder.c: mb_xy > i_first_mb
        if (m.type == P_SKIP || m.type == B_SKIP) {
            int ctx = m.neighSkip + 11 + (c.slice != SLICE_P ? 13 : 0);
            enc_decision(cb, ctx, 1);
        } else {
            int ctx = m.neighSkip + 11 + (c.slice != SLICE_P ? 13 : 0);
            enc_decision(cb, ctx, 0);
            write_mb_ref(cb, c, m);
        }
        effQp = m.qp;
    }
    if (c.finish) enc_flush(cb);
    return cb;
}

// ============================ fixtures ===================================
static std::mt19937 rng(12345);
static void syncNnz(MbF &m) {
    for (int idx = 0; idx < 16; idx++) { int s=0; for(int i=0;i<16;i++) s+= m.coef[idx*16+i]!=0; m.nnzCur[idx]=s; }
    for (int idx = 0; idx < 4; idx++) { int s=0; for(int i=0;i<64;i++) s+= m.coef[256+idx*64+i]!=0; /*8x8 uses no nnz*/ (void)s; }
    for (int ch = 0; ch < 2; ch++) { int s=0; for(int i=0;i<4;i++) s+=m.coef[512+ch*4+i]!=0; m.nnzCur[49+ch]=s; }
    int order=0;
    for (int i = 16; i < 48; i += 16) for (int j = i; j < i+4; j++, order++) { int s=0; for(int t=0;t<15;t++) s+=m.coef[520+order*15+t]!=0; m.nnzCur[j]=s; }
}
static void randCoeffs(MbF &m, int density) {
    static const int vals[] = {1,-1,2,-2,3,-5,14,-15,16,-100,1000,-1000,7,-3};
    for (int i = 0; i < 640; i++) if ((int)(rng()%100) < density) m.coef[i] = vals[rng()%(sizeof(vals)/sizeof(int))];
    syncNnz(m);
}
static MbF baseMb() { MbF m; m.coef.assign(640,0); return m; }
static void randNeighbours(MbF &m) {
    for (int i = 0; i < 64; i++) { m.nnzL[i] = (int)(rng()%17); if (rng()%8==0) m.nnzL[i]=128; m.nnzT[i] = (int)(rng()%17); if (rng()%8==0) m.nnzT[i]=128; }
    for (int l = 0; l < 2; l++) for (int i = 0; i < 16; i++) {
        m.refA[l][i] = (int)(rng()%4); m.refB[l][i] = (int)(rng()%4); m.refCur[l][i] = (int)(rng()%5);
        m.skipA[i] = rng()%2; m.skipB[i] = rng()%2;
        static const int mvdx[] = {0,1,-1,8,-9,66,-100,500,-1000,3,-3};
        m.dx[l][i] = mvdx[rng()%11]; m.dy[l][i] = mvdx[rng()%11];
        m.mvdL[l][i] = (int)(rng()%67) | ((int)(rng()%67)<<8);
        m.mvdT[l][i] = (int)(rng()%67) | ((int)(rng()%67)<<8);
        if (rng()%10==0) m.mvdL[l][i] = 66 | (66<<8);
    }
    m.cbpLeft = rng()%4==0 ? -1 : (int)(rng()%64);
    // cbp fields encode chroma bits at >>5 as well; keep full 0..63, -1 occasionally
    m.cbpTop = rng()%4==0 ? -1 : (int)(rng()%64);
    m.neighSkip = (int)(rng()%3);
    m.neighTrans = (int)(rng()%3);
}
static CaseF one(const MbF &m, int slice, int qpInit, int frame=0) { CaseF c; c.slice=slice; c.qp=qpInit; c.frame=frame; c.mbs={m}; return c; }

static std::vector<CaseF> buildFixtures(int &catIds) {
    std::vector<CaseF> cases;
    const int mvdPairs[][2] = {{0,0},{1,-1},{-8,8},{9,-9},{66,-100},{1000,-1000},{-3,4},{-66,66}};
    // A. P_L0 partitions x fref x ref x mvd x qpInit (cbp=0)
    for (int part : {16,14,15}) for (int fr : {1,2,4}) for (int rp = 0; rp < 3; rp++)
        for (auto &pr : mvdPairs) for (int qp : {0,26,51}) {
            MbF m = baseMb(); m.type=P_L0; m.part=part; m.fref0=fr; m.qp=qp; m.lastqp=qp;
            int refs[3] = {0,1,3};
            for (int l=0;l<2;l++) for (int i=0;i<16;i++){ m.refCur[l][i]= (rp==1? (i%3) : refs[rp]); m.refA[l][i]=i%3; m.refB[l][i]=(i+1)%2; m.dx[l][i]=pr[0]; m.dy[l][i]=pr[1]; m.mvdL[l][i]=(i%5)|((i%3)<<8); m.mvdT[l][i]=2|(40<<8); }
            cases.push_back(one(m, SLICE_P, qp));
        }
    // B. P_8x8 sub partitions
    for (int fr : {1,3}) for (int pat = 0; pat < 12; pat++) for (int qp : {26,51}) {
        MbF m = baseMb(); m.type=P_8x8T; m.fref0=fr; m.qp=qp; m.lastqp=qp;
        for (int i=0;i<4;i++) m.sub[i] = pat<4? pat : (int)(rng()%4);
        randNeighbours(m);
        cases.push_back(one(m, SLICE_P, qp));
    }
    // C. B_DIRECT neighbour ctx
    for (int lt : {-1, B_SKIP, B_DIRECT, B_L0_L0, P_L0}) for (int tt : {-1, B_SKIP, B_DIRECT, B_L0_L0}) for (int cbp = 0; cbp < 2; cbp++) {
        MbF m = baseMb(); m.type=B_DIRECT; m.hasL = lt>=0; m.hasT = tt>=0; m.leftType = lt<0?0:lt; m.topType = tt<0?0:tt;
        if (cbp) { m.cbpL=5; m.cbpC=1; randCoeffs(m, 20); randNeighbours(m); syncNnz(m); }
        cases.push_back(one(m, SLICE_B, 26));
    }
    // D. B modes 8..16 x partitions x frefs x mvd/ref patterns
    for (int type = B_L0_L0; type <= B_BI_BI; type++) for (int part : {16,14,15})
        for (auto frp : {std::pair<int,int>{1,1},{2,3},{4,2}}) for (int pat = 0; pat < 2; pat++) {
            MbF m = baseMb(); m.type=type; m.part=part; m.fref0=frp.first; m.fref1=frp.second;
            randNeighbours(m);
            for (int l=0;l<2;l++) for (int i=0;i<16;i++){ m.dx[l][i]=mvdPairs[pat*3%8][0]; m.dy[l][i]=mvdPairs[pat*5%8][1]; }
            cases.push_back(one(m, SLICE_B, pat?51:0, pat));
        }
    // E. B_8x8 sub partitions (all 13 sub types uniform + random mixes)
    for (int sub = 0; sub < 13; sub++) for (auto frp : {std::pair<int,int>{1,1},{3,2},{2,4}}) {
        MbF m = baseMb(); m.type=B_8x8T; for(int i=0;i<4;i++) m.sub[i]=sub; m.fref0=frp.first; m.fref1=frp.second; randNeighbours(m);
        cases.push_back(one(m, SLICE_B, 26));
    }
    for (int k = 0; k < 80; k++) {
        MbF m = baseMb(); m.type=B_8x8T; for(int i=0;i<4;i++) m.sub[i]=(int)(rng()%13);
        m.fref0 = 1+(int)(rng()%4); m.fref1 = 1+(int)(rng()%4); randNeighbours(m);
        cases.push_back(one(m, SLICE_B, (int)(rng()%52)));
    }
    // F. Skips (single)
    for (int fr = 0; fr < 3; fr++) { MbF m=baseMb(); m.type=P_SKIP; m.neighSkip=fr; cases.push_back(one(m, SLICE_P, 26)); }
    for (int fr = 0; fr < 3; fr++) { MbF m=baseMb(); m.type=B_SKIP; m.neighSkip=fr; cases.push_back(one(m, SLICE_B, 26)); }
    // G. Residual-focused inter (P_L0 16x16 and P_8x8/B_8x8 with cbp, 4x4 and 8x8)
    for (int cbpL = 0; cbpL < 16; cbpL += 3) for (int cbpC = 0; cbpC < 3; cbpC++) for (int t8 = 0; t8 < 2; t8++) {
        MbF m = baseMb(); m.type=P_L0; m.part=16; m.cbpL=cbpL; m.cbpC=cbpC; m.bTrans=t8; m.transAllow=1;
        m.qp = 20 + (int)(rng()%32); m.lastqp = m.qp + (int)(rng()%7)-3; m.qpCtx = rng()%2;
        randCoeffs(m, 25); randNeighbours(m); syncNnz(m);
        cases.push_back(one(m, SLICE_P, 26, cbpL));
    }
    // transform_size gating: transAllow=0 with cbp, neighTrans variations
    for (int nt = 0; nt < 3; nt++) for (int ta = 0; ta < 2; ta++) {
        MbF m = baseMb(); m.type=P_L0; m.part=14; m.cbpL=9; m.cbpC=2; m.bTrans=nt%2; m.transAllow=ta; m.neighTrans=nt;
        randCoeffs(m, 30); randNeighbours(m); syncNnz(m);
        cases.push_back(one(m, SLICE_P, 51));
    }
    // H. qp_delta extremes via residual MBs
    for (int dqp : {-26,-3,-1,0,1,2,25,26}) {
        MbF m = baseMb(); m.type=P_L0; m.part=16; m.cbpL=1; m.cbpC=0; m.qp=std::max(0,std::min(51,26+dqp)); m.lastqp=26; m.qpCtx = dqp<0?1:0;
        randCoeffs(m, 15); randNeighbours(m); syncNnz(m);
        cases.push_back(one(m, SLICE_P, 26));
    }
    // I. Multi-MB sequences (>=4 MBs): terminal + context carry
    for (int seq = 0; seq < 120; seq++) {
        CaseF c; c.slice = seq%2? SLICE_B : SLICE_P; c.qp = (int)(rng()%52); c.model = (int)(rng()%3); c.frame = seq;
        int nmb = 4 + (int)(rng()%5);
        for (int k = 0; k < nmb; k++) {
            MbF m = baseMb(); randNeighbours(m);
            int r = (int)(rng()%10);
            if (c.slice == SLICE_P) {
                if (r==0) m.type=P_SKIP;
                else if (r<4) { m.type=P_L0; m.part = 14+(int)(rng()%3); }
                else if (r<7) { m.type=P_8x8T; for(int i=0;i<4;i++) m.sub[i]=(int)(rng()%4); }
                else { m.type=P_L0; m.part=16; }
            } else {
                if (r==0) m.type=B_SKIP;
                else if (r<2) m.type=B_DIRECT;
                else if (r<5) { m.type = B_L0_L0 + (int)(rng()%9); m.part = 14+(int)(rng()%3); }
                else if (r<8) { m.type=B_8x8T; for(int i=0;i<4;i++) m.sub[i]=(int)(rng()%13); }
                else { m.type=B_DIRECT; }
            }
            m.fref0 = 1+(int)(rng()%4); m.fref1 = 1+(int)(rng()%4);
            m.qp = std::max(0, std::min(51, c.qp + (int)(rng()%9)-4)); m.lastqp = c.qp; m.qpCtx = rng()%2;
            if ((int)(rng()%3)) { m.cbpL=(int)(rng()%16); m.cbpC=(int)(rng()%3); m.bTrans=rng()%2; m.transAllow=rng()%2; randCoeffs(m, 18); randNeighbours(m); syncNnz(m); }
            if (k>0) { m.hasL=1; m.leftType = c.slice==SLICE_B? (int)(rng()%19) : 0; }
            if (k>1) { m.hasT=1; m.topType = c.slice==SLICE_B? (int)(rng()%19) : 0; }
            c.mbs.push_back(m);
        }
        cases.push_back(c);
    }
    catIds = (int)cases.size();
    return cases;
}

// ============================ serialization ==============================
static const int CASE_IN_STRIDE = 64 + 8*512;
static const int OUT_STRIDE = 2560;
static void putMbWords(std::vector<int> &w, int base, const MbF &m) {
    auto P = [&](int off, int v){ w[base+off]=v; };
    P(0,m.type); P(1,m.part); for(int i=0;i<4;i++) P(2+i,m.sub[i]);
    P(6,m.cbpL); P(7,m.cbpC); P(8,m.qp); P(9,m.lastqp); P(10,m.qpCtx); P(11,m.neighSkip);
    P(12,m.hasL); P(13,m.hasT); P(14,m.leftType); P(15,m.topType); P(16,m.cbpLeft); P(17,m.cbpTop);
    P(18,m.neighTrans); P(19,m.bTrans); P(20,m.transAllow);
    for(int l=0;l<2;l++) for(int i=0;i<16;i++){
        P(32+l*16+i,m.refCur[l][i]); P(64+l*16+i,m.refA[l][i]); P(96+l*16+i,m.refB[l][i]);
        P(160+l*16+i,m.dx[l][i]); P(192+l*16+i,m.dy[l][i]); P(224+l*16+i,m.mvdL[l][i]); P(256+l*16+i,m.mvdT[l][i]);
    }
    for(int i=0;i<16;i++){ P(128+i,m.skipA[i]); P(144+i,m.skipB[i]); }
    for(int i=0;i<64;i++){ P(288+i,m.nnzCur[i]); P(352+i,m.nnzL[i]); P(416+i,m.nnzT[i]); }
    P(480,m.fref0); P(481,m.fref1);
}
int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: %s <cabac_syntax.spv>\n", argv[0]); return 2; }
    int dummy; auto cases = buildFixtures(dummy);
    int ncases = (int)cases.size();
    std::printf("fixtures: %d cases\n", ncases);

    // tables buffer
    std::vector<uint32_t> tab;
    for (auto &row : T_RANGE_LPS) for (int v : row) tab.push_back(v);
    for (auto &row : T_TRANSITION) for (int v : row) tab.push_back(v);
    for (int v : T_RENORM) tab.push_back(v);
    for (int v : T_SIG8_FRAME) tab.push_back(v);
    for (int v : T_LAST8) tab.push_back(v);
    while ((int)tab.size() < 704) tab.push_back(0);
    for (int md = 0; md < 3; md++) for (int j = 0; j < 460; j++) { tab.push_back((uint32_t)T_CTXINIT_PB0[md][j][0]); tab.push_back((uint32_t)T_CTXINIT_PB0[md][j][1]); }

    std::vector<uint32_t> inbuf((size_t)ncases * CASE_IN_STRIDE, 0);
    std::vector<uint32_t> coefbuf((size_t)ncases * 8 * 640, 0);
    std::vector<uint32_t> outbuf((size_t)ncases * OUT_STRIDE, 0xdeadbeefu);
    for (int ci = 0; ci < ncases; ci++) {
        auto &c = cases[ci]; int base = ci * CASE_IN_STRIDE;
        inbuf[base+0] = (uint32_t)c.mbs.size(); inbuf[base+1] = (uint32_t)c.slice;
        inbuf[base+2] = (uint32_t)c.qp; inbuf[base+3] = (uint32_t)c.model;
        inbuf[base+4] = (uint32_t)c.frame; inbuf[base+5] = (uint32_t)c.finish;
        std::vector<int> tmp(512);
        for (size_t k = 0; k < c.mbs.size(); k++) {
            std::fill(tmp.begin(), tmp.end(), 0);
            putMbWords(tmp, 0, c.mbs[k]);
            for (int i = 0; i < 512; i++) inbuf[base + 64 + (int)k*512 + i] = (uint32_t)tmp[i];
            for (int i = 0; i < 640; i++) coefbuf[((size_t)ci*8 + k)*640 + i] = (uint32_t)c.mbs[k].coef[i];
        }
    }

    byteexact::Gpu gpu;
    std::vector<std::vector<uint32_t>> buffers{tab, inbuf, coefbuf, outbuf};
    gpu.run(argv[1], buffers, {(uint32_t)ncases}, 1);
    auto &out = buffers[3];

    long fails = 0; long long totalCases = 0;
    for (int ci = 0; ci < ncases; ci++) {
        int effQp = 0; Cabac ref = run_ref(cases[ci], effQp);
        bool ok = true;
        int obase = ci * OUT_STRIDE;
        for (int i = 0; i < 2048 && ok; i++) if (out[obase+i] != ref.buf[i]) { ok=false; std::printf("case %d byte %d: gpu %u ref %u\n", ci, i, out[obase+i], ref.buf[i]); }
        for (int i = 0; i < 460 && ok; i++) if ((int)out[obase+2048+i] != ref.state[i]) { ok=false; std::printf("case %d ctx %d: gpu %u ref %u\n", ci, i, out[obase+2048+i], ref.state[i]); }
        int meta[6] = {(int)ref.i_low, ref.i_range, ref.i_queue, ref.i_bytes_outstanding, ref.pos, effQp};
        const char *names[6] = {"low","range","queue","outstanding","pos","lastQp"};
        for (int i = 0; i < 6 && ok; i++) if ((int)out[obase+2508+i] != meta[i]) { ok=false; std::printf("case %d meta %s: gpu %d ref %d\n", ci, names[i], (int)out[obase+2508+i], meta[i]); }
        totalCases++;
        if (!ok) { fails++; if (fails > 10) break; }
    }
    std::printf("cases=%lld fails=%ld\n", totalCases, fails);
    if (fails) { std::printf("FAIL\n"); return 1; }
    std::printf("PASS %lld cases exact (bytes+ctx+meta)\n", totalCases);
    return 0;
}
