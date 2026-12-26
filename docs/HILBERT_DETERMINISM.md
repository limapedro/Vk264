# Hilbert: determinism audit and contract

Branch `hilbert` (from `v0.3-asuka` @ Wave 27 merge `814fc0d`).

## The finding

Vk264's byte-identical repeated encodes were **empirical, not architectural**.
On the development GPU (RX 7600) repeated encodes hash-identical across every
fixture we measured, because workgroup retirement order happens to be regular
for these dispatch shapes. Nothing in the shader graph *guaranteed* it:

- at least one live cross-workgroup read/write race existed (below);
- several stages were safe only by an invariant that was nowhere enforced or
  documented (seed snapshot in motion, slice-local sequential residual,
  deblock wavefronts), and one comment in `residual.comp` actively claimed
  neighbour values could be stale/overwritten concurrently.

Determinism must be a property of the schedule, not of the scheduler. This
branch ports the codebase under that contract, keeping shader math identical
wherever the math was not itself the race.

## Contract (enforced per stage)

- **R1 — Immutable inputs only across workgroups.** A dispatch may read
  another workgroup's outputs only if a pipeline barrier separates the
  dispatches. Within one dispatch, workgroups read only buffers no
  workgroup writes during that dispatch (source, references, pyramid).
- **R2 — Causal neighbours are sequential or wave-gated.** MB N may read
  MB M<N's recon/matches/coefficients only if (a) both are in the same
  workgroup processed in raster order with a buffer barrier between MBs, or
  (b) a dispatch barrier / wavefront dispatch guarantees M finished.
- **R3 — No scheduling-dependent choices.** Any predicate that can change
  coded syntax (RD decisions, predictors, guards, skip) must read only
  final, immutable values at its point of evaluation.
- **R4 — Reductions are fixed-order or order-insensitive.** Sequential
  single-invocation scans, fixed shared-memory reduction trees, or
  commutative atomics (OR on disjoint fields). No float atomics anywhere
  (verified: none exist in shaders/).

## Audit (stage by stage, at branch creation)

| Stage | Dispatch shape | Neighbour reads | Verdict |
|---|---|---|---|
| Pyramid, HalfPel | per-pixel | source/pyramid only | Safe (R1) |
| Motion | per-MB (+part rows) | own MB slots only (motion.comp:98,159) | Safe |
| Spatial | per-MB | seeds from motion snapshot region `motionSeedIndex` (layout.glsl:160), written by Motion, read-only during Spatial; writes own slot0 | Safe (R1 snapshot) — verified, not a race |
| OlderReferences | per-MB | own slot0 + own candidate slots | Safe |
| Residual (paired) | 1 workgroup/slice, raster-sequential | left/top/top-right/top-left gated slice-local (`haveLeft/haveTop`), predecessor MBs final via per-MB buffer barrier | Safe (R2a) |
| Residual (IDR wavefront) | anti-diagonal waves, barrier per wave | top/left/top-left are earlier waves; predictor helpers unreachable (all-intra gates) | Safe (R2b) |
| Residual RD helpers | (in residual) | `interPredictorRd`/`skipPredictor` slice-local sequential | Safe; stale comment corrected |
| FlatIntra | 1 workgroup/slice, sequential | **guard read `isIntraMb` of below/right neighbours in *other* slices while their workgroup could write mode — RACE** | **FIXED** (scoped to same-slice neighbours by local index; cross-slice neighbours never predict from this MB) |
| MbFlags | 1 workgroup/slice | matches/coefficients immutable (post-barrier); shared reduction tree fixed-order | Safe |
| Deblock mode 1 | 1 workgroup/slice, sequential | neighbour recon words finalised in-order | Safe (R2a) |
| Deblock mode 2 (frame) | tile wavefront, barrier per wave | left/top neighbours are earlier waves; within-tile local wavefront + barriers; disjoint word writes per wave (argued in shader comments) | Safe (R2b) — corner argument recorded, see below |
| MbEntropy (parallel CAVLC) | per-MB | matches/mbSyntax/coefficients immutable (post-barriers); `pairedPredictor` neighbour reads are final values | Safe (R1) |
| Entropy legacy | 1 invocation/slice, sequential | same | Safe |
| SliceOffsets/Bodies/EPB | parallel chunks | `atomicOr` on disjoint bit fields; OR is commutative | Safe (R4) |
| Cabac | 1 workgroup/slice, sequential | coefficients/matches/mbSyntax immutable | Safe |
| Scan (RC) | 1 invocation | reads MbFlags stats; sequential float RC state | Safe (R4) |
| Assemble | per-slice | disjoint output regions at scan prefix offsets | Safe |
| Host ring (WX_RING) | async submissions | **already force-disabled** with serialised-queue determinism comment (gpu.cpp:265-278) | Safe; keep disabled |

