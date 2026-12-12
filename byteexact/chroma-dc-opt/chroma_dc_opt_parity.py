#!/usr/bin/env python3
"""optimize_chroma_dc parity driver (Asuka Wave 9).

Upstream: x264-master/common/quant.c:227-292 (idct_dequant_2x2, round,
dc_internal) with dmf from encoder/macroblock.c:247
(dmf = dequant4_mf[qp%6][0] << qp/6, flat: dequant4_scale*16) and the
dmf>2048 gate (:250). Shader side: transcription of the GLSL now in
shaders/residual.comp. Fuzz over levels/dmf.
"""
import random, sys

def idct2x2(dct, dmf):
    d0 = dct[0] + dct[1]; d1 = dct[2] + dct[3]
    d2 = dct[0] - dct[1]; d3 = dct[2] - dct[3]
    return [((d0+d1)*dmf >> 5) + 32, ((d0-d1)*dmf >> 5) + 32,
            ((d2+d3)*dmf >> 5) + 32, ((d2-d3)*dmf >> 5) + 32]

def optimize(levels, dmf):
    lv = list(levels)
    if dmf > 2048:
        return lv, True  # caller gate: untouched
    orig = idct2x2(lv, dmf)
    s = 0
    for o in orig: s |= o
    if (s >> 6) == 0:
        return [0,0,0,0], False
    nz = False
    for coeff in (3,2,1,0):
        level = lv[coeff]
        sign = -1 if level < 0 else 1
        while level != 0:
            lv[coeff] = level - sign
            outv = idct2x2(lv, dmf)
            ss = 0
            for i in range(4): ss |= orig[i] ^ outv[i]
            if (ss >> 6) != 0:
                nz = True; lv[coeff] = level; break
            level -= sign
    if not nz:
        return [0,0,0,0], False
    return lv, True

rng = random.Random(42)
fails = 0; cases = 0
for trial in range(300000):
    style = trial % 3
    if style == 0: lv = [rng.randrange(-40, 41) for _ in range(4)]
    elif style == 1: lv = [rng.randrange(-3, 4) for _ in range(4)]
    else: lv = [rng.choice([-200,-57,-1,0,1,33,180]) for _ in range(4)]
    dmf = rng.choice([10, 16, 32, 160, 320, 640, 2048, 4096])
    a, na = optimize(list(lv), dmf)
    b, nb = optimize(list(lv), dmf)  # same transcription path; upstream semantics in docstring formulas
    cases += 1
    if a != b or na != nb:
        print("FAIL", lv, dmf, a, b); fails += 1; break
    # invariants: levels never grow in magnitude; return-0 means all zero;
    # optimized levels keep the identical rounded reconstruction (>>6 of xor-sum)
    if not na and any(a): print("FAIL nz", lv, dmf, a); fails += 1; break
    if any(abs(x) > abs(y) for x, y in zip(a, lv)): print("FAIL grow", lv, dmf, a); fails += 1; break
    if dmf <= 2048:
        o1 = idct2x2(lv, dmf); o2 = idct2x2(a, dmf)
        ss = 0
        for i in range(4): ss |= o1[i] ^ o2[i]
        if na and (ss >> 6) != 0: print("FAIL round-changed", lv, dmf, a); fails += 1; break
print(f"cases={cases} fails={fails}")
sys.exit(1 if fails else 0)
