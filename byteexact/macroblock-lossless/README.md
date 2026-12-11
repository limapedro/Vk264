# macroblock-lossless (U09)

Byte-exact Vulkan port of the **lossless branches** of
`x264-vulkan/encoder/macroblock.c` (upstream `c24e06c2…`), plus the lossless
helpers in `encoder/macroblock.h` that `macroblock_encode_internal` dispatches
to. Lossy scalar paths were already byte-exact upstream
(`intra16.comp`, `intra_chroma.comp`, `inter8x8.comp`, `inter_frame.comp`);
this unit does not re-port them.

## Branch audit (macroblock.c encode functions vs existing shaders)

| Branch in C | Existing coverage | This unit |
|---|---|---|
| `mb_encode_i16x16` lossless (`b_lossless`: `sub_4x4ac` per 4×4, raw DC residuals scanned, no `dct4x4dc`, `cbp_luma \|= block_cbp*0xf`) | **none** — `intra16.comp` is lossy-only (quant + hadamard DC) | op 0 |
| `mb_encode_chroma_internal` lossless (`sub_4x4ac`, `chroma422_scan`, final `cbp_chroma += (nnzDC0\|nnzDC1\|cbp_chroma)`) | partly — `intra_chroma.comp:encodeLossless/predictChromaLossless` covers 4:2:0/4:2:2 residuals per-plane (INVENTORY line 24), but not the two-plane final CBP combine or the leading nnz zeroing | op 1 (whole function) |
| inter lossless 4×4 (`sub_4x4`, `cbp_luma \|= nz<<(i>>2)`) | **none** — `intra16.comp` inter path is lossy scalar quant | op 2 |
| inter lossless 8×8 (`sub_8x8`, `STORE_8x8_NNZ`) | **none** — `inter8x8.comp` is lossy scalar quant | op 3 |
| `I_4x4` → `x264_mb_encode_i4x4` lossless + `x264_predict_lossless_4x4` V/H specials | **none** | op 4 |
| `I_8x8` → `x264_mb_encode_i8x8` lossless residual (`sub_8x8` + `STORE_8x8_NNZ`) | **none** | op 5 (prediction supplied, see Gaps) |
| `macroblock_encode_p8x8_internal` lossless (incl. discarded chroma DC temp, constant `cbp_chroma=0x02`) | **none** | op 6 |
| `macroblock_encode_p4x4_internal` lossless | **none** | op 7 |
| `I_PCM` branch of `macroblock_encode_internal` (copy fenc→fdec, early return; `cbp_luma=0`, LUMA_DC nnz zeroed, `cbp[]` not stored) | **none** in macroblock.c shaders (pcm *syntax* lives in cabac/cavlc, already covered there) | op 8 |
| `x264_predict_lossless_16x16` / `_chroma` / `_4x4` V/H copies-from-fenc | `_chroma` covered upstream; 16×16 and 4×4 V/H not | ops 0, 1, 4 (V/H from fenc, first row/col from fdec) |
| Trellis *selection* (`b_trellis && !b_lossless`, `b_decimate &= !b_trellis \|\| !b_cabac` in 8×8 inter, `mb_optimize_chroma_dc` gate) | n/a | selection outputs below; unreachable in lossless paths, fixtures toggle the flags to prove inertness |
| `macroblock_probe_skip`, noise-reduction update, `macroblock_encode_skip` | lossy / out of scope (quant-based) | not ported |

Notes on semantics preserved exactly:

- `zigzag_sub_4x4ac_*`: DC residual goes to `*dc`, `level[0]=0`, and the
  returned `nz` **excludes** the DC pixel (a DC-only difference yields
  `nz=0`). Then `COPY4x4` overwrites fdec with fenc (reconstruction = source).
- `zigzag_sub_4x4_*` / `sub_8x8_*`: all coefficients incl. DC participate in `nz`.
- I16x16 DCs are stored per-block at `dct_dc4x4[block_idx_yx_1d[i]]`, then
  scan-ordered into `luma16x16_dc` — **no** hadamard (`dct4x4dc`) in lossless.
