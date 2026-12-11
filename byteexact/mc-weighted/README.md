# mc-weighted — weighted prediction from `common/mc.c`

Byte-exact Vulkan port of the **weighted** paths in
`x264-vulkan/common/mc.c` (scalar C), verified against the original code
compiled side-by-side. The unweighted `mc_luma`/`mc_chroma`/`get_ref`/
`hpel_filter` paths already exist upstream in
`x264-vulkan/vulkan/motion_compensation.comp`; this unit fills the
weighted gap only.

## Functions ported (upstream names)

| Upstream (`common/mc.c`) | Shader mode | Notes |
|---|---|---|
| `mc_weight` (+ `opscale`/`opscale_noden`) | 0 | `clip(((src*scale + (1<<(denom-1))) >> denom) + offset)` for `denom>=1`; unshifted `clip(src*scale + offset)` for `denom==0`. `offset = i_offset * (1<<(BIT_DEPTH-8))`, factor 1 at 8-bit. |
| `mc_weight_w{2,4,8,12,16,20}` via `mc_weight_wtab` | 0 | Fixed-width wrappers; generic width in push constants. |
| `mc_luma` (weighted branches) | 1 | qpel `pixel_avg` then in-place `mc_weight`; plain `mc_weight(src1)`; `mc_copy` when unweighted & phase needs no interpolation. |
| `get_ref` (weighted branches) | 2 | Same three-way selection; zero-copy return encoded in binding 3 (below), `dst` untouched on the copy path. |
| `pixel_avg_wxh` (weight==32) & `pixel_avg_weight_wxh` via all 12 `PIXEL_AVG_C` `pixel_avg_*` wrappers | 3 | Implicit bipred: `clip((s1*w1 + s2*(64-w1) + 32) >> 6)`; `weight==32` takes the plain-average branch. (No functions literally named `avg_weight_*` exist in this snapshot.) |
| `mc_chroma` + caller-side per-plane `mc_weight` (`common/macroblock.c` `mb_mc_0xywh`) | 4 | `mc_chroma` itself has no weight parameter upstream; weighting is applied to planes 1/2 afterwards. Mode 4 reproduces that two-step sequence with independent U/V weights. |

`weight_cache` (scalar `mc.c`) only assigns `w->weightfn = h->mc.weight`;
its SIMD offsetadd/offsetsub fast paths (`common/x86/mc-c.c`) are out of
scope — weights are modelled by the `weighted`/`weightedV` booleans.
`x264_hpel_ref0/1` copied verbatim from `common/tables.c`.

## Layout contract

- One pixel per `uint32` word (value 0..255) in every buffer; strides and
  widths in the push constants are in pixels (= words). 8-bit only
  (`BIT_DEPTH=8`, `PIXEL_MAX=255`).
- Bindings: 0 = dst (mode 4: dstU), 1 = src (mode 0: src plane; modes 1/2:
  four 64×64 hpel planes concatenated, padded origin at word 1040 =
  16·64+16; mode 3: src1; mode 4: interleaved UV, stride 64, same padded
  origin), 2 = src2 (mode 3) / dstV (mode 4), 3 = `get_ref` result
  (mode 2 only): `[refPlane, refOffset, refStride]` where `refPlane=-1`
  means the result is in dst (`refOffset=0`, `refStride=dstStride`);
  otherwise `refPlane` is the hpel plane index, `refOffset` the absolute
  word index into that plane buffer, `refStride` the luma source stride.
- Push constants (16 `int32` words): `mode, width, height, dstStride,
  srcStride, src2Stride, mvx, mvy, weighted, scale, denom, offset,
  scaleV, denomV, offsetV, weightedV`. For mode 3, `scale` carries the
  implicit-bipred weight. Arithmetic shifts are signed (arithmetic) in
  both C (gcc/msvc) and GLSL, including for negative numerators/MVs.
- `local_size_x = 64`; one invocation per output pixel; the two-stage
  average→weight and chroma→weight sequences are evaluated per pixel in
  registers, which is exactly the C result because `mc_weight` is
  pointwise (in-place aliasing is unobservable).

