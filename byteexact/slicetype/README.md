# U16 — slicetype (byte-exact unit)

Port of the **decision logic** of `x264-vulkan/encoder/slicetype.c`, plus the
pure decision sequencing of `x264-vulkan/encoder/lookahead.c`
(`x264_lookahead_get_frames` non-threaded path: `x264_slicetype_decide` →
shift `bframes+1` → optional keyframe analyse). One sequential invocation
(gid 0) owns the whole lookahead window, preserving upstream candidate
order, `<` vs `<=`, early termination, and the `bframes--` IDR quirk in
decide exactly.

## Audit of upstream (slicetype.c, 2036 lines)

| Function | Disposition |
|---|---|
| `x264_slicetype_decide` (type loop, GOP limits, B-pyramid, coded-order shift) | **Ported** (decision core) |
| `x264_slicetype_analyse` (keyint_limit, scenecut-at-1, KEYFRAME→I/IDR, IDR GOP close, trellis/fast/none B assignment, minigop scenecut, keyframe-limit enforcement, reset-to-forced) | **Ported** (decision core) |
| `slicetype_path` / `slicetype_path_cost` (trellis, Viterbi strings) | **Ported verbatim** over the cost oracle |
| `scenecut_internal` / `scenecut` (bias interpolation, flash suppression, frame-packing right-view rule) | **Ported** (float note below) |
| `slicetype_frame_cost` post-processing (`*100/(120+i_bframe_bias)` for B) | **Ported** (exact limb arithmetic) |
| `slicetype_frame_cost` / `slicetype_mb_cost` per-MB lowres ME + intra SATD accumulation | **Not ported** — this is U11 (`frame-lowres`) output; consumed as oracle input (contract below) |
| `slicetype_frame_cost_recalculate`, `macroblock_tree*` (mbtree propagation/qp offsets) | Not ported (no slice-type effect; float-heavy) |
| `x264_weights_analyse`, `weight_*` (weighted prediction) | Not ported (affects weighted costs only, via U11/GPU ME in real encoder) |
| `vbv_lookahead`, `calculate_durations`, pic_struct→duration, `f_duration` | Not ported (VBV/CPB planning; no type effect). `b_vbv_lookahead` is still honoured as the `num_frames` extension/gate flag upstream uses it as |
| `x264_rc_analyse_slice` | Not ported (reads `i_cost_est` produced upstream of this unit) |
| lookahead.c thread/queue plumbing (`lookahead_shift`, mutexes, `lookahead_thread`) | Not ported (host queueing); the non-threaded decide→shift→analyse-keyframe decision sequence is modelled in the driver pipeline |

## Ported subset (in both C reference and GLSL, identical control flow)

- `slicetype_path_cost` incl. pyramid middle-frame recursion and
  `cost > threshold` early break; costs accumulated as upstream `uint64_t`
  (GLSL: hi/lo uint32 pair; `COST_MAX64=(1<<60)` sentinel).
- `slicetype_path` trellis incl. `possible` forced-type constraints and
  `best_paths[length % 17]` ring.
- `scenecut_internal`/`scenecut`: `f_thresh_max = thr/100.0f`,
  `f_thresh_min = f_thresh_max*0.25` (or `=f_thresh_max` if
  `kmin==kmax`), three bias branches in upstream order; flash loops that
  clear `b_scenecut`; frame-packing==5 odd-poc suppression.
  - **NaN quirk (kmin==kmax, gop>kmin):** upstream computes
    `(f_thresh_max-f_thresh_min)*(gop-kmin)/(kmax-kmin)` = `0/0` = NaN,
    so the comparison is false. glslc `-O`/GPU evaluates the runtime
    `0/0` as +Inf (verified: bias bits `0x7f800000`), so the shader
    forces `res=0` explicitly when the denominator is zero — semantically
    identical to C.
  - **Double-vs-float:** C compares `pcost >= (1.0 - f_bias) * icost` in
    double; GLSL uses float32. All 392 fixtures (incl. an engineered
    boundary case) agree; a sub-ULP adversarial case is not proven
    byte-exact. Flagged as residual risk, not a silent assumption.