Deblock-frame corner argument (mode 2): tiles are dispatched in
(u+v) waves with a pipeline barrier between waves. In skewed coordinates a
MB depends only on left/top/top-right neighbours, each strictly reducing
u or v, hence in an earlier wave or an earlier local wavefront step inside
the tile (which has its own barriers). Two tiles in the same dispatch wave
are diagonal neighbours; a MB's left/top neighbours lie in strictly earlier
waves, so no word is read or written concurrently by two tiles in one
dispatch. Each recon word is written by its owner MB and later by the
right/below neighbour MBs, which are strictly later in wave order.

## Full-code audit (Hilbert phase 1, extended)

Beyond the stage table above, the rest of the tree was audited:

**Native shaders not covered by the first table**

- `pyramid.comp`: per-pixel; reads source + previous reference (immutable
  during the frame, R1); writes own quarter pixel. Safe.
- `halfpel.comp`: shared-tile stencil over the reference buffer; writes
  own output pixels; barriers inside the tile. Safe.
- `motion.comp`: per-MB (×partition-row) parallel; seeds come from the
  pyramid of its own MB; writes only its own slot/seed region
  (motion.comp:98,159). No neighbour reads. Safe.
- `older_references.comp`: per-MB parallel; reads own slot0 MV + own
  candidate slots (Motion/Spatial outputs, dispatch barrier before it);
  writes own MB only. Safe.
- `trellis.glsl` / `rdcost.glsl` / `transform.glsl`: pure functions of
  invocation-local data inside residual/spatial. Safe.
- `slice_offsets.comp`: sequential loop per slice invocation over
  `mbSyntax.y` lengths (MbEntropy output, barrier-separated); writes own
  slice offsets. Safe.
- `slice_bodies.comp` / `slice_epb.comp`: `atomicOr` only on disjoint bit
  fields (neighbouring MBs/chunks sharing a word); OR is commutative and
  the three EPB passes are barrier-separated dispatches. Safe (R4).
- `assemble.comp`: per-slice copy into disjoint output ranges (scan
  prefix offsets). Safe.
- `cabac_smoke.comp`: compile-only smoke shader, never dispatched. N/A.

**Host code (`src/`)**

- No threads, no OpenMP, no host atomics in the encode path (grep-verified).
  Single compute queue; frames serialised by fence waits. `WX_RING`
  async overlap is force-disabled in `init()` (gpu.cpp:265-278) — keep it
  disabled; re-enabling it requires re-proving R1 for shared scratch.
- `std::chrono` uses are reporting-only (`seconds()` feeds JSON stats and
  `frameMs`, never a decision). `frame_source.hpp`'s `unordered_map` is a
  keyed frame cache with deque eviction — iteration order never affects
  output bytes.
- Planner/two-pass/RC host math is single-threaded with fixed loop order;
  float ops there are scalar and replay-identical on one binary/platform.
  (Cross-platform float reproducibility is out of scope: determinism here
  means same build + same input + same GPU driver stack → same bytes.)

**Out of scope for this branch (separate ports, same contract applies)**

- `x264-vulkan/` (the wx264 backend): a full x86-x264-derived tree with
  its own frame-parallel shaders. Spot-checked hazard patterns:
  `atomicOr` on disjoint fields (`cavlc_frame.comp`, `cavlc_packet.comp`)
  and integer `atomicAdd` counters (`inter_frame.comp:191`) are
  order-insensitive (R4-safe); a stage-by-stage audit equivalent to the
  table above remains future work before that backend claims determinism.
- `obs/` plugin host code: shares the native encoder entry points; no
  independent pixel pipeline of its own to audit.
- `harness/`, `tests/`, `tools/`: test/oracle tooling. Fixture RNGs are
  seeded (`random.Random(491)` etc.); they consume encoder output, never
  feed decisions back into it.

