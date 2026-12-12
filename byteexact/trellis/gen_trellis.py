#!/usr/bin/env python3
"""Generate shaders/trellis.glsl from the verified byteexact/rdo-trellis port.

Extracts the DP core (tables + functions) from
byteexact/rdo-trellis/rdo_trellis.comp lines 38-219 verbatim, drops the
8x8/422-only tables, routes bs_size_ue_big through rdcost.glsl's
ueSizeTab, makes the unary tables shared (computed once per workgroup),
and appends trellisQuantize44(): the verified main()'s quant_trellis_cabac
scalar path specialised to 4x4 AC blocks (dc=0, num_coefs=16,
b_interlaced=0).

Also regenerates the trellis lambda2 table into shaders/rdcost.glsl is
NOT done here (see ../rdo-costs/gen_rdcost.py); this script only emits
trellis.glsl.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "byteexact" / "rdo-trellis" / "rdo_trellis.comp"
OUT = ROOT / "shaders" / "trellis.glsl"

lines = SRC.read_text().splitlines()

def find(prefix):
    for i, l in enumerate(lines):
        if l.startswith(prefix):
            return i
    raise SystemExit(f"not found: {prefix}")

# Tables: cabac_transition_flat (line with that name), cabac_entropy, dct4_weight2_tab
tables = []
for name in ("const uint cabac_transition_flat", "const uint cabac_entropy", "const uint dct4_weight2_tab"):
    tables.append(lines[find(name)])

# DP globals + functions: lines from "struct Node" to just before "void store_out"
start = find("struct Node")
end = find("void store_out")
body = lines[start:end]

out = []
out.append("// CABAC trellis quantization DP (4x4 AC blocks) — extracted from the")
out.append("// verified byteexact/rdo-trellis port (byteexact/rdo-trellis/rdo_trellis.comp,")
out.append("// master: encoder/rdo.c quant_trellis_cabac scalar path). Regenerate:")
out.append("//   python byteexact/trellis/gen_trellis.py")
out.append("// Requires: rdcost.glsl (ueSizeTab) included before this file, and")
out.append("// GL_ARB_gpu_shader_int64. Unary tables are shared (init once per")
out.append("// workgroup by lane 0 via trellisInitUnary()); DP state is per-invocation.")
out.append("#extension GL_ARB_gpu_shader_int64 : require")
out.append("")
out.extend(tables)
out.append("")
out.append("const uint64_t TRELLIS_SCORE_MAX = uint64_t(0xffffffffu) | (uint64_t(0xffffffffu) << 32);")
out.append("const uint64_t TRELLIS_SCORE_BIAS = (uint64_t(1) << 60);")
out.append("")
# Latent bug fix vs the verified port: upstream COEF macro passes
# j?ssd1:ssd0 (rdo.c:571-572), so ctx_hi=0 calls for j=1,2 must use s1,
# not s0. The verified port used s0 (only matters at i==0 where the DC
# special rounding makes ssd0 != ssd1; its fixtures did not flip).
SSD_FIXES = [
    "coef_call(0, 1, 1, abs_level, prefix, suffix_cost, 2, 2, 0, s0)",
    "coef_call(0, 2, 1, abs_level, prefix, suffix_cost, 3, 3, 0, s0)",
    "coef_call(0, 1, 2, abs_level, prefix, suffix_cost, 4, 2, 5, s0)",
    "coef_call(0, 2, 2, abs_level, prefix, suffix_cost, 4, 3, 5, s0)",
]
for line in body:
    if line.startswith("uint size_unary_g"):
        out.append("shared uint size_unary_g[15][128];")
    elif line.startswith("uint trans_unary_g"):
        out.append("shared uint trans_unary_g[15][128];")
    elif "ue_size_tab" in line:
        out.append(line.replace("ue_size_tab", "ueSizeTab"))
    else:
        for old in SSD_FIXES:
            if old in line:
                line = line.replace(old, old[:-3] + "s1)")
        out.append(line)

out.append(r'''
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
''')
OUT.write_text("\n".join(out) + "\n")
print(f"wrote {OUT} ({len(out)} lines)")
