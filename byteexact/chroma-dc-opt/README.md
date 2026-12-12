# chroma-dc-opt parity (Asuka Wave 9)

`optimize_chroma_dc_internal` (2x2 form, `x264-master/common/quant.c:227-292`)
ported into the chroma-DC lane block of `shaders/residual.comp`:
greedy decrement of quantized DC levels while the rounded
reconstruction (`optimize_chroma_round`) is unchanged; the all-zero
return case drops the DC levels. Gate `dmf <= 2048`
(`encoder/macroblock.c:247-251`), flat-list dmf from `dequant4_scale`.

Upstream applies this only in DC-only branches; we apply whenever DC
levels are quantized because the criterion guarantees the decoder's
rounded DC reconstruction is unchanged either way (verified by
recon==decoder stream tests). `mb_optimize_chroma_dc`'s caller-side
early termination (variance thresh) is not ported.

Run: `python chroma_dc_opt_parity.py`.
