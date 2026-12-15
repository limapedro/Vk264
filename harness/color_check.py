"""Verify raw/container colour signalling and refusal to mis-tag HDR input."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path


def run(command, expect_ok=True):
    result = subprocess.run([str(arg) for arg in command], capture_output=True, text=True)
    if expect_ok and result.returncode != 0:
        raise ValueError(f"Command failed: {command}\n{result.stderr}")
    return result


def probe(ffprobe, path):
    result = run([ffprobe, "-v", "error", "-select_streams", "v:0", "-show_entries",
                  "stream=pix_fmt,color_range,color_space,color_transfer,color_primaries",
                  "-of", "json", path])
    return json.loads(result.stdout)["streams"][0]


def check_color(ffprobe, path, expected, label):
    actual = probe(ffprobe, path)
    for key, value in expected.items():
        if actual.get(key) != value:
            raise ValueError(f"{label}: {key} is {actual.get(key)!r}, expected {value!r} ({actual})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", required=True, type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as temp_name:
        root = Path(temp_name)
        raw = root / "in.yuv"
        width = height = 64
        frame = bytearray(width * height * 3 // 2)
        for i in range(len(frame)):
            frame[i] = (i * 7) & 255
        raw.write_bytes(bytes(frame) * 2)

        cases = [
            ("default", [], {}),
            ("bt709", ["--colorimetry", "bt709"],
             {"color_range": "tv", "color_space": "bt709", "color_transfer": "bt709", "color_primaries": "bt709"}),
            ("range-full", ["--range", "full"], {"color_range": "pc"}),
            ("bt709-full", ["--colorimetry", "bt709", "--range", "full"],
             {"color_range": "pc", "color_space": "bt709", "color_transfer": "bt709", "color_primaries": "bt709"}),
            ("bt2020-sdr", ["--colorimetry", "bt2020-sdr"],
             {"color_range": "tv", "color_space": "bt2020nc", "color_transfer": "bt709", "color_primaries": "bt2020"}),
        ]
        for name, flags, expected in cases:
            out = root / f"{name}.h264"
            report = run([args.encoder, raw, out, width, height, 2, 30, "--qp", 30, *flags])
            parsed = json.loads(report.stdout)
            color = parsed["settings"]["color"]
            if color["signal_present"] != int(name != "default"):
                raise ValueError(f"{name}: unexpected signal_present {color}")
            check_color(args.ffprobe, out, expected, name)
            if name == "default":
                if any(key in probe(args.ffprobe, out) for key in
                       ("color_range", "color_space", "color_transfer", "color_primaries")):
                    raise ValueError("default raw stream must not emit a VUI colour signal")

        # Container metadata inheritance: make a real BT.709 limited MP4, then
        # let vk264 auto-detect everything (0/0/0/0) without colour flags.
        source_mp4 = root / "source-bt709.mp4"
        run([args.ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "testsrc=size=64x64:rate=30", "-t", "0.2", "-c:v", "libx264",
             "-pix_fmt", "yuv420p", "-x264-params",
             "colorprim=bt709:transfer=bt709:colormatrix=bt709:range=tv", source_mp4])
        inherited = root / "inherited.h264"
        report = run([args.encoder, source_mp4, inherited, 0, 0, 0, 0, "--qp", 30])
        if json.loads(report.stdout)["settings"]["color"]["primaries"] != 1:
            raise ValueError("container colour metadata was not inherited")
        check_color(args.ffprobe, inherited,
                    {"color_range": "tv", "color_space": "bt709", "color_transfer": "bt709",
                     "color_primaries": "bt709"}, "container-inherited")
        # Explicit option overrides only the named field.
        overridden = root / "overridden.h264"
        run([args.encoder, source_mp4, overridden, 0, 0, 0, 0, "--qp", 30, "--range", "full"])
        check_color(args.ffprobe, overridden,
                    {"color_range": "pc", "color_space": "bt709", "color_transfer": "bt709",
                     "color_primaries": "bt709"}, "container-overridden-range")

        # HDR input must fail rather than be silently tagged as SDR.
        hdr_mp4 = root / "source-hdr.mp4"
        run([args.ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "testsrc=size=64x64:rate=30", "-t", "0.2", "-c:v", "libx264",
             "-pix_fmt", "yuv420p", "-x264-params",
             "colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:range=tv", hdr_mp4])
        rejected = run([args.encoder, hdr_mp4, root / "hdr.h264", 0, 0, 0, 0, "--qp", 30],
                       expect_ok=False)
        if rejected.returncode == 0 or "HDR" not in rejected.stderr:
            raise ValueError("HDR container input was not rejected with an HDR diagnostic")
    print("colour signalling checks passed", flush=True)


if __name__ == "__main__":
    main()
