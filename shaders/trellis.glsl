// CABAC trellis quantization DP (4x4 AC blocks) — extracted from the
// verified byteexact/rdo-trellis port (byteexact/rdo-trellis/rdo_trellis.comp,
// master: encoder/rdo.c quant_trellis_cabac scalar path). Regenerate:
//   python byteexact/trellis/gen_trellis.py
// Requires: rdcost.glsl (ueSizeTab) included before this file, and
// GL_ARB_gpu_shader_int64. Unary tables are shared (init once per
// workgroup by lane 0 via trellisInitUnary()); DP state is per-invocation.
#extension GL_ARB_gpu_shader_int64 : require

const uint cabac_transition_flat[256] = uint[256](0, 0, 1, 1, 2, 50, 51, 3, 2, 50, 51, 3, 4, 52, 53, 5, 6, 52, 53, 7, 8, 52, 53, 9, 10, 54, 55, 11, 12, 54, 55, 13, 14, 54, 55, 15, 16, 56, 57, 17, 18, 56, 57, 19, 20, 56, 57, 21, 22, 58, 59, 23, 24, 58, 59, 25, 26, 60, 61, 27, 28, 60, 61, 29, 30, 60, 61, 31, 32, 62, 63, 33, 34, 62, 63, 35, 36, 64, 65, 37, 38, 66, 67, 39, 40, 66, 67, 41, 42, 66, 67, 43, 44, 68, 69, 45, 46, 68, 69, 47, 48, 70, 71, 49, 50, 72, 73, 51, 52, 72, 73, 53, 54, 74, 75, 55, 56, 74, 75, 57, 58, 76, 77, 59, 60, 78, 79, 61, 62, 78, 79, 63, 64, 80, 81, 65, 66, 82, 83, 67, 68, 82, 83, 69, 70, 84, 85, 71, 72, 84, 85, 73, 74, 88, 89, 75, 76, 88, 89, 77, 78, 90, 91, 79, 80, 90, 91, 81, 82, 94, 95, 83, 84, 94, 95, 85, 86, 96, 97, 87, 88, 96, 97, 89, 90, 100, 101, 91, 92, 100, 101, 93, 94, 102, 103, 95, 96, 104, 105, 97, 98, 104, 105, 99, 100, 108, 109, 101, 102, 108, 109, 103, 104, 110, 111, 105, 106, 112, 113, 107, 108, 114, 115, 109, 110, 116, 117, 111, 112, 118, 119, 113, 114, 118, 119, 115, 116, 122, 123, 117, 118, 122, 123, 119, 120, 124, 125, 121, 122, 126, 127, 123, 124, 127, 126, 125);
const uint cabac_entropy[128] = uint[128](7, 1469, 8, 1450, 8, 1431, 9, 1411, 9, 1392, 10, 1373, 10, 1354, 11, 1334, 11, 1315, 12, 1296, 12, 1277, 13, 1257, 14, 1238, 14, 1219, 15, 1200, 16, 1180, 17, 1161, 18, 1142, 19, 1123, 20, 1103, 21, 1084, 22, 1065, 23, 1046, 24, 1026, 26, 1007, 27, 988, 28, 969, 30, 949, 32, 930, 33, 911, 35, 892, 37, 872, 39, 853, 41, 834, 44, 815, 46, 795, 49, 776, 51, 757, 54, 738, 58, 718, 61, 699, 64, 680, 68, 661, 72, 641, 76, 622, 81, 603, 86, 584, 91, 564, 96, 545, 102, 526, 109, 507, 115, 487, 123, 468, 131, 449, 139, 430, 148, 410, 158, 391, 169, 372, 180, 353, 193, 334, 207, 314, 222, 295, 238, 276, 256, 256);
const uint dct4_weight2_tab[16] = uint[16](800, 320, 800, 320, 320, 128, 320, 128, 800, 320, 800, 320, 320, 128, 320, 128);