**Net result of the full audit:** the flat-intra guard race fixed in
phase 1 was the only confirmed live cross-workgroup race in the native
encoder. Every other stage either snapshot-separates its inputs (spatial
seeds), is slice/workgroup-sequential (residual, cabac, legacy entropy,
deblock mode 1), is wavefront-scheduled with dispatch barriers
(deblock mode 2, IDR residual), or reduces in fixed/commutative order
(scan, slice assembly, MbFlags tree). The port work remaining is
verification depth (targeted repeat-hash tests per configuration class),
not rewrites.

## Preset-by-preset parity progress

Current state (integrated rerun on 2026-12-23, full Annex-B comparison on the
120f 720x1280@24 fixture unless noted). The integrated branch now reproduces
all eight early full x264 streams, including the core-164 settings SEI. A
preset counts as fully done only when IDR 1f and IDR+119P/120f are
byte-identical in **both** CAVLC and CABAC, recon == x264 decode,
decode-clean, and repeated encodes identical; broader QP/corpus coverage and
CI reference regeneration remain separate gates.

|preset|x264 target|Vk264 flags|status|commit|
|---|---|---|---|---|
|ultrafast|pure `--preset ultrafast` (+`--cabac`)|`--preset fast --ref 1 --deblock 0 --subpel 0 --parity 1 [--cabac 1]`|**full local golden match; broader verification pending** (CAVLC+CABAC, QP22/30/38)|88d6c86, 1469316, 7daf252|
|superfast|preset + `--no-8x8dct --no-deblock --aq-mode 0 --scenecut 0 --bframes 0 --weightp 0 --psy-rd 0:0 --level 4.2 --aud --qp 30 --fps 24` (+`--cabac`)|same + `--intra46 1 --psubme 1 [--cabac 1]`|**full local golden match; broader verification pending** (CAVLC+CABAC)|e4ed1d9|
|veryfast|preset + isolation overrides TBD|`--preset fast --ref 1 --deblock 0 --subpel 0 --parity 1 --intra46 1 --psubme 2 --partitions 1 [--cabac 0|1]`|partitioned CAVLC and CABAC byte-exact through 120 frames; low-level MV-range golden also passes; broader verification pending|`0536ff8`|
|faster|constrained P16 refs=1/2 and refs=2 partitions: subme=4, HEX|`--preset fast --ref 1 or 2 --deblock 0 --subpel 0 --parity 1 --intra46 1 --psubme 4 [--partitions 1] [--cabac 0|1]`|**P16 refs=1/2 small goldens and 16/16 P16 corpus streams pass in serial and wave; refs=2 partitions pass small goldens and 8/8 larger corpus byte comparisons; full normal faster pending** (trellis=1, defaults, subme>=6 RD)|this branch|
|fast|TBD|TBD|pending: subme=6, `i_mbrd=1` RD|—|
|medium|TBD|TBD|pending: subme=7 default|—|
|slow|TBD|TBD|pending: subme=8, trellis=2, ref=5|—|
|slower|TBD|TBD|pending: UMH, PSUB8x8, ref=8|—|
|veryslow|TBD|TBD|pending: UMH/subme=10/QPRD/ref=16/bframes=8|—|
|placebo|TBD|TBD|pending: TESA/subme=11/bframes=16|—|

### Ultrafast default-stream update

The constrained ultrafast profile remains byte-exact with the pinned reference
options. The pure-default mode (`--parity-default 1`) now also matches pure
x264 `ultrafast` pinned fixed-QP streams: it removes AUD NALs, selects the automatic
level and MV range, and emits the default `psy_rd=1.00:0.00` settings SEI.
The expanded `harness/parity_serial_golden.py` suite passes 42 cases in both
serial and wave modes, including QP 22/30/38, CAVLC/CABAC, six constrained
faster P16 refs=2 cases, six refs=1 P16 cases, six refs=2 partition cases,
and pure-default level 1.1/3.0 streams. A separate 18-case short QP matrix
also passes. The same-name `--preset ultrafast` CLI alias and broader
corpus/CI regeneration remain separate integration gates.

### Faster P16 update

