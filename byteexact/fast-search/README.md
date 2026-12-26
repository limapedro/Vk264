# fast-search — standalone x264 subme=6 P16 motion search

This directory is a new, self-contained CPU reference for the **P16 HEX
motion-search schedule at subme=6**.  It does not modify the encoder, the
existing `shaders/faster.glsl`, any other byteexact unit, or any GPU state.

## Source schedule

The reference follows `x264-vulkan/encoder/me.c` and the P16 caller in
`x264-vulkan/encoder/analyse.c`:

- `subpel_iterations[6]` is **`{0,0,2,2}`** (`me.c:33-50`).  The last pair is
  the in-search refinement count; the first pair is the final
  `x264_me_refine_qpel` count.
- For subme>=3, `x264_me_search_ref` evaluates the clipped MVP and extra
  predictors at quarter-pel precision, rounds the best predictor for the
  full-pel HEX search, and then applies the subme>=3 epilogue (`me.c:214-320`).
- The HEX branch includes the radius-two hexagon, half-hexagon iterations,
  and the eight-candidate square refine (`me.c:344-420`).
- Every reference then enters `refine_subpel(..., hpel=2, qpel=2, ...,
  b_refine_qpel=0)` (`me.c:792-796`).  This includes two SAD half-pel diamond
  iterations, an SATD reseed of the current MV, the optional shared
  half-pel threshold, and two SATD quarter-pel diamond iterations with the
  opposite-direction gate (`me.c:865-992`).
- The P16 multi-reference caller subtracts each `i_ref_cost` from the shared
  threshold before the search, adds it back afterward, adds it to `m.cost`,
  and uses strict `<` for the winner (`analyse.c:1260-1314`).  Exact total
  ties therefore keep the earliest reference.
- `x264_me_refine_qpel` reads the first pair `{0,0}` at subme=6.  Since
  `PIXEL_16x16=0 <= PIXEL_8x8=3`, P16 subtracts `i_ref_cost` before the
  zero-iteration epilogue.  It performs no half-pel or quarter-pel distortion
  evaluations and leaves the MV unchanged; the resulting cost excludes
  `i_ref_cost`, and the normal epilogue still refreshes `cost_mv`
  (`me.c:801-810`, `me.c:985-992`).

The current `shaders/faster.glsl` is a subme=4 profile and is not copied or
modified here.  Its final two-qpel-iteration path is deliberately not used as
the subme=6 rule.

## Files and API

- `fast_search.hpp` — public types and the standalone API.
- `fast_search.cpp` — CPU implementation of predictor handling, HEX, in-search
  refinement, one/two-reference selection, threshold handling, and the final
  zero-iteration/ref-cost-subtraction helper.
- `fast_search_test.cpp` — dependency-free targeted and deterministic tests.
- `fast_search_refine.comp` — optional syntax-only GLSL companion for the
  refinement helper, using an analytic synthetic cost; it is not a complete
  motion-search shader and is never dispatched.
- `CMakeLists.txt` — optional CPU-only build; no Vulkan dependency.

All MVs passed to `CostModel` are quarter-pel MVs.  Full-pel HEX evaluation
passes `full_pel_mv * 4`, matching the C addressing.  The cost-model boundary
is intentional:

```cpp
class MyCostModel final : public fast_search::CostModel {
public:
    int distortion(int ref, fast_search::MV mv,
                   fast_search::Metric metric) override;
    int motionCost(int ref, fast_search::MV mv,
                   fast_search::MV mvp) override;
};
```

`distortion` supplies P16 luma SAD or SATD, and `motionCost` supplies the
lambda*MVD term relative to `mvp`.  Reference cost is not included in either
callback.  This makes the schedule testable without reimplementing MC
interpolation; an integrator can connect these callbacks to the existing
`get_ref`/SAD/SATD path or to a future shader cost evaluation.

