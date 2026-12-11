# U14 rdo-trellis — byte-exact trellis quantization (CABAC scalar path)

## Audit of `x264-vulkan/encoder/rdo.c` (snapshot `c24e06c2…`)

Functions present:

| Upstream | What | Ported? |
|---|---|---|
| `x264_rdo_init` | builds `x264_cabac_size_unary`/`x264_cabac_transition_unary` (+ 5-ones tables, unused by trellis) | Yes — unary part, verbatim loop, computed per invocation in shader / once in driver |
| `trellis_dc_shortcut` | DC-only block shortcut (levels q−1/q, rounded-to-16 distortion) | Yes |
| `trellis_coef` | one coef in one node context: f8-bit cost (siglast + level1 entropy + gt1 unary/suffix), node replacement on strict `<` | Yes |
| `trellis_coef0_0/_1`, `trellis_coef1_0/_1`, `trellis_coefn_0/_1` | level-0/1/n− updates per `ctx_hi` phase, early-return via `COEF` macro when `nodes_prev[j]` invalid | Yes |
| `quant_trellis_cabac` | full DP: initial scalar quant, `coeff_last`, DC shortcut, `TRELLIS_LOOP(0)` → optional `goto next1` → `TRELLIS_LOOP(1)`, best-node backtrack | Yes — scalar (non-asm) path only, `i_psy_trellis == 0` |
| `quant_trellis_cavlc` | CAVLC QNS greedy search (`cavlc_block_residual_internal`, `nC` via `x264_mb_predict_non_zero_code`) | **No — remainder** |
| `x264_quant_{luma_dc,chroma_dc,4x4,8x8}_trellis` | wrappers selecting mf/bias/unquant/lambda2/zigzag tables | Yes, as parameters (see Layout) |
| `rd_cost_*`, `ssd_plane/mb`, `cached_*` | macroblock-level RD decisions (need pixel planes + full MB encode) | No — out of trellis-quant scope; they consume trellis output |
| `macroblock_size_*` (via `#include "cavlc.c"/"cabac.c"` with `RDO_SKIP_BS`) | bit-cost-only encoders used by `rd_cost_*` | No |

Corrections to the task brief, verified in this snapshot:

- **No floating point.** The trellis DP is integer: `uint64_t` node scores
  (`TRELLIS_SCORE_BIAS = 1<<60`, `TRELLIS_SCORE_MAX = ~0ULL`), SSD terms
  `(int64_t)d*d*coef_weight`, bit costs scaled by
  `f8_bits * lambda2 >> (CABAC_SIZE_BITS - LAMBDA_BITS)` (8/4).
  There is no fp32/fp64 exactness issue to document beyond this:
  q/ssd/score arithmetic is reproduced operation-by-operation in
  `uint64_t`/`int64_t` (GLSL `GL_ARB_gpu_shader_int64`).
- **No quenching** (`x264_quench_*` does not exist in this snapshot).
- **No `x264_quant_trellis_*` names**: entry points are
  `x264_quant_4x4_trellis`, `x264_quant_8x8_trellis`,
  `x264_quant_luma_dc_trellis`, `x264_quant_chroma_dc_trellis`, all
  thin wrappers over `quant_trellis_cabac`/`quant_trellis_cavlc`.
- **Asm fast paths excluded**: `quant_trellis_cabac` dispatches to
  `h->quantf.trellis_cabac_*` (x86 asm) under `HAVE_MMX && ARCH_X86_64`.
  This unit ports the scalar C fallback below that dispatch, which is
  the reference semantics; asm equivalence is *not* verified here.

## Ported subset (byte-exact, verified)

`quant_trellis_cabac` scalar path for **all** its block shapes, driven
by parameters instead of the wrapper tables:

- 4×4 luma/chroma AC (`num_coefs=16, dc=0, b_ac∈{0,1}`), incl. the
  DC-coef special rounding (`ssd0` at `i==0, !ctx_hi`)
- 8×8 (`num_coefs=64, dc=0`) with 8×8 sig/last context offset tables
- luma DC 4×4 (`num_coefs=16, dc=1`, `quant_mf[0]>>1`, `quant_bias[0]<<1`)
- chroma DC 2×2 (`num_coefs=4, dc=1`, identity zigzag)
- chroma 4:2:2 DC (`num_coefs=8, dc=1`, zigzag `{0,2,1,4,6,3,5,7}`,
  two 2×2 quant groups)
- frame + interlaced zigzag/context variants
- DC-only shortcut (`trellis_dc_shortcut`) and all-zero-quant early
  returns, including upstream's latent output-buffer contents
  (e.g. 8×8/DC blocks are *not* zero-filled on the node-0 return;
  only 4×4 non-DC is `memset` — reproduced exactly)
- `x264_rdo_init` unary size/transition tables (recomputed per block
  in-shader; verbatim algorithm)
- tables copied verbatim (values) into `rdo_tables.h` /
  embedded in the shader: `x264_cabac_transition`, `x264_cabac_entropy`
  (`FIX8(v)=(int)(v*256+.5)` evaluated), `x264_dct{4,8}_weight{,2}_tab`,
  `x264_significant/last_coeff_flag_offset_8x8`,
  `x264_coeff_flag_offset_chroma_422_dc`, `x264_ue_size_tab` (for
  `bs_size_ue_big`), `x264_zigzag_scan{4,8}`, `x264_trellis_lambda2_tab`

### Sequential semantics preserved

