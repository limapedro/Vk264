"""Repeated-run determinism plus clean decode and reconstruction agreement.

Every fixture is encoded several times with identical arguments in fresh
processes and must produce the same H.264 bytes and GPU reconstruction.  The
resulting stream is also decoded with FFmpeg's hard error detector and its
decoded frames are compared byte-for-byte against the encoder reconstruction.
"""

import argparse
import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

from check import check_reconstruction, make_source, verify_stream


def run(command):
    result = subprocess.run([str(arg) for arg in command], capture_output=True)
    if result.returncode:
        raise ValueError(f"Command failed: {command}\n"
                         f"{result.stdout.decode(errors='replace')}\n"
                         f"{result.stderr.decode(errors='replace')}")
    return result


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def decode_clean(ffmpeg, ffprobe, stream, width, height, frames):
    result = run([ffmpeg, "-v", "error", "-xerror", "-err_detect", "explode",
                  "-i", stream, "-fps_mode", "passthrough", "-f", "null", "-"])
    if result.stderr:
        raise ValueError(f"FFmpeg reported decode errors: {result.stderr.decode(errors='replace')}")
    verify_stream(ffprobe, stream, width, height, frames)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", required=True, type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    args = parser.parse_args()

    # name, pattern, width, height, frames, fps, extra arguments
    fixtures = [
        ("abr-medium", "motion", 160, 96, 32, 30,
         ["--preset", "medium", "--bitrate", "400", "--gop", "8", "--qp", "30"]),
        ("fixed-cavlc-nonspatial", "motion", 160, 96, 20, 30,
         ["--preset", "fast", "--cabac", "0", "--search", "2", "--qp", "30", "--gop", "8"]),
        ("partitions-intra-context", "flat-grid", 128, 96, 20, 30,
         ["--preset", "slow", "--partitions", "1", "--qp", "32", "--gop", "8"]),
        ("flat-intra-deblock1", "flat-grid", 128, 96, 20, 30,
         ["--preset", "slow", "--cabac", "0", "--deblock", "1",
          "--qp", "30", "--gop", "8"]),
    ]

    with tempfile.TemporaryDirectory() as temp_name:
        root = Path(temp_name)
        for name, pattern, width, height, frames, fps, extra in fixtures:
            source = root / f"{name}.yuv"
            make_source(source, width, height, frames, pattern)
            hashes = []
            for run_index in range(3):
                stream = root / f"{name}.{run_index}.h264"
                recon = root / f"{name}.{run_index}.recon.yuv"
                command = [args.encoder.resolve(), source, stream, width, height,
                           frames, fps, *extra, "--recon", recon]
                result = run(command)
                if result.stderr:
                    raise ValueError(f"{name}: unexpected stderr: "
                                     f"{result.stderr.decode(errors='replace')}")
                report = json.loads(result.stdout)
                if report["frames"] != frames:
                    raise ValueError(f"{name}: encoder reported wrong frame count")
                if name == "flat-intra-deblock1" and report["flat_intra_macroblocks"] == 0:
                    raise ValueError(f"{name}: fixture did not exercise flat-intra")
                hashes.append((digest(stream), digest(recon)))
            if len(set(hashes)) != 1:
                raise ValueError(f"{name}: repeated encodes are not deterministic: {hashes}")
            stream, recon = root / f"{name}.0.h264", root / f"{name}.0.recon.yuv"
            decode_clean(args.ffmpeg, args.ffprobe, stream, width, height, frames)
            check_reconstruction(args.ffmpeg, stream, recon, width, height, frames)
            print(f"{name}: 3 identical runs, clean decode, recon exact "
                  f"({stream.stat().st_size} bytes)", flush=True)

        # Two-pass probe+final runs must also repeat byte-for-byte; this
        # exercises the probe encoders and planner as well as the final pass.
        name = "twopass"
        width, height, frames = 128, 96, 16
        source = root / f"{name}.yuv"
        make_source(source, width, height, frames, "motion")
        hashes = []
        for run_index in range(2):
            stream = root / f"{name}.{run_index}.h264"
            command = [args.encoder.resolve(), source, stream, width, height, frames, 30,
                       "--preset", "medium", "--bitrate", "300", "--gop", "8",
                       "--twopass", "1"]
            result = run(command)
            if result.stderr:
                raise ValueError(f"{name}: unexpected stderr: "
                                 f"{result.stderr.decode(errors='replace')}")
            hashes.append(digest(stream))
        if len(set(hashes)) != 1:
            raise ValueError(f"{name}: repeated encodes are not deterministic: {hashes}")
        decode_clean(args.ffmpeg, args.ffprobe, root / f"{name}.0.h264", width, height, frames)
        print(f"{name}: 2 identical runs, clean decode", flush=True)

    print("determinism checks passed", flush=True)


if __name__ == "__main__":
    main()
