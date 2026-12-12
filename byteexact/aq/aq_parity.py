#!/usr/bin/env python3
"""AQ mode-1 parity driver (Asuka Wave 6).

Upstream: encoder/ratecontrol.c:225-302 ac_energy_mb, :392-396 VARIANCE
offset (strength=aq_strength*1.0397, aq_strength=1), :1754-1767 mb_qp
clip((qp+offset)+0.5); common/base.h:226-230 x264_log2 LUT.
Shader side: energy integer formula + x264Log2 in shaders/residual.comp
and shaders/rdcost.glsl (tables parsed from the generated GLSL here).
Float ops emulated in float32 (struct round-trip per op). Intra MBs are
not AQ-offset in our pipeline (documented divergence); this driver
covers the inter path formula only.
"""
import random, re, struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

def f32(x): return struct.unpack("f", struct.pack("f", x))[0]

def parse_floats(path, name):
    text = Path(path).read_text()
    m = re.search(name + r"\s*(?:\[[^\]]*\])*\s*=\s*\{(.*?)\};", text, re.S)
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S).replace(",", " ")
    return [float(x) for x in body.split()]

def parse_glsl_floats(name):
    text = (ROOT / "shaders/rdcost.glsl").read_text()
    m = re.search(name + r"\[\d+\]\s*=\s*\w+\[\d+\]\((.*?)\);", text, re.S)
    return [float(x) for x in m.group(1).replace(",", " ").split()]

LUT_UP = parse_floats(ROOT / "x264-master/common/tables.c", "x264_log2_lut")
LUT_GL = parse_glsl_floats("log2Lut")
LZ_UP = [31,30,29,28,27,26,25,24,23,22,21,20,19,18,17,16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0]
fails = 0
if LUT_UP != LUT_GL:
    print("FAIL log2 lut mismatch"); fails += 1

def x264_log2(x, lut, lzlut):
    lz = 32 - x.bit_length()
    return f32(f32(lut[(x << lz >> 24) & 0x7f]) + f32(lzlut[lz]))

def energy_of(blocks):
    # blocks: (sum, ssd, is_luma) aggregated per plane
    e = 0
    for s, ssd, is_luma in blocks:
        if is_luma:
            e += ssd - ((s * s) >> 8)
        else:
            e += ssd - ((s * s) >> 6)
    return e

def shader_energy(luma_sum, luma_ssd, chroma):
    a, b = luma_sum >> 8, luma_sum & 255
    e = luma_ssd - (a * a * 256 + 2 * a * b + ((b * b) >> 8))
    for s, ssd in chroma:
        e += ssd - ((s * s) >> 6)
    return e

def adaptive_qp(qp, energy, lut):
    off = f32(f32(1.0397) * f32(f32(x264_log2(max(energy, 1), lut, LZ_UP)) - f32(14.427)))
    v = int(f32(f32(float(qp) + off) + f32(0.5)))  # trunc toward zero
    return max(0, min(51, v))

rng = random.Random(777)
cases = 0
for trial in range(60000):
    # random luma 16x16 + chroma 8x8x2 blocks, varied structure
    style = trial % 3
    def px():
        if style == 0: return rng.randrange(256)
        if style == 1: return 128 + rng.randrange(-8, 9)
        return rng.choice([0, 16, 128, 240, 255])
    lsum = lssd = 0
    for _ in range(256):
        v = px(); lsum += v; lssd += v * v
    chroma = []
    for _ in range(2):
        s = ss = 0
        for _ in range(64):
            v = px(); s += v; ss += v * v
        chroma.append((s, ss))
    e_up = energy_of([(lsum, lssd, True)] + [(s, ss, False) for s, ss in chroma])
    e_sh = shader_energy(lsum, lssd, chroma)
    if e_up != e_sh:
        print("FAIL energy", e_up, e_sh); fails += 1; break
    for qp in (0, 14, 30, 51):
        cases += 1
        up = adaptive_qp(qp, e_up, LUT_UP)
        sh = adaptive_qp(qp, e_sh, LUT_GL)
        if up != sh:
            print("FAIL qp", qp, "energy", e_up, up, sh); fails += 1
    if fails > 5: break
print(f"cases={cases} fails={fails}")
sys.exit(1 if fails else 0)
