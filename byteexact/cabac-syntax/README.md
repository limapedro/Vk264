# U08 cabac-syntax — inter/B CABAC syntax (encoder/cabac.c)

Byte-exact Vulkan port of the inter/B slice CABAC syntax from
`x264-vulkan/encoder/cabac.c`, on top of the arithmetic coder from
`x264-vulkan/common/cabac.c`. Sequential semantics: one invocation loops
over all cases (slices); within a case, macroblocks (MBs) are coded in
order, threading the single arithmetic state exactly as the C slice loop
in `encoder/encoder.c` does.

## Coverage audit vs existing `x264-vulkan/vulkan/cabac.comp`

Existing `cabac.comp` already covers (ops 0–15): decision/bypass/
ue_bypass/terminal/flush arithmetic, intra mb_type suffixes, intra4x4 and
intra-chroma pred modes, cbp_luma/cbp_chroma, qp_delta, transform_size,
macroblock_skip bin, single-component `cabac_mvd_cpn`, block residual
internal (all categories), intra16 MB, and a hard-coded
`encodeInter16Macroblock` for **P_L0 16x16 with exactly one reference**
(decisions 14/15/16 = 0,0,0; no ref coding; mvd contexts from
`motionDeltaContexts` over capped 66 neighbour magnitudes of a median
16x16 predictor).

Not covered there, ported here:

| Upstream function | This unit |
|---|---|
| `x264_cabac_mb_skip` + slice-loop skip bin | yes (P_SKIP/B_SKIP, ctx 11+ns [+13 for B]) |
| `cabac_mb_header_p` (P_L0 16x16/16x8/8x16, P_8x8) | yes, all partitions |
| `cabac_mb_header_b` (B_DIRECT, B_L0_L0…B_BI_BI bit table, B_8x8) | yes, all 9 B modes × 3 partitions + B_8x8 |
| `cabac_subpartition_p` (ctx 21/22/23) | yes, all 4 sub types |
| `cabac_subpartition_b` (ctx 36–39, incl. D_BI_8x8 4-bin path) | yes, all 13 B sub types |
| `cabac_ref_internal`/`cabac_ref_p`/`cabac_ref_b` (ctx 54+, skip-aware for B) | yes, ref_idx 0..4 fixtures, neighbour ref/skip contexts |
| `cabac_mvd_cpn` (ctxes {3,4,5,6,6,6,6,6}, ue_bypass tail, sign bypass, cap 66) | yes, mvd extremes incl. ±1000, ±66 |
| `cabac_mvd` ctx via `x264_cabac_mvd_sum` (common/base.h) | yes, from supplied packed neighbour magnitudes |
| `cabac_8x8_mvd` (per-subpartition mvd fan-out) | yes |
| `cabac_cbp_luma`/`cabac_cbp_chroma` | yes (also in cabac.comp; reused here in inter flow) |
| `cabac_transform_size` gating | yes (`transform_allowed && cbp_luma`, ctx 399+nnz) |
| `cabac_qp_delta` + `cabac_cbf_ctxidxinc` (inter branch, `&0x7f` nnz) | yes |
| `cabac_block_residual_internal` for inter (LUMA_4x4 cat2, LUMA_8x8 cat5 no-cbf for 4:2:0, CHROMA_DC cat3, CHROMA_AC cat4) | yes, incl. verbatim WRITE_SIGMAP all-zero/append-at-count_m1 edge |
| end_of_slice terminal before every MB after the first (encoder.c line ~2869) | yes |
| `x264_cabac_mb_skip` for B (ctx offset +13) | yes |

### Interface mismatches found in existing `cabac.comp` (not fixed here; integrator note)

1. Its inter16 path hard-codes a single-reference P_L0 16x16: decisions
   14/15/16, no `cabac_ref_*` bins at all — wrong bytes whenever
   `i_fref[0] > 1` or partition ≠ 16x16.
