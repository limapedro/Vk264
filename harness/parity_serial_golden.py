#!/usr/bin/env python3
"""Pinned x264 core-164 golden checks for the raster parity scheduler.

The fixtures are generated deterministically, so CI does not need the reference
executable or external media. Expected streams were produced with the vendored
core-164 options used by harness/parity.py: QP 22, GOP 4, one thread, no B,
scene-cut, AQ, weighted prediction, 8x8 DCT or deblocking. The veryfast cases
also pin partitioned P analysis and level-dependent MV ranges at levels 1.1
and 3.0. Ultrafast cases pin QP 22/30/38 with IDR and P pictures in both
constrained and pure default-stream modes. Superfast cases pin the same QP
sweep for the constrained profile. Faster cases pin the constrained P16-only
refs=2/subme=4 profile for QP 22/30/38 in both entropy modes. Faster P16
refs=1 and refs=3 cases pin the same subme=4 profile with one and three
references. Faster-partition
cases pin the refs=2/subme=4 P8x8/P16x8/P8x16 profile with explicit per-partition
reference indices in both entropy modes.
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
    ("ultrafast-pure", "cavlc"): (347297, "28556b4b1b2b984ae2fd0b0d4634b90495785c520e80b7e7c81472dedab1baf9"),
    ("ultrafast-pure", "cabac"): (242157, "e3f5b24de0d66c6e12cf6934617cfccdd5fe982d982afa26cb342e85f82db24b"),
}
ULTRAFAST_QP_EXPECTED = {
    ("cavlc", 30): (25786, "045a50b555f43a52be841a5adf4ac3deacd9b5eddd1f1907d44ee07a2249c7bb"),
    ("cabac", 30): (20505, "9cdab3fe99b5a538d3e6036e35b4a40d34cf5639319e4d691c3970f6eca6180c"),
    ("cavlc", 38): (14924, "0297b510e50cd956658f4b883cf1fa7b00854d67f792a8ac697ee91964245f9a"),
    ("cabac", 38): (12948, "4a9451560d11525b661f0a09cc888e9e66bb90a053bbc9cd16d87dbab2d036d9"),
}
ULTRAFAST_PURE_QP_EXPECTED = {
    ("cavlc", 22): (41413, "5785244af002ffe5a6c4352fc32295b70c6f74d558246794c73e64767b866700"),
    ("cabac", 22): (29355, "4ff8792e1c5e7fcb1ebcb1966dcdae99e6769b5502f01f1edd4cdac79b7cc798"),
    ("cavlc", 30): (25754, "b9deef734e4096d122982898c43078db48d18efc89a20485d35e67fd59b79998"),
    ("cabac", 30): (20473, "2715ae0e3955fa1503a2b9ba860afe15eef6e7393bb5bce5be7084984399ff3b"),
    ("cavlc", 38): (14892, "595e5727576ce8de4d60fbbeb60bab6a0c2e854d4d941faad1651d45f77412b1"),
    ("cabac", 38): (12916, "9e2756df8b762d376b12cbe1a9ca3b74d3da32b9e52c633ca9a3ad41e9f98a58"),
}
SUPERFAST_QP_EXPECTED = {
    ("cavlc", 30): (24519, "8b6c86cb1283a895af7f56aa21e76a11795abe9b87960306fc25cf9711a3b830"),
    ("cabac", 30): (20046, "0fbc9a47ce9716948f1eb705238f021f8aebe75a338c3773040d0733fc6d6a2a"),
    ("cavlc", 38): (14401, "5e27842cf829ec9344f626a054df5ac0b63e8d60ef45617a307f02446a4b16f3"),
    ("cabac", 38): (12702, "299c373c03c96c3445908698c7a9ea58d7f406f74c78c3a10ef6f433c3e7c99a"),
}
FASTER_QP_EXPECTED = {
    ("cavlc", 22): (36466, "b2c8738c25b208775d26dda8e16554ca521768bc74527ae923d77ba14d77c098"),
    ("cabac", 22): (25346, "d69956d71d8ba2c6f81171b04dcc504d7226cdb97c7aeb13397203f40ece312c"),
    ("cavlc", 30): (23202, "1d481d4b9cc4003d5386e94eefd0e3b15dc01b27df4f5ce193cb71c1d8dd9a64"),
    ("cabac", 30): (17805, "698bed53d6e7018c824ca5f4fb3d3eb05074571f1c5c41fd4a5e7b790ef99cfb"),
    ("cavlc", 38): (14029, "15213bb3802005b9cfa75cd1fbf3655e6053a44ff444c0be43a0497777e7d691"),
    ("cabac", 38): (11948, "099863692e1054a3d42aeb94ac259b21f361cf0756d6037af09c85e860f73cb8"),
}
FASTER_P16_REF1_QP_EXPECTED = {
    ("cavlc", 22): (36338, "6dd0ab285c438e51b0133b94dadcf6d02d820a269a92b8bda63c14e856bb5a73"),
    ("cabac", 22): (25334, "2e036857ea42232d9f2e4463f7d8c2e99d1eec8c9e359842e767c985a1781137"),
    ("cavlc", 30): (23141, "8bbee57633a1f2a24db8b77ac0560e3b678277231c166344a2a55bc6df127da0"),
    ("cabac", 30): (17779, "206b3e2d6c751742944065dcfb771d7800025a2275dba1496f7b9da45ecc387c"),
    ("cavlc", 38): (14032, "8912a91c276d0f3ad764f1ed88751d2a207643833a0ce5c2963501714566b37b"),
    ("cabac", 38): (11976, "1d5c0a1d0f5b28191ff3a74ace7b7af07a176082a9076289db527e0e5e8662a9"),
}
FASTER_P16_REF3_QP_EXPECTED = {
    ("cavlc", 22): (36708, "05a5ca3be8760f8ee0fcbf8cee01636ece82f0e0c2e0d36d13c8c90807449540"),
    ("cabac", 22): (25401, "881806ab8b5514e6164906f33aa45dd708935ef17088af7b2f86a8be728a1193"),
    ("cavlc", 30): (23343, "02ef989bcb63dad2b77ad4ab3bc5e28337ae1bc54ec65025eb71d475f4a537f4"),
    ("cabac", 30): (17888, "95075ffd2b736890e76a7a4819d687aff5de6a842b21242b9f408a71df8d4d30"),
    ("cavlc", 38): (14309, "711e8797747c38475b7c635ea77b9b6d530354543e0c09692a44d4079b90ec4f"),
    ("cabac", 38): (12154, "833f6f36f19d0624333b7aba6b83fc3b9eb393c6e3df0ea6b0361d690d13a145"),
}
FASTER_PARTITION_QP_EXPECTED = {
    ("cavlc", 22): (36528, "377c6688e09d0e52aa5b6eec221f20cee3da52c7bea302c3b627633055ef8e6c"),
    ("cabac", 22): (25422, "3ec263cde7c5dd6708e61ea33cd33c0b72e0f6d2c28dc921ca5010e3a39b08d1"),
    ("cavlc", 30): (23243, "df8baf32626d3ea08b843929a326e91926216168a76ea8bb08438dd6158327be"),
    ("cabac", 30): (17855, "0a8096b4bf16474e8fbf09590219c94a14b3b93704846a6a66a59b282fb53b25"),
    ("cavlc", 38): (14084, "10bd2aba56254ce64e5f65f2d80e9c7e21ebfa26bcb23cb6eef37867b149ef34"),
    ("cabac", 38): (12048, "1d89c24ab1f1109df7372b20deb84abc29993886a74343f65df515f71642bfca"),
}


def encoder_command(args, source: Path, stream: Path, preset: str, entropy: str,
                    recon: Path | None = None, width=WIDTH, height=HEIGHT,
                    frames=FRAMES, fps=FPS, qp=QP, gop=GOP):
    reference_count = "3" if preset == "faster-p16-ref3" else (
        "2" if preset in ("faster", "faster-partitions") else "1")
    command = [args.encoder, source, stream, width, height, frames, fps,
               "--preset", "fast", "--ref", reference_count, "--deblock", "0", "--subpel", "0",
               "--parity", "1", "--qp", qp, "--gop", gop,
               "--cabac", "1" if entropy == "cabac" else "0"]
    if preset == "ultrafast-pure":
        command += ["--parity-default", "1"]
    if preset == "superfast":
        command += ["--intra46", "1", "--psubme", "1"]
    if preset in ("faster", "faster-partitions", "faster-p16-ref1", "faster-p16-ref3"):
        command += ["--intra46", "1", "--psubme", "4"]
    if preset == "faster-partitions":
        command += ["--partitions", "1", "--p-slice-rows", "2"]
    if preset == "veryfast":
        command += ["--parity-default", "1", "--intra46", "1", "--psubme", "2",
                    "--partitions", "1", "--p-slice-rows", "2"]
    if recon is not None:
        command += ["--recon", recon]
    return command


def run_case(args, root: Path, source: Path, config, preset: str, entropy: str,
             expected, label=None):
    width, height, frames, fps, qp, gop = config
    expected_size, expected_sha = expected
    if label is None:
        suffix = "" if config == (WIDTH, HEIGHT, FRAMES, FPS, QP, GOP) else f"_{width}x{height}_{fps}fps"
        stem = f"{preset}_{entropy}{suffix}"
    else:
        stem = f"{preset}_{entropy}_{label}"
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
        for (entropy, qp), expected in ULTRAFAST_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "ultrafast", entropy, expected, label=f"qp{qp}")
        for (entropy, qp), expected in ULTRAFAST_PURE_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "ultrafast-pure", entropy, expected,
                     label=f"pure-qp{qp}")
        for (entropy, qp), expected in SUPERFAST_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "superfast", entropy, expected, label=f"qp{qp}")
        for (entropy, qp), expected in FASTER_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "faster", entropy, expected, label=f"qp{qp}")
        for (entropy, qp), expected in FASTER_P16_REF1_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "faster-p16-ref1", entropy, expected, label=f"qp{qp}")
        for (entropy, qp), expected in FASTER_P16_REF3_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "faster-p16-ref3", entropy, expected, label=f"qp{qp}")
        for (entropy, qp), expected in FASTER_PARTITION_QP_EXPECTED.items():
            config = (WIDTH, HEIGHT, FRAMES, FPS, str(qp), GOP)
            run_case(args, root, source, config, "faster-partitions", entropy, expected, label=f"qp{qp}")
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
