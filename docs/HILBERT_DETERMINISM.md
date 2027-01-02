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

Current state (2026-12-20, branch `hilbert`, SEI-stripped byte compare on the
120f 720x1280@24 fixture unless noted). Each row is gated: a preset counts as
done only when IDR 1f and IDR+119P/120f are byte-identical in **both** CAVLC
and CABAC, recon == x264 decode, decode-clean, repeated encodes identical.

|preset|x264 target|Vk264 flags|status|commit|
|---|---|---|---|---|
|ultrafast|pure `--preset ultrafast` (+`--cabac`)|`--preset fast --ref 1 --deblock 0 --subpel 0 --parity 1 [--cabac 1]`|**done** (CAVLC+CABAC, QP22/30/38)|88d6c86, 1469316, 7daf252|
|superfast|preset + `--no-8x8dct --no-deblock --aq-mode 0 --scenecut 0 --bframes 0 --weightp 0 --psy-rd 0:0 --level 4.2 --aud --qp 30 --fps 24` (+`--cabac`)|same + `--intra46 1 --psubme 1 [--cabac 1]`|**done** (CAVLC+CABAC)|e4ed1d9|
|veryfast|preset + `--no-8x8dct --no-deblock --aq-mode 0 --scenecut 0 --bframes 0 --weightp 0 --psy-rd 0:0 --level 4.2 --aud --qp 30 --fps 24` (+`--cabac`)|same + `--intra46 1 --psubme 2 --pme 1 [--cabac 1]`|**CAVLC done** (IDR + 120f exact); CABAC IDR exact, P CABAC in progress|2587d24, this branch|
|faster|TBD|TBD|pending: subme=4, ref=2|—|
|fast|TBD|TBD|pending: subme=6, `i_mbrd=1` RD|—|
|medium|TBD|TBD|pending: subme=7 default|—|
|slow|TBD|TBD|pending: subme=8, trellis=2, ref=5|—|
|slower|TBD|TBD|pending: UMH, PSUB8x8, ref=8|—|
|veryslow|TBD|TBD|pending: UMH/subme=10/QPRD/ref=16/bframes=8|—|
|placebo|TBD|TBD|pending: TESA/subme=11/bframes=16|—|

Cross-cutting gaps (all presets): SEI emission parity; I8x8 signalling with
transform8 on; RD (`i_mbrd>0`); trellis; B-frames; weighted pred; AQ/ABR;
`ctest` packet-parity harness tests (3 pre-existing failures).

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

### Veryfast CAVLC parity (this branch, `--parity 1 --intra46 1 --psubme 2 --pme 1`)

Target A: x264 `--preset veryfast --no-8x8dct --no-deblock --aq-mode 0
--scenecut 0 --bframes 0 --weightp 0 --psy-rd 0:0 --level 4.2 --aud
--qp 30 --fps 24` with default HEX ME, SEI-stripped; Vk264 `--preset fast
--qp 30 --ref 1 --deblock 0 --subpel 0 --parity 1 --intra46 1 --psubme 2
--pme 1`. Ported to x264 `analyse.c`/`me.c`/`mvpred.c` semantics: HEX+DIA
ME with packed tags, subme=2 refine_subpel (SAD hpel diamond, SATD re-eval,
SATD qpel diamond), per-partition `i_satd8x8` estimates and early
termination, cache-accurate MV predictors for 16x16/8x8/16x8/8x16 and
P_8x8 entropy syntax, post-refine qpel partition cost sums, and
P-slice intra decision gates.

|case|bytes|equal|SHA-256 (prefix)|
|---|---|---|---|
|IDR 1f CAVLC|21,746|yes|d8e7ff16cc30|
|IDR 1f CABAC|19,066|yes|ba43f2f6ebd2|
|8f CAVLC|41,788|yes|b64e5522dba0|
|8f CABAC|37,628|yes|0151e68f51eb|
|IDR+119P 120f CAVLC|476,089|yes|737e3ca69bf8|

Recon == x264 decode, decode-clean (0 FFmpeg error lines), repeated
encodes byte-identical. Remaining gap: veryfast 120f P-slice CABAC has a
4-byte divergence (first diff at byte 87,142); 8f CABAC is exact and P CABAC
is decode-clean.

### Deterministic parity-path performance

The parity path was profiled with `WX_PROFILE` (99.7% of wall time in GPU
fence wait) and A/B stage-skipping (75% in `motion.comp`, 18% in wave
barriers, 6% in `residual.comp`). Three exactness-preserving optimizations
were applied:

1. `motion.comp` reads `halfpel.comp`'s precomputed 6-tap h/v/diag planes
   (`lumaHalf`) instead of evaluating 36-tap filters per SAD/SATD pixel.
2. Parity ME runs all 32 workgroup lanes through identical decisions and
   splits SAD/SATD pixels across the subgroup with `subgroupAdd` (integer
   addition is associative/commutative, so results are bit-identical), with
   only lane 0 writing `matches[]`.
3. The exact raster intra-prefix counts fixed point (`parity_counts`) needs
   one extra wave pass, not two, and `parity_counts` sets `BAux[15]` so that
   extra pass early-outs in both shaders when no fast-intra gate actually
   flips (single command-buffer submission, fully deterministic).

Measured on the 120f 720×1280@24 QP30 fixture (encode_loop_fps):

