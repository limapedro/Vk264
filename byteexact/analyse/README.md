# analyse — byte-exact port (subset) of `x264-vulkan/encoder/analyse.c`

Unit U13 of the byte-exact port campaign (`docs/BYTE_EXACT_PORT_PLAN.md`).
Upstream owned file (read-only reference): `x264-vulkan/encoder/analyse.c`
(3,895 lines, snapshot `c24e06c2…`). Related existing shaders consulted as
read-only reference only: `motion_search.comp`, `motion_metrics.comp`,
`predict_intra.comp`, `coeff_analysis.comp` (not re-ported here — see audit).

## Audit of analyse.c (function by function)

| Function (analyse.c line) | Status in this unit |
|---|---|
| `init_costs` (143), `x264_analyse_init_costs` (179) | **Ported** (task 0): `cost_mv`, `cost_table->ref`, `cost_i4x4_mode` tables |
| `x264_analyse_free_costs` (204) | Host malloc/free bookkeeping; nothing to port |
| `x264_analyse_weight_frame` (219) | Not ported: calls `x264_weight_scale_plane` (mc-weighted unit U04 territory); feeds ME, not mode arithmetic |
| `mb_analyse_load_costs` (248) | Trivial pointer selection; the *values* (`cost_ref` clip to [0,2]) are produced by task 0 and consumed by ME (input here) |
| `mb_analyse_init_qp` (255) | **Ported** (lambda-relevant part): `i_lambda`, `i_lambda2`, `i_chroma_lambda2_offset` (psy on/off). Trellis lambda2 table selection and noise-reduction state are rdo-trellis/host state, not decision arithmetic |
| `mb_analyse_init` (294) | **Ported** (decision-relevant part): `i_mbrd` derivation, `b_early_terminate`, PCM cost. MV-range/thread/interlace limiting is ME input plumbing (other unit), `b_fast_intra` neighbour heuristics are inputs (flag bit) |
| `predict_16x16/chroma/8x8/4x4_mode_available` (530–558) + tables (476–528) | **Ported verbatim** |
| `psy_trellis_init` (561), `mb_init_fenc_cache` (570) | Not ported: DCT/cache plumbing for psy-rd (macroblock/rdo units) |
| `mb_analyse_intra_chroma` (586) | **Ported** for 4:2:0: x3 path (:619–636) and generic path (:638–662) cost accumulation over supplied per-plane SATDs. 4:4:4 branch (:591–613) not ported (documented gap) |
| `mb_analyse_intra` (668) | **Ported**: I16x16 (:690–742, x3 + generic), I8x8 generic aggregation (:746–862), I4x4 generic aggregation (:865–979), incl. thresholds, early returns and incomplete-block scaling. Pixel prediction, `intra_mbcmp_x9_*` fast paths, `x264_mb_encode_i4x4/i8x8` calls, and the direction-shortcut truncation are **not** in this shader (see Gaps — SATDs and the predicted mode are inputs) |
| `intra_rd` (982) | **Decision layer ported** as task 2: SATD-threshold gating, `i_mbrd`, PCM cost, and final I16/I4/I8/PCM strict-`<` selection over supplied RD candidates. Pixel encoding, `rd_cost_mb`, cache updates, and `intra_rd_refine` remain external inputs/work |
| `intra_rd_refine` (1016) | Not ported: it calls `rd_cost_mb` for alternative predictions and updates the selected cache |
| `mb_analyse_inter_p16x16` (1255), `…_p8x8*` (1334/1425), `…_p16x8` (1480), `…_p8x16` (1546), `…_p4x4*` (1611–1795), `analyse_bi_chroma` (1796), `mb_analyse_inter_direct` (1844), `mb_analyse_inter_b16x16` (1890), `…_b8x8*` (2171/2283), `…_b16x8` (2360), `…_b8x16` (2454) | Not ported: these run `x264_me_*` searches (me.c / motion_search units). Their outputs (`x264_me_t.cost/cost_mv/i_ref_cost`, `i_satd8x8`) are this unit's inputs |
| `mb_analyse_p_rd` (2547) | **Ported** over supplied RD candidates: thresh (:2549), 16x16/16x8/8x16/8x8 gating (:2552–2619), sub-8x8 `bcost/btype` loop (:2589–2611) incl. the `subtype==btype continue` quirk |
| `mb_analyse_b_rd` (2622) | **Ported** over supplied RD candidates: thresh (:2624), per-candidate gating (:2626–2689) |
| `refine_bidir` (2692) | Not ported: calls `x264_me_refine_bidir_satd` (me.c) |
| `mb_analyse_transform` (2735) | The `i_cost8 < i_cost4` comparison is trivial; the SATDs are inputs to other units. Not ported as a stage (no arithmetic beyond the compare) |
| `mb_analyse_transform_rd` (2773) | **Ported**: :2789–2799 (`*i_satd = (int64)*i_satd * i_rd8 / *i_rd` when `*i_rd >= i_rd8`) |
| `mb_analyse_qp_rd` (2810) | Not ported: sequential RD-cost walk calling `rd_cost_mb` per QP (rdo unit) |
| `x264_macroblock_analyse` (2918) | **Ported** (selection arithmetic): P-slice inter selection (:3055–3113) incl. sub-8x8 aggregation (:3070–3092) and 16x8/8x16 estimates; B-slice selection (:3397–3485) incl. 16x8/8x16 estimates, `try_16x8_first` ordering with the updated-`i_cost` gate quirk, and B-skip threshold (:3350); RD-selection COPY chains (:3208–3213, :3576–3585); final intra-vs-inter/PCM COPY chains (:3221–3224, :3616–3619, I-slice :2943–2948); chroma add-back (:3193–3195/:3603–3605). ME calls, qpel refinement, `analyse_update_cache`, force-intra re-encode, and cache fixups are **not** ported |
| `analyse_update_cache` (3734) | Not ported: writes MB cache (mv/ref/sub_partition) from analysis state for subsequent MBs; host/downstream unit |

