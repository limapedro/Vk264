# predict-lossless (U03) — lossless predictive intra prediction

Byte-exact Vulkan port of the **lossless** intra-prediction paths of
`x264-vulkan/common/predict.c` plus the `encoder/macroblock.c` lossless
wrappers that `predict.c` delegates to. Verified against the scalar C
reference compiled side by side in the parity driver.

## Audit (what was already there, what was missing)

`x264-vulkan/vulkan/INVENTORY.md` line 38 claims all 45 scalar modes of
`common/predict.c` plus `predict_8x8_filter_c` are covered. Verified —
that claim is **correct for the standard predictors**:

| Kind | Modes | Pre-existing shader | Verdict |
|---|---|---|---|
| 16×16 luma (`x264_predict_16x16_*_c`, 7) | V,H,DC,P,DC_LEFT,DC_TOP,DC_128 | `predict_intra.comp` + `predict_intra_math.glsl` | covered |
| 8×8 chroma 4:2:0 (`x264_predict_8x8c_*_c`, 7) | DC,H,V,P,DC_LEFT,DC_TOP,DC_128 | `predict_intra.comp` + math | covered |
| 8×16 chroma 4:2:2 (`x264_predict_8x16c_*_c`, 7) | DC,H,V,P,DC_LEFT,DC_TOP,DC_128 | `predict_intra.comp` + math | covered (4:2:2 was **not** missing) |
| 4×4 luma (`x264_predict_4x4_*_c` + dir., 12) | V,H,DC,DDL,DDR,VR,HD,VL,HU,DC_LEFT,DC_TOP,DC_128 | `predict_directional.comp` | covered |
| 8×8 luma (`x264_predict_8x8_*_c` + dir., 12) | same 12, edge-based | `predict_directional.comp` | covered |
| `predict_8x8_filter_c` | — | `predict_directional.comp` `filter8x8()` | covered (128 neighbour/filter combos in `dct_parity.cpp`) |

Helper check: there is no standalone `avg_dc` helper in this snapshot —
DC values are computed inline in each predictor; all of them are in the
table above. `pack_pixel_1to2/2to4` are only packing helpers for the
8×8 HD/HU predictors (covered indirectly through those modes).

**The gap was the lossless wrappers in `encoder/macroblock.c`** — none of
them existed as a standalone Vulkan function (chroma V/H existed only
embedded inside `intra_chroma.comp`'s `predictChromaLossless()`, and
`x264_predict_lossless_16x16` was a `[[noreturn]]` stub in `dct_parity.cpp`):

| Upstream function | File:lines | Status before U03 | U03 |
|---|---|---|---|
| `x264_predict_lossless_16x16` | `encoder/macroblock.c:595-613` | not ported | **ported + proven** |
| `x264_predict_lossless_4x4` | `encoder/macroblock.c:555-573` | not ported | **ported + proven** |
| `x264_predict_lossless_8x8` | `encoder/macroblock.c:575-593` | not ported | **ported + proven** |
| `x264_predict_lossless_chroma` | `encoder/macroblock.c:526-553` | only inside `intra_chroma.comp` | **ported standalone + proven** (4:2:0 and 4:2:2) |
| `x264_copy_column8` | `common/macroblock.c:561-566` | embedded in chroma path | transcribed in driver; net column effect ported |

### Lossless semantics (the part that differs from predict.c)

For V/H the lossless predictors do **not** use the standard predictor:
they copy shifted *original* (fenc) samples into fdec, then overwrite
only the first row (V) / first column (H) with reconstructed neighbours:

- V: `dst(x,0) = fdec above` (or `edge[16+x]` for 8×8 luma), `dst(x,y) = fenc(x,y-1)`, y>0
- H: `dst(0,y) = fdec left` (or `edge[14-y]` for 8×8 luma), `dst(x,y) = fenc(x-1,y)`, x>0

All other modes delegate to the standard `predict.c` predictors, so
this unit re-proves those 45 modes through the lossless dispatch as
well (the shader reuses the already-verified `predict_intra_math` /
`predict_directional` logic, adapted to this fixture layout).

## Layout

