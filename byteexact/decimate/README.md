# decimate parity (Asuka Wave 4)

`decimateScore` in `shaders/residual.comp` ports
`x264-master/common/quant.c:326-364` (`decimate_score_internal/15/16`)
with tables from `common/tables.c:373-383` (in `shaders/transform.glsl`).

Gates applied (all `encoder/macroblock.c`), **intra MBs only** — our inter
RD heuristic already drops low-value groups, and upstream's inter gates
assume RD scores that include decimation (`rd_cost_mb` encodes the
candidate). Measured: applying inter gates too cost −0.26 dB at matched
size (obs1080 qp28/30 interpolation), so they are documented here but
not applied until Wave 5+ RD rework:
- I16 luma AC dropped when MB score15 sum < 6 (:207-211)
- chroma AC dropped (DC-only) when plane score15 sum < 7 (:431);
  upstream also runs `mb_optimize_chroma_dc` in that branch — not yet
  ported (DC levels unchanged here).

`decimate_parity.py` parses master + GLSL tables, compares them, and
fuzzes the upstream algorithm vs the shader transcription (400k cases).

Run: `python decimate_parity.py` — expect fails=0.
