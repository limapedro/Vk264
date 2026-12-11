# U02 pixel-scores — `common/pixel.c` byte-exact port

Verifies/ports every scalar (8-bit `_c`) pixel-score entry point in
`x264-vulkan/common/pixel.c` in `pixel_scores.comp`, one dispatch per
fixture (single active invocation, `groupsX = 1`), integer arithmetic
preserved verbatim (full sums, no early termination). The parity driver
embeds the C references copied verbatim from `pixel.c` (with minimal
stubs: `pixel`, `FENC_STRIDE=16`, `FDEC_STRIDE=32`, `PIXEL_MAX=255`,
the `pf` fields used by `ssd_wxh`/`ssd_nv12`/`ssim_wxh`) and compares
full output buffers including untouched sentinel slots.

## Audit table (vs `x264-vulkan/vulkan/INVENTORY.md` claims)

| Entry point(s) | Count | Upstream claim | Verdict | This unit |
|---|---|---|---|---|
| `x264_pixel_{sad,ssd,satd}_WxH` (8 sizes: 16x16,16x8,8x16,8x8,8x4,4x16,4x8,4x4) | 24 | `motion_metrics.comp` (INVENTORY L33) | Claim holds: generic WxH loops, 4x4-tiled SATD, slots ≥count untouched | ops 0–2, re-verified |
| `x264_pixel_sa8d_{8x8,16x16}` | 2 | `motion_metrics.comp` | Holds (8x8-tiled magnitude, single `(sum+2)>>2`; sa8d slot untouched for non-square) | op 3, re-verified |
| `x264_pixel_{sad,satd}_x3_WxH`, `_x4_WxH` (7 sizes, no 4x16) | 28 | `motion_metrics.comp` (54 total with above) | Holds | ops 4–5, re-verified incl. untouched `scores[3]` for x3 |
| `x264_pixel_ads{1,2,4}` (`ads[16x8]→ads2`, `[16x16]→ads4`, `[8x8]→ads1`) | 3 | `motion_elimination.comp` (INVENTORY L34) | Holds (blocks=1/2/4 parameterisation matches) | ops 14–16, re-verified |
| `pixel_var_{16x16,8x16,8x8}` | 3 | — (not in motion_metrics) | **Missing upstream** | op 7, ported |
| `pixel_var2_{8x8,8x16}` | 2 | used inside macroblock chroma shader only (L25) | No standalone coverage | op 8, ported |
| `x264_pixel_hadamard_ac_{16x16,16x8,8x16,8x8}` | 4 | — | **Missing upstream** | op 6, ported (literal packed `sum2_t` translation) |
| `x264_pixel_ssd_wxh` | 1 | — | **Missing** | op 9 (tiling-independent total; replicates C coverage incl. W/H not multiple of 8) |
| `pixel_ssd_nv12_core`, `x264_pixel_ssd_nv12` | 2 | — | **Missing** | ops 10–11; op 11 replicates the wrapper's remainder quirk exactly: remainder core starts at element offset `width&~7` (not `2*(width&~7)`) |
| `pixel_vsad`, `pixel_asd8` | 2 | — | **Missing** | ops 12–13, ported |
| `ssim_4x4x2_core`, `ssim_end4`, `x264_pixel_ssim_wxh` | 3 | — | **Missing** | ops 17–19, ported (see float notes) |
| `sad_aligned[]` | 8 | alias of `sad[]` in `x264_pixel_init` | Covered by sad ops | — |
| `intra_{sad,satd,sa8d}_x3_{4x4,8x8,8x8c,8x16c,16x16}` | 10 | predict.c-dependent | **Still missing** — these call `x264_predict_*` (U03 predict-lossless owns predictors); pixel-score arithmetic inside them is ops 0–5 | not ported |
| `intra_*_x9_*`, `sa8d_satd[16x16]` | — | ASM only | **No scalar C oracle in pixel.c** (comment at pixel.c:618) | n/a |
| `x264_field_vsad` | 1 | needs `x264_t` frame/MB state | core `pixel_vsad` ported (op 12); field penalty logic is frame-level | partial |
| `BIT_DEPTH>8` instantiations | — | `sum_t=uint32_t` variants | This unit ports the 8-bit instantiation only | known gap |

## Layout contract (`pixel_scores.comp`)