- `x264_slicetype_analyse(h, 0)` core: `keyint_limit` clamping,
  psy/mbtree/VBV `num_frames` extension, open-GOP `num_frames++`,
  `num_frames==0` early-I, scenecut-at-1 early-I, KEYFRAME→I/IDR,
  IDR-closes-GOP, all three b-adapt modes, trailing AUTO_OR_B→P,
  minigop scenecut break, `reset_start`, keyframe-limit loop (incl.
  `last_possible` rewind and bluray last-keyframe adjustment; upstream's
  local `last_keyframe` in analyse does **not** persist — only decide
  writes `i_last_keyframe`), restore-to-forced from `reset_start`.
- `x264_slicetype_decide` core: stat-read gate modelling, BREF pyramid
  demotions (strict: `brefs == i_bframe_pyramid`; normal:
  `i_frame_reference <= brefs+3`), KEYFRAME→I/IDR, GOP limit
  (`>= i_keyint_max`, incl. warn-force), I-promotion at `>= i_keyint_min`
  (open-GOP updates `last_keyframe`, bluray subtracts `bframes`), IDR
  close (`bframes--`, previous→P), max-B clamp, AUTO→B, BREF insertion
  at `(bframes-1)/2`, coded-order permutation
  (`idx_list = {brefs+1, 1}`).
- The analyse gate from decide:
  `(i_bframe && i_bframe_adaptive) || i_scenecut_threshold || b_mb_tree || (vbv && lookahead)`.

Everything else in decide (durations/VFR, RC pre-costs, weights analyse,
`calculate_durations`) is excluded and documented above; none of it feeds
back into slice-type choices except `b_stat_read`, which is modelled by
feeding recorded rc types as input.

## Input contract (for U11 integration)

The shader does **not** consume pixels. Per lookahead window
(frames `0..N`, 0 = `last_nonb` anchor already decided, `1..N` = next list):

| Binding | Contents |
|---|---|
| push (21×u32) | `i_bframe, i_bframe_adaptive, i_bframe_pyramid, i_frame_reference, i_keyint_max, i_keyint_min, i_scenecut_threshold, i_bframe_bias, b_open_gop, b_intra_refresh, b_bluray_compat, i_frame_packing, b_mb_tree, b_vbv_lookahead, b_psy, b_stat_read, i_max_search, next_size, 0, last_keyframe_init, 0` |
| 0 | per-frame stride 6: `[poc(i_frame), i_forced_type, i_type init (=forced), b_scenecut init, rc_type (stat-read only), 0]` |
| 1 | `intra_cost[b]` = upstream `i_cost_est[0][0]` (interior-MB sum, **no** bias) |
| 2 | `inter_cost[b][b-p0][p1-b]` (18×18 per frame) = upstream raw `i_cost_est[b-p0][p1-b]` sum **before** the B-bias. For `p0==p1` use intra cost (binding 1). The B-bias `raw*100/(120+bias)` is applied in-shader (exact limb div; biased result must fit u32). |
| 3 | `intra_mbs[b][b-p0]` = upstream `i_intra_mbs[b-p0]` (only used for scenecut debug logging upstream; carried for completeness) |
| 4 | output (host-initialised 0): per-frame stride 4 `[i_type, b_keyframe, b_last_minigop_bframe, i_bframes]` |
| 5 | output misc: `[bframes, last_keyframe_after, num_frames_used, reset_start, early_return(0/1=num_frames0-I/2=scenecut-I), coded_perm[0..bframes], debug slots 16..=post-analyse types, 90..94=last scenecut(pcost,icost,bias bits,gop,res), 96..97=num_bframes/num_analysed at reset]` |
| 6 | scratch (zeroed by host each dispatch): trellis `best_paths` ring 17×256 + 2 path slots + fast-path slot, uint32 chars |
| 7 | unused |

