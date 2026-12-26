# fast-rd-pixels — real-pixel subme=6 P16 search/RD integration

This is a standalone, CPU-only integration harness for the committed
`fast-search`, `fast-rd`, `rd-cost`, and `rd-pixels` units. It connects the
subme=6 P16 search to real motion compensation, reconstruction, SSD, entropy
size calculation, and the P16 RD gate. It does not modify the encoder, shaders,
or any existing unit, and it starts no Vulkan/GPU job.

This is a constrained integration oracle, **not full x264 `fast` preset parity**.
The full vendored `x264_t` macroblock encoder is not compiled here; the
whole-macroblock golden values come from the constrained `rd-pixels` producer,
with independent C and unpacked primitive oracles for the metric/MVD paths.

## Pinned profile

- 8-bit progressive 4:2:0, one whole `P_L0`/`D_16x16` candidate.
- One to three ordered L0 references; quarter-pel luma MV and explicit MVP/MVD.
- Fixed luma QP 0..51 and standard 4:2:0 chroma-QP mapping.
- Subme=6 P16 HEX schedule from `fast-search`.
- 4x4 transform, flat CQM, no trellis, no weighted prediction, no 8x8 DCT.
- `--no-psy` profile: chroma lambda2 offset is 256. `--psy-rd 0:0` is a
  different profile because it leaves `analyse.b_psy` enabled.
- DCT decimation is enabled, matching the current `rd-pixels` producer.
- Deblock RDO is disabled; at subme=6 x264 does not perform RD deblocking.
- CAVLC and CABAC (460-context, init model 0) observations are available.

## Data flow

`PixelCostModel` implements `fast_search::CostModel` using real pixels:

```text
source/reference planes + candidate ref/MV
  -> rd_pixels::motion_compensate_p16
  -> scalar luma SAD or SATD
  -> fast_search subme=6 P16 search
  -> strict-< reference winner and ref-cost handling
  -> rd_pixels::produce_p16_rd
  -> real reconstructed planes, coefficients/NNZ/CBP, measured SSD
  -> x264_rd::rd_cost_mb_from_ssd
  -> fast_rd P16 early-RD gate and final RD value
```

The search-side motion cost is the sum of the two x264 `cost_mv` table entries
for `MV-MVP`, using `x264_lambda_tab`, not the RD `lambda2` table. Reference
cost remains in `RefInput::refCost` and is handled by `fast-search`.
`mv_range` is an explicit input; the harness does not guess a level-derived
range.

`PixelRdResult::producer` contains the real producer result. The
`compatibility` member is retained only to show the older zero-residual
`fast-rd` path; it is never substituted for the real producer RD. The public
`gate.rd16x16` and `rd` contain the final real-pixel result.

## Files

- `fast_rd_pixels.hpp` / `.cpp` — metric, MVD-cost, search, producer, and gate
  adapters.
- `fast_rd_pixels_test.cpp` — deterministic metric, MVD, search, real-RD,
  gate, profile, and validation tests.
- `c_oracle.c` / `.h` — independent C11 SAD/SATD/lambda/MVD oracle.
- `CMakeLists.txt` — standalone CPU build; existing unit sources are compiled
  read-only from their directories.
- `.gitignore` — excludes local build artifacts.

## Build and test

From the repository root:

```sh
cmake -S byteexact/fast-rd-pixels -B byteexact/fast-rd-pixels/.build/cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build byteexact/fast-rd-pixels/.build/cmake --config Release --parallel
ctest --test-dir byteexact/fast-rd-pixels/.build/cmake -C Release \
  --output-on-failure
```

A direct LLVM build is also sufficient:

```sh
export PATH="/c/Program Files/LLVM/bin:$PATH"
mkdir -p byteexact/fast-rd-pixels/.build/final-direct
clang -std=c11 -O2 -Wall -Wextra -Wpedantic \
  -I byteexact/fast-rd-pixels -c byteexact/fast-rd-pixels/c_oracle.c \
  -o byteexact/fast-rd-pixels/.build/final-direct/c_oracle.o
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic \
  -I byteexact/fast-rd-pixels -I byteexact/rd-pixels \
  -I byteexact/fast-search -I byteexact/fast-rd -I byteexact/rd-cost \
  byteexact/fast-rd-pixels/fast_rd_pixels.cpp \
  byteexact/rd-pixels/rd_pixels.cpp \
  byteexact/fast-search/fast_search.cpp \
  byteexact/fast-rd/fast_rd.cpp byteexact/rd-cost/rd_cost.cpp \
  byteexact/fast-rd-pixels/fast_rd_pixels_test.cpp \
  byteexact/fast-rd-pixels/.build/final-direct/c_oracle.o \
  -o byteexact/fast-rd-pixels/.build/final-direct/fast_rd_pixels_test.exe
byteexact/fast-rd-pixels/.build/final-direct/fast_rd_pixels_test.exe
```

## Verified result

Both the current direct Clang build and the MSVC/CMake build pass:

```text
fast_rd_pixels_cpu: PASS checks=436 failures=0 groups=6
100% tests passed, 0 tests failed out of 1
```

Coverage includes independent C and unpacked SATD oracles, exact lambda/MVD
values, one/two/three-reference search and strict ties, real reconstruction/SSD,
CAVLC/CABAC entropy rounding, QP51 decimation, zero residual, RD clamping,
early-gate boundaries, and input validation. The two initial inverse-pattern
golden constants were checked against an independent Python calculation and
corrected to SAD 32662 and SATD 53832; the implementation and both independent
oracles agree on those values.

## Remaining boundaries

This harness does not provide full frame-border expansion or automatic
neighbour/history capture.  The underlying `rd-pixels` producer accepts an
explicit `initial_mb`/`initial_cabac` for a captured non-first MB; this harness
does not derive that state from a complete frame.  It also does not provide
intra/PCM analysis, P16x8/P8x16/P8x8 or subpartition RD, skip probing,
transform RD, RD quarter-pel refinement, weighted/psy prediction, rate control,
NAL escaping, or a complete slice/bitstream. It also does not dispatch the
real-helper `shaders/fast.glsl` or claim byte-exact fast-preset output. Those
are separate integration steps; no such parity claim is made here.
