#!/usr/bin/env python3
"""Decimation parity driver (Asuka Wave 4).

Upstream: x264-master/common/quant.c:326-364 decimate_score_internal/15/16
with tables from common/tables.c:373-383. Implemented here directly from
the C (scan-order input). Shader side: tables parsed out of
shaders/transform.glsl and compared to master; the GLSL algorithm in
shaders/residual.comp (decimateScore) is transcribed here and fuzzed
against the upstream implementation over random + structured sequences.
"""
import random, re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

def parse_c_table(path, name):
    text = Path(path).read_text()
    m = re.search(name + r"\s*(?:\[[^\]]*\])*\s*=\s*\{(.*?)\};", text, re.S)
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S).replace(",", " ")
    return [int(x, 0) for x in body.split()]

def parse_glsl_table(name):
    text = (ROOT / "shaders/transform.glsl").read_text()
    m = re.search(name + r"\[\d+\]\s*=\s*int\[\d+\]\((.*?)\);", text, re.S)
    return [int(x) for x in m.group(1).replace(",", " ").split()]

T4_UP = parse_c_table(ROOT / "x264-master/common/tables.c", "x264_decimate_table4")
T8_UP = parse_c_table(ROOT / "x264-master/common/tables.c", "x264_decimate_table8")
T4 = parse_glsl_table("decimateTable4")
T8 = parse_glsl_table("decimateTable8")
fails = 0
if T4 != T4_UP: print("FAIL table4 mismatch"); fails += 1
if T8 != T8_UP: print("FAIL table8 mismatch"); fails += 1

def upstream(seq, skip_dc):
    # seq: scan-order levels[16]; decimate_score15 uses seq[1..], 16 uses seq[0..]
    a = seq[1:] if skip_dc else seq[:]
    table = T4_UP if len(a) <= 16 else T8_UP
    idx = len(a) - 1
    while idx >= 0 and a[idx] == 0: idx -= 1
    score = 0
    while idx >= 0:
        if (a[idx] + 1) % (1 << 32) > 2: return 9
        idx -= 1
        run = 0
        while idx >= 0 and a[idx] == 0: idx -= 1; run += 1
        score += table[run]
    return score

def shader(seq, skip_dc):
    # transcription of shaders/residual.comp decimateScore
    offset = 1 if skip_dc else 0
    maxv = 15 if skip_dc else 16
    idx = maxv - 1
    while idx >= 0 and seq[offset + idx] == 0: idx -= 1
    score = 0
    while idx >= 0:
        if abs(seq[offset + idx]) > 1: return 9
        idx -= 1
        run = 0
        while idx >= 0 and seq[offset + idx] == 0: idx -= 1; run += 1
        score += T4[run]
    return score

rng = random.Random(1234)
cases = 0
for trial in range(200000):
    style = trial % 4
    if style == 0: seq = [rng.choice([-2,-1,0,0,1,2]) for _ in range(16)]
    elif style == 1: seq = [rng.choice([-1,0,1]) for _ in range(16)]
    elif style == 2:
        seq = [0]*16
        for _ in range(rng.randrange(4)): seq[rng.randrange(16)] = rng.choice([-1,1])
    else: seq = [rng.choice([0,0,0,1,-1,3,-5]) for _ in range(16)]
    for skip_dc in (True, False):
        cases += 1
        u, s = upstream(seq, skip_dc), shader(seq, skip_dc)
        if u != s:
            print("FAIL", seq, skip_dc, u, s); fails += 1
            if fails > 5: sys.exit(1)
print(f"cases={cases} fails={fails}")
sys.exit(1 if fails else 0)
