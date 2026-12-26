#!/usr/bin/env python3
"""Pinned x264 core-164 golden checks for the raster parity scheduler.

The fixtures are generated deterministically, so CI does not need the reference
executable or external media. Expected streams were produced with the vendored
core-164 options used by harness/parity.py: QP 22, GOP 4, one thread, no B,
scene-cut, AQ, weighted prediction, 8x8 DCT or deblocking. The veryfast cases
also pin partitioned P analysis and level-dependent MV ranges at levels 1.1
and 3.0.
"""
from __future__ import annotations

import argparse
import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check import check_reconstruction, make_source, verify_stream  # noqa: E402
from parity import decode_clean, run  # noqa: E402

WIDTH, HEIGHT, FRAMES, FPS, QP, GOP = 194, 130, 6, "24", "22", "4"
LEVEL30_CONFIG = (640, 360, 6, "30", "22", "4")
EXPECTED = {
    ("ultrafast", "cavlc"): (41445, "2c7012ed33e8348f0abf644ea737a7c7756bb641210b6733ed082fcf0e8a8264"),
    ("ultrafast", "cabac"): (29387, "4a21d2a48e5d772b969cacc5a35ebdaffb33bd36eb1731c9af74a04bb40da853"),
    ("superfast", "cavlc"): (38725, "b1725d633f2b5303f8ee32df7e7b2059441c07b1b19c422b5188616d31298934"),
    ("superfast", "cabac"): (29414, "8a343f24dd23cefff4065177fbd1ada42f05f74c896629925d6ac4fc36c3b362"),
    ("veryfast", "cavlc"): (36340, "b2c95dcbd21c52ca4f2b747287816f65afabdb62a89f0d08a3087bfb32fcc26d"),
    ("veryfast", "cabac"): (25363, "3904537c2f066d78f782ee9f92653baa6ec22aa827e8b22404ac7cad69c025b5"),
}
LEVEL30_EXPECTED = {
    ("veryfast", "cavlc"): (313260, "a6c7e960e3626780f437a0ac39e8cd992954b7eca5bb31df864ce4ba673250a7"),
    ("veryfast", "cabac"): (211413, "bd622e053080e440b15669a3e6f57a29a71dc11abc971e01b8c0d29752cb863e"),
}


def encoder_command(args, source: Path, stream: Path, preset: str, entropy: str,
                    recon: Path | None = None, width=WIDTH, height=HEIGHT,
                    frames=FRAMES, fps=FPS, qp=QP, gop=GOP):
    command = [args.encoder, source, stream, width, height, frames, fps,
               "--preset", "fast", "--ref", "1", "--deblock", "0", "--subpel", "0",
               "--parity", "1", "--qp", qp, "--gop", gop,
               "--cabac", "1" if entropy == "cabac" else "0"]
    if preset == "superfast":
        command += ["--intra46", "1", "--psubme", "1"]
    if preset == "veryfast":
        command += ["--parity-default", "1", "--intra46", "1", "--psubme", "2",
                    "--partitions", "1", "--p-slice-rows", "2"]
    if recon is not None:
        command += ["--recon", recon]
    return command


def run_case(args, root: Path, source: Path, config, preset: str, entropy: str,
             expected):
    width, height, frames, fps, qp, gop = config
    expected_size, expected_sha = expected
    suffix = "" if config == (WIDTH, HEIGHT, FRAMES, FPS, QP, GOP) else f"_{width}x{height}_{fps}fps"
    stem = f"{preset}_{entropy}{suffix}"
    stream = root / f"vk264_{stem}.h264"
    recon = root / f"vk264_{stem}.recon.yuv"
    command = dict(width=width, height=height, frames=frames, fps=fps, qp=qp, gop=gop)
    run(encoder_command(args, source, stream, preset, entropy, recon, **command),
        root / f"vk264_{stem}.log")
    data = stream.read_bytes()
    actual_sha = hashlib.sha256(data).hexdigest()
    if len(data) != expected_size or actual_sha != expected_sha:
        raise ValueError(f"{stem}: pinned golden mismatch: {len(data)} bytes {actual_sha}; "
                         f"expected {expected_size} bytes {expected_sha}")
    verify_stream(args.ffprobe, stream, width, height, frames)
    if not decode_clean(args.ffmpeg, stream, root / f"vk264_{stem}.decode.log"):
        raise ValueError(f"{stem}: FFmpeg decode was not clean")
    check_reconstruction(args.ffmpeg, stream, recon, width, height, frames)
    repeat = root / f"vk264_{stem}.repeat.h264"
    run(encoder_command(args, source, repeat, preset, entropy, **command),
        root / f"vk264_{stem}.repeat.log")
    if repeat.read_bytes() != data:
        raise ValueError(f"{stem}: repeated encode differs")
    print(f"{stem}: pinned golden, decode, reconstruction and repeat passed", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", required=True, type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--out", type=Path, help="Keep generated fixture and streams")
    args = parser.parse_args()
    args.encoder = args.encoder.resolve()
    with tempfile.TemporaryDirectory() as temporary:
        root = args.out.resolve() if args.out else Path(temporary)
        root.mkdir(parents=True, exist_ok=True)
        source = root / "input.yuv"
        make_source(source, WIDTH, HEIGHT, FRAMES, "motion")
        base_config = (WIDTH, HEIGHT, FRAMES, FPS, QP, GOP)
        for (preset, entropy), expected in EXPECTED.items():
            run_case(args, root, source, base_config, preset, entropy, expected)
        level30_source = root / "input-level30.yuv"
        make_source(level30_source, *LEVEL30_CONFIG[:3], "motion")
        for (preset, entropy), expected in LEVEL30_EXPECTED.items():
            run_case(args, root, level30_source, LEVEL30_CONFIG, preset, entropy, expected)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error))
