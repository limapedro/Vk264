# Contributing

Windows-first project (MSVC + Vulkan SDK); the CLI builds anywhere CMake,
a C++17 compiler and `glslc` are available.

## Build and test

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Requirements: Vulkan SDK (for `glslc`), Python 3.9+, and FFmpeg/FFprobe
for the reconstruction tests. Without FFmpeg/Python the reconstruction
tests are skipped with a CMake warning (pass `-DWX_REQUIRE_TESTS=ON` to
make that a configuration error); the GPU-free `cli_help` /
`cli_list_presets` tests always run.

Before proposing an encoder change, run the same gates the roadmap uses:

- `harness/check.py`: shader reconstruction must match an independent
  FFmpeg decode byte-for-byte, all cases.
- `ffmpeg -err_detect explode` clean on the output stream.
- Matched-rate quality comparison (`harness/benchmark.py` with
  `--vmaf` where available): claim a win only at equal bitrate
  (±5%), and record loop/process fps — changes must not regress the
  100 fps loop gate without an explicit decision.
- Determinism: re-encoding the same input must produce identical bytes.

## Ground rules learned the hard way

- `docs/improvement_roadmap.md` lists many tried-and-reverted levers
  (AQ, psy-RD, trellis variants, 8×8 inter, fixed-exponent qcomp, …).
  Do not re-land one without new evidence.
- Host/shader ABI (`FrameConfig`, buffer bindings, `layout.glsl`) is
  load-bearing: change both sides together and re-run reconstruction.
- Experimental paths (native CABAC, B-frames) stay opt-in and must not
  alter the default CAVLC stream bytes.
- Keep generated artefacts out of git: YUV masters, `.h264` outputs,
  probe files and build dirs are ignored; test corpora live outside
  the repo (see README benchmark examples).

## Status

`docs/REPO_AUDIT.md` is the current architecture/blocker overview;
`docs/improvement_roadmap.md` is the experiment history. When they
disagree, trust the audit's dated status and the test suite.