|config|before|after|speedup|
|---|---|---|---|
|ultrafast CAVLC|4.37 fps|7.94 fps|1.82×|
|ultrafast CABAC|3.47 fps|6.32 fps|1.82×|
|superfast CAVLC|1.65 fps|7.40 fps|4.48×|
|superfast CABAC|1.52 fps|6.11 fps|4.02×|
|veryfast CAVLC|0.62 fps|7.00 fps|11.29×|
|veryfast CABAC (8f)|0.55 fps|5.47 fps|9.95×|

All byte-exact SHAs unchanged.

### Wavefront barrier optimization (`c8b12a5`)

Profiling with A/B stage skipping and barrier removal showed ~90% of parity
P-frame time was the ~316 global `VkMemoryBarrier` calls per frame (the
compute queue serializes on every wave boundary), not shader arithmetic.
Three deterministic changes reduced that cost:

1. `shaders/parity_wave.comp` (generated by `harness/gen_parity_wave.py`)
   fuses `motion.comp` and `residual.comp` into one 32-lane workgroup per MB,
   with `memoryBarrierBuffer(); barrier();` between the two entry points.
   Each skewed wave now needs one pipeline barrier instead of two.
2. `vectorBarrier()` in `src/gpu.cpp` scopes wave barriers to this wave's
   `matches[]` range (`Vectors`) and the compact pass-0 intra flags (`BAux`)
   instead of a global memory barrier across all 17 storage buffers.
   `residual.comp` writes one 4-byte intra flag per MB, cutting the exact
   prefix-count scan's memory traffic from 144-byte strided `matches[]`
   reads to contiguous words.
3. `VK_EXT_conditional_rendering` (when available) predicates the entire
   second wave pass on `BAux[15]` (`gateChanged` from `parity_counts`),
   keeping the single-submit GPU-gated design (no host sync, which caused
   device loss in an earlier adaptive two-submit experiment). Devices
   without the extension still use the shader-level early-out.
4. `residual.comp` gates the P_SKIP probe on skip neighbours, matching
   x264 `analyse.c:3009` before running the 24-block transform/quant.

Measured on the same 120f 720×1280@24 QP30 fixture, with all 17 byte-exact
parity SHAs unchanged and 29/29 ctest passing:

|config|7.00 fps baseline|`c8b12a5`|`341e0e4`|speedup vs baseline|
|---|---|---|---|---|
|ultrafast CAVLC (120f)|7.94 fps|12.79 fps|41.25 fps|5.20×|
|ultrafast CABAC (120f)|6.32 fps|9.13 fps|17.20 fps|2.72×|
|superfast CAVLC (120f)|7.40 fps|11.32 fps|23.16 fps|3.13×|
|superfast CABAC (120f)|6.11 fps|8.59 fps|13.77 fps|2.25×|
|veryfast CAVLC (120f)|7.00 fps|10.81 fps|13.15 fps|1.88×|
|veryfast CABAC (8f)|5.47 fps|6.98 fps|7.67 fps|1.40×|

`341e0e4` replaced five redundant 256-pixel fullpel SAD loops (previously
executed on all 32 lanes) with subgroup-cooperative `paritySad16`, added a
packed 4-pixel half-pel SAD path over `halfPel` plane-major words, and packed
the pass-0 intra flags into a 32-MB-per-word bitmask scanned with `bitCount`
instead of an O(mb) strided loop. Compile-time A/B variants showed Motion
and Residual were ~54.5 ms and ~49.1 ms per frame at `c8b12a5`; after the
subgroup SAD conversion, wavefront pipeline barriers dominate veryfast
(~0.18 ms per barrier × ~406 barriers/frame including the conditional
second pass).

### Experiment: persistent software wavefront (reverted)

To remove the remaining ~203 hardware pipeline barriers, a persistent variant
of `parity_wave` was built (one 28-workgroup dispatch; `atomicAdd` + spin on
`atomicOr(counter,0)` at each wave boundary, no `vkCmdPipelineBarrier` between
waves). It was **byte-exact on every fixture tested**, but slower:

| persistent workgroups | veryfast 8f fps |
|---|---|
| 8 | 5.13 |
| 14 | 6.96 |
| 28 | 9.36 |
| 42 | 8.69 |
| hardware pipeline barriers (current) | 13.31 |

Each workgroup's `memoryBarrierBuffer()` at a wave boundary issues a full
device-scope L2 flush, so 28 workgroups × 203 waves causes ~28× more cache
flushes than 203 hardware barriers. Keeping `coherent` buffers to avoid those
flushes disabled L1 caching on `Reconstruction`/`Residual` and was even slower
(9.17 fps) and much slower to compile on the AMD driver (55 s). Hardware
barriers remain the fastest exact synchronization primitive on RX 7600.
With the instance bumped to Vulkan 1.3, `vkCmdPipelineBarrier2` (with and
without `VK_DEPENDENCY_BY_REGION_BIT`) measured 74.6 / 75.3 ms/frame versus
75.2 ms/frame for the legacy barrier — no meaningful gain, so the 1.1 path
was kept.

### Experiment: row-serial raster wavefront (reverted)

A row-serial variant (`gen_parity_row.py`) ran one 32-lane workgroup per MB
row, MBs in exact raster order, giving O(1) exact intra prefix counts and
removing `parity_counts` + the second pass entirely: 80 pipeline barriers
instead of ~406. It was **byte-exact** on the 8f fixture but only 1.30 fps
(770 ms/frame): one active workgroup serializes all 3600 MBs and adds three
`memoryBarrierBuffer()` calls per MB, losing far more parallelism than the
barrier reduction saves. Keeping the 203-wave skewed front with ~22 parallel
workgroups per wave.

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
