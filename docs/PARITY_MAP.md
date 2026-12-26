# Vk264 → x264 full-preset parity map

## Purpose

Reach byte-exact x264 output for every x264 preset, while preserving decode-clean streams, encoder/decoder reconstruction equality, deterministic repeated encodes, and an explicit throughput budget.

This document is the work map. `docs/parity_progress.json` is the machine-readable status used by `docs/parity-progress.png`. A preset or work package is **verified** only when its gates pass in this repository, not when a result is merely reported on another branch.

## 1. Definition of done

For each preset and each applicable entropy mode (CAVLC and CABAC):

1. The input and all x264 options are pinned to a named reference revision.
2. The Vk264 stream is byte-identical to the reference stream, including SPS/PPS, SEI/AUD policy, slice headers, syntax, and picture order.
3. FFmpeg decodes the stream without errors.
4. Vk264 reconstruction equals an independent decode byte-for-byte.
5. Repeating the same encode produces identical bytes.
6. Fixed-QP parity is established before ABR/CRF/VBV parity.
7. Matched-rate PSNR/SSIM/VMAF and process/loop fps are recorded when quality or throughput parity is part of the goal.

A decode-clean stream or a matching average bitrate is **not** sufficient for byte parity.

## 2. Reference and workflow

- PR base: `v0.3-asuka`.
- Integration branch for this effort: `vibe/x264-parity`.
- Vendored reference snapshot in this tree: `c24e06c2e184345ceb33eb20a15d1024d9fd3497` (`x264-vulkan/UPSTREAM-REVISION`).
- Canonical reference for this effort: the vendored `x264-vulkan` snapshot at `c24e06c2e184345ceb33eb20a15d1024d9fd3497`, which identifies itself as x264 core 164. The installed FFmpeg uses core 165 and is not substituted for this reference. CI golden regeneration remains a separate gate.
- Each increment gets its own branch and PR. Merge only after the relevant build, unit, reconstruction, determinism, and golden-stream checks pass.
- The Hilbert parity implementation and core-164 settings SEI are integrated on `vibe/hilbert-parity-integration` and have been rerun here. The current expanded pinned suites pass in both serial and wave modes: 42 cases per mode, including 14 ultrafast cases (constrained and pure-default), six superfast constrained cases, six constrained faster P16 refs=2 cases, six refs=1 P16 cases, and six refs=2 partition cases, plus level 1.1/3.0 pure-default streams. Separate 18-case ultrafast and superfast short QP matrices and an eight-case superfast diverse-corpus matrix also pass. The refs=2 P16 profile passes 16/16 low494/social720 corpus streams with repeat, clean-decode, decoded-reference and reconstruction gates; the larger refs=2 partition corpus passes 8/8 byte comparisons in both modes. Full CTest passes 54/54 with one pre-existing skip. Broader corpus and CI reference regeneration remain required before marking presets verified.
- `harness/parity.py` is the reusable fixed-QP matrix runner and Annex-B comparator. It reports full and SEI-stripped hashes, first byte/NAL differences, clean decode, reconstruction, and deterministic repeats. `docs/parity-evidence.json` records the retained early/long cases and the expanded serial/wave suite metadata. The constrained faster P16 ref0 P_SKIP predictor/cleanup and subme>=3 predictor-clamp fixes also pass 16/16 low494/social720 16-frame corpus streams in both modes, with repeat, clean-decode, decoded-reference and reconstruction gates.

## 3. Preset matrix

x264 preset names: `ultrafast`, `superfast`, `veryfast`, `faster`, `fast`, `medium`, `slow`, `slower`, `veryslow`, `placebo`.