const uint64_t TRELLIS_SCORE_MAX = uint64_t(0xffffffffu) | (uint64_t(0xffffffffu) << 32);
const uint64_t TRELLIS_SCORE_BIAS = (uint64_t(1) << 60);

struct Node { uint64_t score; int level_idx; uint cabac_state[4]; };
struct Level { int next; int abs_level; };

// Per-invocation private state (mirrors C locals in quant_trellis_cabac)
Node nodes_[2][8];
int cur_i; int prev_i;
Level level_tree[2048];
int levels_used_g;
uint level_state_g[16];
uint cabac_state_g[10];     // abs_level_m1 slice (10 contexts)
uint cabac_state_sig_g[64];
uint cabac_state_last_g[64];
shared uint size_unary_g[15][128];
shared uint trans_unary_g[15][128];
int lambda2_g;
uint64_t ssd0_g[2]; uint64_t ssd1_g[2];
uint cost_siglast_g[3];

int SIGNi(int x, int y) { return (x ^ (y >> 31)) - (y >> 31); }
int iabs(int x) { return x < 0 ? -x : x; }
uint entropy_noup(uint state, int b) { return cabac_entropy[state ^ uint(b)]; }
int bs_size_ue_big(uint val) {
    if (val < 255) return int(ueSizeTab[val+1]);
    return int(ueSizeTab[(val+1)>>8]) + 16;
}
// x264_cabac_size_decision2(&ctx,b)
uint size_decision2(inout uint state, int b) {
    uint s = state;
    state = cabac_transition_flat[s*2u + uint(b)];
    return cabac_entropy[s ^ uint(b)];
}
// x264_rdo_init() unary tables, verbatim loop
void init_unary() {
    for (int i_prefix = 0; i_prefix < 15; i_prefix++)
        for (int i_ctx = 0; i_ctx < 128; i_ctx++) {
            int f8_bits = 0; uint ctx = uint(i_ctx);
            for (int i = 1; i < i_prefix; i++) f8_bits += int(size_decision2(ctx, 1));
            if (i_prefix > 0 && i_prefix < 14) f8_bits += int(size_decision2(ctx, 0));
            f8_bits += 1 << 8;
            size_unary_g[i_prefix][i_ctx] = uint(f8_bits);
            trans_unary_g[i_prefix][i_ctx] = ctx;
        }
}

// SET_LEVEL(ndst= nodes_[dsti][dstj], nsrc = nodes_[srci][srcj], l)
void set_level(int dsti, int dstj, int srci, int srcj, int l) {
    level_tree[levels_used_g].next = nodes_[srci][srcj].level_idx;
    level_tree[levels_used_g].abs_level = l;
    nodes_[dsti][dstj].level_idx = levels_used_g;
    levels_used_g++;
}

int trellis_dc_shortcut(int sign_coef, int quant_coef, int unquant_mf, uint coef_weight, int lambda2_c, uint cabac_state_[10], uint cost_sig) {
    uint64_t bscore = TRELLIS_SCORE_MAX;
    int ret = 0;
    int q = iabs(quant_coef);
    for (int abs_level = q-1; abs_level <= q; abs_level++) {
        int unquant_abs_level = (unquant_mf * abs_level + 128) >> 8;
        int d = sign_coef - ((SIGNi(unquant_abs_level, sign_coef) + 8) & ~15);
        uint64_t score = uint64_t(int64_t(d) * int64_t(d)) * uint64_t(coef_weight);
        if (abs_level != 0) {
            uint f8_bits = cost_sig;
            int prefix = min(abs_level - 1, 14);
            f8_bits += entropy_noup(cabac_state_[1], prefix > 0 ? 1 : 0);
            f8_bits += size_unary_g[prefix][cabac_state_[5]];
            if (abs_level >= 15) f8_bits += uint(bs_size_ue_big(uint(abs_level - 15)) << 8);
            score += (uint64_t(f8_bits) * uint64_t(uint(lambda2_c))) >> 4;
        }
        if (score < bscore) { bscore = score; ret = abs_level; } // COPY2_IF_LT
    }
    return SIGNi(ret, sign_coef);
}

