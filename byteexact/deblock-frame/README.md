# U06 deblock-frame: frame-level deblock scheduling

## What was missing

`x264-vulkan/vulkan/deblock_frame.comp` (already byte-exact upstream) covers
only the progressive 4:2:0, single-QP, single-reference, 4x4-transform frame
path (INVENTORY.md). Not covered, and ported here:

- `x264_frame_deblock_row` scheduling itself: per-MB order
  (left edge -> vertical internal edges 0,1..3 -> top edge -> horizontal
  internal edges 1,1..3), `first_edge_only` gating
  (D_16x16 + no CBP, or `qp <= qp_thresh` with alpha/beta/chroma-qp offsets),
  `transform_8x8` skipping odd edges, and per-MB averaged QP/QPC for
  left/top edges vs. own QP for internal edges.
- `macroblock_cache_load_neighbours_deblock`: MBAFF left/top neighbour
  remapping (`i_mb_left_xy[0/1]`, `i_mb_top_xy` adjustments for field/frame
  MB pairs) and slice-boundary suppression of left/top edges
  (`i_disable_deblocking_filter_idc == 2` filters only within-slice edges).
- MBAFF special paths in the row loop: the paired-field left edge
  (`bs[0][0]` + `bs[0][4]`, `deblock_*_mbaff` kernels, second-edge offsets)
  and the paired-field top edge (`bs[1][4*j]`, both fields filtered with the
  inter kernel, strength forced to 3 when either MB is intra), plus the
  `bs[1][0] = 0x03030303` mutation on the inter-with-intra-neighbour path.
  Strength-buffer mutations are compared too, not just pixels.
- The MBAFF column-pair row walk
  (`mb_x += (~b_interlaced | mb_y)&1, mb_y ^= b_interlaced`).

Edge primitives and `deblock_strength_c` were already verified upstream and
are reused (translated/copied), not re-ported as new work.

## Layout contract (`deblock_frame_sched.comp`)

Single invocation (local size 64, only lane 0 runs) executes the whole frame
sequentially — correctness over parallelism, per campaign rule 4.
8-bit, 4:2:0, semi-planar interleaved UV (this fork's fdec chroma layout:
U/V samples alternate in one plane; `deblock_chroma_c` pair loops filter
both). Planes are word-per-pixel, padded by 16 samples, `strideUV == strideY`.

| Binding | Contents |
|---|---|
| 0 | Y plane (`strideY` x padded height) |
| 1 | interleaved UV plane (same stride/size) |
| 2 | dummy (unused by this unit) |
| 3 | per-MB meta, 2 words/MB: `[qp | qpc<<8 | slice<<16 | field<<24]`, `[intra | trans8<<1 | D16<<2 | cbp<<3]` |
| 4 | per-MB strengths, 16 words/MB: word `dir*8+edge`, bytes = segments 0..3 (mutable, mirrors C `bs`) |
| 5 | tables re-derived by the driver from the verbatim C tables: `alpha[88]`, `beta[88]` at +88, `tc0[88][4]` (int32) at +176 |

Push constants (12 uint32): `mbW, mbH, strideY, strideUV, offY, offUV,
aOff, bOff, chromaQpOff, disableIdc, bMbaff, paramInterlaced`
(`aOff`/`bOff`/`chromaQpOff` are signed offsets, bit-cast).

Per-MB `qpc` is precomputed host-side from the H.264 chroma-QP mapping plus
`chroma_qp_index_offset` (the same table `h->chroma_qp_table` points into);
strengths for inter MBs are generated host-side by the verbatim
`deblock_strength_c` over synthetic scan8 data, intra MBs get internal-edge
strength 3 (macroblock.c early return). MBAFF second-edge slots
`bs[0][4]`/`bs[1][4]` are supplied directly (their derivation lives in
`encoder/macroblock.c`, outside this unit's upstream file).

## C reference

`deblock_frame_sched_parity.cpp` copies verbatim from
`x264-vulkan/common/deblock.c`: the three tables (verified value-equal to
upstream by extraction), all `deblock_edge_*_c` / traversal functions,
`deblock_strength_c`, `deblock_edge`, `deblock_edge_intra`,
`macroblock_cache_load_neighbours_deblock`, and `x264_frame_deblock_row`.
Adaptations (only): a minimal `H` stub with upstream macro names
(`SLICE_MBAFF`, `MB_INTERLACED`, ...), prefetch stubbed, 4:2:2/4:4:4
branches compiled out (`CHROMA_FORMAT == CHROMA_420`), per-MB strength
storage (the `b_sliced_threads` form of x264's indexing), effective-QP
reset inert (`mb_info == NULL`, as upstream when that feature is off),
and four counter increments for the summary line.

## Fixtures and results (verified run)

28 cases, exit 0:

- Progressive: inter/intra mixes, all-intra, uniform QP 0-ish/12/28/51 and
  per-MB random QP 0..51, alpha/beta offsets (-6..6), chroma-QP offsets
  (-2..6), slice splits (horizontal/vertical/per-row) x disable_idc 0/2,
  constant/impulse/smooth/random/extreme pixel patterns, 4x4..8x6 sizes.
- MBAFF: frame pairs, field pairs, mixed pairs per column, intra mixes,
  slice splits x disable 0/2, low-QP first-edge-only, QP 51.

Summary line of the verified run:

```
cases=28 failures=0 pixelsCompared=568320 bsWordsCompared=8256 edgeCalls=2806 intraEdgeCalls=756 mbaffLeftSpecial=84 mbaffTopSpecial=11
```

Comparison is over the full padded Y and UV planes plus the full mutated
strength buffer. Non-zero exit on any mismatch.

## Build / run

```powershell
$env:PATH = "C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;$env:PATH"
cmake -S byteexact/deblock-frame -B C:\Users\multi\AppData\Local\Temp\opencode\bx-deblock-frame
cmake --build C:\Users\multi\AppData\Local\Temp\opencode\bx-deblock-frame --config Release
& C:\Users\multi\AppData\Local\Temp\opencode\bx-deblock-frame\Release\deblock_frame_sched_parity.exe `
    C:\Users\multi\AppData\Local\Temp\opencode\bx-deblock-frame\deblock_frame_sched.spv
```

(VS generator is the machine default; add `-G Ninja` only if installed.)

## Integration snippet (for the integrator)

```cmake
# in byteexact/CMakeLists.txt (integrator-owned):
add_subdirectory(deblock-frame)   # standalone project, own test target
```

or lift `deblock_frame_sched.comp` into `x264-vulkan/vulkan/`, add
`deblock_frame_sched` to its `stages` list, and register the parity case
(`deblock_frame_sched_parity.cpp` core) in `dct_parity.cpp`. The shader
needs no `.glsl` includes (tables arrive via binding 5), so it compiles
with a plain `glslc --target-env=vulkan1.1 -O` line.

## Gaps

- 8-bit only; 4:2:2/4:4:4 branches of `FILTER`/`x264_frame_deblock_row`
  excluded (upstream 420 semi-planar path only).
- `x264_macroblock_deblock` (deblock-aware RD single-MB path) not ported;
  edge/strength primitives it uses are shared and covered.
- MBAFF `bs[*][4]` derivation (`macroblock_deblock_strength_mbaff` in
  `encoder/macroblock.c`) not ported; slots are fixture-supplied.
- Multi-threaded row scheduling (`b_sliced_threads` off: strength rows
  reused per `mb_x`) modelled by the equivalent per-MB form.
- Single-invocation sequential dispatch; no parallel/perf claim.