2. Its 4x4 inter residual uses boolean coded-flag contexts
   `93+left+2*top`, whereas upstream `cabac_cbf_ctxidxinc` for inter uses
   the full neighbour nnz counts masked `&0x7f` — differs whenever a
   neighbour nnz ≥ 2 (common). (Its intra16 path likewise uses booleans.)
3. Its `encodeMvdComponent` unary loop `base+min(i+2,6)` happens to be
   equivalent to upstream `ctxes[]`, but it takes a precomputed context
   from `motionDeltaContexts` (median-predictor based, capped at 66)
   instead of `x264_cabac_mvd_sum` over cache neighbours at
   `scan8[idx]-1/-8` — different inputs, different contexts in general.
4. No B-slice syntax at all (no B_DIRECT ctx 27+nnz, no `i_mb_bits`
   table, no subpartition_b, no list0/list1 ref/mvd fan-out).
5. `encodeQpDelta` there is called with qp==lastqp in the integrated
   paths, so the delta>0/mod-QP_MAX_SPEC wrap path is only exercised via
   its op-level test, not in-stream.

## Layout contract

Buffers (harness bindings 0..7, uint32 words; push = `{caseCount}`):

- **binding 0 (tab, readonly):** `x264_cabac_range_lps` (256) |
  `x264_cabac_transition` (256) | `x264_cabac_renorm_shift` (64) |
  significant-8x8 frame offsets (64) | last-8x8 offsets (64) |
  pad to 704 | `x264_cabac_context_init_PB[3][460][2]` (2760).
  Values copied verbatim from `common/tables.c` into `cabac_tables.hpp`.
- **binding 1 (inp, readonly):** per case `CASE_IN_STRIDE = 4160` words:
  header `[mbCount, sliceType(1=P,2=B), sliceQp, model, frame, finish]`
  at 0..5, then up to 8 MB records × 512 words at offset 64.
  MB record offsets: 0 type, 1 partition, 2..5 sub_partition[4],
  6 cbp_luma, 7 cbp_chroma, 8 qp, 9 last_qp, 10 qp_delta_ctx_base,
  11 neighbour_skip, 12 hasLeft, 13 hasTop, 14 left_type, 15 top_type,
  16 cbp_left, 17 cbp_top, 18 neighbour_transform_size, 19 b_transform_8x8,
  20 transform_allowed, 32.. ref_cur[2][16], 64.. ref_a, 96.. ref_b,
  128.. skip_a[16], 144.. skip_b[16], 160.. mvd_dx[2][16], 192.. mvd_dy,
  224.. mvd_left packed (x | y<<8), 256.. mvd_top packed,
  288.. nnz_cur[64], 352.. nnz_left[64], 416.. nnz_top[64],
  480 fref0, 481 fref1.
  Neighbour quantities are the values the C cache (`mb.cache.*`) would
  hold at `scan8[idx]-1` / `scan8[idx]-8`; cache loading itself lives in
  `common/macroblock.c` (not this unit).
- **binding 2 (coef, readonly):** per global MB slot
  `(case*8 + mb_index)*640`: luma4x4 16×16 @0, luma8x8 4×64 @256,
  chroma_dc 2×4 @512, chroma_ac 8×15 @520 (in C iteration order
  idx 16..19, 32..35).
- **binding 3 (out):** per case `OUT_STRIDE = 2560`: bytes[2048]
  (byte 0 = preceding slice-header slot, as in C), final
  context state[460] @2048, meta @2508: low, range, queue, outstanding,
  position, last_qp.
- bindings 4..7 unused (dummy).

Shader: `cabac_syntax.comp`, `local_size_x=64`, only lane 0 of group 0
runs; it loops cases sequentially. Contexts are initialised in-shader
from the PB model table + slice QP with the verbatim
`x264_cabac_init` formula (models 0–2).

## Parity driver & fixtures

`cabac_syntax_parity.cpp`: C reference transcribed from
`encoder/cabac.c` + `common/cabac.c` arithmetic (decision/bypass/
ue_bypass/terminal/flush/context_init), constants from
`cabac_tables.hpp`. Compares, per case: all 2048 output bytes, all 460
final context states, and meta (low/range/queue/outstanding/pos/lastQp).
Non-zero exit on any mismatch.

