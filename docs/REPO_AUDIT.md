# Repository audit (2026-12-11)

Full-project review of `feat/bframes-lookahead` (HEAD `3a9351b`): source,
shaders, harness, OBS plugin, build system, docs and repo hygiene.
Findings are ranked by impact. Items marked **FIXED** were changed in the
accompanying commit; everything else is a recommendation, not a silent
rewrite of encoder behaviour.

## What is genuinely good

- **Byte-exact verification culture.** `harness/check.py` runs 13 synthetic
  cases and compares the shader reconstruction sample-for-sample against an
  independent FFmpeg decode, plus determinism (re-encode must be identical).
  Most hobby encoders never get this far.
- **Measured, documented rejections.** `docs/improvement_roadmap.md` records
  dozens of tried-and-reverted levers with numbers, instead of folklore.
  The acceptance gates (matched-rate VMAF/PSNR, ±5% rate, ≥100 loop fps,
  `ffmpeg -err_detect explode` clean) are the right discipline.
- **Shader ABI is documented at the seams** (`SHADER-ABI:` comments in
  `src/gpu.cpp`, `shaders/layout.glsl`), which matters because host and GLSL
  layouts must agree word-for-word.
- The CAVLC shipping path is conformant and tested; experimental CABAC/B
  work is gated off it (that gating is what kept the default stream valid).

## Flaws, ranked

### 1. Rate control is still the dominant quality bug (known, unresolved)
Fixed-QP output is within ~0.6 dB luma of x264-slow on the reference clip,
but ABR on duplicated-capture content has measured 18–21 Mb/s against a
6 Mb/s target, and matched-rate quality trails x264-slow by ~2.6 VMAF
(−2.62 VMAF, +21.8% BD-rate on `obs_new_src.yuv`, per the roadmap).
Thirteen adaptive-floor variants were tried and reverted. This is a
`.6`-class structural problem (QP-independent complexity signal), not a
tuning knob — see roadmap §3b-extra. **Not fixed here; do not re-attempt
the listed variants without a new complexity signal.**

### 2. Experimental CABAC diverges at macroblock 1 (known, unresolved)
The arithmetic coder itself is proven byte-identical to x264's
(`tools/cabac_ref`, roadmap 2026-11-28 entries); the *binarization* fed to
it diverges starting at MB1's neighbour-dependent contexts. Until MB≥1
bins match x264's, native CABAC cannot ship. Meanwhile the branch pays
real costs for dead groundwork — addressed partially below (**FIXED**):
the pipeline was created (shader load + compile) on every `EncoderGpu`
construction, three times per two-pass run, and was never destroyed in
the destructor — a per-instance Vulkan object leak. It is now opt-in via
`VK264_CABAC_PIPELINE`, and the destructor destroys it. The two SSBOs
(bindings 15/16) remain allocated; removing them is safe only together
with a descriptor-layout change, so that is left to the CABAC work.

### 3. B-frame path is conformant but not reconstruction-exact (known)

**2026-12-26 update:** scheduler-declared IDRs are now propagated through
`PictureInfo` and BAux, fixing later-GOP IDR emission. The constrained
six-frame CAVLC B-wave smoke passes frame-count, clean-decode, cropped
reconstruction, deterministic-repeat, and wave/serial equality checks. This
is a checkpoint, not general B-frame verification: multi-B/BREF, B RD,
CABAC, and other fixtures remain open.

Streams decode cleanly, but frames 3–5 of the 320×180 fixture mismatch
FFmpeg's reconstruction (~456–480 luma samples, originating in the
deblocked P4 anchor that B3 references). Any `--bframes 1` output is
therefore *decodable but not encoder-verified* — the harness's byte-exact
gate would fail it. **FIXED (minor):** the B path also printed one stderr
line per frame unconditionally, which `check.py` treats as failure
(any stderr → raise) and which is log spam at 60 fps. Now behind
`VK264_DEBUG`.

