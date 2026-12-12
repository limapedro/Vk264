# v0.3 “Asuka” — byte-exact x264 parity migration

Branch: `v0.3-asuka`. Goal: **byte-exact input/output parity with upstream x264**
(same parameters in → identical bitstream out), at GPU speed. This is the only
way to be truly confident the encoder is precise: every decision, table and
rounding step either matches the reference implementation or is a documented,
deliberate divergence.

## Reference tree

`x264-master/` in the repo root — extracted from `x264-master.zip` (upstream
x264 master, gitignored, not built). Full inventory: `docs/X264_SOURCE_MAP.md`
(173 C/H files). The older vendored `x264-vulkan/` fork **differs** from this
tree (verified by hash); where they disagree, `x264-master/` wins.

## Method (per function)

1. Read the master implementation; note every table, constant and rounding rule.
2. Port integer-exactly: shaders/host must reproduce the C arithmetic
   operation-for-operation (no float unless x264 itself uses float there —
   rate control is the known hard case: float order-of-operations must match).
3. Prove with a parity driver in the `byteexact/<unit>/` pattern (C reference
   vs GPU on fixtures, 0 failures) before integrating.
4. Integrate behind the existing pipeline; re-verify at stream level
   (decode-clean + pixel parity vs the pre-migration build where the port is
   meant to be behavior-preserving, or vs x264 CLI golden output where it is
   meant to change behavior toward x264).
5. Golden-output infrastructure: build the x264 CLI from `x264-master/` for
   reference bitstreams (whole-stream hash comparison is the end goal).

## Subsystem owners (8 review agents, read-only mapping first)

| # | Subsystem | Master files | Our side |
|---|---|---|---|
| S1 | Slicetype + lookahead | `encoder/slicetype.c`, `encoder/lookahead.c`, `common/frame.c` | `schedule.hpp`, `scan.comp`, host frame loop |
| S2 | Motion estimation + MC + mvpred | `encoder/me.c`, `common/mvpred.c`, `common/mc.c` | `motion.comp`, `pyramid.comp`, `halfpel.comp`, `spatial.comp`, `older_references.comp` |
| S3 | Mode decision + RD | `encoder/analyse.c`, `encoder/rdo.c`, `encoder/macroblock.c` | `residual.comp`, `spatial.comp`, `mb_flags.comp`, `flat_intra.comp` |
| S4 | Transform + quant + trellis | `common/dct.c`, `common/quant.c`, `common/tables.c`, `rdo.c` trellis | `transform.glsl`, `residual.comp` (U14 trellis port exists in `byteexact/rdo-trellis/`) |
| S5 | Intra prediction | `common/predict.c` | `residual.comp` predictI16/chroma DC |
| S6 | Deblocking | `common/deblock.c` | `deblock_filter.glsl`, `deblock_frame.comp`, `deblock.comp` |
| S7 | Entropy + bitstream | `encoder/cabac.c`, `encoder/cavlc.c`, `common/cabac.c`, `common/vlc.c`, `common/bitstream.c` | `cabac.*`, `mb_entropy.comp`, `macroblock_syntax.glsl`, `bitstream.glsl` |
| S8 | Rate control + headers/sets | `encoder/ratecontrol.c`, `encoder/set.c`, `common/set.c`, `encoder/encoder.c`, `common/base.c` | `presets.hpp`, `twopass.hpp`, `scan.comp`, `bitstream.glsl` headers |

## Rules

- Tables are copied **verbatim** from the master tree with a provenance
  comment (`master: path:line`). No hand-transcribed decimals (the
  `cabacBypassLut` incident: entries ≥8 were wrong in decimal transcription).
- Integer arithmetic only in ported paths unless the master code itself uses
  float; float paths must match operation order and be called out explicitly.
- A port is “done” only with a parity driver showing 0 failures, or a
  documented, measured deviation where GPU structure forbids exactness
  (e.g. parallel wavefronts must still be bit-identical by construction).
- Behavior changes toward x264 land one subsystem at a time, each with
  stream-level verification (decode-clean + quality/speed deltas measured).

## Status

- [x] Reference tree extracted + mapped (`docs/X264_SOURCE_MAP.md`)
- [x] Branch `v0.3-asuka` created from `main` (808736d + F2 motion refine fix)
- [ ] 8 subsystem mappings (agents running)
- [ ] x264 CLI golden-build infrastructure
- [ ] Implementation waves in priority order (from mappings)
