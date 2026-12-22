#!/usr/bin/env python3
"""Matched-preset byte comparison: vk264 vs x264, same preset name + QP.

Baseline (preset defaults on both sides) and constrained-parity attempt
(x264 params forced to vk264's supported subset). Reports sizes, hashes,
first-differing byte, common prefix, and PSNR vs source. Not pass/fail:
this is the divergence baseline for the Hilbert parity port.
"""
import hashlib, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VK = ROOT / "build" / "Release" / "vk264.exe"
X264 = ROOT / "x264-master" / "x264.exe"
SRC = Path(r"D:\Videos\vk264-encode-test\audit-wave26\src120.yuv")
OUT = Path(r"D:\Videos\vk264-encode-test\audit-wave26\parity-matrix")
OUT.mkdir(parents=True, exist_ok=True)
W, H, N, FPS, QP = 720, 1280, 120, 24, 30

def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print("FAILED:", " ".join(cmd), "\n", r.stderr[-2000:])
    return r

def psnr(dec_yuv):
    r = subprocess.run(["ffmpeg", "-hide_banner",
        "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", f"{W}x{H}", "-r", str(FPS), "-i", str(SRC),
        "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", f"{W}x{H}", "-r", str(FPS), "-i", str(dec_yuv),
        "-filter_complex", "[0][1]psnr", "-f", "null", "-"], capture_output=True, text=True)
    for line in r.stderr.splitlines():
        if "PSNR" in line:
            return line.strip().split("] ")[-1]
    return "?"

def decode(h264, tag):
    raw = OUT / f"{tag}.dec.yuv"
    run(["ffmpeg", "-hide_banner", "-v", "error", "-threads", "1", "-y",
         "-i", str(h264), "-f", "rawvideo", str(raw)])
    return raw

def compare(vk_path, x_path):
    a = vk_path.read_bytes(); b = x_path.read_bytes()
    n = min(len(a), len(b))
    first = next((i for i in range(n) if a[i] != b[i]), n if len(a) != len(b) else -1)
    prefix = 0
    while prefix < n and a[prefix] == b[prefix]:
        prefix += 1
    return {
        "vk_bytes": len(a), "x_bytes": len(b),
        "vk_sha": hashlib.sha256(a).hexdigest()[:12],
        "x_sha": hashlib.sha256(b).hexdigest()[:12],
        "equal": a == b, "first_diff": first, "common_prefix": prefix,
    }

print(f"{'preset':10} {'vkB':>8} {'xB':>8} {'equal':>6} {'1stdiff':>9} {'vkPSNR-Y':>9} {'xPSNR-Y':>9}")
for preset in ["fast", "medium", "slow", "veryslow"]:
    vk = OUT / f"vk_{preset}.h264"; x = OUT / f"x264_{preset}.h264"
    run([str(VK), str(SRC), str(vk), str(W), str(H), str(N), str(FPS),
         "--preset", preset, "--qp", str(QP), "--recon", str(OUT / f"vk_{preset}.recon.yuv")])
    run([str(X264), "--preset", preset, "--qp", str(QP), "--input-res", f"{W}x{H}",
         "--fps", str(FPS), "--frames", str(N), "-o", str(x), str(SRC)])
    if not vk.exists() or not x.exists():
        print(preset, "MISSING OUTPUT"); continue
    c = compare(vk, x)
    def ypsnr(tag):
        s = psnr(decode(vk if tag == "vk" else x, f"{tag}_{preset}"))
        # 'PSNR y:41.97 u:...'
        return s.split()[1] if s != "?" else "?"
    print(f"{preset:10} {c['vk_bytes']:8} {c['x_bytes']:8} {str(c['equal']):>6} "
          f"{c['first_diff']:9} {ypsnr('vk'):>9} {ypsnr('x'):>9}  sha vk={c['vk_sha']} x={c['x_sha']}")
print("baseline done")
