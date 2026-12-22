#!/usr/bin/env python3
"""Fixed-QP Vk264/x264 preset parity matrix and Annex-B stream comparator.

The runner currently implements the two early parity profiles from the
Hilbert integration: ``ultrafast`` and ``superfast``.  It always reports both
full-stream and SEI-stripped comparisons.  A preset is not considered fully
verified unless ``--require full`` (the default) passes every gate.

Examples:
  python harness/parity.py --encoder build/Release/vk264.exe \
      --reference /path/to/x264.exe --input clip.yuv --out build/parity/run \
      --width 720 --height 1280 --frames 1 120 --fps 24 --qp 30 --gop 120 \
      --presets ultrafast superfast --entropies cavlc cabac --check-recon

  # Compare against locally retained, SEI-stripped golden streams:
  python harness/parity.py --encoder build/Release/vk264.exe \
      --input clip.yuv --out build/parity/run --width 720 --height 1280 \
      --frames 120 --fps 24 --qp 30 --gop 120 --presets ultrafast \
      --entropies cavlc --require sei-stripped \
      --golden ultrafast:cavlc:120:sei-stripped=/path/to/x264_nosei.h264

Golden arguments use ``preset:entropy:frames[:form][:gop]=path`` where
``form`` is ``full`` or ``sei-stripped`` (either may be omitted).  The source
media is only read; all generated streams, logs and reconstructions are
written below ``--out``.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check import check_reconstruction, verify_stream  # noqa: E402

EARLY_PRESETS = ("ultrafast", "superfast")
ENTROPIES = ("cavlc", "cabac")


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def run(command, log: Path | None = None):
    """Run a command and retain its diagnostics beside the generated streams."""
    command = [str(value) for value in command]
    if log is not None:
        log.parent.mkdir(parents=True, exist_ok=True)
        with log.open("wb") as output:
            result = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT)
        if result.returncode:
            detail = log.read_text(errors="replace")[-4000:]
            raise RuntimeError(f"Command exited {result.returncode}: {' '.join(command)}\n{detail}")
        return result
    result = subprocess.run(command, capture_output=True)
    if result.returncode:
        detail = (result.stderr or result.stdout).decode(errors="replace")[-4000:]
        raise RuntimeError(f"Command exited {result.returncode}: {' '.join(command)}\n{detail}")
    return result


def annex_b_records(data: bytes):
    """Return (start, end, NAL type, payload) records for an Annex-B stream."""
    starts = []
    index = 0
    while index < len(data) - 3:
        if data[index:index + 4] == b"\0\0\0\1":
            starts.append((index, 4))
            index += 4
        elif data[index:index + 3] == b"\0\0\1":
            starts.append((index, 3))
            index += 3
        else:
            index += 1
    records = []
    for number, (start, prefix_size) in enumerate(starts):
        end = starts[number + 1][0] if number + 1 < len(starts) else len(data)
        payload = data[start + prefix_size:end]
        if payload:
            records.append((start, end, payload[0] & 31, payload))
    return records


def strip_sei(data: bytes) -> bytes:
    """Remove SEI NALs without changing any other Annex-B bytes."""
    records = annex_b_records(data)
    if not records:
        return data
    output = []
    cursor = 0
    for start, end, nal_type, _ in records:
        if nal_type == 6:
            output.append(data[cursor:start])
            cursor = end
    output.append(data[cursor:])
    return b"".join(output)


def first_difference(left: bytes, right: bytes):
    common = min(len(left), len(right))
    for index in range(common):
        if left[index] != right[index]:
            return index
    return common if len(left) != len(right) else -1


def first_nal_difference(left: bytes, right: bytes):
    a = annex_b_records(left)
    b = annex_b_records(right)
    for index, (left_record, right_record) in enumerate(zip(a, b)):
        if left_record[2:] != right_record[2:]:
            return {"index": index, "left_type": left_record[2], "right_type": right_record[2]}
    if len(a) != len(b):
        index = min(len(a), len(b))
        return {"index": index, "left_type": a[index][2] if index < len(a) else None,
                "right_type": b[index][2] if index < len(b) else None}
    return None


def compare_streams(left: bytes, right: bytes, strip: bool = False):
    if strip:
        left, right = strip_sei(left), strip_sei(right)
    return {
        "left_bytes": len(left), "right_bytes": len(right),
        "left_sha256": sha256(left), "right_sha256": sha256(right),
        "equal": left == right,
        "first_byte_difference": first_difference(left, right),
        "first_nal_difference": first_nal_difference(left, right),
    }


def vk_command(args, preset: str, entropy: str, frames: int, output: Path, recon: Path | None = None, gop=None):
    gop = args.gop if gop is None else gop
    command = [args.encoder, args.input, output, args.width, args.height, frames, args.fps,
               "--preset", "fast", "--ref", "1", "--deblock", "0", "--subpel", "0",
               "--parity", "1", "--qp", args.qp, "--gop", gop,
               "--cabac", "1" if entropy == "cabac" else "0"]
    if preset == "superfast":
        command += ["--intra46", "1", "--psubme", "1"]
    if recon is not None:
        command += ["--recon", recon]
    return command


def reference_command(args, preset: str, entropy: str, frames: int, output: Path, gop=None):
    gop = args.gop if gop is None else gop
    # These are the constrained reference options used by the Hilbert golden
    # streams.  Keep them explicit: x264 defaults otherwise change with the
    # reference revision and with the host CPU count.
    command = [args.reference, "--preset", preset, "--qp", args.qp,
               "--input-res", f"{args.width}x{args.height}", "--input-csp", "i420",
               "--fps", args.fps, "--frames", frames, "--keyint", gop,
               "--threads", "1", "--lookahead-threads", "1", "--aud",
               "--bframes", "0", "--scenecut", "0", "--aq-mode", "0",
               "--weightp", "0", "--psy-rd", "0:0", "--no-8x8dct", "--no-deblock",
               "--level", "4.2", "--no-progress", "-o", output, args.input]
    command += ["--cabac" if entropy == "cabac" else "--no-cabac"]
    return command


def parse_golden(value: str):
    left, separator, path = value.partition("=")
    if not separator:
        raise argparse.ArgumentTypeError("golden must be preset:entropy:frames[:form][:gop]=path")
    fields = left.split(":")
    if len(fields) not in (3, 4, 5):
        raise argparse.ArgumentTypeError("golden must be preset:entropy:frames[:form][:gop]=path")
    preset, entropy, frames = fields[:3]
    if preset not in EARLY_PRESETS or entropy not in ENTROPIES:
        raise argparse.ArgumentTypeError(f"unsupported golden case: {left}")
    form, gop = "full", None
    if len(fields) == 4:
        if fields[3] in ("full", "sei-stripped"):
            form = fields[3]
        else:
            gop = int(fields[3])
    elif len(fields) == 5:
        form, gop = fields[3], int(fields[4])
    if form not in ("full", "sei-stripped"):
        raise argparse.ArgumentTypeError(f"unknown golden form: {form}")
    if gop is not None and gop <= 0:
        raise argparse.ArgumentTypeError("golden GOP must be positive")
    return (preset, entropy, int(frames)), form, Path(path), gop


def decode_clean(ffmpeg, stream: Path, log: Path):
    result = subprocess.run([str(ffmpeg), "-v", "error", "-xerror", "-err_detect", "explode",
                             "-i", str(stream), "-f", "null", "-"], capture_output=True)
    log.write_bytes(result.stdout + result.stderr)
    return result.returncode == 0 and not result.stderr.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", required=True, type=Path)
    parser.add_argument("--reference", type=Path, help="Pinned x264 CLI; omit when using --golden")
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    parser.add_argument("--frames", type=int, nargs="+", default=[120])
    parser.add_argument("--fps", required=True)
    parser.add_argument("--qp", type=int, required=True)
    parser.add_argument("--gop", type=int, required=True)
    parser.add_argument("--presets", nargs="+", choices=EARLY_PRESETS, default=list(EARLY_PRESETS))
    parser.add_argument("--entropies", nargs="+", choices=ENTROPIES, default=list(ENTROPIES))
    parser.add_argument("--golden", action="append", type=parse_golden, default=[],
                        help="Local golden stream; may be repeated")
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--check-recon", action="store_true")
    parser.add_argument("--no-repeat", action="store_true")
    parser.add_argument("--require", choices=("full", "sei-stripped", "none"), default="full")
    args = parser.parse_args()
    args.encoder, args.input, args.out = (path.resolve() for path in (args.encoder, args.input, args.out))
    if args.reference:
        args.reference = args.reference.resolve()
    if min(args.width, args.height, args.gop) <= 0 or args.qp < 0 or not args.frames or any(n <= 0 for n in args.frames):
        parser.error("dimensions, frame counts and GOP must be positive; QP must be nonnegative")
    if (args.width | args.height) & 1:
        parser.error("YUV420 dimensions must be even")
    if not args.reference and not args.golden:
        parser.error("provide --reference or at least one --golden stream")
    golden = {}
    for key, form, path, gop in args.golden:
        golden[key] = (form, path.resolve(), gop)
    args.out.mkdir(parents=True, exist_ok=True)
    summary = {"input": str(args.input), "reference": str(args.reference) if args.reference else "golden manifest",
               "require": args.require, "cases": []}
    all_ok = True
    for preset in args.presets:
        for entropy in args.entropies:
            for frames in args.frames:
                key = (preset, entropy, frames)
                stem = f"{preset}_{entropy}_{frames}"
                vk_stream = args.out / f"vk264_{stem}.h264"
                reference_stream = args.out / f"x264_{stem}.h264"
                golden_gop = None
                if key in golden:
                    reference_form, reference_stream, golden_gop = golden[key]
                elif args.reference:
                    reference_form = "full"
                else:
                    raise FileNotFoundError(f"no reference or golden stream for {key}")
                case_gop = golden_gop or args.gop
                if key not in golden and args.reference:
                    run(reference_command(args, preset, entropy, frames, reference_stream, gop=case_gop),
                        args.out / f"x264_{stem}.log")
                run(vk_command(args, preset, entropy, frames, vk_stream, gop=case_gop), args.out / f"vk264_{stem}.log")
                vk_data, reference_data = vk_stream.read_bytes(), reference_stream.read_bytes()
                full = compare_streams(vk_data, reference_data)
                stripped = compare_streams(vk_data, reference_data, strip=True)
                result = {
                    "preset": preset, "entropy": entropy, "frames": frames, "gop": case_gop,
                    "reference_form": reference_form, "vk264": str(vk_stream), "reference": str(reference_stream),
                    "full": full if reference_form == "full" else None,
                    "sei_stripped": stripped,
                    "full_byte_identical": full["equal"] if reference_form == "full" else None,
                    "sei_stripped_identical": stripped["equal"],
                    "decode_clean": decode_clean(args.ffmpeg, vk_stream, args.out / f"vk264_{stem}.decode.log"),
                    "reconstruction_equal": None, "deterministic": None,
                }
                if args.ffprobe:
                    verify_stream(args.ffprobe, vk_stream, args.width, args.height, frames)
                if not args.no_repeat:
                    repeat = args.out / f"vk264_{stem}.repeat.h264"
                    recon = args.out / f"vk264_{stem}.recon.yuv" if args.check_recon else None
                    run(vk_command(args, preset, entropy, frames, repeat, recon, gop=case_gop),
                        args.out / f"vk264_{stem}.repeat.log")
                    result["deterministic"] = repeat.read_bytes() == vk_data
                    if args.check_recon:
                        check_reconstruction(args.ffmpeg, repeat, recon, args.width, args.height, frames)
                        result["reconstruction_equal"] = True
                gates = [result["decode_clean"]]
                if result["deterministic"] is not None:
                    gates.append(result["deterministic"])
                if result["reconstruction_equal"] is not None:
                    gates.append(result["reconstruction_equal"])
                if args.require == "full":
                    gates.append(result["full_byte_identical"] is True)
                elif args.require == "sei-stripped":
                    gates.append(result["sei_stripped_identical"])
                result["ok"] = all(gates)
                all_ok = all_ok and result["ok"]
                summary["cases"].append(result)
                (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
                print(f"{stem}: full={result['full_byte_identical']} sei_stripped={result['sei_stripped_identical']} "
                      f"decode={result['decode_clean']} repeat={result['deterministic']} ok={result['ok']}", flush=True)
    return 0 if all_ok else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, ValueError, FileNotFoundError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error))