One invocation per block (`local_size_x=1`, one block per dispatch
group — correctness over parallelism, per campaign rules). Exact
order/ties: reverse-coef DP, `COEF` early-return per helper,
`score < nodes_cur[ctx].score` strict replacement, `COPY2_IF_LT`
strict `<` in the DC shortcut, `goto next1` phase transition
(phase-1 re-processes the same coefficient index with swapped
cur/prev arrays, stale `cabac_state` words are *not* cleared on swap —
mirroring C), zero-coef skip branches including the node-0 score
subtraction in phase 0, and `QUANT_ONE`'s wrapping `uint32` product.

One documented deviation: upstream indexes
`x264_coeff_flag_offset_chroma_422_dc[i]` for `i=7` (table size 7) —
an out-of-bounds read (UB). Both C reference and shader clamp the
index to 6; parity is against the clamped reference. Flagging for
the integrator rather than silently copying UB.

## Layout contract

Push constants (8 words): `{nblocks, num_coefs, b_ac, b_chroma, dc,
ctx_block_cat, b_interlaced, lambda2}`. `ctx_block_cat` is currently
unused in-shader (upstream it only selects the base pointers into the
global CABAC state and the `coeff_last` variant; the driver supplies
already-sliced state).

Bindings (stride 64 per block unless noted):

| # | Buffer | Contents |
|---|---|---|
| 0 | `in_dct_b` | int32 raster DCT coefficients |
| 1 | `quant_mf_b` | uint32 quant multipliers (`quant4_mf`/`quant8_mf` rows) |
| 2 | `quant_bias_b` | uint32 quant biases (`*_bias0` rows) |
| 3 | `unquant_mf_b` | int32 unquant multipliers |
| 4 | `cabac_b` | 36 words/block: bytes 0–63 sig slice, 64–127 last slice, 128–143 abs_level_m1 slice (base = upstream `*_offset[ctx]` slice; 10 used) |
| 5 | `out_dct_b` | int32 raster trellis-quantized coefficients |
| 6 | `out_nz_b` | uint32 per-block return value (0/1) |

The CABAC cost is **not** returned: upstream `quant_trellis_cabac`
returns only nz (0/1); the best-path score is internal. Output
coefficients + nz are compared exactly.

mf/bias/unquant rows are supplied by the host (in real x264 they come
from `h->quant4_mf[cat][qp]` etc.). The driver synthesizes
deterministic per-QP rows and passes identical words to C and GPU.
Level-tree capacity: C uses 1024 entries; the shader allocates 2048.
Driver tracks the max `levels_used` over all fixtures: **128**, so
the C bound is never approached in these fixtures (the shader's
extra headroom changes no semantics within the C bound).

## Fixtures & counts (exact)

Driver patterns per block (cycled): random small (±2000), random
large (±20000), all-zero, DC-only, sparse AC, saturated (±9000–20000),
sparse small AC, tiny (±40). CABAC sig/last/level state bytes uniform
in [0,127]. Fixed seeds.

Configs: 8 block shapes × QP {0,12,26,38,51} (λ2 from upstream
`x264_trellis_lambda2_tab` inter row), interlaced × QP {12,38},
λ extremes {1, 16, 1000000, 6060769} at QP-26 mf.

**Result: PASS — 3328 blocks, 0 failures** (exit 0), shader compiles
clean with `glslc --target-env=vulkan1.1 -O`. This covers q=0/1/2/≥3,
`abs_level ≥ 15` ue-suffix paths, DC shortcut, node-0 zero return,
phase-0-only and phase-0→1 (`goto next1`) completions.

## Build / run

Build dir: `C:\Users\multi\AppData\Local\Temp\opencode\bx-rdo-trellis`

```powershell
cmake -S E:\__PROJECTS__\Vk264\byteexact\rdo-trellis `
      -B C:\Users\multi\AppData\Local\Temp\opencode\bx-rdo-trellis
cmake --build C:\Users\multi\AppData\Local\Temp\opencode\bx-rdo-trellis --config Release
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;$env:PATH"
& C:\Users\multi\AppData\Local\Temp\opencode\bx-rdo-trellis\Release\rdo_trellis_parity.exe `
  C:\Users\multi\AppData\Local\Temp\opencode\bx-rdo-trellis\rdo_trellis.spv
```

## Integration snippet (for the integrator)

Standalone: add `byteexact/rdo-trellis/CMakeLists.txt` scenario as in
`byteexact/CMakeLists.txt` (own `add_custom_command` for
`rdo_trellis.spv` + `add_executable` + `add_test`). Graduation into
`x264-vulkan/vulkan/`: copy `rdo_trellis.comp` to
`x264-vulkan/vulkan/trellis.comp`, add to its `stages` list, and add a
`verifyTrellis` case in `dct_parity.cpp` reusing this driver's
`quant_trellis_cabac_ref` + fixture generator.

## Gaps / remainders

1. **CAVLC trellis** (`quant_trellis_cavlc` QNS search) — not ported.
   Needs `cavlc_block_residual_internal` bit counting and `nC`
   from `x264_mb_predict_non_zero_code`.
2. **Psy-trellis** (`i_psy_trellis > 0`, `trellis_cabac_*_psy` asm;
   scalar psy branches in the DP) — compiled out (fixed 0 here).
3. **x86 asm trellis** (`common/x86/trellis-64.asm`) — assumed
   equivalent to scalar C by upstream, not verified here.
4. `ctx_block_cat` slice-base selection and `quant*_mf` table
   generation (`x264_quant_init`) remain host-side, as in x264.
5. `rd_cost_*` / `ssd_*` macroblock RD helpers in `rdo.c` — separate
   scope (pixel-plane dependent).
6. Upstream OOB index `chroma_422_dc[7]` clamped to 6 on both sides
   (see above).