```
byteexact/predict-lossless/
  predict_lossless.comp          shader (binding 0 = fixture corpus)
  predict_lossless_parity.cpp    driver: verbatim predict.c reference +
                                 transcribed lossless wrappers + fixtures
  CMakeLists.txt                 standalone project(predict_lossless)
  README.md                      this file
```

Shader fixture (binding 0, one fixture per invocation, `uint32` words):
header `{kind, mode, neighbors, filters, useFilter, pad}`, then
`fdec[544]`, `fenc[544]`, `edge[36]`. Canvases use stride 32 with the
block origin at word 40, matching the existing predict shaders.
`kind`: 0=16×16 luma, 1=4×4 luma, 2=8×8 luma, 3=8×8 chroma 4:2:0,
4=8×16 chroma 4:2:2. `mode` is the x264 enum index for that kind
(`common/predict.h`). For kind 2, `useFilter=1` first runs
`predict_8x8_filter_c` with `neighbors` (bits LEFT=1, TOP=2,
TOPRIGHT=4, TOPLEFT=8; 0..15) and `filters` (bits LEFT=1, TOP=2,
TOPRIGHT=4; 0..7) — the same convention as `verifyPredictDirectional`
in `x264-vulkan/vulkan/dct_parity.cpp`.

## Fixtures / counts

- Base: 45 modes × 14 patterns = **630** cases. Patterns: 8 random
  seeds (fixed seed stream), all-0, all-255, checkerboard, half-split,
  ramp, impulse. 8×8 base cases run with neighbours=15, filters=7.
- Mask sweep (8×8 luma only): 12 modes × 16 neighbours × 8 filters ×
  2 patterns (random + checkerboard) = **3072** cases.
- **Total: 3702 cases.** Comparison covers the entire fdec canvas, the
  entire fenc canvas, and all 36 edge words — untouched samples and
  untouched edge slots must match too.

Result (2026-12-11, this machine): **PASS, 0 failures**, via both the
exe directly and `ctest` (1/1 passed).

## Build / run

```powershell
cmake -S byteexact\predict-lossless -B C:\Users\multi\AppData\Local\Temp\opencode\bx-predict-lossless
cmake --build   C:\Users\multi\AppData\Local\Temp\opencode\bx-predict-lossless --config Release
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;$env:PATH"  # if 0xC0000135
& C:\Users\multi\AppData\Local\Temp\opencode\bx-predict-lossless\Release\predict_lossless_parity.exe `
    C:\Users\multi\AppData\Local\Temp\opencode\bx-predict-lossless\predict_lossless.spv
# or: ctest --test-dir C:\Users\multi\AppData\Local\Temp\opencode\bx-predict-lossless -C Release
```

## Integration snippet (for the integrator)

Graduation path: copy `predict_lossless.comp` into `x264-vulkan/vulkan/`,
add `predict_lossless.spv` to its CMake `stages` list, and add a
`verifyPredictLossless` case to `dct_parity.cpp` (or include this
driver's reference core). The shader is self-contained (no `#include`
of other unit files); it uses binding 0 only, entry `main`, local size
64, one fixture per invocation — same dispatch shape as
`predict_intra.comp`.

CMake (standalone, already in this dir):

```cmake
add_custom_command(OUTPUT "${shader_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/predict_lossless.comp" -o "${shader_spv}"
    DEPENDS predict_lossless.comp VERBATIM)
```

## Gaps / notes

- High-bit-depth (10/12-bit) builds are out of scope: this snapshot's
  parity corpus is the 8-bit build (same as `dct_parity.cpp`); the
  shader/canvas logic is 8-bit. A 10-bit variant would need re-proof.
- Interlaced strides (`stride << MB_INTERLACED` in the lossless
  wrappers) are not exercised: the fenc/fdec canvases here use one
  stride for both planes. The copy/overwrite *order* (the part that
  can change pixels) is proven; only the stride arithmetic differs in
  the field case, and it does not affect values copied.
- `mc.copy` / `copy_16x16_unaligned` are plain w×h row copies; the
  driver transcribes them as `copy_block`. No SIMD-specific behaviour
  is involved in these copies.
- The standard (non-lossless) 45 modes were already proven upstream;
  this unit re-proves them through the lossless dispatch because the
  lossless wrappers delegate to them for all non-V/H modes.
