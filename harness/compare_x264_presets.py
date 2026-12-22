#!/usr/bin/env python3
"""Portable baseline comparison for Vk264's original four preset names.

This is a divergence report, not a pass/fail parity gate.  For the early
fixed-QP parity profiles and acceptance gates, use ``harness/parity.py``.
All inputs and outputs are explicit; no D: drive or x264-master checkout is
required.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import parity  # noqa: E402
from check import check_reconstruction  # noqa: E402

PRESETS = ("fast", "medium", "slow", "veryslow")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--fps", required=True)
    parser.add_argument("--qp", type=int, default=30)
    parser.add_argument("--gop", type=int)
    parser.add_argument("--presets", nargs="+", choices=PRESETS, default=list(PRESETS))
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--check-recon", action="store_true")
    args = parser.parse_args()
    args.encoder, args.reference, args.input, args.out = (
        path.resolve() for path in (args.encoder, args.reference, args.input, args.out))
    rate = args.fps.split("/")
    args.gop = args.gop or 2 * int(rate[0]) // (int(rate[1]) if len(rate) == 2 else 1)
    args.out.mkdir(parents=True, exist_ok=True)
    rows = []
    for preset in args.presets:
        vk = args.out / f"vk264_{preset}.h264"
        x264 = args.out / f"x264_{preset}.h264"
        recon = args.out / f"vk264_{preset}.recon.yuv"
        vk_command = [args.encoder, args.input, vk, args.width, args.height, args.frames, args.fps,
                      "--preset", preset, "--qp", args.qp, "--gop", args.gop]
        if args.check_recon:
            vk_command += ["--recon", recon]
        parity.run(vk_command, args.out / f"vk264_{preset}.log")
        parity.run([args.reference, "--preset", preset, "--qp", args.qp,
                    "--input-res", f"{args.width}x{args.height}", "--input-csp", "i420",
                    "--fps", args.fps, "--frames", args.frames, "--keyint", args.gop,
                    "--threads", "1", "--no-progress", "-o", x264, args.input],
                   args.out / f"x264_{preset}.log")
        vk_data, x264_data = vk.read_bytes(), x264.read_bytes()
        row = {"preset": preset, "full": parity.compare_streams(vk_data, x264_data),
               "sei_stripped": parity.compare_streams(vk_data, x264_data, strip=True),
               "decode_clean": parity.decode_clean(args.ffmpeg, vk, args.out / f"vk264_{preset}.decode.log")}
        if args.check_recon:
            check_reconstruction(args.ffmpeg, vk, recon, args.width, args.height, args.frames)
            row["reconstruction_equal"] = True
        rows.append(row)
        print(f"{preset}: full={row['full']['equal']} sei_stripped={row['sei_stripped']['equal']} "
              f"first_diff={row['full']['first_byte_difference']} decode={row['decode_clean']}", flush=True)
    (args.out / "baseline.json").write_text(json.dumps(rows, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, ValueError, FileNotFoundError) as error:
        raise SystemExit(str(error))