// trellis_coef(): returns updated levels_used (also in levels_used_g)
void trellis_coef(int j, int const_level, int abs_level, int prefix, int suffix_cost,
                  int node_ctx, int level1_ctx, int levelgt1_ctx, uint64_t ssd) {
    uint64_t score = nodes_[prev_i][j].score + ssd;
    uint f8_bits = cost_siglast_g[j != 0 ? 1 : 2];
    uint level1_state = (j >= 3) ? nodes_[prev_i][j].cabac_state[level1_ctx>>2] : level_state_g[level1_ctx];
    f8_bits += cabac_entropy[level1_state ^ uint(const_level > 1 ? 1 : 0)];
    uint levelgt1_state = 0u;
    if (const_level > 1) {
        levelgt1_state = j >= 6 ? nodes_[prev_i][j].cabac_state[levelgt1_ctx-6] : level_state_g[levelgt1_ctx];
        f8_bits += size_unary_g[prefix][levelgt1_state] + uint(suffix_cost);
    } else f8_bits += 1u << 8;
    score += (uint64_t(f8_bits) * uint64_t(uint(lambda2_g))) >> 4;
    if (score < nodes_[cur_i][node_ctx].score) {
        nodes_[cur_i][node_ctx].score = score;
        if (j == 2 || (j <= 3 && node_ctx == 4)) {
            for (int t = 0; t < 4; t++) nodes_[cur_i][node_ctx].cabac_state[t] = level_state_g[12+t];
        } else if (j >= 3) {
            for (int t = 0; t < 4; t++) nodes_[cur_i][node_ctx].cabac_state[t] = nodes_[prev_i][j].cabac_state[t];
        }
        if (j >= 3)
            nodes_[cur_i][node_ctx].cabac_state[level1_ctx>>2] = cabac_transition_flat[level1_state*2u + uint(const_level > 1 ? 1 : 0)];
        if (const_level > 1 && node_ctx == 7)
            nodes_[cur_i][node_ctx].cabac_state[levelgt1_ctx-6] = trans_unary_g[prefix][levelgt1_state];
        nodes_[cur_i][node_ctx].level_idx = nodes_[prev_i][j].level_idx;
        set_level(cur_i, node_ctx, prev_i, j, abs_level);
    }
}
// COEF macro: if (!j || prev[j] valid) trellis_coef(...); else if (!ctx_hi) return
// returns false if the enclosing C function would return early
bool coef_call(int ctx_hi, int j, int const_level, int abs_level, int prefix, int suffix_cost,
               int node_ctx, int level1_ctx, int levelgt1_ctx, uint64_t ssd) {
    if (j == 0 || int64_t(nodes_[prev_i][j].score) >= 0) {
        trellis_coef(j, const_level, abs_level, prefix, suffix_cost, node_ctx, level1_ctx, levelgt1_ctx, ssd);
        return true;
    }
    return ctx_hi != 0; // !ctx_hi -> early return from caller
}

