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
