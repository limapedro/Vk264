# rd-pixels-gpu — standalone Vulkan P16 and intra pixel producer

This is an isolated correctness milestone for the pinned x264-vulkan core-164
profile. It compiles and dispatches a real Vulkan compute shader, then compares
its output with `byteexact/rd-pixels` and the existing host entropy/RD adapter.
It covers the constrained P16 path and explicit-prediction I16x16/I4x4 pixel
encoding. It is **not** connected to the encoder and is not a full `fast`- or
`medium`-preset parity claim.

## Verified profile

- 8-bit progressive 4:2:0, one whole `P_L0` / `D_16x16` candidate.
- One or two ordered references; the host packs both and the shader selects the
  candidate reference with push-constant word 5. The current test ABI uses a
  32x32 visible luma reference and 16x16 visible chroma references per slot,
  each with an 8-pixel border.
- Quarter-pel luma MV and 1/8-chroma-pel interpolation, including negative MVs.
- Fixed luma QP 0..51 and the standard 4:2:0 chroma-QP mapping.
- 4x4 DCT, flat-CQM quantization/dequantization, DCT decimation, chroma
  DC-only/early-termination paths, reconstruction, CBP/NNZ, and measured SSD.
- No psy, weighted prediction, deblock RDO, 8x8 transform, or trellis.
- Intra tasks use explicit source and prediction planes for I16x16 and I4x4,
  including the separate rounded 16x16 DC transform, intra deadzone, I4 raster
  encoding, intra chroma rules, and the appended luma-DC output.
- CAVLC and CABAC are evaluated on the host from the GPU-produced coefficients
  and NNZ state; RD rounding is compared with the CPU producer.

The shader is intentionally one invocation per candidate. It is a correctness
base for later parallelization, not a performance optimization milestone.

## Private ABI

All buffers are `std430` arrays of `uint32`. One word holds one sample or one
signed coefficient bit pattern. Push constants are 16 words: QP, MV x/y, MVP
x/y, selected reference index (word 5), intra task (word 6: 0=P16, 1=I16x16,
2=I4x4), then nine reserved zero words.

Input binding 0 (9104 words):

| Offset | Contents |
| --- | --- |
| 16 | source Y, 16x16 |
| 272 | source U, 8x8 |
| 336 | source V, 8x8 |
| 400 | reference Y, allocated 48x48 (32x32 visible plus 8 border) |
| 2704 | reference U, allocated 32x32 (16x16 visible plus 8 border) |
| 3728 | reference V, allocated 32x32 |
| 4752 | second reference Y, allocated 48x48 |
| 7056 | second reference U, allocated 32x32 |
| 8080 | second reference V, allocated 32x32 |

The first 16 words are reserved header space. Reference rows are allocated
row-major, including the border; the host uses `Plane::at` so no border pixels
are invented by the shader. For an intra task the reference allocations are
reused for explicit prediction planes with the same border layout; the shader
reads only their visible samples.

Output binding 1 (1840 words):

| Offset | Contents |
| --- | --- |
| 0..31 | header: magic, QP/MV, CBP/packed CBP, chroma QP/lambda, SSD and flags |
| 32 | prediction Y, 16x16 |
| 288 | prediction U, 8x8 |
| 352 | prediction V, 8x8 |
| 416 | reconstruction Y, 16x16 |
| 672 | reconstruction U, 8x8 |
| 736 | reconstruction V, 8x8 |
| 800 | 48 scanned coefficient blocks, 16 int32 words each |
| 1568 | two chroma-DC blocks, 8 words each |
| 1584 | 256-word NNZ cache in x264 scan8 positions |
| 1840 | 16-word scanned I16 luma-DC block (intra task only; output size 1856) |

Binding 2 is reserved for the `codes` table referenced by `transform.glsl`;
the pixel path does not execute that CAVLC helper. The host supplies storage
for it. The shared parity harness supplies dummy descriptors for unused
bindings.

## Compatibility details that are easy to regress