void trellis_coef0_0(uint64_t ssd0v) {
    nodes_[cur_i][0].score = nodes_[prev_i][0].score + ssd0v;
    nodes_[cur_i][0].level_idx = nodes_[prev_i][0].level_idx;
    for (int j = 1; j < 4 && int64_t(nodes_[prev_i][j].score) >= 0; j++) {
        nodes_[cur_i][j].score = nodes_[prev_i][j].score;
        if (j >= 3) for (int t = 0; t < 4; t++) nodes_[cur_i][j].cabac_state[t] = nodes_[prev_i][j].cabac_state[t];
        set_level(cur_i, j, prev_i, j, 0);
    }
}
void trellis_coef0_1(uint64_t ssd0v) {
    for (int j = 1; j < 8; j++)
        if (int64_t(nodes_[prev_i][j].score) >= 0) {
            nodes_[cur_i][j].score = nodes_[prev_i][j].score;
            if (j >= 3) for (int t = 0; t < 4; t++) nodes_[cur_i][j].cabac_state[t] = nodes_[prev_i][j].cabac_state[t];
            set_level(cur_i, j, prev_i, j, 0);
        }
}
void trellis_coef1(int ctx_hi, uint64_t s0, uint64_t s1) {
    int abs_level = 1, prefix = 1, suffix_cost = 0;
    if (ctx_hi == 0) {
        if (!coef_call(0, 0, 1, abs_level, prefix, suffix_cost, 1, 1, 0, s0)) return;
        if (!coef_call(0, 1, 1, abs_level, prefix, suffix_cost, 2, 2, 0, s1)) return;
        if (!coef_call(0, 2, 1, abs_level, prefix, suffix_cost, 3, 3, 0, s1)) return;
        if (!coef_call(0, 3, 1, abs_level, prefix, suffix_cost, 3, 4, 0, s1)) return;
    } else {
        if (!coef_call(1, 1, 1, abs_level, prefix, suffix_cost, 2, 2, 0, s1)) return;
        if (!coef_call(1, 2, 1, abs_level, prefix, suffix_cost, 3, 3, 0, s1)) return;
        if (!coef_call(1, 3, 1, abs_level, prefix, suffix_cost, 3, 4, 0, s1)) return;
        if (!coef_call(1, 4, 1, abs_level, prefix, suffix_cost, 4, 0, 0, s1)) return;
        if (!coef_call(1, 5, 1, abs_level, prefix, suffix_cost, 5, 0, 0, s1)) return;
        if (!coef_call(1, 6, 1, abs_level, prefix, suffix_cost, 6, 0, 0, s1)) return;
        if (!coef_call(1, 7, 1, abs_level, prefix, suffix_cost, 7, 0, 0, s1)) return;
    }
}
void trellis_coefn(int ctx_hi, int abs_level, uint64_t s0, uint64_t s1, int levelgt1_ctx) {
    int prefix = min(abs_level-1, 14);
    int suffix_cost = abs_level >= 15 ? (bs_size_ue_big(uint(abs_level - 15)) << 8) : 0;
    if (ctx_hi == 0) {
        if (!coef_call(0, 0, 2, abs_level, prefix, suffix_cost, 4, 1, 5, s0)) return;
        if (!coef_call(0, 1, 2, abs_level, prefix, suffix_cost, 4, 2, 5, s1)) return;
        if (!coef_call(0, 2, 2, abs_level, prefix, suffix_cost, 4, 3, 5, s1)) return;
        if (!coef_call(0, 3, 2, abs_level, prefix, suffix_cost, 4, 4, 5, s1)) return;
    } else {
        if (!coef_call(1, 1, 2, abs_level, prefix, suffix_cost, 4, 2, 5, s1)) return;
        if (!coef_call(1, 2, 2, abs_level, prefix, suffix_cost, 4, 3, 5, s1)) return;
        if (!coef_call(1, 3, 2, abs_level, prefix, suffix_cost, 4, 4, 5, s1)) return;
        if (!coef_call(1, 4, 2, abs_level, prefix, suffix_cost, 5, 0, 6, s1)) return;
        if (!coef_call(1, 5, 2, abs_level, prefix, suffix_cost, 6, 0, 7, s1)) return;
        if (!coef_call(1, 6, 2, abs_level, prefix, suffix_cost, 7, 0, 8, s1)) return;
        if (!coef_call(1, 7, 2, abs_level, prefix, suffix_cost, 7, 0, levelgt1_ctx, s1)) return;
    }
}

// QUANT_ONE from common/quant.c (uint32 wraparound product)

// QUANT_ONE from common/quant.c (uint32 wraparound product)
int quant_one(int coef, uint mf, uint bias) {
    if (coef > 0) {
        uint64_t prod = uint64_t(bias + uint(coef)) * uint64_t(mf);
        return int(uint(prod & 0xffffffffu) >> 16);
    } else {
        uint64_t prod = uint64_t(bias + uint(-coef)) * uint64_t(mf);
        return -int(uint(prod & 0xffffffffu) >> 16);
    }
}

