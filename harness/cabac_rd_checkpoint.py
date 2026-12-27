#!/usr/bin/env python3
"""Constrained six-frame CABAC RD and determinism checkpoint.

This is not a full-preset parity claim. It pins the verified subme=7,
fixed-QP, three-reference CABAC stream (including its x264 settings SEI)
while checking both schedulers, decoding, and reconstruction.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from check import check_reconstruction, make_source, verify_stream  # noqa: E402

WIDTH, HEIGHT, FRAMES = 194, 130, 6
EXPECTED_BYTES = 25233
EXPECTED_SHA256 = "89ea41407f34455a51384d689bf4f17cc082f52df0f4816413fa7dd29c3794ee"


def encode(encoder: Path, source: Path, stream: Path, recon: Path | None,
           serial: bool) -> None:
    command = [encoder, source, stream, WIDTH, HEIGHT, FRAMES, 24,
               "--preset", "fast", "--ref", 3, "--deblock", 0,
               "--subpel", 0, "--partitions", 0, "--parity", 1,
               "--intra46", 1, "--psubme", 7, "--cabac", 1,
               "--qp", 22, "--gop", 4, "--p-slice-rows", 2]
    if recon is not None:
        command += ["--recon", recon]
    env = os.environ.copy()
    if serial:
        env["VK264_PARITY_SERIAL"] = "1"
    else:
        env.pop("VK264_PARITY_SERIAL", None)
    subprocess.run([str(value) for value in command], check=True,
                   capture_output=True, env=env)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", required=True, type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    args.encoder = args.encoder.resolve()
    with tempfile.TemporaryDirectory() as temporary:
        root = args.out.resolve() if args.out else Path(temporary)
        root.mkdir(parents=True, exist_ok=True)
        source = root / "input.yuv"
        make_source(source, WIDTH, HEIGHT, FRAMES, "motion")
        serial = root / "serial.h264"
        repeat = root / "repeat.h264"
        wave = root / "wave.h264"
        serial_recon = root / "serial-recon.yuv"
        wave_recon = root / "wave-recon.yuv"
        encode(args.encoder, source, serial, serial_recon, True)
        encode(args.encoder, source, repeat, None, True)
        encode(args.encoder, source, wave, wave_recon, False)
        for stream, recon in ((serial, serial_recon), (wave, wave_recon)):
            verify_stream(args.ffprobe, stream, WIDTH, HEIGHT, FRAMES)
            check_reconstruction(args.ffmpeg, stream, recon, WIDTH, HEIGHT, FRAMES)
        data = serial.read_bytes()
        assert len(data) == EXPECTED_BYTES, (len(data), EXPECTED_BYTES)
        assert hashlib.sha256(data).hexdigest() == EXPECTED_SHA256
        assert data == repeat.read_bytes(), "serial repeat differs"
        assert data == wave.read_bytes(), "serial/wave streams differ"
    print("cabac_rd_checkpoint: serial/wave, repeat, decode and reconstruction PASS")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error))
