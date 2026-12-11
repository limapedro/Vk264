# Byte-exact port campaign plan

Goal: complete the x264 → Vulkan port function-by-function, where every
ported function is **100% byte-exact** against the scalar C reference in
`x264-vulkan/` (upstream snapshot `c24e06c2…`). The verification
bottleneck of the previous approach (whole-encoder quality comparisons,
broken Python CABAC decoders, one 5,642-line parity harness everyone
collides in) is removed by construction: each unit carries its own
golden driver that compares GPU output against the original C code,
compiled side by side, over randomized + edge-case fixtures.

## Existing foundation (read-only reference for all units)

`x264-vulkan/vulkan/` already contains byte-exact ports of most leaf
functions (`common/dct.c`, `quant.c`, `predict.c`, `pixel.c` scores,
`mc.c` unweighted, `deblock.c` edges, `cabac.c` arithmetic + intra
syntax, `mvpred.c` P-slice prediction, bitstream/NAL/SPS/PPS/slice
headers, `me.c` single-reference search) — see
`x264-vulkan/vulkan/INVENTORY.md` for the authoritative coverage table
and `README.md` for the pending list. **Units below fill the gaps that
inventory/README name as pending; they must not re-port what is already
byte-exact.** Known concrete defects to retire along the way:

- `x264_cavlc_packet_parity` fails with "Unknown kernel test":
  `cavlc_packet` is in the CMake stage list but has no case in
  `runParityTests` (`dct_parity.cpp` dispatch, ~line 5765).
- `rate_control.comp` is built but has no parity case at all.
- Native vk264 CABAC (`shaders/cabac.comp`) has three P0 binarization
  defects (missing `end_of_slice` terminal for MB≥1, missing chroma
  ctx64 bin, qp_delta/DC order + unconditional DC sigmap) — a
  candidate to retire by adopting the x264-vulkan CABAC sequence
  verified by U01/U08 instead of debugging the vk264 shader further.

## Architecture of the campaign

```
byteexact/
  harness/parity_harness.hpp   FROZEN shared dispatch (integrator-owned)
  harness/selftest.*           harness proof (passing)
  <unit>/                      one directory per upstream x264 file
    <unit>.comp (+ _math.glsl) the shader; includes only files in this dir
    <unit>_parity.cpp          standalone driver: verbatim C reference
                               functions + fixtures + byte comparison
    CMakeLists.txt             standalone project (own build dir)
    README.md                  coverage, layout contract, gaps, snippet
```

Rules that keep 16 parallel agents collision-free:

1. **One agent = one upstream file = one `byteexact/<unit>/` directory.**
   No exceptions. Agents never edit `byteexact/CMakeLists.txt`,
   `byteexact/harness/*`, `x264-vulkan/**`, `src/**`, or any other
   unit's directory. Integration is the orchestrator's job.
2. The C reference inside `<unit>_parity.cpp` is **copied verbatim**
   from `x264-vulkan/<upstream>` (with its minimal type stubs, the way
   `tools/cabac_ref/` and `dct_parity.cpp` do it). Byte-exactness is
   only meaningful against the original code, compiled.
3. Fixtures must include: random inputs (fixed seed), min/max extremes,
   impulses/all-zero, and **every discrete mode/branch** of the unit
   (all modes, all QPs where QP matters, tie cases). A unit is done
   when its driver exits 0 printing exact case counts.
4. Shaders must preserve x264's **sequential semantics and tie-breaking**
   exactly (candidate order, `<` vs `<=`, saturation, narrowing casts).
   Parallelising a reduction in a way that changes ties is a parity
   failure, not an optimisation. Where an algorithm is inherently
   sequential (CABAC state threading, ME search walk, rate control),
   the port runs it with one invocation/workgroup owning the sequence —
   correctness first, performance is a later, separately-verified step.