* Negative MV addressing uses positive-magnitude division and an explicit floor
  adjustment. Signed GLSL `%`/division behavior must not be allowed to change
  the x264 floor/modulo result.
* Reconstruction uses a direct port of `rd_pixels.cpp`'s
  `idct4x4_residual`, including its transposed first pass and arithmetic-floor
  shifts. `transform.glsl`'s `inverseBlock` has a different layout and is not
  interchangeable with this CPU oracle.
* NNZ output uses the full 256-word cache: chroma AC scan8 positions extend to
  119. The host merges only current-MB entries, preserving either the legacy
  `P16Input::initial_nnz` neighbours or an explicit `initial_mb` history and
  `initial_cabac` context supplied by the caller.

## Build and test

From the repository root:

```sh
cmake -S byteexact/rd-pixels-gpu -B byteexact/rd-pixels-gpu/.build/cmake
cmake --build byteexact/rd-pixels-gpu/.build/cmake --config Release --parallel
ctest --test-dir byteexact/rd-pixels-gpu/.build/cmake -C Release --output-on-failure
```

Or run the driver directly:

```sh
byteexact/rd-pixels-gpu/.build/cmake/Release/rd_pixels_gpu_test.exe \
  byteexact/rd-pixels-gpu/.build/cmake/rd_pixels_gpu.spv \
  byteexact/rd-pixels-gpu/.build/cmake/analyse.spv
```

Verified with direct Clang and MSVC/CMake builds and Vulkan 1.1 on the AMD
Radeon RX 7600:

```text
rd_pixels_gpu: PASS checks=503 failures=0 cases=19 plus repeat
100% tests passed, 0 tests failed out of 1
```

Coverage includes patterned two-reference input with first-MB unavailable NNZ
markers, explicit selection of either reference, a two-reference captured
neighbour/QP/CBP/MVD/CABAC-history case, zero residual, QP51 decimation,
negative quarter-pel motion, aligned full-pel motion, half-pel motion, exact
planes/coefficients/NNZ/SSD, host CAVLC/CABAC/RD comparisons, and deterministic
repeated dispatch. Intra coverage includes the canonical MB 0 I16/I4 replay,
explicit predictions, the separate I16 DC coefficients, an AC-only/zero-DC
regression, and synthetic QP 0/26/51 cases; both entropy writers and RD are
checked from GPU-produced state.  The shared strict MB 1 fixture also replays
CAVLC and CABAC I16/I4 candidates with their captured neighbour NNZ, QP/CBP
history, and CABAC context state.

When `analyse.spv` is supplied, the canonical MB 0 I16/I4 RD costs measured
from the GPU-produced state are also dispatched through the Vulkan `intra_rd`
decision task. Both CAVLC and CABAC select I4 with the measured cost, closing
the isolated pixel → entropy/RD → decision chain.  The strict MB 1 pair checks
the opposite entropy-dependent outcomes as well: CAVLC selects I16 (`3538`
versus `3568`) and CABAC selects I4 (`2498` versus `2618`).  This still is not
production `residual.comp` integration or a full-stream parity claim.

An ignored canonical core-164 replay also passed all four frame-2 refs=2
cases (MB 0 and MB 1, CAVLC and CABAC) through the real Vulkan shader.  The
reference list was `[frame 1, frame 0]`; MB 1 matched CAVLC total SSD/raw
bits/RD `359/210/2264` and CABAC `396/38704/1767`, while MB 0 matched
`1066/531/5882` and `1066/136768/5912`.  These are single-MB oracle checks,
not a full-stream or encoder-dispatch parity claim.

## Remaining boundaries

This unit does not provide automatic frame-border expansion or automatic
preceding-MB history capture (callers supply `initial_mb`/`initial_cabac`
explicitly), partitions, skip candidates, intra mode search, rate control, NAL
construction, or production encoder integration. Those are separate parity
milestones.
The vendored x264 source is GPL-licensed; see `x264-vulkan/COPYING`.
