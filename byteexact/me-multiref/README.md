# me-multiref (U10) — multi-reference ME selection

Byte-exact Vulkan port of the multi-reference scheduling gaps in
`x264-vulkan/encoder/me.c` (with the winner loop from
`x264-vulkan/encoder/analyse.c`), verified against the verbatim C
reference in `me_multiref_parity.cpp`.

## Gap audit vs the existing shaders

`x264-vulkan/vulkan/motion_search.comp` is byte-exact for
single-reference DIA/HEX/UMH/ESA/TESA + qpel refine (one `Fixture` per
invocation, one reference plane set). It does **not** contain:

| Upstream behaviour | Where | In motion_search.comp? |
|---|---|---|
| Loop over `i_ref`, add `i_ref_cost`, keep winner | `analyse.c` (p16x16:1268-1314, p8x8-mixed:1377-1404, p16x8:1501-1529, p8x16, B lists) | **No** — single ref per fixture; no ref-cost, no cross-ref `m.cost < best.cost` |
| Shared `i_halfpel_thresh` adjusted by `i_ref_cost` around each ref | `analyse.c:1270-1310` (p16x16 only) + `refine_subpel` gate `me.c:932-944` | Partial — per-fixture threshold in/out only, no cross-ref carry or ref-cost adjustment |
| Weighted prediction inside search/refine costs | `get_ref(..., &m->weight[0])` in COST_MV_HPEL/COST_MV_SAD/COST_MV_SATD; `weightfn` on chroma after `mc_chroma` | Partial — one luma weight per fixture (`weightedPixel` in `motion_sampling.glsl`), chroma weights per fixture; no per-ref/per-plane weight sets |
| Chroma-cost gating in qpel refine | `COST_MV_SATD` `me.c:826-863`: U added only if `b_chroma_me && cost < bcost`, V only if still `< bcost`; `b_chroma_me` gate `me.c:872`; SATD recompute gate `me.c:925-929`; dir gate `me.c:827` | Partial — `refinedCost` mirrors the two-step add for one ref, without the recompute/dir/threshold sequencing against a running cross-ref state |
| `x264_me_refine_qpel` ref-cost subtraction | `me.c:801-810`: `if (i_pixel <= PIXEL_8x8) cost -= i_ref_cost` | Present single-ref (`operation==1`, `refCost` subtract), not in a multi-ref sequence |

## What this unit ports

Model boundary (documented choice, mirroring `motion_search.comp`):
single-ref search and MC interpolation (`get_ref`/hpel/qpel filtering,
owned by the already-verified `motion_search`/`mc` units) are upstream.
This shader consumes, per reference, the motion-compensated samples at
the start MV and at the final candidate MV — the `src` that
`COST_MV_SATD` diffs against — plus per-plane `x264_weight_t` parameters
and `cost_mv` values, and performs exactly, sequentially in `i_ref`
order (one invocation per case):

1. **Weighted adjustment** — `mc_weight` (`common/mc.c:117-136`,
   `opscale` for `denom>=1`, `opscale_noden` otherwise, clip to
   `[0,255]`; identity when `weightfn==NULL`) applied per sample before
   the SAD for luma/U/V independently, as `get_ref`/chroma `weightfn`
   do inside the COST_MV_* macros.
2. **SATD recompute gate** (`refine_subpel`, `me.c:925-929`, mode 0
   only): if `mbcmp_unaligned != fpelcmp || b_chroma_me`, reset
   `bcost = COST_MAX` and re-evaluate the current MV (with chroma gating
   against `COST_MAX`).
3. **Halfpel-threshold gate** (`me.c:932-944`, mode 0, when enabled):
   `(bcost*7)>>3 > thresh` ⇒ early exit for this ref (candidate never
   evaluated); else `bcost < thresh` tightens the shared threshold.
   The p16x16 caller adjustment is applied around it:
   `thresh -= i_ref_cost` before, `+= i_ref_cost` after
   (`analyse.c:1271,1310`).
4. **`x264_me_refine_qpel` pre-step** (`me.c:806-807`, mode 1):
   `bcost -= i_ref_cost` for `i_pixel <= PIXEL_8x8` (enum ≤ 3); the
   recompute and threshold gates are absent (`b_refine_qpel=1`,
   `p_halfpel_thresh=NULL`).
5. **Candidate evaluation** through `COST_MV_SATD`'s outer dir gate
   (`b_refine_qpel || (dir^1) != odir`, `me.c:827`) and chroma gate
   (`me.c:833-860`): `b_chroma_me = b_chroma_me_flag &&
   (i_pixel <= PIXEL_8x8 || CHROMA444)`; U added only if
   `cost < bcost`, V only if still `< bcost`; `COPY4_IF_LT` strict `<`.
6. **Multi-reference winner loop** (`analyse.c`): per ref,
   `total = bcost + i_ref_cost`; `if (total < bestCost) copy` — strict
   `<`, so **exact ties keep the earliest `i_ref`**.

Partitions modelled: `PIXEL_16x16/16x8/8x16/8x8` (the multi-ref loop
partitions) plus sub-8x8 sizes `8x4/4x8/4x4`; chroma 4:2:0 (half
resolution) and 4:4:4 (full resolution, the `CHROMA444` branch).