### 4. The CLI loads the entire input into RAM
`src/main.cpp` allocates `frameCount × frameBytes` before encoding
(1080p ≈ 3.1 MB/frame; the parser allows up to 1,000,000 frames).
A 600-frame clip is ~1.9 GB; long captures will OOM or swap-thrash
despite the GPU ring existing precisely to stream. The two-pass planner
genuinely needs random access, but the plain ABR/fixed-QP path does not.
**Recommendation:** stream frames through the ring (bounded buffer,
e.g. 64 frames) when `--twopass` is off; keep the preload only for
two-pass. Not done here — it changes the probe/main loops and needs
GPU-test verification this environment cannot currently provide (below).

### 5. `main.cpp` does too much, twice
746 lines contain: argument parsing, the two-pass planner (~250 lines),
the probe encode loop, the final encode loop, the B-frame schedule, and
JSON reporting. The ring drain/record logic is duplicated between probe
and final loops — exactly the pattern that produced the fixed
"tiny clips read uninitialised ring slots" bug. **Recommendation:**
extract `encodeRange(frames, sink, ring)` used by both passes; the
two-pass planner is a pure function of per-frame probe bits and should
be unit-testable without a GPU.

### 6. `argv` was mutated in place to strip `--timestamps`
**FIXED.** The old code shifted the caller's `argv` down over itself.
For the standalone CLI that happened to work; for any embedding/OBS-style
caller it corrupts process arguments. Filtering now builds a private
pointer vector.

### 7. Tests could pass vacuously
**FIXED.** If Python/FFmpeg/FFprobe were missing, CMake registered *zero*
tests and `ctest` still exited 0. Now: a warning names the missing
reconstruction tests, `WX_REQUIRE_TESTS=ON` makes it fatal, and two
GPU-free CLI smoke tests (`cli_help`, `cli_list_presets`) are always
registered under `BUILD_TESTING`.

### 8. No CI existed
**FIXED (best effort).** Added `.github/workflows/build.yml`: Windows
build (compiling every shader, which is what catches a missing `.spv`
registration), Python syntax checks, CLI smoke tests. GPU reconstruction
tests run non-blocking on hosted runners, which may lack a real compute
device — treat a green build as "compiles and CLI works", not "encoder
verified"; that still requires a GPU machine running full `ctest`.

### 9. Repo hygiene — 406 tracked files, 339 of them vendored
- `x264-vulkan/` is a full x264 tree committed in-tree (not a submodule),
  including asm for mips/loongarch/arm the Windows build never compiles.
  Provenance/patch discipline lives only in `x264-vulkan/vulkan/INVENTORY.md`.
  **Recommendation:** submodule + patch series, or at minimum a
  `VENDORED.md` recording upstream commit and every local patch.
- `handoff/Vk264-Vulkan-Opencode.zip` (1.9 MB binary snapshot of the
  import commit) was tracked in git. **FIXED:** untracked
  (`git rm --cached`, file kept locally, `*.zip` under `handoff/` ignored).
  Note: removing it from *history* needs a rewrite — not done unilaterally.
- `.gitignore` missed `*.exe` generally (only one filename), probe
  outputs (`*.probe*.h264`), `clips/` (referenced by the README but not
  ignored — one `git add .` away from committing gigabytes of YUV), and
  editor/VS artefacts. **FIXED.** Four stray `*.obj` files and a stale
  `build/` tree sit in the working copy; ignored, but worth deleting.
- ~150 remote branches and a default branch named `vk264-phoenix` make
  "what is shipping?" unanswerable from the repo alone. **Recommendation:**
  merge or delete stale `pr/*`/`docs/*` branches, rename the default to
  `main` when the CABAC/B branch lands, and say in the README which
  branch is supported.

### 10. No root license — and the tree contains GPL code
`x264-vulkan/COPYING` is GPL-2.0; the CAVLC tables are BSD (OpenH264,
`src/OPENH264_LICENSE.txt`); the project's own code has no license at
all. Because `vk264` links `x264_vulkan_backend`, *distribution* of
built binaries likely carries GPL obligations regardless of intent.
**This needs the owner's decision** (e.g. GPL-2.0-or-later for the whole
tree, or separating the x264 backend so the native encoder can be
licensed independently) — an auditor should not guess it. Until then,
treat binaries as all-rights-reserved and source as source-available.