- Chroma DCs are written directly into `chroma_dc[ch][lossless scan]`
  (`{0,2,1,5,3,6,4,7}` for 4:2:2).
- `STORE_8x8_NNZ` writes the 4 nnz entries at `scan8[idx*4]`, `+1`, `+8`, `+9`.
- Final chroma CBP uses C arithmetic `base + (dcAny|base)`, not OR.
- PCM returns before `cbp[mb_xy]` is stored; LUMA_DC nnz (per plane) are zeroed
  before the PCM check in `macroblock_encode_internal`.

## Shader layout (`macroblock_lossless.comp`)

One invocation (`local_size_x=1`) executes one operation sequentially —
C order and tie-breaking are therefore identical by construction.

Push constants (8×u32): `op, mode, chroma422(0=420,1=422,2=444), field, idx, aux, aux2, b_trellis`

| op | function |
|---|---|
| 0 | `mb_encode_i16x16` lossless (mode 0–6: V,H,DC,P,DC_LEFT,DC_TOP,DC_128) |
| 1 | `mb_encode_chroma_internal` lossless, both planes (`aux`=intra-predict) |
| 2 | inter lossless 4×4 (supplied prediction) |
| 3 | inter lossless 8×8 (supplied prediction) |
| 4 | `x264_mb_encode_i4x4` lossless, one block (`idx`); V/H use `predict_lossless_4x4`, other modes take supplied `predict_4x4` output |
| 5 | `x264_mb_encode_i8x8` lossless, one block, supplied prediction |
| 6 | `macroblock_encode_p8x8_internal` lossless (`aux`=b_transform_8x8, `aux2`=plane_count−1) |
| 7 | `macroblock_encode_p4x4_internal` lossless (`aux2`=plane_count−1) |
| 8 | `I_PCM` (`aux`=plane_count−1, `aux2`=chroma present) |

Bindings (uint32 words per harness contract):

- **0 `src`** (1024): luma 16×16 compact at 0; chroma planes at 256/384
  (8-wide, ≤16 rows); 4:4:4 planes at `p*256`; fenc extra top row at 512,
  left column at 528 (for lossless V/H prediction above/left of the MB).
- **1 `fdec`** (1632): 3 planes × 544, stride 32, origin 40 (top row, left
  column and corner neighbours included, as in upstream fixture shaders).
- **2 `coeff`** (2048, int32 bit patterns): luma4×4 blocks 0–255 (scan-order
  block index), luma8×8 at 256, `luma16x16_dc` at 512, `chroma_dc` at
  528+8·ch, chroma AC blocks at `544 + (slot+16·ch)·16` (mirroring C's
  `luma4x4[16+slot+ch*16]` placement).
- **3 `out`** (256): nnz in `x264_scan8` index space (0–119 used);
  `[128]` cbp_luma, `[129]` cbp_chroma, `[131]` effective-trellis selection
  (always 0 lossless), `[132]` effective-decimate selection (always 0).

Frame and field scan orders both implemented (`field` push word).

## Parity driver (`macroblock_lossless_parity.cpp`)

C reference transcribed from `encoder/macroblock.c`, `encoder/macroblock.h`,
`common/dct.c` (`zigzag_sub_*`) and `common/predict.c` (16×16/chroma DC/Plane
bodies), adapted only in strides/buffer access. Buffers are sentinel-filled
(`coeff=0x7E7E…`, `out=0xABCDEF…`) so spurious or missing writes fail; all
four buffers are compared word-exactly per case.

Fixtures: 8 source patterns (independent random; src==pred; all-0 vs all-255;
all-255 vs all-0; impulse; constant 42; DC-pixel-only difference;
AC-pixel-only difference) × the mode/branch enumeration below.