// quant_trellis_cabac specialised to 4x4 AC (see byteexact/rdo-trellis
// main() for the general form). Arrays are in spec raster order:
//   dctR[16]  inout: DCT coefficients in, trellis levels out
//   mfR/bias0R/unquantR[16]: quant4_mf / quant4_bias0 / unquant4_mf rows
// sigSt/lastSt: initial CABAC states for scan positions 0..15 (sig/last
// slices for this block category); absSt: coeff_abs_level_m1 slice [0..9].
void trellisQuantize44(inout int dctR[16], uint mfR[16], uint bias0R[16], int unquantR[16],
                       int lambda2, int b_ac, uint sigSt[16], uint lastSt[16], uint absSt[10]) {
    lambda2_g = lambda2;
    const uint zigzag[16] = uint[16](0,4,1,2,5,8,12,9,6,3,7,10,13,14,11,15);
    int orig_coefs[16];
    int quant_coefs[16];
    int out_dct[16];
    for (int t = 0; t < 16; t++) { orig_coefs[t] = dctR[t]; out_dct[t] = 0; }
    int nzq = 0;
    for (int t = 0; t < 16; t++) {
        out_dct[t] = quant_one(orig_coefs[t], mfR[t], bias0R[t]);
        nzq |= out_dct[t];
    }
    if (nzq == 0) {
        for (int t = 0; t < 16; t++) dctR[t] = out_dct[t];
        return;
    }
    for (int t = 0; t < 16; t++) quant_coefs[t] = out_dct[zigzag[t]];
    for (int t = 0; t < 64; t++) { cabac_state_sig_g[t] = 0u; cabac_state_last_g[t] = 0u; }
    for (int t = 0; t < 16; t++) {
        cabac_state_sig_g[t] = sigSt[t];
        cabac_state_last_g[t] = lastSt[t];
    }
    for (int t = 0; t < 16; t++) level_state_g[t] = 0u;
    for (int t = 0; t < 10; t++) { cabac_state_g[t] = absSt[t]; level_state_g[t] = absSt[t]; }
    level_state_g[12] = cabac_state_g[0]; level_state_g[13] = cabac_state_g[4];
    level_state_g[14] = cabac_state_g[8]; level_state_g[15] = cabac_state_g[9];

    int last_nnz = b_ac - 1;
    for (int t = 15; t >= b_ac; t--) if (quant_coefs[t] != 0) { last_nnz = t; break; }
    const int levelgt1_ctx = 9;
    if (last_nnz == 0) {
        uint cost_sig = entropy_noup(cabac_state_sig_g[0], 1) + entropy_noup(cabac_state_last_g[0], 1);
        uint w2 = dct4_weight2_tab[zigzag[0]];
        out_dct[0] = trellis_dc_shortcut(orig_coefs[0], quant_coefs[0], unquantR[0], w2, lambda2, cabac_state_g, cost_sig);
        for (int t = 0; t < 16; t++) dctR[t] = out_dct[t];
        return;
    }
    for (int a = 0; a < 2; a++) for (int b = 0; b < 8; b++) {
        nodes_[a][b].score = 0u; nodes_[a][b].level_idx = 0;
        for (int t = 0; t < 4; t++) nodes_[a][b].cabac_state[t] = 0u;
    }
    level_tree[0].abs_level = 0; level_tree[0].next = 0;
    levels_used_g = 1;
    cur_i = 0; prev_i = 1;
    for (int j = 1; j < 8; j++) nodes_[cur_i][j].score = TRELLIS_SCORE_MAX;
    nodes_[cur_i][0].score = TRELLIS_SCORE_BIAS;
    nodes_[cur_i][0].level_idx = 0;

    int i = last_nnz;
    bool done = false;
    bool goto_hi = false;
    for (int ph = 0; ph < 2 && !done; ph++) {
        int ctx_hi = ph;
        if (ph == 1 && goto_hi) i--; // upstream goto next1 skips reprocessing this coef
        goto_hi = false;
        for (; i >= b_ac; i--) {
            if (quant_coefs[i] == 0) {
                if (ctx_hi == 0) {
                    uint64_t cost_sig0 = uint64_t(entropy_noup(cabac_state_sig_g[i], 0)) * uint64_t(uint(lambda2)) >> 4;
                    nodes_[cur_i][0].score -= cost_sig0;
                }
                int jmax = ctx_hi != 0 ? 8 : 4;
                for (int j = 1; j < jmax; j++) set_level(cur_i, j, cur_i, j, 0);
                continue;
            }
            int sign_coef = orig_coefs[int(zigzag[i])];
            int abs_coef = iabs(sign_coef);
            int q = iabs(quant_coefs[i]);
            int tmp = cur_i; cur_i = prev_i; prev_i = tmp;
            for (int j = ctx_hi; j < 8; j++) nodes_[cur_i][j].score = TRELLIS_SCORE_MAX;
            if (i < 15 || ctx_hi != 0) {
                cost_siglast_g[0] = entropy_noup(cabac_state_sig_g[i], 0);
                uint cost_sig1 = entropy_noup(cabac_state_sig_g[i], 1);
                cost_siglast_g[1] = entropy_noup(cabac_state_last_g[i], 0) + cost_sig1;
                if (ctx_hi == 0) cost_siglast_g[2] = entropy_noup(cabac_state_last_g[i], 1) + cost_sig1;
            } else { cost_siglast_g[0] = cost_siglast_g[1] = cost_siglast_g[2] = 0u; }

            for (int k = 0; k < 2; k++) {
                int abs_level = q - 1 + k;
                int uqt = unquantR[zigzag[i]];
                int unquant_abs_level = (uqt * abs_level + 128) >> 8;
                int d = abs_coef - unquant_abs_level;
                uint w2 = dct4_weight2_tab[zigzag[i]];
                ssd1_g[k] = uint64_t(int64_t(d) * int64_t(d) * int64_t(w2));
                ssd0_g[k] = ssd1_g[k];
                if (i == 0 && ctx_hi == 0) {
                    d = sign_coef - ((SIGNi(unquant_abs_level, sign_coef) + 8) & ~15);
                    ssd0_g[k] = uint64_t(int64_t(d) * int64_t(d) * int64_t(w2));
                }
            }
            if (q == 1) {
                ssd1_g[0] += (uint64_t(cost_siglast_g[0]) * uint64_t(uint(lambda2))) >> 4;
                if (ctx_hi == 0) {
                    trellis_coef0_0(ssd0_g[0] - ssd1_g[0]);
                    trellis_coef1(0, ssd0_g[1] - ssd1_g[0], ssd1_g[1] - ssd1_g[0]);
                } else {
                    trellis_coef0_1(ssd0_g[0] - ssd1_g[0]);
                    trellis_coef1(1, ssd0_g[1] - ssd1_g[0], ssd1_g[1] - ssd1_g[0]);
                }
            } else if (q == 2) {
                trellis_coef1(ctx_hi, ssd0_g[0], ssd1_g[0]);
                trellis_coefn(ctx_hi, q, ssd0_g[1], ssd1_g[1], levelgt1_ctx);
                if (ctx_hi == 0) { goto_hi = true; break; }
            } else {
                trellis_coefn(ctx_hi, q - 1, ssd0_g[0], ssd1_g[0], levelgt1_ctx);
                trellis_coefn(ctx_hi, q, ssd0_g[1], ssd1_g[1], levelgt1_ctx);
                if (ctx_hi == 0) { goto_hi = true; break; }
            }
        }
        int bnode = ctx_hi;
        int jend = ctx_hi != 0 ? 8 : 4;
        for (int j = ctx_hi + 1; j < jend; j++)
            if (nodes_[cur_i][j].score < nodes_[cur_i][bnode].score) bnode = j;
        if (ph == 0 && !goto_hi) {
            if (bnode == 0) {
                for (int t = 0; t < 16; t++) out_dct[t] = 0;
                done = true; break;
            }
            int level = nodes_[cur_i][bnode].level_idx;
            for (int t = b_ac; t <= last_nnz; t++) {
                out_dct[int(zigzag[t])] = SIGNi(level_tree[level].abs_level, out_dct[int(zigzag[t])]);
                level = level_tree[level].next;
            }
            done = true; break;
        }
        if (ph == 1) {
            int level = nodes_[cur_i][bnode].level_idx;
            for (int t = b_ac; t <= last_nnz; t++) {
                out_dct[int(zigzag[t])] = SIGNi(level_tree[level].abs_level, out_dct[int(zigzag[t])]);
                level = level_tree[level].next;
            }
            done = true; break;
        }
    }
    for (int t = 0; t < 16; t++) dctR[t] = out_dct[t];
}