### 11. Docs contradict themselves at the seams
`improvement_roadmap.md` is excellent as a lab notebook but its header
claims "HEAD `0451b2d` plus local uncommitted fixes" on a branch that is
now pushed and merged through dozens of commits; B-frames are declared
both "FIXED" and parity-failing within a few pages (both true:
conformance fixed, recon parity not — but a reader must excavate that);
entries are dated 2026-11-28 while describing same-day uncommitted work.
**Recommendation:** freeze the roadmap as history, and keep a short
current-status section (this file's "open blockers" list is a start)
that is updated per merge.

### 12. Standalone CABAC tools don't build from a clean tree
`tools/cabac_parity.cpp` / `cabac_gpu_seq.cpp` include `cabac_tables.h`,
which exists nowhere in the repo (the generator emits
`build/cabac_ref_tables.h`, a different name, for the ref tool). These
are valuable differential instruments — one of them contains the proof
in flaw #2 — but a new contributor cannot compile them without reverse-
engineering the manual steps, which is presumably how root-level `.obj`
litter happened. **Recommendation:** one CMake option
(`WX_BUILD_CABAC_TOOLS`) generating the header and building all three
tools into the build dir. Not wired here because the header-name
mismatch needs a decision from whoever maintains the scripts.

### 13. Smaller items
- `shaders/cabac_smoke.comp` is compiled by nothing and referenced by
  nothing (the CMake shader list omits it). Either register it or delete it.
- `twoPass` probe files (`<out>.probe34.h264` etc.) are written next to
  the output and never cleaned up; fine for debugging, worth a
  `--keep-probes` note — at minimum they're now git-ignored.
- `frameCount`'s 1,000,000 cap paired with flaw #4 is a promise the
  allocator cannot keep; see #4.
- The OBS plugin builds two near-identical modules (`obs-vk264`,
  `obs-vk264`) sharing `src/gpu.cpp`; any ABI change must be smoke-tested
  in both. That is currently manual (`obs/smoke*.c`).

## Verification performed for these fixes

- `cmake --build build --config Release` — succeeds with no warnings in
  the `vk264` target (all shaders incl. `cabac.spv` compile; the
  CABAC pipeline gate does not affect the build or the stream).
- Python syntax-checked: `harness/*.py`, `tools/*.py`.
- Full `ctest` (Release, GPU machine): **47/48 passed**, 1 skipped
  (`x264_deblock_frame_subgroup_parity`, subgroup width not suitable on
  this device). This includes the 13-case `shader_reconstruction`
  byte-exact check, both Vulkan-backend reconstruction tests, and the
  two new CLI smoke tests.
- The single failure, `x264_cavlc_packet_parity` ("Unknown kernel
  test", fails in 0.01 s), is the pre-existing failure recorded
  throughout `improvement_roadmap.md` (previously "ctest 45/46, only
  the known `x264_cavlc_packet_parity`"); these fixes do not touch the
  x264 backend or its parity harness, and the count is unchanged
  (47/48 = 45/46 + the 2 new CLI tests).
- Environment note: this machine's System32/SDK currently lack
  `vulkan-1.dll` (the executable exits `0xC0000135` before `main`);
  the suite was run with a Vulkan loader placed on `PATH` for the
  test process only. Nothing in the repo should depend on that.

## Recommended order of future work

1. Run the full test suite on a GPU machine; land this audit's fixes.
2. Decide the license (#10) before any binary distribution beyond personal use.
3. Stream input instead of whole-file preload (#4); de-duplicate probe/final
   loops (#5) — both are prerequisites for safe long-clip OBS use.
4. Submodule or patch-series the vendored x264 (#9); prune branches.
5. CABAC MB≥1 binarization differential (#2) — the single biggest
   quality-per-bit lever left (~3% bits + the chroma gap rides on it).
6. B-frame recon parity (#3), then B/lookahead rate impact.
7. ABR complexity signal (#1) — research-grade, needs the thumbnail SAD
   replaced by a QP-independent per-frame complexity estimate.
