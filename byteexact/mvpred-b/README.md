# mvpred-b — B-slice motion-vector prediction (`common/mvpred.c`)

Byte-exact Vulkan port of the B-slice paths of `x264-vulkan/common/mvpred.c`
that the existing `x264-vulkan/vulkan/mv_predict.comp` does not cover
(P-slice `x264_mb_predict_mv_16x16`, `x264_mb_predict_mv_pskip` and
`x264_cabac_mvd_sum` are already covered there per `INVENTORY.md`, 7,500 cases).

## Function inventory (`common/mvpred.c`, this snapshot)

| Function (mvpred.c) | Status |
|---|---|
| `x264_mb_predict_mv` (:30) — general per-partition predictor, used for both lists in B slices; D_16x8/D_8x16 early outs, MBAFF top-right fallback, median/single/a-only fallback | **Ported here** (`predictMvGeneral`) |
| `x264_mb_predict_mv_16x16` (:129) | Already in `mv_predict.comp`; also recomputed here against the spatial neighbour slots so one fixture checks it in both models |
| `x264_mb_predict_mv_pskip` (:166) | Already in `mv_predict.comp` (P-skip). **There is no separate B-skip function in this snapshot** — B_SKIP/B_DIRECT derivations go through the direct predictor + `x264_mb_predict_mv(..., i_list, ...)` for L0/L1, which is what is ported here |
| `mb_predict_mv_direct16x16_temporal` (:183, static) | **Ported here** (`temporalC` / GLSL temporal block): colocated partition derivation, preshift/postshift/offset/yshift, intra partitions, `map_col_to_list0` scaling, `dist_scale_factor` scaling `(dsf*mv+128)>>8`, int16 truncation on cache store, L1 = L0 − col MV, thread-guard early return, unmapped-col early return |
| `mb_predict_mv_direct16x16_spatial` (:289, static) + `_interlaced`/`_progressive` wrappers (:444/:449) | **Ported here** (`spatialC`): per-list min-ref neighbour median, both-negative → refs 0, thread guard, `!M64(mv)` / intra-col / both-refs-nonzero early returns, col-zero flag loop (`abs <= 1`) |
| `x264_mb_predict_mv_direct16x16` (:454) — dispatcher + `b_changed` direct-cache comparison | **Ported here**, incl. the p0 / p3 (≠D_16x16) / p1+p2 (D_8x8) changed checks and the unchanged ⇒ no-copy shortcut |
| `x264_mb_predict_mv_ref16x16` (:518) — encoder candidate list | **Ported here**: B-direct candidate, lowres candidate (`&0xfffeffff` mask semantics), spatial candidates (incl. MBAFF `*2>>shift`), temporal candidates with POC-ratio scale and `clip3` to int16 |
| Helpers actually in `common/macroblock.c`, consumed by the above | **Ported here as supporting kernels**: `x264_macroblock_bipred_init` core (:1896-1921, `td==0 ⇒ dsf=256`, clip3 ranges −128..127 / −1024..1023, bipred weight) and the `map_col_to_list0` construction (:443-455, first POC match wins, −1/−2 identity) |

Nothing in `mvpred.c` is left unported. Named functions from newer/older
x264 snapshots that do not exist here (e.g. separate
`x264_mb_predict_mv_tdirect_16x16` / `_b16x16` entry points, a B-specific
pskip) are absent in this snapshot; the temporal/spatial logic above is the
whole B-direct implementation.

## Layout contract

One invocation per case. Binding 0 = input words (280/case, read-only),
binding 1 = output words (144/case), push constants `{count, inW, outW}`.

The cache is modelled at 8×8-block granularity (4 slots in scan order
TL,TR,BL,BR = `x264_scan8[0,4,8,12]`). Colocated gathers (which 4×4/8×8 slot
a partition reads: `i_mb_4x4 + 3*x8 + ypart*i_b4_stride`,
`i_part_8x8`, `o4`/`o8` in spatial) are fixture setup — per-partition
effective colocated ref/MV values, exactly the slot model
`verifyMvPrediction` uses for neighbours in `dct_parity.cpp`. Untouched
cache slots carry the sentinel `7777` so stray writes are caught.
Every decision/arithmetic step after the gather (partition derivation,
loop bounds/step/width-height selection, scaling, clipping, early
returns, zero-flag, dispatcher comparison) is ported from the C.

Input words (index: meaning): 0 direct mode (0 none, 1 temporal,
2 spatial-progressive, 3 spatial-interlaced), 1 `SLICE_MBAFF`,
2 current `MB_INTERLACED` (`mb.b_interlaced`), 3 `PARAM_INTERLACED`,
4 threads>1, 5 `mv_max_spel[1]`, 6-9 mb_x/mb_y/mb_stride/mb_xy,
10-12 fdec delta_poc[2]/poc, 13-16 col poc/delta_poc[2]/field,
17-20 col type & partition for the mb_xy row and the mb_xy+stride row,
21 current partition, 22 left field, 23-26 predict_mv list/idx/width/ref,
27-30 neighbour refs a/b/c/topleft, 31-38 neighbour MVs, 39 corner ref
(`cache.ref[list][scan8[0]-1]`), 40-48 MBAFF top-right refs/MVs,
49-72 spatial neighbour refs/MVs per list, 73-76 temporal colocated raw
ref per partition, 77-84 temporal colocated MV per partition,
85-116 `dist_scale_factor[i_ref]` (32), 117-134 `map_col_to_list0[col+2]`,
135-158 spatial colocated L0/L1 refs & MVs per partition,
159-206 `x264_mb_predict_mv_ref16x16` inputs (see parity cpp `Case`),
207-210 dsf-helper POCs/weighted flag, 211-244 map_col POC lists,
245 b_changed non-null, 246 prior direct partition, 247-262 prior direct
MVs, 263-270 prior direct refs, 271 spatial `b_interlaced`,
272-279 padding.