5. Build in an isolated dir (`%TEMP%\bx-<unit>`), run the unit driver
   there. If the process dies with `0xC0000135`, prepend
   `C:\Program Files\Blender Foundation\Blender 5.0\blender.shared`
   to PATH (this machine's System32 lacks `vulkan-1.dll`); retry once
   on transient device errors (16 agents share one GPU).
6. Agents do not commit. Deliverable = files in the unit dir + a final
   report: functions ported (upstream names), fixture counts, pass/fail,
   shader compile status, and the exact CMake/dispatch snippet the
   integrator needs.

## Graduation path (integrator)

Verified unit → copy shader into `x264-vulkan/vulkan/`, add stage to
its CMake `stages` list, add `verifyXxx` (or an `#include` of the unit
driver's core) to `dct_parity.cpp` + dispatch line, extend
`INVENTORY.md`, rerun full `ctest`. Units whose shader already exists
upstream in x264-vulkan (U01, parts of U07) instead graduate by adding
the missing parity **case** against the existing `.spv`.

## The 16 work packages

Wave 1 — independent leaf/foundation units (spawn first):

| Unit | Upstream file | Scope (gaps vs INVENTORY.md) |
|---|---|---|
| `cabac-arith` | `common/cabac.c` | Audit `cabac.comp` coverage function-by-function (`init`, `context_init` models 0/1/2, `decision`, `bypass`, `ue_bypass`, `terminal`, `flush`, `pos`); port any missing path into isolated shader; byte-exact state+bytes over all QPs/models/carry cases. Foundation for `cabac-syntax`. |
| `pixel-scores` | `common/pixel.c` | Entry points not covered by `motion_metrics`: audit `pixf` tables (sad/ssd/satd/sa8d ×3/×4/×8, chroma sizes, `pixel_var_*`, `ads` variants); port missing ones with full score-array comparison incl. untouched slots. |
| `predict-lossless` | `common/predict.c` | Lossless intra predictors and any 4:2:2/gap modes not in the 45-mode coverage; byte-exact pixels + edge handling. |
| `mc-weighted` | `common/mc.c` | Weighted prediction: `mc_luma`/`mc_chroma` with `x264_weight_t`, offset & weight-denominator rounding, `get_ref` weight selection, `avg_weight_*`. |
| `mvpred-b` | `common/mvpred.c` | B-slice prediction: temporal/spatial direct, Pskip B variants, L0/L1 lists, colocated derivation (`x264_mb_predict_mv_*` B paths, `mvd_...`). |
| `deblock-frame` | `common/deblock.c` | Frame-level scheduling not yet ported: MBAFF frame filtering order and slice-boundary edge scheduling, built on the verified edge functions (fixtures: frame strips fed through both C and GPU). |

Wave 2 — syntax & integration units (spawn after wave-1 reports land):

| Unit | Upstream file | Scope |
|---|---|---|
| `cavlc` | `encoder/cavlc.c` | Inter/B CAVLC syntax: `x264_macroblock_write_cavlc` inter branches (mb_type/submb/ref/mvd), residual categories; recreate the missing `cavlc_packet` parity case in isolation (existing `cavlc_packet.comp` is reference input, may be copied into the unit dir if its logic is what gets verified). |
| `cabac-syntax` | `encoder/cabac.c` | Inter/B CABAC syntax: `cabac_mb_type_inter`, submb types, mvd per partition, ref_idx, direct modes, remaining residual categories. Depends on U01's verified sequences. |
| `macroblock-lossless` | `encoder/macroblock.c` | Lossless branches of `mb_encode_*` (incl. PCM `mb_type`), and the trellis *branch selection* paths not covered by the scalar-quant tests. |
| `me-multiref` | `encoder/me.c` | Multi-reference search scheduling over the verified single-ref search, weighted prediction costs, chroma refinement gating (`me_refine_qpel` weighted paths). |
| `frame-lowres` | `common/frame.c` | Lowres cost planes for lookahead (`x264_frame_init_lowres` cost outputs, intra/inter lowres costs) — the input `slicetype` consumes. |
| `set-sei` | `encoder/set.c`, `common/set.c` | SEI writers (user_data, pic_timing, HRD-related), scaling-list generation from config strings; SPS/PPS already done — gaps only. |

Wave 3 — decision units (hardest, inherently sequential):

| Unit | Upstream file | Scope |
|---|---|---|
| `analyse` | `encoder/analyse.c` | Intra/inter mode-decision candidate generation and RD cost evaluation (`x264_analyse`, `analyse_*`) as a single-owner sequential shader over precomputed candidates. |
| `rdo-trellis` | `encoder/rdo.c` | Trellis quantization (`quant_trellis_*`), `rd_cost`, quenching decisions — byte-exact coeff + cost outputs. |
| `ratecontrol` | `encoder/ratecontrol.c` | Full ABR/VBV: `x264_rate_control_start`, per-frame QP via `rate_analyse`/`x264_vbv_*`, `pred` model. `rate_control.comp` exists with no case — audit it first, port what's missing. Sequential single-invocation semantics. |
| `slicetype` | `encoder/slicetype.c`, `encoder/lookahead.c` | Keyframe/slicetype decisions over lowres costs (U11 output as fixture data), IDR forcing rules, `x264_slicetype_*`, scene-cut detection. |

## Verification gates (per unit, then integrated)

1. Unit driver exits 0 with exact fixture counts; shader compiles clean.
2. Integrated: full `ctest` — no previously-passing test regresses;
   `x264_cavlc_packet_parity` must pass once U07 lands.
3. End-to-end: `x264_cabac_raw_decode` stream still FFmpeg-exact; the
   vk264 CAVLC default stream still byte-exact (`shader_reconstruction`).

## Campaign status (2026-12-11)

All 16 units landed and are independently verified; the unified
`byteexact/` build passes 17/17 CTest tests (16 units + harness
self-test) under MSVC:

| Unit | Cases | Result |
|---|---:|---|
| U01 cabac-arith | 1484 | PASS |
| U02 pixel-scores | 798 | PASS |
| U03 predict-lossless | 3702 | PASS |
| U04 mc-weighted | 2071 (353,912 words) | PASS |
| U05 mvpred-b | 8000 (1,152,000 words) | PASS |
| U06 deblock-frame | 28 frames (568,320 px) | PASS |
| U07 cavlc | 1316 + 57 packet | PASS |
| U08 cabac-syntax | 1193 (bytes+460 ctx) | PASS |
| U09 macroblock-lossless | 876 | PASS |
| U10 me-multiref | 631 | PASS |
| U11 frame-lowres | 240 (5,700 words) | PASS |
| U12 set-sei | 723 | PASS |
| U13 analyse | 1431 (697,824 words) | PASS |
| U14 rdo-trellis | 3328 blocks | PASS |
| U15 ratecontrol | 2630 frames integer-exact | PASS (float ≤5.2e-4 QP documented) |
| U16 slicetype | 392 cases / 8287 frames | PASS |

Open integrator follow-ups (not unit work):

- Graduate shaders into `x264-vulkan/vulkan/` (CMake stage + dispatch
  case in `dct_parity.cpp`), including the one-line `cavlc_packet`
  dispatch that closes the "Unknown kernel test" failure, and update
  `INVENTORY.md` rows.
- Fix the four `cabac.comp` inter-path defects U08 documented
  (hardcoded decisions 14/15/16, boolean cbf contexts, capped-median
  mvd contexts, no B syntax) — either by adopting U08's sequences or
  by retiring the vk264-native CABAC shader in favour of U01+U08.
- Performance pass: several units are deliberately sequential
  (single invocation). Any parallelisation must re-prove parity.

## Risks

- **Sequential algorithms on GPU**: CABAC, ME walk, trellis and rate
  control are serial in C. Byte-exact ports may be slow (one
  workgroup); that is accepted for this campaign — a later perf pass
  must re-prove parity. This is the same wall the vk264-native CABAC
  hit, but here the oracle is per-function, so progress is measurable
  even if the final integrated encoder needs a host/GPU split.
- **Fixture completeness**: byte-exact over fixtures ≠ byte-exact over
  all inputs. Mode/branch enumeration in fixtures is mandatory, plus
  random fuzzing at the driver level.
- **Harness divergence**: if a unit needs a harness feature that isn't
  there, it goes in the unit README — the harness stays frozen during
  the campaign to prevent 16-way merge pain.
