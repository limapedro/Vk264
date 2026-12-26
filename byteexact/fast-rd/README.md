# fast-rd — CPU P16 search-to-RD integration harness

This directory is a new, self-contained C++17 CPU integration test for the
committed `byteexact/fast-search` and `byteexact/rd-cost` units.  It connects
subme=6 P16 search/refinement results to `x264_rd::MbState` and
`x264_rd::rd_cost_mb_from_ssd`, and ports the P16 decision arithmetic around
`x264-vulkan/encoder/analyse.c:mb_analyse_p_rd` as far as is practical without
pixels or partitions.

No existing source, CMake file, shader, branch, or external state is modified
by this unit.  It has no Vulkan dependency and starts no GPU job or dispatch.
It is an integration milestone, **not full x264 fast-preset parity**.

## Data flow and scope

The test driver performs these steps explicitly:

1. Build one to three `fast_search::RefInput` values and a deterministic
   `SyntheticModel` implementing `fast_search::CostModel`.
2. Call `fast_search::searchP16` with subme=6's committed P16 schedule.  The
   model supplies synthetic SAD/SATD distortion and lambda-scaled synthetic
   MVD cost; reference cost remains in `RefInput::refCost`.
3. Select the committed strict-`<` multi-reference winner.  A separate test
   also calls `fast_search::refineSubpelP16` on an explicit `MeState` and feeds
   that result through the same RD adapter.  The latter is an isolated helper
   probe, not a claim that repeating in-search refinement is the normal x264
   caller sequence.
4. Convert the winning/refined `RefResult` to a whole-P16 `MbState`:
   `P_L0`/`D_16x16`, L0 reference count and reference cache, QP, zero CBP and
   residual state, and `MVD = candidate.mv - input.mvp`.  Neighbour contexts
   are deterministic zero/`-1` defaults; no sub-block predictors are inferred.
5. Pass an **explicit, nonnegative SSD integer** and QP-derived `lambda2` to
   `rd_cost_mb_from_ssd`, selecting CAVLC or CABAC.  SSD is not calculated from
   the search SAD/SATD and is not calculated from pixels here.
6. Apply the P16 RD gate and, when allowed, record the measured RD cost.  The
   pure gate/selection helpers also accept already computed costs for the
   other inter partitions so their threshold and strict-tie arithmetic can be
   tested independently.

The search cost and RD cost are intentionally different quantities:

```text
search cost = synthetic SAD/SATD + synthetic MV cost + reference cost
RD cost     = explicit SSD + lambda2-scaled entropy bit cost
```

`rd_cost_mb_from_ssd` remains an entropy/rounding adapter.  It does not perform
transform, quantization, residual encoding, deblocking, or `ssd_mb` itself.

## P16 gate and selection reference

The implementation in `fast_rd.cpp` follows the relevant operations in
`analyse.c:2547-2619` and the inter-only selection at `analyse.c:3210-3215`:

```text
threshold = early_terminate ? i_satd * 5 / 4 + 1 : COST_MAX

evaluate P16 RD =
    existing_rd16x16 == COST_MAX &&
    (!early_terminate || me16_cost <= i_satd * 3 / 2)
```

The P16 comparison is **`<=`**.  The optional 16x8, 8x16, and 8x8 gates use
strict **`cost < threshold`**; their RD values are explicit inputs, not new
partition searches.  `select_p16_inter_rd` applies strict `<` in P16, 16x8,
8x16, 8x8 order, so exact ties retain the earlier candidate.  It does not
include skip, intra, transform-RD, or the final intra comparison.

`P16GateResult::rd16x16` is `COST_MAX` while a new P16 evaluation is pending;
`evaluate_p16_rd` replaces it with the actual `RdCostResult::cost`.  An
existing non-`COST_MAX` value is preserved when evaluation is suppressed.

## Files

- `fast_rd.hpp` — integration types and public adapter/gate API.
- `fast_rd.cpp` — P16 state construction, gate arithmetic, inter-only
  selection, and the `rd_cost_mb_from_ssd` connection.
- `fast_rd_test.cpp` — deterministic synthetic model, independent gate/RD
  oracle calculations, CAVLC/CABAC checks, search and refinement integration
  tests, and boundary/tie tests.
- `CMakeLists.txt` — standalone CPU build with warnings enabled; it compiles
  the existing unit sources without editing them.
- `README.md` — this scope and integration note.

## Build and run (CPU only)

From the repository root:

```sh
cmake -S byteexact/fast-rd -B byteexact/fast-rd/build
cmake --build byteexact/fast-rd/build --config Release --parallel
ctest --test-dir byteexact/fast-rd/build -C Release --output-on-failure
```

The test can also be run directly.  With the Visual Studio multi-config
generator used for validation, the executable is under `Release`:

```sh
./byteexact/fast-rd/build/Release/fast_rd_cpu_test.exe
```

On a single-config or non-Windows build it is normally directly under the
build directory and has no `.exe` suffix on non-Windows.  The CMake target uses
`/W4` with MSVC and `-Wall -Wextra -Wpedantic` with other compilers.
There is no need for Vulkan, glslc, Python, FFmpeg, or a GPU to build or run
this test.

## Verification coverage

The test executable checks:

- the P16 `<= 3/2` boundary, existing-RD suppression, disabled early
  termination, shared-threshold arithmetic, and strict partition thresholds;
- a deterministic 24-case comparison against a separately written gate
  oracle, plus strict-`<` inter-partition selection ties;
- P16 `MbState` reference/MVD/QP/CBP construction;
- CAVLC and CABAC entropy connections, independent bit-cost rounding, explicit
  SSD addition, and the exact SSD delta when SSD changes;
- one- and two-reference `searchP16` runs, including subme=6 SATD reseed and
  quarter-pel trace phases, reference-cost totals, winner selection, and RD
  connection;
- an isolated `refineSubpelP16` result connected to CABAC RD with explicit
  SSD;
- a blocked gate returning without constructing RD state or initialising an
  entropy context.

Validation performed in this worktree:

```text
fast_rd_cpu: PASS checks=293 failures=0 groups=4
1/1 Test #1: fast_rd_cpu ......................   Passed    0.05 sec
100% tests passed, 0 tests failed out of 1
```

The direct Clang `-Wall -Wextra -Wpedantic` build was warning-free.  The MSVC
`/W4` build also passed, with two pre-existing C4458 member-hiding warnings in
`byteexact/rd-cost/rd_cost.cpp`; no existing source was changed to suppress
them.

## Remaining work / integration boundary

This harness deliberately does **not** implement or verify:

- pixel motion compensation, interpolation, actual SAD/SATD kernels, chroma
  ME, weighted prediction, or reference/MV prediction outside the supplied
  `RefInput` values;
- pixel encoding, transform/quantization, residual coefficients, deblocking,
  actual SSD computation, rate control, or NAL/bitstream output;
- P16x8/P8x16/P8x8 searches and their actual RD state/encoding, sub-8x8 and
  sub-4x4 partition RD, skip probing, transform RD, or intra RD;
- `x264_me_refine_qpel_rd` RD refinement (the committed `refineSubpelP16` is
  the SATD in-search helper), final intra/PCM comparisons, or complete
  `mb_analyse_p_rd` side effects and cache scheduling;
- Vulkan/shader integration or dispatch, and byte-exact fast-preset output.

To graduate this integration, supply real per-reference predictors, MV limits,
reference costs, pixel-derived distortion/SSD inputs, residual/encoding state,
and the remaining partition/intra RD candidates.  Only then can the result be
compared with the full x264 fast path.  No such parity claim is made here.
