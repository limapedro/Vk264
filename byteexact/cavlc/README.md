# U07 — cavlc (encoder/cavlc.c)

Byte-exact verification of CAVLC macroblock syntax against the scalar C in
`x264-vulkan/encoder/cavlc.c` (verbatim reference in the driver), plus the
previously-unverified `cavlc_packet.comp` RBSP emulation-prevention stage.

## Coverage findings (existing shaders audited first)

| Syntax element (cavlc.c) | Existing shader | This unit |
|---|---|---|
| `cavlc_mb_header_p` P_L0 (16x16/16x8/8x16): mb_type `1`/`ue(1)`/`ue(2)`, ref `te(fref-1,ref)` gated `fref>1`, `cavlc_mvd` | `cavlc_frame.comp` only P_L0_16x16, single ref list, hardcoded predictor, no partitions/ref_idx | **ported** `cavlc_syntax.comp` op0 |
| `cavlc_mb_header_p` P_8x8: `ue(4/3)` sub-refmb_type, `ue(subpartition_p_to_golomb)` or `4×0xf` when `!X264_ANALYSE_PSUB8x8`, 4× ref te, per-sub `cavlc_8x8_mvd` (8x8/8x4/4x8/4x4 = 1/2/2/4 mvds) | none | **ported** op0 |
| `cavlc_mb_header_b` B_8x8: `ue(22)`, `ue(subpartition_b_to_golomb[13])`, listX-gated ref te (both lists), listX-gated mvd | none | **ported** op0 |
| `cavlc_mb_header_b` B_L0_L0..B_BI_BI (9 types × 3 partitions): `ue(mb_type_b_to_golomb[part-14][type-8])`, list-table-gated te/se order | none | **ported** op0 (valid golomb cells only; the `D_16x16` row has `-1` holes for 6 types — C writes `ue(255)` there, unreachable from a real encoder) |
| `cavlc_mb_header_b` B_DIRECT `write1(1)`; intra fallback `header_i(offset 5/23/0)` incl. I_16x16 codeNum formula, I_4x4/I_8x8 prev-intra bits, chroma ue | none (frame shader has a hardcoded I_16x16 subset) | **ported** op0 |
| `cavlc_mvd`: `se(mv−mvp)×2` per partition, exact call order/count | subset in frame shader | **ported** op0 (prediction `x264_mb_predict_mv` is the mvpred unit; driver supplies `mv−mvp`, exactly what `cavlc_mvd` encodes) |
| CBP `ue(cbp_to_golomb[chroma][IS_INTRA][(cbp_chroma<<4)\|cbp_luma])` (skipped for I_16x16), 8x8-transform flag gated `allowed && cbp_luma` | frame shader: hardcoded inter pattern row | **ported** op1/op3 |
| `cavlc_qp_delta`: se(dqp) with ±26/25 wrap (QP_MAX_SPEC=51), empty-I_16x16 suppression | frame shader: always se(0) | **ported** op1/op3 |
| Residual category selection: `nC = cat==CHROMA_DC ? 5−CHROMA_V_SHIFT : ct_index[predict_non_zero_code]`, `coeff0_token[nC]` when nnz==0 (chroma DC/AC, luma AC/DC, 4x4, 8x8 cats) | `cavlc_frame.comp`+`cavlc_residual.glsl` (host-filled 732-entry code table) — non-empty residual body | **ported** op2/op3 (nC + coeff0 bits; non-empty body verified by that existing path, not re-ported) |
| RBSP emulation prevention (`nal_escape_c`): `0x03` inserts after `00 00` | **`cavlc_packet.comp` (existing, copied verbatim here, hash-identical)** | **verified** (closes the missing-dispatch gap) |
| I_PCM branch of `x264_macroblock_write_cavlc` (ue(offset+25), align, raw samples) | none | **missing** — pixel-data path, belongs with macroblock-lossless unit |
| MBAFF `field_decoding_flag` bit, slice-level skip run (`mb_skip_run`/P_SKIP/B_SKIP are slice syntax, written outside `x264_macroblock_write_cavlc`) | — | out of scope for this file |
| `RDO_SKIP_BS` size-only variants (`partition_size_cavlc` etc.) | — | not ported (RD-only, no bitstream) |

Note on the CBP table: in C the `[0][*]` rows have only 16 initializers
(zero-filled to 48); the GLSL literal reproduces that zero-fill explicitly.

## Layout

- `cavlc_syntax.comp` — single-invocation sequential port (ops via push constant:
  0=mb header dispatch by slice, 1=cbp+transform-flag+qp_delta, 2=residual-category
  head, 3=full header+tail+empty-residual heads). Binding 0 input words (layout
  documented in the shader header), binding 1 output: `out[0]`=bit count,
  `out[1..]`=MSB-first bits, `out[63]`=mvd pairs consumed, `out[1023]`=residual-head
  count, `out[1024+i]`=nC of head i.