| Preset | Required x264 behaviors to mirror | Current Vk264 starting point | Initial status |
|---|---|---|---|
| ultrafast | 1 ref, DIA, subme 0, no B, no deblock, CAVLC by default; CABAC variant | Constrained parity profile plus `--parity-default 1` pure-default AUD/level/SEI mode; expanded serial/wave goldens pass | in progress; CLI preset alias, broader corpus and CI verification pending |
| superfast | 1 ref, DIA, subme 1, intra 4x4/8x8 analysis, no 8x8 DCT/deblock/AQ/B/weighted pred in the constrained reference | Constrained I4x4/subme=1 profile; expanded serial/wave goldens, short QP and diverse-corpus checks pass | in progress; pure-default features, CLI alias and CI verification pending |
| veryfast | subme 2, lookahead 10, CABAC and default feature set | subme=2 HEX and partitioned analysis integrated; CAVLC and CABAC byte-exact checkpoints through 120 frames pass | in progress; broader QP/corpus verification pending |
| faster | 2 refs, subme 4, lookahead 20 | Constrained P16 refs=1/2 and refs=2 P8x8/P16x8/P8x16 profiles; small wave/serial goldens pass, P16 refs=2 passes 16/16 corpus gates, and larger partitions pass 8/8 byte comparisons | in progress; normal trellis=1/default features, subme>=6 RD and broader CI verification pending |
| fast | 2 refs, subme 6, lookahead 30, weighted prediction simple | Next milestone: subme=6 enables `i_mbrd=1`; port `rd_cost_mb` and the P RD decision layer before integrating the fast search profile | in progress, not parity-verified |
| medium | x264 defaults: 3 refs, subme 7, B3, lookahead 40, trellis 1, AQ, MB-tree | Vk264 `medium` has refs 3 and restricted CABAC; the native constrained P16 path now matches canonical refs=3 CAVLC/CABAC full streams in wave and serial modes, and the standalone producer matches single-MB replays | in progress, not parity-verified; subme=7 RD, B/lookahead, trellis, AQ/MB-tree, weighted prediction, 8x8 DCT and broader gates remain open |
| slow | 5 refs, subme 8, direct auto, trellis 2, lookahead 50 | Vk264 `slow` has refs 5 and restricted CABAC | in progress, not parity-verified |
| slower | 8 refs, UMH, subme 9, PSUB8x8, lookahead 60 | No equivalent preset | not started |
| veryslow | 16 refs, UMH, subme 10, PSUB8x8, B8, lookahead 60 | Vk264 `veryslow` has refs 16 but lacks most decision features | in progress, not parity-verified |
| placebo | TESA, subme 11, B16, lookahead 60 | No equivalent preset | not started |

The existing four Vk264 names are not a substitute for this matrix. A same-name comparison is only one part of the work; the final CLI must expose the same preset names and semantics as x264.

Scheduler caveat: the default partitioned P wave/count path is a bounded heuristic, not a convergence proof on arbitrary content. The exact raster scheduler is available with `VK264_PARITY_SERIAL=1` and now dispatches the standalone Motion and Residual pipelines one macroblock at a time, avoiding the combined-shader pipeline-creation stall. Full-preset parity is not claimed until broader content is gated. CABAC framing normalization preserves length-delimited zero payload bytes. The committed 194x130 GOP4 and 640x360@30 GOP4 golden suites also cover veryfast CAVLC/CABAC and level-dependent MV ranges at levels 1.1 and 3.0.

## 4. Work packages

```text
P0  Reference contract and golden-stream harness
    ├── pin x264 revision and option schema
    ├── select/read-only video corpus; decode into build/ only
    ├── stream comparator: first NAL/byte difference, hashes, decode, recon, determinism
    └── integrate standalone byteexact units into root CTest
        ├── depends on: none
        └── unlocks: all golden-stream packages

P1  Headers, SEI/AUD and slice structure
    ├── SPS/PPS/VUI fields and scaling matrices
    ├── SEI/AUD policy and IDR QP offsets
    ├── slice count/layout, frame_num/POC and reference-list headers
    └── depends on: P0
        └── unlocks: meaningful first-diff comparisons

P2  Early preset ladder
    ├── ultrafast constrained profile
    ├── superfast constrained profile
    ├── veryfast subme=2 refinement
    ├── faster refs=2/subme=4
    └── depends on: P1, P3, P4
        └── unlocks: fast/medium baseline comparisons

P3  Intra, transform and partition decisions
    ├── I4x4/I8x8 analysis and neighbour prediction
    ├── I16/chroma modes and lossless/PCM tails
    ├── 8x8 transform and transform-size signalling
    ├── 16x8/8x16/8x8 and sub-8x8 inter partitions
    └── depends on: P0
        └── unlocks: P2 and P4

P4  Motion estimation and RD decisions
    ├── DIA/HEX/UMH/TESA search per preset
    ├── subme 0–11 refinement and exact costMv/lambda behavior
    ├── chroma ME, mixed/multi-reference and weighted prediction
    ├── quantized-residual RD finalists and exact syntax costs
    ├── trellis/psy-RD integration
    └── depends on: P0, P3
        └── unlocks: P2 and all non-early presets

P5  B-frames, slicetype and lookahead
    ├── DPB/reference lists and decode/display ordering
    ├── direct and bi-prediction, B-RD and B-pyramid
    ├── scenecut, slicetype, lowres costs and lookahead
    ├── MB-tree and adaptive B decisions
    └── depends on: P3, P4
        └── unlocks: medium/slow/slower/veryslow/placebo

P6  Complete entropy syntax
    ├── inter/B CAVLC syntax and packet assembly
    ├── inter/B CABAC syntax, contexts, MVD/ref/CBP/QP delta
    ├── CAVLC and CABAC trellis paths
    └── depends on: P0, P3, P4, P5
        └── unlocks: byte-exact streams for every picture type

P7  Rate control and VBV
    ├── fixed-QP/CQP golden paths
    ├── x264 predictors, complexity trackers and QP clipping
    ├── VBV/HRD, ABR/CRF, two-pass and filler behavior
    ├── MB-tree propagation and per-frame QP parity
    └── depends on: P2, P5, P6
        └── unlocks: matched-rate and live/OBS parity

P8  Corpus and regression matrix
    ├── short diverse clips from D:\Videos
    ├── fixed-QP and matched-rate runs for every preset
    ├── CAVLC/CABAC, recon, determinism and decode checks
    ├── first-difference reports and retained golden hashes
    └── depends on: P0; runs continuously with P1–P7

P9  Throughput and production optimization
    ├── causal wavefronts/parallel independent MBs
    ├── subgroup/tiled paths only after parity proof
    ├── 1080p60 process/loop fps and memory measurements
    └── depends on: P2–P8; never relax a parity gate for speed

P10 Repository and release hygiene
    ├── consolidate stale status docs and branches
    ├── update INVENTORY and parity dashboard
    ├── decide root license/GPL distribution policy
    └── depends on: all verified increments
```