Fixture counts (1193 cases total, seed 12345):

- A P_L0: 3 partitions × fref0{1,2,4} × 3 ref patterns × 8 mvd pairs
  (0, ±1, ±8/9, ±66/100, ±1000) × slice QP {0,26,51} = 648
- B P_8x8: fref{1,3} × 12 sub-patterns × QP{26,51} = 48
- C B_DIRECT: left/top neighbour types {none,B_SKIP,B_DIRECT,others} × cbp = 40
- D B_L0_L0…B_BI_BI: 9 types × 3 partitions × fref pairs × 2 patterns = 162
- E B_8x8: 13 sub types uniform × 3 fref pairs + 80 random mixes = 119
- F P_SKIP/B_SKIP × neighbour_skip 0..2 = 6
- G residual inter: cbp_luma patterns × cbp_chroma{0,1,2} × 8x8-transform on/off = 36
- transform_size gating (allowed on/off × neighbour 0..2) = 6
- qp_delta extremes (dqp −26..+26) = 8
- I multi-MB sequences: 120 sequences of 4–8 mixed MBs (terminal +
  context carry across MBs) with random neighbours/mvd/ref/nnz/QP/coeffs

Result: **PASS, 1193/1193 cases exact** (bytes + final contexts + meta),
exit 0, also green under `ctest`.

## Build / run

The VS2022 generator was unavailable on this machine; built with
MinGW g++ + Ninja (Vulkan SDK 1.4.363):

```
cmake -S byteexact/cabac-syntax -B %TEMP%\bx-cabac-syntax -G Ninja -DCMAKE_CXX_COMPILER=g++
cmake --build %TEMP%\bx-cabac-syntax
set PATH=C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;%PATH%
%TEMP%\bx-cabac-syntax\cabac_syntax_parity.exe %TEMP%\bx-cabac-syntax\cabac_syntax.spv
ctest --test-dir %TEMP%\bx-cabac-syntax --output-on-failure
```

## Integration snippet (for the integrator)

1. Copy `cabac_syntax.comp` into `x264-vulkan/vulkan/`, add to its
   CMake stage list.
2. In the host dispatch, fill bindings as per the layout above:
   binding0 = tables from `cabac_tables.hpp` values, binding1 = case/MB
   records built from `mb.cache.*` and `h->mb.*` (the same fields the
   C syntax reads), binding2 = coefficient bank, binding3 = output.
3. Push `{caseCount}`, dispatch 1 group; read bytes/context/meta back.
   (For a whole-slice dispatch this replaces the per-op fixture list in
   `cabac.comp`; the arithmetic core is identical.)

## Gaps / out of scope

- Intra MBs inside P/B slices (`cabac_mb_header_i` branches, I_PCM,
  I_16x16 residual, intra pred modes) — already covered by cabac.comp.
- `RDO_SKIP_BS` variants (size-only coding) — not byte-emitting.
- MBAFF `cabac_field_decoding_flag`, field scans — frame-only port;
  sig/last 8x8 offsets use the frame row (`MB_INTERLACED=0`).
- Chroma 4:2:2 DC residual (`cabac_block_residual_422_dc`) and 4:4:4
  plane_count=3 paths (incl. 8x8 nnz munging) — 4:2:0 only here.
- MV prediction (`x264_mb_predict_mv`) and mvd/ref/skip cache loading
  from neighbouring MBs: the driver supplies the resulting dx/dy,
  neighbour ref/skip and packed neighbour mvd magnitudes per block idx;
  the cache-mutation side effects of `cabac_mvd` (macroblock_cache_mvd)
  are therefore not modelled across MBs — neighbour values are inputs,
  exactly as `mb.cache` presents them to the C syntax functions.
- `x264_cabac_pos`/stats accounting and PCM raw-byte path: not modelled.