## Parity driver & counts

`mc_weighted_parity.cpp` copies the scalar C functions verbatim
(`pixel_avg`, `pixel_avg_wxh`, `pixel_avg_weight_wxh`, the 12
`PIXEL_AVG_C` wrappers, `mc_weight`, `MC_WEIGHT_C`/`mc_weight_wtab`,
`mc_copy`, `mc_luma`, `get_ref`, `mc_chroma`) and compares **full**
destination buffers, including sentinel-filled untouched_regions
(stride padding and extra rows pre-filled with `0xA5`).

Fixtures: random planes (fixed seeds), all-0 / all-255 / checkerboard
planes; every qpel phase (16) and representative chroma 1/8 phases
incl. negative MVs; block sizes 16×16…2×2 (all 12 `pixel_avg_*` sizes,
`mc_weight` widths 2/4/8/12/16/20); denominators 0..7; scales
{0,1,64,127,128,192,255} (+33 for avg-weight interior); offsets
{−128,−1,0,1,127,128}; bipred weights {0,1,32,33,64} (+127/192/255).

Result (this machine, Release):

```
mc_weighted_parity: cases=2071 failed_cases=0 words_compared=353912 mismatch_words=0 PASS
```

Case breakdown: `mc_weight` core sweep 280 + edge patterns 54 +
`mc_weight_wtab` 288; `mc_luma` 528 + `get_ref` 128 dispatches ×2
comparisons (pixels + ref-info) = 784; `pixel_avg_*` 93;
`mc_chroma`+weights 280 dispatches ×2 planes + 12 extreme = 572.

## Build & run

```powershell
cmake -S byteexact/mc-weighted -B C:\Users\multi\AppData\Local\Temp\opencode\bx-mc-weighted -G "Visual Studio 18 2026"
cmake --build C:\Users\multi\AppData\Local\Temp\opencode\bx-mc-weighted --config Release
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;$env:PATH"  # if 0xC0000135
& C:\Users\multi\AppData\Local\Temp\opencode\bx-mc-weighted\Release\mc_weighted_parity.exe `
  C:\Users\multi\AppData\Local\Temp\opencode\bx-mc-weighted\mc_weighted.spv
# or: ctest --test-dir C:\Users\multi\AppData\Local\Temp\opencode\bx-mc-weighted -C Release
```

## Integration snippet (for the integrator)

1. Copy `mc_weighted.comp` into `x264-vulkan/vulkan/`, add `mc_weighted`
   to its CMake `stages` list.
2. Add dispatch case(s) in `dct_parity.cpp` (`runParityTests`) that
   `#include` this unit's driver core, or wire the standalone target
   into `byteexact/CMakeLists.txt`:

```cmake
add_subdirectory(mc-weighted)   # standalone project(mc_weighted); provides mc_weighted_parity + its test
```

## Gaps / notes

- 8-bit only. For `BIT_DEPTH>8`, `offset` scaling `(1<<(BIT_DEPTH-8))`
  and `PIXEL_MAX` in `clipPixel` must be parameterised.
- The four hpel source planes are supplied prefiltered (as in
  `motion_compensation.comp`); `hpel_filter` itself is already ported
  upstream and not repeated here.
- `mc_weight` with `dst == src` aliasing is not dispatched directly
  (the harness binds distinct buffers); the equivalent in-place
  sequences inside `mc_luma`/`get_ref`/`mc_chroma`+weight **are**
  covered, and `mc_weight` is pointwise so the two are arithmetically
  identical.
- SIMD x86 `weight_cache` offsetadd/offsetsub specialisation
  (`scale == 1<<denom`) is a performance path over the same scalar
  arithmetic; not ported separately.
- No rounding divergences found: denom-0 (noden) branch, the
  `(1<<(denom-1))` rounding term, `weight==32` plain-average branch,
  and negative-weight2 implicit-bipred clipping all match C exactly
  over the fixtures above.
