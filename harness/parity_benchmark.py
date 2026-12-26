#!/usr/bin/env python3
"""Benchmark fixed-QP x264-parity profiles without changing their stream options."""

import argparse
import hashlib
import json
import os
import statistics
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROFILES = {
    "p16-ref1": {"references": 1, "partitions": False},
    "p16-ref2": {"references": 2, "partitions": False},
    "partitions-ref2": {"references": 2, "partitions": True},
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_timed(command, log, env=None):
    start = time.perf_counter()
    with log.open("wb") as stream:
        result = subprocess.run([str(value) for value in command], cwd=ROOT, env=env,
                                stdout=stream, stderr=subprocess.STDOUT)
    elapsed = time.perf_counter() - start
    if result.returncode:
        raise RuntimeError(f"command exited {result.returncode}; see {log}\n"
                           f"{log.read_text(errors='replace')[-3000:]}")
    return elapsed


def vk_command(args, profile, output):
    settings = PROFILES[profile]
    command = [args.encoder, args.input, output, args.width, args.height, args.frames, args.fps,
               "--preset", "fast", "--ref", settings["references"], "--deblock", "0",
               "--subpel", "0", "--parity", "1", "--qp", args.qp, "--gop", args.gop,
               "--cabac", args.cabac, "--intra46", "1", "--psubme", "4"]
    if settings["partitions"]:
        command += ["--partitions", "1", "--p-slice-rows", "2"]
    return command


def reference_command(args, profile, output):
    settings = PROFILES[profile]
    command = [args.reference, "--preset", "faster", "--ref", settings["references"],
               "--qp", args.qp, "--input-res", f"{args.width}x{args.height}",
               "--input-csp", "i420", "--fps", args.fps, "--frames", args.frames,
               "--keyint", args.gop, "--threads", "1", "--lookahead-threads", "1", "--aud",
               "--bframes", "0", "--scenecut", "0", "--aq-mode", "0", "--weightp", "0",
               "--psy-rd", "0:0", "--no-8x8dct", "--no-deblock", "--level", "4.2",
               "--no-progress", "--partitions", "i4x4,p8x8" if settings["partitions"] else "i4x4",
               "--trellis", "0", "--cabac" if args.cabac else "--no-cabac",
               "-o", output, args.input]
    return command


def write_summary(path, summary):
    path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New results directory")
    parser.add_argument("--encoder", type=Path, default=ROOT / "build/Release/vk264.exe")
    parser.add_argument("--reference", type=Path, help="Optional canonical x264 executable")
    parser.add_argument("--width", type=int, default=720)
    parser.add_argument("--height", type=int, default=1280)
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--fps", type=int, default=24)
    parser.add_argument("--qp", type=int, default=30)
    parser.add_argument("--gop", type=int, default=120)
    parser.add_argument("--cabac", type=int, choices=(0, 1), default=0)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--modes", nargs="+", choices=("wave", "serial"), default=("wave", "serial"))
    parser.add_argument("--profiles", nargs="+", choices=tuple(PROFILES),
                        default=("p16-ref2", "partitions-ref2"))
    args = parser.parse_args()
    args.input, args.out, args.encoder = (path.resolve() for path in (args.input, args.out, args.encoder))
    if args.reference:
        args.reference = args.reference.resolve()
    if min(args.width, args.height, args.frames, args.fps, args.qp, args.gop, args.runs) <= 0:
        parser.error("dimensions, counts, QP, GOP, and runs must be positive")
    expected_bytes = args.width * args.height * 3 // 2 * args.frames
    if args.input.stat().st_size < expected_bytes:
        parser.error("input is shorter than the requested frame count")
    args.out.mkdir(parents=True)
    summary = {
        "input": str(args.input), "input_sha256": digest(args.input),
        "width": args.width, "height": args.height, "frames": args.frames, "fps": args.fps,
        "qp": args.qp, "gop": args.gop, "cabac": args.cabac,
        "results": [],
    }
    output_summary = args.out / "summary.json"

    if args.reference:
        env = os.environ.copy()
        env["PATH"] = "C:/msys64/mingw64/bin;C:/msys64/usr/bin;" + env.get("PATH", "")
        for profile in args.profiles:
            output = args.out / f"{profile}_x264.h264"
            log = args.out / f"{profile}_x264.log"
            command = reference_command(args, profile, output)
            elapsed = run_timed(command, log, env)
            row = {"profile": profile, "mode": "x264", "wall_seconds": elapsed,
                   "process_fps": args.frames / elapsed, "bytes": output.stat().st_size,
                   "sha256": digest(output), "command": list(map(str, command))}
            summary["results"].append(row)
            write_summary(output_summary, summary)
            print(f"{profile:18s} x264    {row['process_fps']:8.2f} process fps", flush=True)

    for profile in args.profiles:
        for mode in args.modes:
            runs = []
            for index in range(args.runs):
                output = args.out / f"{profile}_{mode}_run{index + 1}.h264"
                log = args.out / f"{profile}_{mode}_run{index + 1}.log"
                command = vk_command(args, profile, output)
                env = os.environ.copy()
                env["VK264_PARITY_SERIAL"] = "1" if mode == "serial" else ""
                elapsed = run_timed(command, log, env)
                lines = [line.strip() for line in log.read_text(errors="replace").splitlines()
                         if line.strip().startswith("{")]
                if not lines:
                    raise RuntimeError(f"missing vk264 JSON report in {log}")
                report = json.loads(lines[-1])
                row = {"run": index + 1, "wall_seconds": elapsed,
                       "process_fps": args.frames / elapsed, "bytes": output.stat().st_size,
                       "sha256": digest(output), "encode_loop_seconds": report["encode_loop_seconds"],
                       "encode_loop_fps": report["encode_loop_fps"],
                       "initialization_seconds": report["initialization_seconds"],
                       "gpu": report["gpu"], "command": list(map(str, command))}
                runs.append(row)
                case = {"profile": profile, "mode": mode, "runs": runs,
                        "median_process_fps": statistics.median(item["process_fps"] for item in runs),
                        "median_encode_loop_fps": statistics.median(item["encode_loop_fps"] for item in runs)}
                for result in summary["results"]:
                    if result.get("profile") == profile and result.get("mode") == mode:
                        result.update(case)
                        break
                else:
                    summary["results"].append(case)
                write_summary(output_summary, summary)
                print(f"{profile:18s} {mode:6s} run {index + 1}: "
                      f"{row['process_fps']:8.2f} process fps, "
                      f"{row['encode_loop_fps']:8.2f} loop fps", flush=True)
    write_summary(output_summary, summary)
    print(f"wrote {output_summary}", flush=True)


if __name__ == "__main__":
    main()