## 5. Test corpus plan

- Treat `D:\Videos` as read-only source media. Do not write decoded YUV, H.264, probe, or temporary outputs there; the D: drive is nearly full.
- Put generated files under the worktree's ignored `build/parity/` directory on E:.
- Select a small diverse set first: short duration, different resolutions/frame rates, motion/text/static/duplicate content, and both gameplay and screen-capture material.
- Record exact source path, width, height, fps, frame count, duration, codec, and SHA-256 in `docs/parity-corpus.json` or the ignored build manifest.
- Start with fixed QP and a single IDR, then IDR+P, then B/lookahead cases, then longer multi-GOP clips.
- Keep full-resolution 1080p60 clips for the final throughput and matched-rate gates, not for the first debugging iterations.

## 6. Required checks per increment

```powershell
cmake -S . -B build -A x64 -DWX_REQUIRE_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

For golden comparisons, additionally run the parity harness for every applicable preset/entropy case and require:

- exact stream hash or an explicitly documented header-only exception;
- clean `ffmpeg -err_detect explode` decode;
- byte-exact reconstruction;
- identical repeated-encode hashes;
- no previously passing test regressions.

## 7. Golden-stream matrix runner

```powershell
python harness/parity.py `
  --encoder build/Release/vk264.exe --reference /path/to/pinned/x264.exe `
  --input D:\Videos\clip.yuv --out build/parity/run `
  --width 720 --height 1280 --frames 1 120 --fps 24 --qp 30 --gop 120 `
  --presets ultrafast superfast --entropies cavlc cabac --check-recon
```

Use `--require full` for the acceptance gate (the default). `--require
sei-stripped` is only a diagnostic mode and must not be used to mark a preset
verified. A local golden manifest can be supplied with repeated
`--golden preset:entropy:frames[:sei-stripped]=path` arguments when the
reference executable is not available.

For pure x264 `ultrafast` default-stream comparisons, add `--parity-default 1`
to the constrained Vk264 flags. This enables AUD removal, automatic level and
MV-range selection, and the pure-default `psy_rd=1.00:0.00` settings SEI. The
CLI still exposes the constrained profile through `--preset fast` plus parity
flags; a same-name `--preset ultrafast` alias remains a separate integration
step.

Superfast pure defaults are a separate, larger feature set. The core-164 probe
shows CABAC, B-frames, 8×8 DCT, deblocking, weighted prediction, and scene-cut
analysis enabled, whereas the byte-exact constrained profile explicitly
disables those features. Do not treat `--parity-default 1` on the superfast
constrained profile as pure-preset parity; that work remains separate.

## 8. Dashboard maintenance

Edit `docs/parity_progress.json` with verified counts and statuses, then run:

```powershell
python tools/render_parity_dashboard.py
```

The script uses Pillow and writes `docs/parity-progress.png`. Do not mark a preset verified from a branch report alone; record the commit and test evidence in the JSON note.

## 9. PR sequence

1. P0 harness/map/dashboard.
2. P1 header and early-tier increments.
3. P3/P4 decision increments, one subsystem per PR.
4. P5 B/lookahead increments.
5. P6 entropy completion.
6. P7 rate control and matched-rate matrix.
7. P9 optimization and final full-matrix verification.

Each PR should contain a small, reviewable change with its test evidence. Merge after checks pass, then update the dashboard and continue.
