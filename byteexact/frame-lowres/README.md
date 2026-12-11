# U11 frame-lowres — lowres cost computation for lookahead/slicetype

## Audit (what actually exists upstream)

**`common/frame.c` contains no lowres cost computation at all.** Function-by-function:

| frame.c function | Lowres relevance | Ported? |
|---|---|---|
| `align_stride`, `align_plane_size` (static) | buffer sizing only | no (host) |
| `frame_internal_csp` | CSP mapping | no (host) |
| `frame_new` | allocates `buffer_lowres` (4 planes), `lowres_mvs`, `lowres_mv_costs`, `lowres_costs[..][..]`; aliases `i_intra_cost = lowres_costs[0][0]` and `memset(..., -1)` (0xFFFF sentinel) | no (host allocation; sentinel semantics noted below) |
| `x264_frame_expand_border_lowres` → `plane_expand_border` | replicates edge samples into PADH/PADV border of all 4 lowres planes | **semantics ported**: shader clamps sample coordinates (replicated border), which equals reading the expanded border for displacements inside the pad band |
| `x264_frame_copy_picture`, `x264_frame_expand_border{,_filtered,_chroma,_mod16}`, `x264_expand_border_mbpair`, `pixel_memset` | full-res plane handling | no (other units / host) |
| threading conds, frame list ops, sync frame list | host/concurrency | no |
| `x264_weight_scale_plane` | weighted-prediction plane scaling (used by lookahead weights) | no — see Gaps |

The lowres **cost** code lives elsewhere, and that is what this unit ports:

- `common/mc.c:458` `x264_frame_init_lowres` — calls `frame_init_lowres_core` (already ported upstream as `motion_lowres.comp`), expands borders, then resets `i_cost_est[] = -1`, `i_row_satds[y][x][0] = -1`, and `lowres_mvs[y][x][0][0] = 0x7FFF` ("not yet searched" sentinel).
- `encoder/slicetype.c:45` `lowres_context_init` — lookahead QP (`X264_LOOKAHEAD_QP` = 12 + offset) and `lambda = x264_lambda_tab[qp]`.
- `encoder/slicetype.c:514-791` `slicetype_mb_cost` — per-MB lowres intra cost (`i_intra_cost`) and inter cost (`lowres_costs[b-p0][p1-b] = min(bcost, LOWRES_COST_MASK) + list_used<<LOWRES_COST_SHIFT`), row SATD accumulators, interior-MB cost-est accumulation.
- `encoder/slicetype.c:836-995` `slicetype_frame_cost` — sums accumulators, B-frame bias scaling `(uint64)score*100/(120+i_bframe_bias)`.
- Cost metric: `pixf.mbcmp[PIXEL_8x8]`, which `mbcmp_init` (`encoder/encoder.c:1409-1413`) sets to **SATD** if `!lossless && subpel_refine > 1`, else **SAD**. Both are ported.
- `encoder/lookahead.c` itself contains no cost arithmetic (thread/list plumbing only) — audited, nothing to port there.

## What this unit ports (`frame_lowres.comp`)

The **supplied-MV evaluation half** of `slicetype_mb_cost` (i.e. the `do_search[l] == 0` path taken when lowres MVs are already known) plus the `slicetype_frame_cost` accumulation, with motion search replaced by caller-supplied integer-pel displacements:

- `mbcmp` 8x8: unpacked equivalent of `x264_pixel_satd_8x4`+`PIXEL_SATD_C(8,8)` (both 8-bit `uint16_t/uint32_t` and >8-bit `uint32_t/uint64_t` packed forms verified against the verbatim C copies) or `x264_pixel_sad_8x8`, selected by push `use_satd`.
- Intra x3 part of `lowres_intra_mb`: `intra_mbcmp_x3_8x8c` over `predict_8x8c_{dc,h,v}` (common/predict.c:221-281), `i_icost = ((min_satd + 5*lambda) >> (BIT_DEPTH-8)) + 4`; when `intra_calculated`, reads the cached `i_intra_cost` instead (slicetype.c:762-764).
- Uni candidates with the searched-path penalty `cost += 5*lambda if mv != 0` (slicetype.c:696-697; MV-bit cost itself is a gap, below), `COPY2_IF_LT` strict-`<` ordering uni0 → uni1 → bidir.
- Bidir candidate: implicit weighted bipred average (`pixel_avg_wxh` / `pixel_avg_weight_wxh`, common/mc.c) with `bipred_weight = weighted ? 64-(dist_scale>>2) : 32` (slicetype.c:529) and `TRY_BIDIR(...,5)` penalty `5*lambda` (slicetype.c:600-602, 711-712).
- Tail: `i_bcost = (i_bcost >> (BIT_DEPTH-8)) + 4` (`lowres_penalty`, slicetype.c:542,758); intra replacement only when not bidir (slicetype.c:760-773); packing `min(bcost,16383) + list_used<<14` (slicetype.c:790); `i_intra_cost` stored truncated to `uint16_t` as in C.
- Accumulation exactly as slicetype.c:748-788 + 946-989: per-row inter/intra SATD (AQ-weighted `(cost*inv_qscale+128)>>8` when `aq_mode`), cost-est totals counted only for interior MBs (or all MBs when `mb_w<=2 || mb_h<=2`), `INTRA_MBS` counted only when `b==p1`, intra-frame (`p0==p1`) inter accumulation skipped, final B-bias score in a second dispatch (`mode=1`).

### Layout contract

Buffers are `uint32_t` words, one pixel per word (same convention as upstream `motion_lowres.comp`):

| Binding | Contents |
|---|---|
| 0 | fenc lowres plane0, `stride*height` words |
| 1 | fref0 lowres plane0 |
| 2 | fref1 lowres plane0 (dummy if no bidir) |
| 3 | per-MB inputs, 6 int32/MB: `mv0x_pel, mv0y_pel, mv1x_pel, mv1y_pel, inv_qscale, cached_intra_cost` |
| 4 | out: `lowres_costs[mb]` (packed, per MB) |
| 5 | out: `i_intra_cost[mb]` (uint16 value) |
| 6 | accumulators, zero-initialised by host: `[0]=cost_est_inter [1]=cost_est_inter_aq [2]=cost_est_intra [3]=cost_est_intra_aq [4]=intra_mbs [5]=final_score(mode=1) [6..6+mb_h)=row_satd_inter [..]=row_satd_intra` |
| 7 | unused (dummy) |

Push constants (18 words): `mode, mb_w, mb_h, stride, lines, width, height, lambda, use_satd, bd_shift, bidir, weighted_bipred, dist_scale, aq_mode, intra_calculated, intra_frame, is_p1, bframe_bias`.

Dispatch: `mode=0` with `groupsX = ceil(mb_count/64)`; then `mode=1` with 1 group. Host must zero binding 6 before `mode=0` (mirrors the `memset(output,0,...)` in `slicetype_frame_cost`).

## Parity driver

`frame_lowres_parity.cpp` includes `../harness/parity_harness.hpp`; the C reference copies verbatim from `common/pixel.c` (`x264_pixel_sad_8x8`, `x264_pixel_satd_8x4/8x8` in both bit-depth typedef forms, `intra_mbcmp_x3_8x8c`), `common/predict.c` (`predict_8x8c_{dc,h,v}_c`) and `common/mc.c` (`pixel_avg[_weight]_wxh`), and the wrapper reproduces `slicetype_mb_cost`'s arithmetic line-for-line for the supplied-MV path.

Fixtures: **240 cases, 5,700 output words compared exactly, 0 mismatches.** Sweep covers geometries 8x8…40x24 plus odd crops 33x19 and 13x11 (partial edge blocks use replicated-border samples), padded strides, content kinds {random, flat, 0/max checkerboard, gradient, displaced copy of fenc, blocky}, identical (zero-cost) and independent (scene-cut) references, zero MVs and random MVs (±3/±4 pels) plus clamp-exercising ±25/±18 pels, and every discrete branch: SATD/SAD, 8-bit/10-bit (`bd_shift` 0/2), bidir on/off, weighted bipred with dist_scale ∈ {0,64,128,173,255}, AQ on/off, intra already-calculated on/off, intra-frame, P vs B (`is_p1`) with biases {0,10,25}, lambda ∈ {1,5,17,64}. Non-zero exit on any mismatch.

## Build / run