The constrained faster P16 profile now preserves ref0's completed search MV
through the subme=4 multi-reference early P_SKIP path, predicts P_SKIP and
the early probe against ref0, and clips the subme>=3 predictor with x264's
`mv_limit_fpel` range. The 14-frame QP38 CAVLC repro is byte-identical in
both scheduler modes. Six pinned QP/entropy goldens and 16/16 low494/social720
16-frame corpus streams pass in serial and wave, including deterministic
repeats, clean decode, decoded-reference equality and reconstruction checks.
The full 54-test CTest suite passes with the existing subgroup skip. Normal
faster P8x8 analysis, trellis=1 and default features remain separate work.

### Superfast scope

Pure x264 `superfast` defaults are not equivalent to the constrained parity
profile. The core-164 reference enables CABAC, B-frames, 8×8 DCT, deblocking,
weighted prediction, and scene-cut analysis by default. The current byte-exact
superfast work therefore keeps those features explicitly constrained off and
does not claim pure-default preset parity. B-frame, transform-size, deblocking,
and weighted-prediction support must land before that alias can be made exact.

Cross-cutting gaps (all presets): SEI emission for higher presets and rate-control
modes; I8x8 signalling with transform8 on; RD (`i_mbrd>0`); trellis; B-frames;
weighted pred; AQ/ABR; broader QP/corpus and CI reference regeneration. The default
partitioned P wave/count scheduler is still a bounded heuristic without a convergence
check; `VK264_PARITY_SERIAL=1` selects the exact raster path for comparison.

## x264 parity baseline (the actual Hilbert goal)

Determinism is necessary but not sufficient: the end goal is **byte-exact
output vs x264 at matched preset/params**. Measured 2026-12-16 on the
120f fixture (720x1280@24, QP30; `harness/compare_x264_presets.py`):

|preset|vk264 B|vk264 Y|vk264 sha|x264 B|x264 Y|x264 sha|byte-exact|
|---|---|---|---|---|---|---|---|
|fast|726,336|43.09|b7e823485dec|369,033|44.57|3ebfd86a460a|no|
|medium|646,836|41.97|80fb4b1a950f|362,260|44.50|30235c7c926c|no|
|slow|648,336|41.97|d1fa8e837229|352,416|44.44|88d2163129cc|no|
|veryslow|650,308|41.92|31b48fd618ac|319,255|45.35|284326f99a2a|no|

No preset is byte-exact; streams diverge at byte 4 (Vk264 emits AUD,
x264 does not by default). Structural first divergences, in order:

1. **AUD/SEI**: Vk264 always emits AUD; x264 emits a settings SEI instead.
   Parity mode must match both choices (SEI text is a literal option dump).
2. **SPS**: identical through `pic_struct_present_flag`; Vk264 then ends
   the SPS (`bitstream_restriction_flag=0`), x264 writes restriction VUI
   (`motion_vectors_over_pic_boundaries=1`, denoms 0, log2 mv lengths 11).
3. **PPS**: `weighted_pred_flag` (vk 0 vs x264 slow 1 — also adds a
   pred_weight_table to P slice headers), `transform_8x8_mode_flag` +
   `pic_scaling_matrix_present_flag` + `second_chroma_qp_index_offset=-2`
   (x264 writes all three; Vk264 writes none).
4. **Slice headers**: IDR `slice_qp_delta` vk 0 vs x264 −3 (x264 ip_ratio
   1.40 applied to IDR QP at QP30 ⇒ QP27); Vk264 CABAC uses paired-row
   slices (40/frame) vs x264 single slice.
5. **Decisions**: frame0 MB types agree on only 52.9% (x264 slow codes
   47% I4x4, Vk264 100% I16). P-frame decisions diverge further (x264 RD
   mode decisions, partitions, trellis=2, weighted pred, AQ, B-frames,
   lookahead/mbtree — Vk264 preset mapping currently mirrors only
   refs/radius/candidates; see presets.hpp comment).

Constrained attempt (x264 `--preset slow --bframes 0 --aq-mode 0
--scenecut 0 --keyint 120 --level 4.2` vs Vk264 `--preset slow --gop 120`):
438,983 B vs 648,336 B — still nowhere near byte-exact. Remaining deltas
above (weighted_pred still on in that run; needs `--weightp 0`; 8x8dct
PPS fields; AUD/SEI; slice structure; IDR QP offset) are header-level and
fixable mechanically. Decision-level parity is the long pole:

- **P0 headers**: SPS restriction VUI, PPS field completeness under a
  parity flag, IDR qp_delta formula, AUD/SEI emission matching.
- **P1 IDR decisions**: I4x4 search with x264's analyse.c SATD+lambda
  scoring and neighbour prediction, trellis quant parity (byteexact
  drivers exist), single-slice CABAC IDR option.
- **P2 P decisions**: identical ME (dia/umh per preset + subme chain),
  partitions, RD mode decisions (rdo.c), CABAC bit-exact entropy (mostly
  mirrored already; cabac packet-parity tests are the gate).
- **P3 rate control**: x264 CRF/CQP path only after P0–P2; ABR/mbtree
  parity is a separate project.

Until P2, any "byte-exact" claim would be false; the table above is the
baseline to beat, preset by preset.

### Parity results (2026-12-17, `--parity 1`, SEI-stripped)

Target: x264 `--preset ultrafast` (+`--cabac` variant) QP30/QP38,
720x1280@24, vs Vk264 `--preset fast --ref 1 --deblock 0 --subpel 0
--parity 1 [--cabac 1]`. Ported decision-exactly: dia ME (SAD +
costMv epilogue), probe_pskip + encode-time skip conversion, per-plane
chroma decimation (inter only), luma group decimation, fast-intra plane
gating, temporal candidates, single-slice P, flat-intra disabled.

|case|bytes|equal|SHA-256 (prefix)|
|---|---|---|---|
|IDR 1f CAVLC|29,974|yes|1375d81d67ed|
|IDR 1f CABAC|25,656|yes|7884e5678a93|
|all-intra 120f CAVLC|3,579,986|yes|9393e7411197|
|IDR+119P 120f CAVLC|704,945|yes|528469aa2e79|
|IDR+119P 120f CABAC|623,502|yes|ea5a22c82213|
|8f QP38 CAVLC|25,264|yes|031c65f55a34|
|8f QP22 CAVLC|150,443|yes|f99bdd18bb69|
|8f QP22 CABAC|134,080|yes|99fdc13770b8|

Recon == independent FFmpeg decode of the x264 stream in all cases.
Remaining gaps: SEI emission parity, matched presets above ultrafast
(I4x4/I8x8/RD/subme>0/trellis/B-frames/weighted pred/AQ/ABR), and
`ctest` packet-parity harness tests. (I4x4 and subme=1 landed with superfast
below.)

### Superfast parity (2026-12-20, `--parity 1 --intra46 1 --psubme 1`, SEI-stripped)

Target A: x264 `--preset superfast --no-8x8dct --no-deblock --aq-mode 0
--scenecut 0 --bframes 0 --weightp 0 --psy-rd 0:0 --level 4.2 --aud
--qp 30 --fps 24` (+`--cabac` variant) vs Vk264 `--preset fast --ref 1
--deblock 0 --subpel 0 --parity 1 --intra46 1 --psubme 1 [--cabac 1]`.
Ported decision-exactly: sequential I4x4 analysis (scan-order scoring/coding
into reconstruction, x3/cat shortcuts, early termination incl. i8-scaled
thresh when transform8 is on), i16-residue fdec prefill (Plane on IDR,
DC otherwise), topright splat emulation for not-yet-coded blocks, skewed
`w=2y+x` IDR waves (topright causality), subme=1 `refine_subpel` (hpel
diamond + simplified qpel step, direct 6-tap subpel SAD), pre-refine MVs in
the `mvr[]` neighbour-candidate mirror, fast-intra i16-return gate, CABAC
I4x4 (pred-mode ctx 68/69, cbp, cat-2 cbf ctx base 93, empty-I4 qpd gate,
intra16 ctx counts non-I4 neighbours only).

|case|bytes|equal|SHA-256 (prefix)|
|---|---|---|---|
|IDR 1f CAVLC|22,375|yes|b14a1b9565a8|
|IDR+119P 120f CAVLC|495,102|yes|c387a1560fb8|
|IDR 1f CABAC|19,789|yes|254c3f05257f|
|IDR+119P 120f CABAC|448,487|yes|ac2ba6d73be0|