`encoder/rdo.c` helpers called by analyse (`rd_cost_mb`, `rd_cost_part`,
`rd_cost_i4x4`, `rd_cost_i8x8`, `rd_cost_chroma`) are **inputs** here
(their ports belong to the rdo-trellis unit). `ssd_mb` (B-skip SSD) is an
input; only the :3350 threshold predicate is ported.

## Ported scope (what analyse.comp computes)

Single-owner sequential shader, one invocation per candidate case,
`local_size_x = 1`. Two tasks selected by push constant `task`:

- **Task 0 — cost tables** (`init_costs`): for each `(qp, i_mv_range, interlaced)`
  case, `cost_mv[0..2*4*mv_range]` (i_mv_range shifted by interlaced as at
  :148), `cost_table->ref[3][33]`, `cost_i4x4_mode[17]`.
- **Task 1 — decision core**: lambda/PCM init → mode-available tables →
  chroma aggregation → I16x16/I8x8/I4x4 aggregation → P/B SATD selection →
  P_RD/B_RD gating over supplied RD costs → transform-RD arithmetic →
  final `COPY2_IF_LT` compares. All candidate order, `<` vs `<=`, saturation
  and narrowing casts follow analyse.c.

Deliberate subset boundaries (documented deviations, all mirrored in the
driver's C reference so parity is meaningful):

1. **Pixel layer is input.** Per-mode SATDs (from `pixf.intra_mbcmp_x3_*`,
   `mbcmp`, `sa8d`), per-partition ME costs, RD costs (`rd_cost_*` outputs),
   `x264_mb_predict_intra4x4_mode` results, neighbour-availability masks,
   `i_satd_chroma` for the 4:4:4 shortcut, and `ssd_mb` are fixture inputs.
   This matches the campaign plan's Wave-3 formulation ("single-owner
   sequential shader over precomputed candidates").
2. **Intra shortcuts omitted.** In `mb_analyse_intra` the generic path's
   direction-shortcut list replacement (`intra_analysis_shortcut`, :673–683,
   applied at :800–803/:916–919) and the `intra_mbcmp_x9_*` fast paths
   (:771–781, :890–900) are not reproduced; instead all available modes are
   evaluated. Everything downstream of the evaluated-mode list (biases,
   accumulation, break rules, `i_best` guards at :806/:922, the
   `s<=0` early-exit at :938–943) is reproduced exactly. The x3 first-three
   reverse-order evaluation (:791–796 for 8x8, :910–912 for 4x4) **is**
   reproduced, including its tie-breaking.
3. **Unevaluated-mode records are sentinel `-1`.** Upstream leaves
   uninitialised/stale values in `i_satd_i16x16_dir[3]` (x3 path when the
   plane test is skipped), `i_satd_i8x8_dir`/`i_satd_i4x4` entries for
   skipped blocks/modes, and `i_sub_partition` when a gate fails. This
   subset explicitly writes `-1` (dir records) / `D_L0_8x8` (sub-partition
   defaults) / `0` (whole output block is zero-initialised first) so the
   shader is deterministic. These words are marked as subset-defined in
   the layout below; no *decision* in analyse.c reads them back.
4. **4:2:0, 8-bit only.** `X264_PCM_COST = 3088` assumes
   `FRAME_SIZE(256*8)` at 4:2:0 (common.h:57,90). Chroma 4:4:4/4:2:2
   branches and >8-bit are gaps.
5. **QP range 0..81** (full `x264_lambda_tab`/`lambda2_tab` domain);
   `i_subpel_refine` 0..10 for the LUT-indexed thresholds (the shader
   clamps the LUT index to 10 as a guard; upstream indexes
   `i16x16_thresh_lut[i_subpel_refine]` unchecked — fixtures stay ≤ 10).
6. **RD candidate costs are int32.** Upstream `rd_cost_part` returns
   `uint64_t` compared against `COST_MAX64`; this subset carries the
   candidates as int32 (fixtures keep them < 2^31) and encodes the
   never-improved `bcost` sentinel as `-1` instead of `1<<60`.

## Float handling (the only floating point in analyse.c)

analyse.c's decision arithmetic is integer except `init_costs`/
`x264_analyse_init_costs` (:143–202):

```c
logs[0] = 0.718f;
logs[i] = log2f(i+1) * 2.0f + 1.718f;
cost_mv[qp][i] = X264_MIN( (int)(lambda * logs[i] + .5f), UINT16_MAX );
```

- **No `double` exists in analyse.c's cost path.** `lambda * logs[i] + .5f`
  is float arithmetic (`lambda` promotes to float). GLSL `float` is IEEE
  fp32 with correctly-rounded multiply/add on Vulkan, so the multiply/add
  and the truncating `(int)` cast reproduce C exactly — *provided* the
  `logs[i]` bits match.
- **GLSL `log2()` is not bit-exact vs C `log2f`.** First build (shader-side
  `log2(float(i+1))*2.0f+1.718f`) produced 18 mismatches over the cost
  fixtures (e.g. case qp=64 mv=32: expected 30791, got 30790) — 1-ulp log2
  differences flipping the truncation. Fix: the 513 `logs[]` values are
  embedded as **bit patterns** (`LOGS_BITS`, generated by compiling the
  exact C expression with MSVC `log2f`), and the shader does
  `uintBitsToFloat(LOGS_BITS[i])` then the same fp32 multiply/add/cast.
  This is a constant table like `x264_lambda_tab`, not an approximation;
  the arithmetic that consumes it is still executed in fp32 in-shader.
  Caveat: the embedded bits were produced by MSVC's `log2f` on this
  machine (the parity reference). A different libm whose `log2f` differs
  by 1 ulp on some input would shift those entries; the multiply/add
  itself is correctly rounded everywhere.
- **64-bit products emulated exactly, no fp at all:** PCM cost
  `((uint64)3088*lambda2+128)>>8` is computed in the shader by hi/lo
  16-bit decomposition (exact for lambda2 ≤ 134217727, the table cap);
  transform-RD `(int64)i_satd * i_rd8 / i_rd` is computed by a signed
  limb-exact `mulDiv32` (base-2^16 long division, C truncation toward
  zero). Both were verified against the C `uint64_t`/`int64_t` reference
  over the full fixture grid (including negative `i_satd` cases, which
  the first build got wrong unsigned — fixed and now covered).

## Layout contract

Push constants: `uint task, nCases, inStride, outStride` (words).
Binding 0 = inputs, binding 1 = outputs (uint32 words, int32 payloads);
bindings 2–7 unused. Dispatch: `groupsX = nCases` (one invocation/case).

Task 0: input stride 3 `[qp, mv_range, interlaced]`; output stride 629:
`cost_mv[513]` at 0 (only first `2*4*(mv_range<<interlaced)+1` written;
rest untouched), `cost_ref[3][33]` at 513, `cost_i4x4_mode[17]` at 612.
`mv_range<<interlaced ≤ 64` required by the fixed stride.

Task 1: input stride 420, output stride 368. Offsets are named constants
in both `analyse.comp` (`IN_*`/`O_*`) and `analyse_parity.cpp` (identical
values). Input highlights: 0 qp, 1 flags, 2 i_subpel_refine, 3 slice type
(P=0,B=1,I=2), 4 effective chroma QP (input: `i_chroma_qp_table` is a
set.c-owned table; driver computes it from macroblock.h:249 for 8-bit),
5 neighbour mask, 6–9 neighbour8, 10–25 neighbour4, 26–29/30–45 predicted
modes, 46–49 I16 raw SATDs, 50–63 chroma U/V SATDs [7], 64–111 I8 raw SATDs
[4][12], 112–303 I4 raw SATDs [16][12], 304+ P candidates, 340+ B
candidates, 377+ P-RD candidates/existing, 382–397 sub-RD [4][4],
398+ B-RD candidates, 405–411 B-RD existing [7], 412 transform i_rd8,
413 B-skip SSD. Flag bits are documented at the top of `analyse.comp`.
Output highlights: 0–5 lambda/lambda2/chroma-offset/mbrd/early/pcm,
6–11 I16, 12–20 chroma, 21–25+26–89 I8 (dir [4][16]), 90–106+107–298 I4
(dir [16][12]), 299–303 I8/I4 completion + early-return flags,
304–315 P selection, 316–329 B selection, 330–346 P-RD, 347–354 B-RD,
355–357 pre-intra-compare result, 358–360 transform-RD, 361 B-skip
predicate, 362–364 final type/partition/cost.

## Fixtures and counts (exact)

Driver: `analyse_parity.cpp` (C reference transcribed from analyse.c;
lambda tables generated from `common/tables.c`, other tables verbatim).

- **Cost task: 656 cases** = qp 0..81 (82) × i_mv_range {1,4,16,32} ×
  interlaced {0,1}; all 629 output words compared per case
  (untouched `cost_mv` tail checked against the 0xDEADBEEF sentinel).
- **Decision task: 775 cases** = 375 structured (slice {I,P,B} × qp
  {0,18,26,38,51} × i_subpel_refine {0,3,6,8,10} × pattern {flat,
  winner-rotated, large, random, tie}) + 400 random fuzz (seed 12345,
  all flags/slices/QPs/neighbours/candidate costs randomised).
  Patterns make each I16 mode, each chroma mode, each P partition
  (16x16/16x8/8x16/8x8 + sub-8x8 subtypes) and each B type win in turn
  across the grid; tie pattern (constant SATDs) pins `<` vs `<=`.
- **Compared words: 697,824** (656×629 + 775×368), **mismatches: 0**.
  Exit 0, prints `PASS`.

## Build / run

```powershell
cmake -S byteexact/analyse -B C:\Users\multi\AppData\Local\Temp\opencode\bx-analyse
cmake --build C:\Users\multi\AppData\Local\Temp\opencode\bx-analyse --config Release
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;" + $env:PATH  # only if exit 0xC0000135
C:\Users\multi\AppData\Local\Temp\opencode\bx-analyse\Release\analyse_parity.exe `
    C:\Users\multi\AppData\Local\Temp\opencode\bx-analyse\analyse.spv
# or: ctest --test-dir C:\Users\multi\AppData\Local\Temp\opencode\bx-analyse -C Release
```

Requires Vulkan SDK (glslc) via `find_package(Vulkan REQUIRED COMPONENTS glslc)`.

## Integration snippet (for the integrator)

1. Copy `analyse.comp` → `x264-vulkan/vulkan/shaders/analyse.comp`, add
   `"analyse"` to the `stages` list in `x264-vulkan/vulkan/CMakeLists.txt`.
2. Add a `verifyAnalyse` case (or `#include` the driver core) to
   `dct_parity.cpp` + dispatch line, mirroring
   `byteexact/analyse/analyse_parity.cpp` (task 0: push `{0,n,3,629}`,
   groupsX=n; task 1: push `{1,n,420,368}`, groupsX=n; task 2 intra-RD:
   push `{2,n,12,8}`, groupsX=n).
3. Extend `INVENTORY.md`: `encoder/analyse.c` row → partial (cost tables,
   intra aggregation over supplied SATDs, P/B SATD selection, p_rd/b_rd
   gating, transform-rd, final compares); remaining gaps below.

## Gaps / follow-ups (precise)

1. Pixel layer feeding this unit: `pixf.intra_mbcmp_x3_*`, `mbcmp/sa8d`
   scores per mode and `predict_*` pixel generation (predict-intra /
   pixel-scores units), plus `x264_mb_predict_intra4x4_mode` (macroblock).
2. `intra_analysis_shortcut` truncation and `intra_mbcmp_x9_8x8/4x4`
   fast paths in `mb_analyse_intra` (decision-equivalent only if the
   shortcut's mode list is fed as the available list — input-side fix).
3. `rd_cost_mb/rd_cost_part/rd_cost_i4x4/rd_cost_i8x8/rd_cost_chroma`
   (rdo.c — U14 rdo-trellis), plus cache updates and `intra_rd_refine`.
   Task 2 consumes their RD outputs; it does not implement those pixel/entropy
   calls or the `mb_analyse_qp_rd`/qpel-RD refinement loops.
4. ME search outputs (`x264_me_*`, me.c — U10 me-multiref): all
   `mb_analyse_inter_*` search bodies, `refine_bidir`, weighted/chroma ME.
5. `analyse_update_cache`, MV-limit/thread/interlace plumbing in
   `mb_analyse_init`, `x264_analyse_weight_frame`, force-intra masking.
6. Chroma 4:2:2/4:4:4 and >8-bit variants; `cost_mv_fpel` table
   (:161–170, ESA-only derivative of `cost_mv` — trivially derivable from
   task 0 output, not emitted here); uint64 RD candidates > 2^31.