Push constants (uint32 words): `[0]op [1]width [2]height [3]stride1
[4]stride2 [5]count [6]a0 [7]a1 [8]planeSize`.
Ops: 0 SAD, 1 SSD, 2 SATD, 3 SA8D, 4 SAD_X3/X4, 5 SATD_X3/X4,
6 HADAMARD_AC, 7 VAR, 8 VAR2 (`a1`=shift), 9 SSD_WXH, 10 SSD_NV12_CORE,
11 SSD_NV12, 12 VSAD, 13 ASD8, 14 ADS1, 15 ADS2, 16 ADS4
(`a0`=delta, `a1`=thresh), 17 SSIM_4X4X2_CORE, 18 SSIM_END4, 19 SSIM_WXH.

Buffers (harness bindings 0..7, one uint32 per pixel):
- binding 0: pix1/fenc with row stride `stride1` (VAR2: `FENC_STRIDE`,
  V plane at `+stride1/2`); ADS: `enc_dc[4]` as int32 words.
- binding 1: pix2/fdec with stride `stride2`; x3/x4 candidates are
  back-to-back planes of `planeSize` words each; ADS: `sums`.
- binding 2: outputs — `[0]` score (ops 0–5: `[0..count-1]`, rest
  untouched); uint64 results as `[lo,hi]` (ops 6,7,9), NV12 as
  `[lo_u,hi_u,lo_v,hi_v]` (ops 10–11), VAR2 as `[ret,ssd0,ssd1]`
  (op 8, `[3]` untouched); ADS: `cost_mvx` input.
- binding 4 (ADS only): `[0]=count, [1..]=mvs`, trailing untouched.
- SSIM_WXH: binding 2 = `[float_bits, cnt]`, trailing untouched.

Float notes: GPU `OpFDiv` differed from C `divss` by 1 ulp on the test
GPU, so `ssimEnd1` divides via `divF` (correctly-rounded IEEE division
by bit-serial integer long division; normal operands, zero handled).
Accumulation grouping mirrors C exactly (`ssim_end4` block subtotal
added to the wxh total) — flattening changed results by 1 ulp.

## Fixtures (798 cases, all PASS)

Kinds per block: random (seed 20261211), all-zero, all-255, impulses,
checkerboard, identical, gradient; strides padded with `0xAB` garbage
rows to catch stride bugs. Counts: sad/ssd/satd 7 per size (24 entries),
sa8d 7×2, sad/satd x3/x4 7×28, hadamard_ac 7×4, var 7×3, var2 7×2,
ssd_wxh 70 (10 dims × 7), nv12 core/nv12 35 each (5 dims × 7),
vsad 21, asd8 28, ads1/2/4 28 each (4 thresholds incl. `ads==thresh`
edge × 7), ssim core 7, ssim_end4 28 (widths 1–4), ssim_wxh 49
(7 dims × 7). Output arrays are sentinel-prefilled (`0xDEADBEEF`) on
both sides and compared in full.

Result: **798/798 PASS, exit 0** (also via `ctest`).

## Build / run

```
cmake -S byteexact/pixel-scores -B %TEMP%\bx-pixel-scores -G "Visual Studio 18 2026"
cmake --build %TEMP%\bx-pixel-scores --config Release
%TEMP%\bx-pixel-scores\Release\pixel_scores_parity.exe %TEMP%\bx-pixel-scores\pixel_scores.spv
ctest --test-dir %TEMP%\bx-pixel-scores -C Release
```
If the exe dies with `0xC0000135`, prepend
`C:\Program Files\Blender Foundation\Blender 5.0\blender.shared` to PATH.

## Integration snippet (for the integrator)

Copy `pixel_scores.comp` into `x264-vulkan/vulkan/`, add
`"pixel_scores"` to the `stages` list in its `CMakeLists.txt`, and add
a parity case that `#include`s this driver's core (verbatim C refs +
fixture loop) or calls it as a subprocess during transition. The op
dispatch is self-contained (no `.glsl` includes), so graduation is a
file copy plus stage/dispatch wiring; `motion_metrics` /
`motion_elimination` coverage can then be retired or kept as the
batched production path (this unit's shader is one-fixture-per-dispatch).

## Known gaps

- `intra_*_x3` predictors (needs U03), `intra_*_x9`/`sa8d_satd` (no C
  oracle), `x264_field_vsad` frame-state logic, BIT_DEPTH>8.
- Performance: single-invocation dispatch; production batching (as in
  `motion_metrics`) is a later, separately-verified step.
- `divF` assumes normal float operands (true for SSIM products of
  integer factors ≥1 in magnitude, and zero numerator); subnormal
  operands are not handled.