```powershell
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;$env:PATH"
cmake -S byteexact\frame-lowres -B C:\Users\multi\AppData\Local\Temp\opencode\bx-frame-lowres
cmake --build C:\Users\multi\AppData\Local\Temp\opencode\bx-frame-lowres --config Release
& C:\Users\multi\AppData\Local\Temp\opencode\bx-frame-lowres\Release\frame_lowres_parity.exe `
    C:\Users\multi\AppData\Local\Temp\opencode\bx-frame-lowres\frame_lowres.spv
# -> frame_lowres_parity: 240 cases, 5700 words compared, 0 mismatches / PASS (exit 0)
ctest --test-dir C:\Users\multi\AppData\Local\Temp\opencode\bx-frame-lowres -C Release
```

## Integration snippet (for the integrator)

CMake (upstream `x264-vulkan/vulkan/CMakeLists.txt` stage list + parity case, or top-level `byteexact/CMakeLists.txt`):

```cmake
set(frame_lowres_spv "${CMAKE_CURRENT_BINARY_DIR}/frame_lowres.spv")
add_custom_command(OUTPUT "${frame_lowres_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/frame_lowres.comp" -o "${frame_lowres_spv}"
    DEPENDS frame_lowres.comp VERBATIM)
```

Host dispatch (bindings/push as in the layout contract above):

```cpp
gpu.run(spv, bufs, push_mode0, (mb_count + 63) / 64);  // accum[6] pre-zeroed
gpu.run(spv, bufs, push_mode1, 1);                     // accum[5] = final score
// bufs[4][mb] -> frame->lowres_costs[b-p0][p1-b][mb]
// bufs[5][mb] -> frame->i_intra_cost[mb]
// bufs[6]     -> i_cost_est / i_cost_est_aq / i_intra_mbs / i_row_satds / i_satd(final)
```

## What U16 (slicetype) consumes from this unit

For each candidate `(p0, p1, b)` triple, U16 supplies lowres plane0 of frames `b`, `p0`, `p1` (from `motion_lowres.comp` output), per-MB displacements and `inv_qscale_factor`, and receives back exactly the quantities `slicetype_frame_cost` returns and stores: per-MB packed `lowres_costs`, per-MB `i_intra_cost`, `i_cost_est[b-p0][p1-b]` (with B-bias applied in `accum[5]`), `i_cost_est_aq`, `i_intra_mbs`, and per-row `i_row_satds` for both inter and intra. These feed `slicetype_path_cost`, scene-cut/keyframe decisions, and MB-tree propagation (`mbtree_propagate_cost` reads `i_intra_cost` and `lowres_costs & LOWRES_COST_MASK`).

## Gaps (explicitly not ported)

1. **Motion search**: `x264_me_search` over the lowres planes (which produces the MVs and MV-bit costs `m[l].cost -= p_cost_mv[0]` at slicetype.c:694-695) is replaced by supplied integer-pel displacements. Quarter-pel MVs and the hpel phase planes `lowres[1..3]` produced by `motion_lowres.comp` are not consumed; a full search port must either supply hpel-phase selection or restrict MVs to fullpel lowres units.
2. **dmv bidir tries** (slicetype.c:629-651): the temporal-scaled MVs derived from `fref1->lowres_mvs[0][p1-p0-1]` are not evaluated.
3. **Intra modes beyond x3**: when `subpel_refine > 1`, slicetype.c:732-744 also evaluates `predict_8x8c` plane and `predict_8x8[3..8]` (with `predict_8x8_filter`). Only DC/H/V chroma modes are ported.
4. **Weighted prediction**: `x264_weights_analyse` / `weight_cost_luma` (including its `min(cmp, i_intra_cost)` accumulation) and the `fenc->weighted[0]` plane are not ported; only the implicit weighted-biped average is.
5. `slicetype_frame_cost_recalculate` (AQ `exp2fix8` re-scoring, slicetype.c:999+) and the cost-est caching/thread-slice splitting in `slicetype_frame_cost` are host/U16 concerns.
6. `x264_frame_init_lowres`'s resets (`i_cost_est = -1`, row-satd `-1`, `lowres_mvs = 0x7FFF` sentinel) and `frame_new`'s allocation/sentinel initialisation remain host-side; the shader assumes the accumulators buffer is zeroed by the host as documented.
7. Odd/partial edge blocks (width/height not multiples of 8) never occur in real mb-aligned frames; the shader's replicated-border completion of partial blocks is a defined extension exercised by fixtures, not upstream behaviour.
