# CPU-only x264 RD-cost reference

This directory is a standalone, deterministic C++17 test harness for the
entropy and RD-rounding portion of the vendored x264 core-164 snapshot.  It
does not use Vulkan, shaders, GPU jobs, or the x264 library at build time or
run time.  The generated table header is checked in, so Python is not needed
to build or run the tests.

## Verified scope

The test executable currently runs **757 checks with zero failures**.  The
golden vectors were compared with the vendored C implementation during
development:

- **175 macroblock header cases**: CAVLC bit counts, CABAC fixed-point bit
  counts, and FNV-1a hashes of the 460 CABAC context bytes.
- **12 residual patterns**: CAVLC bit counts, CABAC fixed-point bit counts and
  context hashes, and post-write `nnz` hashes.  The patterns cover 4x4 and
  transformed 8x8 residuals, luma/chroma DC and AC blocks, and large levels.
- Focused checks for Exp-Golomb and lambda2 helpers, CABAC pass-by-value
  behavior, `rd_cost_mb_from_ssd` rounding and clamping, P/B skip handling,
  CAVLC emitted-length/overflow accounting, and invalid input domains.

The golden fixtures are in `test_header_cases.inc` and
`test_residual_cases.inc`; they are deterministic and require no external
files.  `test_rd_cost.cpp` contains the fixture construction and assertions.

## Direct-prediction supplement

`direct_prediction.hpp/.cpp` is a progressive CPU reference for x264 spatial
and temporal direct MV prediction.  It includes neighbour median selection,
`col_zero_flag`, collocated L0-to-current-L0 remapping, temporal distance
scaling, negative rounding, and partition sampling.  `direct_prediction_cpu_test`
covers these rules; the existing `byteexact/mvpred-b` unit remains the broader
GPU/dispatcher harness.  These are reference components, not a claim of
production B-frame or preset parity.

## Build and run

From the repository root, using a standalone build directory:

```sh
cmake -S byteexact/rd-cost -B byteexact/rd-cost/build -DCMAKE_BUILD_TYPE=Release
cmake --build byteexact/rd-cost/build --config Release --parallel
ctest --test-dir byteexact/rd-cost/build -C Release --output-on-failure
```

The expected test output is:

```text
rd-cost CPU tests: 757 checks, 0 failures
PASS
```

A direct compiler invocation is also sufficient:

```sh
c++ -std=c++17 -Wall -Wextra -Wpedantic -I byteexact/rd-cost \
  byteexact/rd-cost/test_rd_cost.cpp byteexact/rd-cost/rd_cost.cpp \
  -o /tmp/rd_cost_cpu_test
/tmp/rd_cost_cpu_test
```

To regenerate `x264_tables.hpp` after an intentional vendored-table change,
run this from the repository root (Python is needed only for regeneration):

```sh
python byteexact/rd-cost/generate_tables.py
```

## API and adapter boundary

`rd_cost.hpp` exposes:

- `macroblock_size_cavlc` and `macroblock_size_cabac` for non-skip, non-PCM
  macroblocks;
- `rd_cost_mb_from_ssd`, which supplies SSD and predicted MVDs through
  `MbState` and ports the entropy/RD rounding and `COST_MAX` clamp layer;
- size-only partition helper entry points and public Golomb helpers.

This is deliberately an **adapter around the entropy writers**, not a complete
port of `rd_cost_mb`.  It does not perform pixel encoding, transform or
quantization, motion estimation/prediction, deblocking, `ssd_mb`, rate control,
or NAL escaping.  CAVLC `emit_bitstream=true` is a test aid for MSB-first RBSP
bits without NAL escaping; the golden comparisons are bit counts, CABAC
fixed-point costs, and state hashes.

The golden vectors use the vendored 8-bit 4:2:0, 460-context configuration.
Other chroma formats and the 1024-context CABAC initialization are not claimed
as fully verified by this suite.

## Remaining work / integration notes

- The partition helper functions are compiled and have domain checks, but
  their golden partition fixtures are not yet part of this verified suite.
  Do not interpret the 757-check result as full partition or full macroblock
  RD parity.
- A complete `rd_cost_mb` still needs the pixel encode/deblock/SSD inputs or a
  separately verified adapter for them.  Skip is handled in the RD wrapper;
  the entropy macroblock writers intentionally reject skip and PCM.
- This standalone `CMakeLists.txt` is intentionally not wired into
  `byteexact/CMakeLists.txt`; the integrator can add it after reviewing the
  verified scope.  No existing source, shader, branch, or GPU configuration is
  changed by this unit.