void trellisInitUnaryShared() { init_unary(); }

// Forward CABAC residual bit-cost simulation (f8 units), mirroring
// cabacResidualBlock bin order (master encoder/cabac.c:665-748) with
// slice-initial context states supplied by the caller. Used only as an
// RD decision estimate in residual.comp (not bitstream-exact CABAC).
int cabacBlockBitsF8(int seq[16], int cat, int first, uint sigSt[16], uint lastSt[16], uint lvlSt[10]) {
    const int lvl1Ctx[8] = int[8](1,2,3,4,0,0,0,0);
    const int gt1Ctx[8] = int[8](5,5,5,5,6,7,8,9);
    const int trans0[8] = int[8](1,2,3,3,4,5,6,7);
    const int trans1[8] = int[8](4,4,4,4,5,6,7,7);
    int countM1 = cat == 3 ? 3 : (cat == 2 ? 15 : 14);
    int last = -1;
    for (int i = first; i < 16; ++i) if (seq[i] != 0) last = i;
    // No early return: an all-zero block still codes sig bins up to
    // countM1 plus the implicit coefficient's level/sign bins.
    uint sigS[16]; uint lastS[16]; uint lvlS[10];
    for (int i = 0; i < 16; ++i) { sigS[i] = sigSt[i]; lastS[i] = lastSt[i]; }
    for (int i = 0; i < 10; ++i) lvlS[i] = lvlSt[i];
    int total = 0;
    int coeffs[16];
    int coeffIdx = -1;
    for (int i = 0;; ++i) {
        int idx = first + i;
        int value = seq[idx];
        if (value != 0) {
            coeffs[++coeffIdx] = value;
            total += int(size_decision2(sigS[i], 1));
            if (idx == last) { total += int(size_decision2(lastS[i], 1)); break; }
            total += int(size_decision2(lastS[i], 0));
        } else {
            total += int(size_decision2(sigS[i], 0));
        }
        if (i + 1 == countM1) {
            coeffs[++coeffIdx] = seq[first + countM1];
            break;
        }
    }
    int node = 0;
    for (int i = coeffIdx; i >= 0; --i) {
        int value = coeffs[i];
        int magnitude = abs(value);
        int ctx = lvl1Ctx[node];
        if (magnitude > 1) {
            total += int(size_decision2(lvlS[ctx], 1));
            int gctx = gt1Ctx[node];
            for (int k = min(magnitude, 15) - 2; k > 0; --k)
                total += int(size_decision2(lvlS[gctx], 1));
            if (magnitude < 15) {
                total += int(size_decision2(lvlS[gctx], 0));
            } else {
                int v = magnitude - 15;
                int ebits = 2 * findMSB(uint(v + 1)) + 1;
                total += ebits << 8;
            }
            node = trans1[node];
        } else {
            total += int(size_decision2(lvlS[ctx], 0));
            node = trans0[node];
        }
        total += 256; // sign bypass
    }
    return total;
}