U11 must therefore deliver, per frame and per `(d0,d1)` with `d0+d1 ≤ 17`:
the interior-MB-summed inter cost (the same sum upstream accumulates into
`i_cost_est` in `slicetype_mb_cost`/`slicetype_frame_cost`, including the
`b_frame_score_mb` interior rule and AQ/row-SATD side outputs handled
outside this unit), plus `i_cost_est[0][0]` and `i_intra_mbs[]`.
Window cap in this unit: `N ≤ 64` (driver), distances ≤ 17
(`i_bframe ≤ 16`, upstream `X264_BFRAME_MAX`). `i_max_search` is the
host-effective value (min(next.size, 250), deterministic fold) exactly as
upstream computes it before calling analyse.

## Fixtures / counts

`392 cases, 8287 words compared, 0 mismatches` (exit 0), covering:
flat/static and gradual-motion trellis at N∈{1,2,3,4,5,8,16,32}; hard cuts
at every position 1..12; multiple cuts; 1/2/3-frame flashes (incl. at
start/end); all b-adapt modes × `i_bframe`∈{0,1,2,3,5,8,16}; pyramid
0/1/2 × refs 1/2/3/4/6; bias {0,10,25,50,100}; scenecut thresholds
{0,5,10,25,40,60,100}; GOP min/max grids, last-keyframe distances
(incl. keyint_limit==0 early-I), open-GOP and bluray on/off,
`kmin==kmax`, keyint infinite (`1<<30`), intra-refresh, forced
types {KEYFRAME,I,IDR,P,B,BREF} at positions {1,2,4,7}, forced-BREF
pyramid demotions, frame-packing=5, nonzero poc0, gate-off path,
stat-read recorded types, psy/VBV extension, truncated `i_max_search`,
engineered path-cost ties (uniform costs, bias=-20), scenecut boundary
{899999,900000,900001} vs icost=1000000, icost=0, and 220 seeded random
fuzz cases. Compared per frame: `i_type, b_keyframe,
b_last_minigop_bframe, i_bframes`, plus misc `[bframes, last_keyframe,
num_frames_used, reset_start, early_return, coded_perm...]`.

Upstream invariant respected by fixtures: anchor poc − last_keyframe <
`i_keyint_max` (so `keyint_limit ≥ 0`); upstream itself would index
`frames[num_frames]` with a negative `num_frames` otherwise.

## Build / run

```
cmake -S byteexact/slicetype -B %TEMP%\bx-slicetype\build
cmake --build %TEMP%\bx-slicetype\build --config Release
%TEMP%\bx-slicetype\build\Release\slicetype_parity.exe %TEMP%\bx-slicetype\build\slicetype.spv
```
(On this box, prepend `C:\Program Files\Blender Foundation\Blender 5.0\blender.shared`
to PATH first for `vulkan-1.dll`.)
`ST_DEBUG=<substring>` env var dumps per-case params and post-analyse
types (C vs GPU) for diagnosis.

## Integration snippet (integrator)

1. Copy `slicetype.comp` → `x264-vulkan/vulkan/`, add `slicetype` to the
   stage list in `x264-vulkan/vulkan/CMakeLists.txt`.
2. Add a `verifySlicetype` case (or `#include` this driver's core) to
   `dct_parity.cpp` + dispatch line.
3. Host side: fill bindings 1–3 from the U11 lowres cost sums
   (`i_cost_est` raw sums pre-bias, `i_cost_est[0][0]`, `i_intra_mbs`;
   note upstream applies the B-bias when storing `i_cost_est` — subtract/
   supply pre-bias values per the contract above), push the 21 params,
   dispatch 1 group, read back binding 4/5.

## Gaps / remainder

- Per-MB lowres ME/intra accumulation feeding the oracle (U11 owns it;
  this unit is intentionally decision-only over cost arrays).
- MB-tree propagation, VBV planning, weighted-prediction analysis,
  durations/pic_struct, RC slice-cost precompute in decide.
- Scenecut final comparison is float32 in-shader vs double in C
  (see above); adversarial sub-ULP cases not proven.
- `i_max_search` host computation (threaded lookahead lengths,
  deterministic mode) is an input, not ported.
- Window capped at N≤64 in fixtures (shader buffers are sized by host
  allocation, so larger windows work if buffers 0–3 are sized for them;
  trellis scratch is fixed at upstream `X264_LOOKAHEAD_MAX+1` strings).