- `cavlc_packet.comp` — verbatim copy of `x264-vulkan/vulkan/cavlc_packet.comp`
  (confirmed hash-identical). Arena: `words[13]`=idr flag (`0x65…`/`0x61…` NAL word),
  `words[14]`=start of [bitcount, RBSP bytes packed BE], `words[15]`=scratch.
  Binding 4 = packet (`packet[0]`=length incl. 4-byte header word, then escaped RBSP).
- `cavlc_parity.cpp` — driver. C reference copied verbatim: `bs_write_ue/se/te` +
  `x264_ue_size_tab` (common/bitstream.h), `nal_escape_c` (common/bitstream.c),
  tables from encoder/cavlc.c + common/tables.c + common/macroblock.h, and
  transcriptions of `cavlc_mb_header_i/p/b`, `cavlc_mvd`, `cavlc_8x8_mvd`,
  `cavlc_qp_delta`, the CBP line and the residual-category macro head, over a
  minimal `bs_t`/state stub. Compares exact bits, bit positions, mvd consumption
  count and nC values; non-zero exit on any mismatch.

## Fixtures / counts (exact, from the run)

- `cavlc_syntax`: **1316/1316 passed** — P_L0 (3 partitions × fref {1,2,3,16}),
  P_8x8 (uniform + random subpartition combos, PSUB8x8 on/off, zero/non-zero sub-ref),
  B types 8..16 (all valid partition cells × 6 fref pairs), B_8x8 (all 13 subpartition
  values uniform + random), B_DIRECT, intra headers in I/P/B slices, MVD extremes
  (0, ±1…±32000 incl. ±32767), all 96 CBP×chroma×intra cells × transform flag,
  qp_delta for all dqp −51..51 plus wrap thresholds and the empty-I16 suppression grid,
  residual-category for all nz_code 0..16 × 5 cats (empty + non-empty) and chroma-DC
  shifts, 220 randomized full-MB cases. Fixed seed `0xca71c`.
- `cavlc_packet`: **57/57 passed** — empty, all-zero, `00 00 0x` boundaries, chunk
  boundaries (63/64/65/127/128/129/200 bytes), random small-alphabet and full-byte
  streams, both NAL header words. Expected bytes via verbatim `nal_escape_c`.

## Build / run

Standalone (own build dir, VS2026 generator on this machine):

```
cmake -S byteexact/cavlc -B %TEMP%\bx-cavlc -G "Visual Studio 18 2026"
cmake --build %TEMP%\bx-cavlc --config Release
set PATH=C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;%PATH%
%TEMP%\bx-cavlc\Release\cavlc_parity.exe %TEMP%\bx-cavlc\cavlc_syntax.comp.spv %TEMP%\bx-cavlc\cavlc_packet.comp.spv
```

Result: `cavlc_syntax: 1316/1316 passed | cavlc_packet: 57/57 passed | total 1373/1373`, exit 0.

## Integration snippet (integrator-owned files — not edited here)

`cavlc_packet` is already in the `stages` list of `x264-vulkan/vulkan/CMakeLists.txt`
(line 70) and therefore already gets `x264_cavlc_packet_parity` CTest registration
(lines 203-206) — **no CMake change needed for the packet shader**. The only missing
piece is the dispatch case in `x264-vulkan/vulkan/dct_parity.cpp::runParityTests`,
immediately before line 5765 (`else throw std::runtime_error("Unknown kernel test");`):

```cpp
    else if (side == "cavlc_packet") verifyCavlcPacket(argv[2]);
```

with a `verifyCavlcPacket` modelled on this unit's packet section (arena layout above,
3 passes, expected = verbatim `nal_escape_c`).

For the new syntax shader (optional graduation):

```cmake
# x264-vulkan/vulkan/CMakeLists.txt, stages list: append cavlc_syntax
# (then x264_cavlc_syntax_parity is auto-registered like the others)
```

```cpp
    else if (side == "cavlc_syntax") verifyCavlcSyntax(argv[2]);
```

## Gaps / notes

- |mvd| ≥ 32768: upstream `bs_write_se` indexes `x264_ue_size_tab[tmp>>8]` with
  `tmp>>8 ≥ 256` — out of bounds (UB). Fixtures cap at ±32767; the GLSL `ue()` is
  mathematically correct beyond that. Flagging for the integrator/upstream, not
  reproduced.
- Non-empty residual bodies, I_PCM, MBAFF flag bit and slice skip syntax: see table.
- `cavlc_frame.comp` remains the frame-level driver of the existing residual path;
  `cavlc_syntax.comp` is a per-MB sequential syntax writer suitable as its header
  replacement, but wiring it into the resident pipeline is integrator work.