`searchRefP16` runs one reference with the fast-default HEX range 16.
`searchP16` accepts one or two ordered references and exposes `meRange` and
`earlyTerminate` in `SearchOptions`.  `bestRef` is the zero-based position in
the input vector (normally the reference index), and `bestCost` includes the
winning reference cost.  `Trace` records every distortion evaluation with its
phase, MV, metric, reference, and candidate direction for schedule tests.

On an early threshold return, `refine_subpel` does not refresh `cost_mv`.
The standalone search initializes that field to a deterministic zero
placeholder; callers must not treat it as an x264-quality value on that path.
Normal returns refresh it exactly through the motion-cost callback.

## Build and test (CPU only)

From the repository root, using the compiler available on this machine:

```sh
cd byteexact/fast-search
"/c/Program Files/LLVM/bin/clang++.exe" -std=c++17 -O2 -Wall -Wextra -pedantic \
  fast_search.cpp fast_search_test.cpp -o fast_search_test.exe
./fast_search_test.exe
```

A normal `c++`/`g++` installation can be used instead.  The optional CMake
build is also self-contained:

```sh
cmake -S byteexact/fast-search -B byteexact/fast-search/.cmake-build
cmake --build byteexact/fast-search/.cmake-build
ctest --test-dir byteexact/fast-search/.cmake-build --output-on-failure
```

The optional GLSL companion can be syntax-compiled without running it:

```sh
glslc --target-env=vulkan1.1 -O \
  byteexact/fast-search/fast_search_refine.comp \
  -o byteexact/fast-search/fast_search_refine.spv
```

It models only the refinement helper with a synthetic analytic cost.  It does
not implement predictor/HEX/multi-reference scheduling, pixel MC, or RD, and
no Vulkan dispatch is part of this milestone.

The test executable covers:

1. The `{0,0,2,2}` row and the zero-evaluation final P16 helper, including
   nonzero refCost subtraction with an unchanged MV.
2. Exact half-pel/SATD/quarter-pel trace order, two iterations, and the
   opposite-direction gate.
3. Strict threshold early-exit/tightening boundaries and preservation of
   `cost_mv` on early return.
4. Initial HEX-ring and square-refine targets, plus subpel predictor survival.
5. One/two-reference ref-cost totals, strict cross-reference ties, threshold
   adjustment, and early termination.
6. A 24-case deterministic one-/two-reference sweep with cost, unchanged-MV,
   and final refCost-subtraction invariants.

Validation performed in this worktree:

- CPU: `fast_search_cpu: PASS checks=383 groups=6 deterministicSweepCases=24`.
- CTest: `1/1 Test #1: fast_search_cpu ... Passed`, `100% tests passed, 0 tests failed`.
- GLSL: `glslc --target-env=vulkan1.1 -O` exited 0 for
  `fast_search_refine.comp`; the shader was not executed.

## Integration boundary — not fast preset parity

This is a **motion-search milestone only**.  It does not implement P8x8,
P16x8, P8x16, sub-8x8 partitions, intra analysis, weighted prediction,
chroma-ME/CHROMA444 cost assembly, MC interpolation itself, rate control, or
macroblock RD.

In particular, x264 `fast` sets subme=6 and two references
(`x264-vulkan/common/base.c:546-550`), and P-slice analysis computes
`i_mbrd = (subme>=6) + ...`, so the normal fast P path enters the **mandatory
macroblock RD layer** (`analyse.c:296-303`, `analyse.c:3119-3126`).  The
standalone `finalRefineQpelP16` helper documents the zero-iteration SATD
helper and its P16 refCost subtraction; it is **not** a replacement for that
RD layer or for
`x264_me_refine_qpel_rd`.

To integrate, supply actual per-reference predictors, MV limits, MVD costs,
and reference costs to `searchP16`, then add the macroblock RD/partition
layer separately.  Do not claim byte-exact fast-preset output from this unit.
No Vulkan dispatch or GPU job is required or performed by this directory.