## Layout contract

Bindings 0..7 = storage buffers (harness), push constant `[0] = nCases`.
One invocation per case, sequential over references inside the shader.

Input binding 0, case stride **8640** uint32 words:

- header `[0..31]`: `nRef, iPixel, mode(0=search_ref,1=refine_qpel),
  bChromaFlag, chroma444, threshOn, useSatdDiff, dirCand, odir,
  threshInit`, rest zero.
- fenc planes at `+32/+288/+544` (`Y/U/V`, 256 words each, byte/word,
  16-wide storage, block at origin).
- per-ref block `r` at `+800 + r*1568`: header
  `startCost, costMvStart, costMvCand, iRefCost, mvSX, mvSY, mvCX, mvCY`,
  weights `Y/U/V × {enabled, scale, denom, offset}`, then planes
  `lumaStart, lumaCand, UStart, UCand, VStart, VCand` (256 words each).

Output binding 1, stride **64** words: `bestRef, bestMvX, bestMvY,
bestCostInclRef, bestCostMv, bestRefCost, threshFinal, earlyExitMask`,
then per-ref arrays (r=0..4) `early`, `chromaMask` (bit0=U added,
bit1=V added, from the evaluation that produced the final bcost),
`costExclRef, costInclRef, mvX, mvY, costMv`.

## Fixtures / counts

`me_multiref_parity.exe` (seed `0xC0FFEE11`): **631 cases, 0 mismatches**:

- systematic sweep: 7 partitions × 1..5 refs × 16 variants
  (mode × weighted-profile × chroma × threshold × SATD-diff × dir gate);
- targeted chroma gates: bcostPre at `luma-1`, `luma` (strict-`<`
  boundary), `luma+U-1`, `luma+U`, `luma+U+V+1` × {16x16,16x8,8x8} ×
  {4:2:0,4:4:4};
- exact cross-ref ties (identical planes + equal ref costs), ref-cost
  orderings, and SAD-vs-ref-cost exact-total ties at 2..5 refs;
- weighted denominator sweep `denom=0..6` (incl. the `denom=0`
  `opscale_noden` branch), all-zero / all-255 planes.

Branch coverage observed in the C reference run: chroma U added 600,
both 600, luma-skip 193, V-skip-after-U 24, threshold early-exit 290,
dir-gate skip 287, weighted evals 1235, cross-ref tie events 42;
winner histogram by ref `325,157,88,50,11`. The driver **fails** if
any of these branches is uncovered. Sensitivity check: flipping the
winner comparison to `<=` in a mutated shader produced 28 word
mismatches (exit 1), confirming the fixtures actually pin the
tie-breaking.

Result: **PASS** — `me_multiref_parity: cases=631 mismatches=0`.

## Build / run

```powershell
cmake -S byteexact/me-multiref -B $env:TEMP\bx-me-multiref -G Ninja `
  -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe
cmake --build $env:TEMP\bx-me-multiref
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;" + $env:PATH
& $env:TEMP\bx-me-multiref\me_multiref_parity.exe $env:TEMP\bx-me-multiref\me_multiref.spv
# or: ctest --test-dir $env:TEMP\bx-me-multiref
```

(The `0xC0000135` PATH prepend is for this machine's missing
`vulkan-1.dll`; the VS generator also works where installed.)

## Integration snippet (for the integrator)

```cmake
# byteexact/CMakeLists.txt
add_subdirectory(me-multiref)   # or copy the stages below
set(me_multiref_spv "${CMAKE_CURRENT_BINARY_DIR}/me-multiref/me_multiref.spv")
add_test(NAME me_multiref_parity
         COMMAND me_multiref_parity "${me_multiref_spv}")
```

Graduation into `x264-vulkan/vulkan/`: copy `me_multiref.comp` to
`me_multiref.comp` there, add `me_multiref` to the `stages` list in
`x264-vulkan/vulkan/CMakeLists.txt`, and feed it cases laid out per the
contract above (per-ref MC samples from the existing `get_ref` path +
per-ref `x264_weight_t[3]`, `i_ref_cost`, `cost_mv`).

## Known gaps / boundaries

- Single candidate per ref: the full qpel diamond walk inside
  `refine_subpel` and the DIA/HEX/UMH/ESA/TESA search are upstream
  (already byte-exact single-ref); this unit verifies the scheduling,
  gating and selection arithmetic they feed into.
- MC interpolation, interlaced chroma `mvy_offset`, and 4:2:2 chroma
  are absorbed into the supplied MC samples (same boundary as
  `motion_search.comp` fixtures); 4:2:2 would need only a chroma-dim
  variant of the layout.
- B-slice L1 lists use the identical loop shape (`analyse.c` B paths)
  and are covered by the same code path; per-list threshold arrays map
  to independent cases.
- `ref_blind_dupe` shortcut (`x264_me_refine_qpel_refdupe`) is the same
  `refine_subpel` sequence with `hpel=0` (mode 0, candidate = supplied
  MV); not modelled as a separate entry point.