Output words: 0-1 general predict_mv, 2-3 predict_mv_16x16,
4-9 spatial init MVs/refs, 10-29 temporal (ret, partition,
preshift/postshift/offset/yshift, ref0[4], i_ref[4], mv0[4], mv1[4],
list1 ref preset), 30-55 spatial (ret, partition, ref/mv per list×slot),
56-... temporal MVs are at 56-71, 72-75 list1 preset (0, per mvpred.c:233),
76-103 dispatcher (ret, b_changed or −99999 sentinel if untouched,
final partition, direct partition, direct refs/MVs),
104-122 ref16x16 (count, mvc[9]), 123-124 dsf helper,
125-142 map_col_to_list0[col+2].

## Fixtures / counts

`mvpred_b_parity.cpp` builds 8,000 cases (seed `0xB5EED105`), computes the
expected 144 words per case with the C reference, runs the shader once,
and compares all 1,152,000 output words (non-zero exit on any mismatch;
also fails if a required branch was never exercised). Categories cover:
all neighbour-ref combinations incl. −2/−1 in every position, ref
mismatches, idx ∈ {0,1,2,3,4,5,8,10,12} × width {2,4} × partition
{D_8x8,D_16x8,D_8x16,D_16x16}, MBAFF top-right slots, temporal intra
partitions, unmapped colocated refs (−2/−1 through `map_col`), dsf values
at clip boundaries ±1024 and random, colocated MV extremes ±32768/32767,
POC distances small/large/negative and the `td==0` zero-guard, thread
guard on/off at the `mv_max_spel` boundary, spatial col-zero boundary
(|mv| ≤ 1 vs 2), dispatcher unchanged/equal-cache seeding, changed-only-
at-BR and changed-only-at-TR/BL cases, ref16x16 lowres sentinel `0x7fff`,
temporal-candidate clip3 saturation.

Last run (Release, this machine):

```
mvpred-b: 8000 cases x 144 output words, temporal(ok=4665 ret0map=3173 ret0thread=162 intraParts=8661) spatial(bothNeg=889 zeroed=304 earlyZero=866 ret0thread=426) dispatcher(none=1946 unchangedNoCopy=639 changedP3=72 changedP12=79) predA-mbaffTr=1385 dsfTd0=1006 rbLowres=458 rbTempClip=4091
PASS mvpred_b (8000 cases, 1152000 output words compared)
```

## Build / run

Standalone project (own build dir, per campaign rules):

```
cmake -S byteexact/mvpred-b -B %TEMP%\bx-mvpred-b
cmake --build %TEMP%\bx-mvpred-b --config Release
%TEMP%\bx-mvpred-b\Release\mvpred_b_parity.exe %TEMP%\bx-mvpred-b\mvpred_b.spv
```

On this machine, if the exe dies with `0xC0000135`, prepend
`C:\Program Files\Blender Foundation\Blender 5.0\blender.shared` to PATH
(System32 lacks `vulkan-1.dll`); retry once on transient device errors.

## Integration snippet (for the integrator)

Graduation: copy `mvpred_b.comp` into `x264-vulkan/vulkan/` (rename e.g.
`mvpred_b.comp` already matches stage naming), add `"mvpred_b"` to the
`stages` list in `x264-vulkan/vulkan/CMakeLists.txt`, and in
`byteexact/CMakeLists.txt` add an analogous `add_custom_command` for
`mvpred-b/mvpred_b.comp` plus:

```cmake
add_executable(mvpred_b_parity mvpred-b/mvpred_b_parity.cpp "${mvpred_b_spv}")
target_link_libraries(mvpred_b_parity PRIVATE Vulkan::Vulkan)
target_compile_features(mvpred_b_parity PRIVATE cxx_std_17)
add_test(NAME mvpred_b_parity COMMAND mvpred_b_parity "${mvpred_b_spv}")
```

The parity driver includes `../harness/parity_harness.hpp` relatively, so
it only compiles in-tree; the standalone CMakeLists works because the
unit dir sits under `byteexact/` in the repo layout.

## Gaps / notes for the integrator

- **Gather is host-side.** In production the integrator must fill the
  per-partition colocated slots using the real indices
  (`i_mb_4x4 + 3*x8 + ypart*i_b4_stride`, `i_mb_8x8 + x8 + (ypart>>1)*i_b8_stride`,
  spatial `o4`/`o8`) and the real cache arrays; this unit verifies
  everything after the gather. The `width`/`height` cache-fill sizes are
  collapsed to whole 8×8-slot writes for the same reason.
- **Odd `mb_y` parity row**: fixtures use even `mb_y`, so in the
  progressive-colocated derivation branch the parity-selected row is one
  of the two supplied rows (mb_xy / mb_xy+stride). With odd `mb_y` the C
  reads the row at `(mb_y&~1)+col_parity`, i.e. the same two rows of the
  field pair — the integrator's gather must supply those rows; the
  parity *selection* arithmetic itself is ported and exercised both ways.
- Slot values the C leaves untouched (e.g. temporal list1 MVs for
  partitions never visited, list0 refs before the loop's first write)
  are modelled with sentinel 7777 on both sides; in production these are
  whatever the real cache holds.
- `x264_mb_predict_mv_pskip` B-slice use is list-0 only in this snapshot
  and already covered by `mv_predict.comp`; B_SKIP itself is a
  macroblock-type decision in `encoder/analyse.c`/`macroblock.c`, not
  `mvpred.c`.