Recon == x264 decode, decode-clean, repeated encodes byte-identical.
Remaining gaps: presets above superfast (veryfast subme=2 next), I8x8
signalling with transform8 on, RD (`i_mbrd>0`), trellis, B-frames,
weighted pred, AQ/ABR, SEI emission parity. See the preset progress table
above for the tracked queue.

## Fixed in Hilbert phase 1

1. `flat_intra.comp`: conversion guard scoped to same-slice neighbours
   (local-index based). Cross-slice neighbours (next slice's first row)
   never predict from this MB because top/left are unavailable across
   slices, so excluding them from the guard changes no legal decision —
   it only removes the race.
2. `residual.comp`: replaced the stale "neighbour workgroups may
   overwrite" comment with the actual invariant (slice-local sequential
   reads; IDR wavefront gates make the helpers unreachable there).

Everything else audited safe as-is; the port's remaining work is
verification depth, not rewrites: (a) formalise the deblock-frame corner
argument with a targeted test (solid-colour diagonal patterns at tile
corners, mode 2, repeat-hash), (b) IDR-wavefront repeat-hash test at
several sizes, (c) keep `ctest` deterministic_output green.

## Traversal note ("hilbert")

A literal Hilbert-curve MB order does **not** respect causal dependencies
(north/east neighbours can be later in the curve), so it cannot replace
raster/wavefront scheduling where intra prediction or MV prediction reads
neighbours. The port therefore keeps causal schedules (raster-sequential
slices, anti-diagonal wavefronts) and treats Hilbert ordering strictly as
a *locality* device for assigning independent MBs to workgroups inside a
wave/band — never as the dependency order. The branch name is retained as
the codename for the determinism port.

## Verification

- `vk264_unit_tests`: pass.
- `ctest -R 'shader_reconstruction|deterministic_output'`: pass.
- Full ctest: only the 3 pre-existing failures on `v0.3-asuka` HEAD
  (`x264_cavlc_packet_parity`, `x264_cabac_stream_decode`,
  `x264_cabac_raw_decode`), verified by stash+rerun on HEAD.
- Determinism stress matrix (120f fixture, each config encoded twice,
  SHA-256 compared, FFmpeg decode error-lines counted): parallel CAVLC,
  legacy partitions, fast preset, AQ on, trellis on, `--p-slice-rows 4`,
  and medium ABR 800 kb/s — all byte-identical repeats, 0 error lines.
- 120f fixture QP30 slow and full 601f clip: recon == FFmpeg decode
  byte-exact; repeated encodes byte-identical by SHA-256 (full clip
  1500 kb/s: `d6d32a5819a472e007e792fe7874f8b901980391d11b856723d1c4415d6c1910`,
  4,702,964 B; 120f QP30: `d1fa8e8372293e92e785998c7b728d84637e1367f1bf8c35
  35a8706e39b4b90d`, PSNR unchanged vs Wave 27 at 41.97 Y).

## Current parity increment (2026-12-26)

The current branch adds the constrained faster P16 refs=1 and refs=2 paths and the refs=2 P8x8/P16x8/P8x16 partition path. The refs=1 P16 enablement also fixes the previous fallback to legacy subme=0/1/2 motion search. Host profile claims now require the actual constrained flags, and non-partitioned subme=4 parity rejects more than two references instead of entering unsupported search state.

Verification evidence:

- Full `harness/parity_serial_golden.py`: 42 cases per scheduler mode, including six refs=1 P16 and six refs=2 partition cases; both wave and serial passed.
- Full CTest: 54/54 passed, with the existing `x264_deblock_frame_subgroup_parity` skip.
- Refs=2 small partition stream gates: deterministic repeat, clean decode, decoded-reference equality and reconstruction equality all passed.
- P16 refs=2 corpus: 16/16 low494/social720 streams passed in both modes with all gates.
- Larger refs=2 partition corpus: 8/8 low494/social720 QP30 streams matched byte-for-byte in both modes; this is recorded separately from the repeat/reconstruction gate suite.
- RX 7600 benchmark results and the reproducible `harness/parity_benchmark.py` command are recorded in `README.md` and `build/parity/benchmarks/social720-16f/summary.json`.

The next preset is x264 `fast`. Its subme=6 setting enables `i_mbrd=1`, so the next implementation milestone is the `rd_cost_mb`/P macroblock RD decision layer, not just another motion-search iteration count. Normal fast defaults and the other unfinished preset features remain outside the current verified claim.
