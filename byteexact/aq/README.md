# aq parity (Asuka Wave 6)

Upstream mode-1 VARIANCE AQ (`encoder/ratecontrol.c:225-302,392-396,1754-1767`)
ported into `shaders/residual.comp`: full-res integer AC energies
(luma `ssd-(sum²>>8)`, chroma `ssd-(sum²>>6)`), LUT `x264_log2`
(`common/base.h:226-230`, tables generated into `shaders/rdcost.glsl`),
`offset = 1.0397*(log2(max(E,1))-14.427)`, `mb_qp = clip(int(qp+offset+0.5))`.

Divergences retained (documented):
- aq_strength fixed at 1.0 (no host parameter plumbing yet).
- Intra MBs get no AQ offset (residual AQ branch is inter-only; IDR
  signalling uses frame QP). Upstream applies AQ to all MBs.
- No mbtree `quant_offsets` added (no lookahead yet).

`aq_parity.py` fuzzes energies/QPs: upstream implementation vs shader
mirror with float32 op emulation. Run: `python aq_parity.py`.