| op | cases |
|---|---|
| 0 I16 (7 modes × 2 scans × 8 patterns) | 112 |
| 1 chroma (7 modes × 420/422 × 2 scans × intra/inter × 5 patterns) | 280 |
| 2 inter4 (2 scans × 8 patterns) | 16 |
| 3 inter8 (2 scans × 8 patterns) | 16 |
| 4 i4×4 (16 blocks × V/H/DC × 4 patterns + angular-supplied 3 blocks × 6 modes × 2) | 228 |
| 5 i8×8 (4 blocks × 2 scans × 5 patterns) | 40 |
| 6 p8×8 (420/422: 4×2×2×2×3; 444: 4×2×2) | 112 |
| 7 p4×4 (16×3 + 444 4×3) | 60 |
| 8 PCM (420/422/444/no-chroma × 3 patterns) | 12 |
| **total** | **876** |

Result: **876 cases, 0 mismatching buffers, exit 0** (see build below).

## Build / run

```powershell
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;$env:PATH"
cmake -S byteexact/macroblock-lossless -B C:\Users\multi\AppData\Local\Temp\opencode\bx-mb-lossless -G "Visual Studio 18 2026"
cmake --build C:\Users\multi\AppData\Local\Temp\opencode\bx-mb-lossless --config Release
& C:\Users\multi\AppData\Local\Temp\opencode\bx-mb-lossless\Release\macroblock_lossless_parity.exe `
    C:\Users\multi\AppData\Local\Temp\opencode\bx-mb-lossless\macroblock_lossless.spv
```

## Integration snippet (integrator)

```cmake
# byteexact/CMakeLists.txt — add alongside the selftest target
set(mb_lossless_spv "${CMAKE_CURRENT_BINARY_DIR}/macroblock_lossless.spv")
add_custom_command(OUTPUT "${mb_lossless_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/macroblock-lossless/macroblock_lossless.comp"
            -o "${mb_lossless_spv}"
    DEPENDS macroblock-lossless/macroblock_lossless.comp VERBATIM)
add_executable(macroblock_lossless_parity
    macroblock-lossless/macroblock_lossless_parity.cpp "${mb_lossless_spv}")
target_link_libraries(macroblock_lossless_parity PRIVATE Vulkan::Vulkan)
target_compile_features(macroblock_lossless_parity PRIVATE cxx_std_17)
add_test(NAME macroblock_lossless_parity
         COMMAND macroblock_lossless_parity "${mb_lossless_spv}")
```

For graduation into `x264-vulkan/vulkan/`: copy
`macroblock_lossless.comp` into the stages list; the driver's buffer layout
(above) is self-contained and does not depend on the upstream fixture structs.

## Gaps / non-goals

- **Prediction generation for `I_8x8`** (`x264_predict_lossless_8x8` V/H uses the
  *filtered* edge array from `predict_8x8_filter`; all other 8×8 modes use
  `predict_8x8`) and for angular/DC **`I_4x4`** modes: supplied in fdec
  (ops 4/5). Those predictors belong to the predict units
  (`predict_intra.comp` et al. already cover the 45 scalar modes); only the
  macroblock.c residual/CBP/nnz branch is ported here.
- Final `cbp[mb_xy]` packing (incl. CABAC DC bits) and the P_SKIP/B_SKIP
  reclassification at the end of `macroblock_encode_internal` are syntax-level
  decisions over `cache.mv/ref` — not ported (cabac/cavlc units consume the
  cbp/nnz outputs produced here).
- PCM *bitstream* syntax (`cabac_mb_type` I_PCM termination, CAVLC PCM) is in
  `encoder/cabac.c`/`cavlc.c`, not this file.
- 8-bit only (hardcoded 0–255 clipping, DC_128), matching the existing
  upstream Vulkan fixture shaders. Field scan orders are included; MBAFF
  frame-level scheduling is not.
- Trellis quantizers themselves are U14 (`rdo-trellis`); here only their
  branch selection (unreachable when lossless) is modelled.
