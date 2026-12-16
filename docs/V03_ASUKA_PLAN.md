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
- [x] 8 subsystem mappings (S1 slicetype/lookahead, S2 ME/MC/mvpred, S3 mode/RD,
      S4 transform/quant/trellis, S5 intra, S6 deblock, S7 entropy/bitstream,
      S8 RC/headers — load-bearing claims re-verified against `x264-master/`)
- [ ] x264 CLI golden-build infrastructure
- [x] Waves 0–10 merged via PRs #544–#554 (docs synthesis; CABAC trailing
      byte; exact quantizer tables; λ/RD tables + I16/RD wiring; intra
      decimation; CABAC qp_delta + AQ enablement; centred mode-1 AQ;
      SPS/PPS/slice-header derivations; chroma mode search; chroma-DC
      optimisation; Plane/scan correctness fixes)
- [ ] Remaining: trellis integration, 16x8/8x8 partitions, I4x4/I8x8
      intra, B-frame RD, slicetype/lookahead/mbtree, host RC, startcode
      lengths, speed work (CABAC serial latency, deblock)

## Measured standing vs x264-slow (Hangover 600f, 2026-12-12)

- vk264 slow ABR6000: PSNR-Y 49.66 @5,696,572 B, 4.2 s wall
- vk264 slow qp24: PSNR-Y 48.51 @4,206,836 B
- x264 slow ABR6000 (ffmpeg libx264): PSNR-Y 53.24 @7,013,366 B, 7.1 s
- Log-rate interpolation: at matched 7.01 MB vk264 ≈ 50.5 dB
  (≈ −2.8 dB vs x264-slow), ≈1.7× faster wall-clock. Remaining quality
  gap is dominated by missing trellis/partitions/B-RD/lookahead.

## Blocking-artifact ablation (evals clip, 60f, medium, ABR6000)

Boundary-discontinuity ratio (MB-boundary gradient / interior gradient;
x264 medium = 1.06). Baseline vk264 = 1.38.

| Variant | Ratio | PSNR-Y | VMAF |
|---|---|---|---|
| baseline (gate6 + exact sizing) | 1.38 | 34.38 | 64.1 |
| flat-intra off | 1.22 | 32.80 | 60.7 |
| skip + group-drop off | 1.13 | 29.54 | 42.9 |
| flat-intra bitPrice ×4 | 1.24 | 33.81 | 65.4 |

Root causes, ranked: (1) heuristic skip/coded-group dropping in
`residual.comp` (skip rate far above x264's ~16% — the code's own edge
penalty comment records 56% vs 16%); (2) flat-intra DC-only conversions;
(3) residual RD/deblock tuning gap vs x264 (1.13–1.22 vs 1.06 plateau
once both heuristics are disabled). None of these is a correctness bug
(recon == decoder everywhere); they are decision-quality divergences
from upstream RD. The fix is the RD wave (`rd_cost_mb` with
deblock-aware scoring + trellis-in-cost), not gate tuning: every gate
experiment traded ≥1 dB PSNR per 0.1 ratio.

## Workflow (PR-per-wave)

Work lands **one wave per PR**: branch `asuka/<wave>` off `v0.3-asuka` →
parity driver / stream verification → PR into `v0.3-asuka` → merge → delete
branch → next wave off the updated `v0.3-asuka`. No direct commits to
`v0.3-asuka`; each PR body records the verification evidence (commands +
results) for the wave.

## Verified false positives (agent findings checked and rejected)

- **Zigzag table (S4 claim)**: upstream frame scan (raster indices)
  `0,4,1,2,5,8,12,9,6,3,7,10,13,14,11,15` (`common/dct.c:817-821,840`).
  Ours (`bitstream.glsl:153`) is `0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15` —
  exactly the transpose, which is correct because our coefficients are
  stored transposed. **No change.**
- **`flat_intra` neighbour predicate (S5 claim)**: our `isIntraMb()` gate
  matches decoder behaviour because PPS signals
  `constrained_intra_pred = flatIntra` (`bitstream.glsl:123`). Divergence
  from x264 *default* (0) only. **No change in isolation.**
- **I16 Plane gating (S5 claim)**: unreachable in current slice layouts
  (top ∧ left ⇒ topleft in-slice). Revisit when slice layouts change.
- **F1 (older-ref ME units, pre-Asuka review)**: `olderCandidate`
  qpel→pixel conversion + clamp is correct.

## Migration waves (synthesis of S1–S8)

Already byte-identical, no work: deblock pixel kernels + α/β/tc tables (S6),
CABAC arithmetic core + 4×4/420 residual/CBP/MVD-cpn (S7), CAVLC level encode
incl. escape paths (S7), MC sample kernels (6-tap, qpel avg, chroma bilinear)
(S2), I16/DC intra prediction (S5), verified trellis DP in
`byteexact/rdo-trellis/` (S4, port exists — integration only).

| Wave | Contents | Key sources | Pri |
|---|---|---|---|
| 0 | This synthesis (docs only) | S1–S8 | — |
| 1 | CABAC spurious trailing `0x80` after flush (`cabac.comp:279`) — verified vs `common/cabac.c:165-183`, `encoder.c:3080-3084` (upstream ends at flush; decode-tolerated here, byte-divergent) | S7 | P1, tiny |
| 2 | Quantizer tables: host/shader-exact `quant4_mf/bias/bias0/dequant4_mf` generation replacing `transform.glsl` divisor approximation; QUANT_ONE uint32-wrap; DC variants (`mf>>1, bias<<1`; `dequant_4x4_dc`) | `common/set.c:81-83,130-205`, `common/quant.c:50-57,112-165` | P0 |
| 3 | λ tables + SATD-stage costs: `lambda_tab/lambda2_tab/chroma_lambda2_offset`, `cost_mv/cost_ref/i4x4_mode`, mb/sub-mb type cost tables, chroma mode search; replace float-λ heuristics | S3 | P0 |
| 4 | `rd_cost_mb`/`ssd_mb` (CAVLC bits first, CABAC f8 second), decimation gates (score15/16/64, chroma <7), restructure `residual.comp` SATD→RD; trellis integration (verified U14 port) | S3/S4 | P0 |
| 5 | Headers host-side: SPS/PPS byte blobs ported from `set.c`, slice-header struct (frame_num log2 derivation, ref defaults, cabac_init_idc plumbing into both header writers *and* CABAC ctx init, deblock-idc rule, first-MB QP), 3-byte startcodes, version SEI decision | S7/S8 | P0/P1 |
| 6 | qp_delta end-to-end (CABAC ctx60 chase + unary + empty-I16 suppression; CAVLC wrap mod 53 + suppression) + AQ (`ac_energy_*`, `adaptive_quant_frame`, per-MB QP in deblock frame path) | S7/S8 | P1 |
| 7 | MVP/ME exactness: three-state `predict_mv*`, `predictor_clip/roundclip`, per-MB MV limits (reject-not-clamp), DIA/HEX/UMH search + two-stage subpel refine, full-sample SAD | S2 | P0/P1 |
| 8 | Intra I4×4/I8×8 + chroma H/V/Plane search (MPM, x9, shortcuts) | S5/S3 | P1 |
| 9 | Partitions 16×8/8×16/sub-8×8, mixed-ref 8×8, transform-8×8 decision + 8×8 DCT/quant/CABAC offsets/CAVLC interleave | S3/S4/S7 | P1 |
| 10 | Slicetype/lookahead: lowres init/ME/costs, scenecut+flash, keyint rules, adaptive B (fast→trellis), BREF/pyramid, mbtree propagation | S1 | P0 (types) / P1 (mbtree) |
| 11 | RC host port: qp↔qscale, predictors, cplxr/ABR, CRF constant, VBV (row feedback decision: exact host readback vs shader predictor), 2pass `init_pass2` over rce records | S8 | P1/P2 |
| 12 | B-frame RD tree (direct/bi-pred/`me_refine_bidir`), weighted pred, PCM, lossless, psy-RD/trellis, tunes, interlace/422/444 (feature-gated tails) | S2/S3/S6/S7 | P2/P3 |

Open decisions to record per wave: version-SEI policy (byte-exact vs x264
requires identical `param2string` output); chroma_qp_offset (x264 default 0
vs our −2 — wave 5 decides and adjusts `chromaQp()`); RC row feedback
exactness vs speed (wave 11).

## Pipeline stage-output diff vs x264 (evals clip, qp30 CAVLC, 30f)

Per-stage outputs extracted with a bench CAVLC parser (tables from
x264-master/common/tables.c; vk frames 1-3 parse fully, x264 frame 1
fully, x264 frame 2 MBs 0-1547; deeper frames desync in the bench
parser at skip_run boundaries -- counts below are from the cleanly
parsed regions only).

Frame 1 (8160 MBs, both full parse):
- vk: 8147 P_Skip + 13 P_16x16 coded (nnz total 24)
- x264: 8160 P_Skip (nnz 0)

Frame 2, first 1548 MBs (top ~22 rows):
- vk: 1098 P_16x16 coded, 349 I16_3 (flat-intra DC), 101 P_Skip
- x264: 1546 P_Skip, 2 P_16x16 coded (both cbp=0, mv_d (0,0) and (1,-1))
- vk frame total: 3143 P_16x16 / 2712 I16_3 / 2198 skip;
  98.9% of coded MBs have zero first-partition mvd.
  (Correction Wave21: an earlier "41% cbp=0 coded" figure here was a
  measurement bug -- it counted P_Skip MBs; only 1 coded P MB in frame 2
  actually has cbp=0. The divergence is coded-with-residual vs skip,
  not zero-residual coding.)

Stage verdicts:
1. Skip/mode decision (residual.comp heuristic skipCost/interCost):
   dominant divergence. vk refuses to skip static MBs that x264's RD
   skips (codes them with residual instead). Wave21: removed the ad-hoc
   edge-energy penalty on skipCost (no upstream counterpart; up to ~4000x
   the 1-bit skip cost) and added the upstream 1-bit skip term
   (rdo.c:178). A median-predictor skip candidate was prototyped and
   reverted: it interacts with parallel-residual neighbour races and the
   deblock/skip-signalling trio (harness regressions), measured neutral
   where clean. Remaining gap is ME overfitting static texture
   (fractional MV beats median prediction by > syntax cost) vs x264's
   predictor-biased search -- i.e. spatial-search parity, tracked for
   later waves. Wave21 eval-clip effect is neutral (PSNR -0.10 dB,
   VMAF -0.7, ratio 1.377 vs 1.38 at ABR6000/60f).
2. Intra conversion: vk flat-intra converts 2712 MBs in frame 2 alone
   (I16_3 DC); x264 codes ~0 intra MBs in the same region.
3. ME/MV: where both code (MB48), mv_d agrees ((0,0)); vk mvd field is
   predictor-smooth (98.9% zero). No evidence ME search is the primary
   divergence (absolute-MV compare limited by parser: mvd only, and
   x264 frame 2 desyncs at MB1548 in the bench parser).
4. Residual: vk spends ~4x bits at qp30 (stage2: 1.35 MB vs 342 KB /
   30f) -- consistent with (1)+(2) overcoding, not transform/quant
   (both byte-exact vs master). Decoded MB-SAD at qp30 is lower for vk
   (f2: 0.35 vs 1.48) purely from bit spend; the ABR gap measured
   earlier (-6.7 dB) is the rate-normalized form of the same decisions.

## Wave 22: four-agent blocking experiments (60f evals, ABR6000)

Baseline (post-Wave21): size 788608, PSNR-Y 34.28, VMAF 63.4, ratio 1.377.
Four parallel agents, disjoint files, own worktrees:

- ME predictor bias (spatial.comp): REJECTED (no commit). Predictor
  candidate + upstream shortlist weighting + forced finalist regressed:
  PSNR -0.22 dB, ratio 1.400, +3.0% size at qp30. Predictor from motion
  seeds is itself fractional noise; downstream RD does not convert it.
- Exact RD syntax costs (residual.comp, +89/-8): exact mb_type/ref/mvd
  se bits + joint CBP/qp_delta replacing heuristic motionRate for
  P_L0_16x16. Ratio 1.357, PSNR -0.24, VMAF -1.3, size -2.3% (agent
  recipe caveat: raw-input fps60 vs container 59.94).
- Deblock fidelity (deblock_filter.glsl): audit found tables/kernels/
  strength already upstream-exact (0 diffs vs deblock.c); one latent
  spec deviation fixed (intra boundary strength gated on flatIntra flag;
  spec 8.7.2.1 is unconditional). Bit-identical output on tested content.
- Flat-intra admission pricing (flat_intra.comp): heuristic bitPrice
  replaced with rd_cost_mb lambda2 pricing; DC pred/quant already
  upstream-faithful. Conversions -20%, ratio 1.368->1.336 (same-recipe),
  VMAF +0.6, PSNR -0.06.

Integrated (RD + FI + DB cherry-picked, verified combined): ratio 1.325,
PSNR-Y 33.98, VMAF 62.3, size 775932 (-1.6%). Harness + recon (both
entropies) clean. Remaining gap to x264 (1.06) is systemic RD/ME parity
(spatial search behaviour + residual group decisions), not deblock
strength -- any stronger filtering would be non-conformant drift.

## Wave 26: pipeline divergence audit + RC/skip/chroma fixes

Goal: trace the real test clip (`ssstwitter_1732159620389`, 720x1280, 601f,
23.976) stage by stage against `x264-master/x264.exe` and fix concrete
divergences rather than retune heuristics.

### IDR budget theft (fixed)

Legacy `scan.comp` gave every IDR `idrExtra = budget*min(5,interFrames/8)`
(6x frame budget) and forced `idrQpOffset <= -6`. On the 601-frame 1500 kb/s
run 4-5 IDRs at QP 8 consumed ~950 KB each (78% of the stream); following
P pictures were starved up to QP 45. Fix: every picture charges the same ABR
budget; the IDR offset follows the controller. Full-clip PSNR-Y 38.29 -> 39.44.

### P-skip reconstructed the wrong reference (correctness fix)

`residual.comp` picked a "skip" whose reconstruction copied the *collocated*
(zero-MV) block while the spec P_Skip copies the *predicted-MV* block. The
stored MV was then zero, so most such MBs were not signalled as skip anyway.
Fix: `skipPredictor()` mirrors `pairedPredictor(...,skip=true)` exactly, the
candidate is motion-compensated at that MV, and the same MV is stored so
`mb_flags` codes true P_Skip. Encoder recon still equals the FFmpeg decode
byte-for-byte.

### Chroma AC was discarded by an over-priced screen (color fix)

The inter chroma RD compared `rdBitCost(dcBits+acBits+2)` against the
prediction-vs-coded SSD delta; `cabacBlockBitsF8` prices a near-empty 4x4 AC
block near its full syntax cost, so real quantized chroma detail was zeroed.
Measured at fixed QP30: 664,716 B, Y 41.43 / U 44.61 / V 44.17. Keeping every
non-empty chroma block (still no chroma bits when flat): 684,236 B,
Y 41.44 / U 47.40 / V 47.10 -- +2.8 dB U/V for +2.9% bits. On the full clip at
1500 kb/s and identical luma: U 44.94 -> 47.97, V 43.19 -> 46.64.

### Evidence (full clip, 1500 kb/s ABR)

| stream | bytes | PSNR-Y | U | V |
|---|---:|---:|---:|---:|
| wave25 | 4,904,530 (mp4) | 39.44 | 44.94 | 43.19 |
| wave26 | 4,706,528 | 39.49 | 47.97 | 46.64 |
| x264 slow | 5,070,573 | 46.30 | 53.71 | 52.69 |

Recon == independent FFmpeg decode byte-exact; repeated encodes byte-identical
(SHA-256 4AF9E39E...58DB). Block-boundary/interior gradient ratio 1.164 vs
x264 1.191 (Vk is not edge-blockier; the residual gap is absolute error).

### Remaining divergence (measured, not fixed here)

MB-type maps (`ffmpeg -debug mb_type`, x264 `--bframes 0 --analyse none` at
QP30): Vk and x264 agree on skip (53-70%) and P16x16 inter, but x264 codes
**2-14% intra MBs in P frames while Vk codes ~0%** (only flat-intra DC
escapes, ~0.2%). Vk at QP30 spends 664 KB for Y 41.4 where x264 P-only spends
475 KB for Y 43.9. P-frame intra16 search is the confirmed next lever for the
luma/bitrate gap; the chroma gap is closed.

## Wave 27: P-slice intra16 search (RD escape in residual.comp)

`residual.comp` now runs the intra neighbour gather + directional I16/chroma
mode search for P macroblocks (paired-rows paths only) and compares the best
intra16 prediction SSD against the motion stage's inter prediction SSD, both
priced as `SSD + rdBitCost(qp, bits)` (inter bits from the paired predictor
MVD + ref syntax; intra bits from mode/chroma ue()). Strict `<` switches the
MB to intra16: mode/MV are rewritten before quantize/recon, the existing
I16 DC+AC machinery codes it, and CABAC P-slice intra16 (ctx 17-20) already
existed. x264 parity references: encoder/analyse.c mode lists, macroblock.c
i_neighbour_intra, cabac.c cabac_mb_header_i/header_p.

Three decoder-consistency fixes this required, each found by controlled
single-MB probes (synthetic one-coefficient intra MB at frame 45):

- `cabac.comp` `packedNeighbourCbp`: an intra16 neighbour's cbp_table luma
  bits are 0xF when any AC is coded (spec 8.3.4; x264 encoder/macroblock.c
  `i_cbp_luma |= block_cbp * 0xf`), not the per-group pattern. Per-group bits
  corrupted the following MB's cbp_luma contexts and desynchronised CABAC
  after any P-intra MB with AC (this latently affected flat-intra neighbours
  too). This was the decode failure that blocked the first implementation.
- PPS `constrained_intra_pred_flag` is now always 0 (`bitstream.glsl`), and
  `flat_intra.comp` predicts DC from any available neighbour (it previously
  restricted to intra neighbours, which only matched a decoder under
  constrained=1). RD-intra prediction from inter neighbours is then legal
  and identical encoder/decoder.
- `flat_intra.comp` skips conversions on or adjacent (right/below/
  below-right) to residual-stage intra MBs: flat-intra runs after residual
  and overwrites recon DC-only, which would change an RD-intra neighbour's
  prediction in the decoder. Also `entropy.comp` (legacy CAVLC) now takes a
  per-MB `isIntraMb` path with P type offset 5, and RD-intra is gated to
  paired-rows paths (the legacy partitioned predictor does not replicate
  decoder ref-matching with intra neighbours).

### Evidence

120f fixture, 720x1280, QP30, slow, CABAC (flat-intra on):

| stream | bytes | PSNR-Y | U | V |
|---|---:|---:|---:|---:|
| decision off (A/B) | 682,132 | 41.40 | 47.34 | 47.10 |
| wave27 RD-intra | 648,120 | 41.97 | 48.26 | 48.19 |

P-frame intra share rises from ~0% to ~13.7%. Full clip 601f at 1500 kb/s:
4,702,296 B, Y 39.42 / U 48.29 / V 46.68 (wave26: 4,706,528 B, 39.49/47.97/
46.64 -- ABR absorbs the gain into QP, chroma still improves). Encoder recon
== independent FFmpeg decode byte-exact on both; repeated encodes
byte-identical (full-clip SHA-256 158E5BC0...04D). ctest: all pass except
the three pre-existing failures on HEAD (`x264_cavlc_packet_parity`,
`x264_cabac_stream_decode`, `x264_cabac_raw_decode` metadata asserts).
Parallel-CAVLC paired path also verified clean + byte-exact.

### Remaining divergence

x264 slow at QP30 still spends 352 KB for Y 44.65 on the 120f fixture vs
648 KB / Y 41.97 here. The RD decision is prediction-SSD only (no quantized
residual RD, no SATD), and I4x4/I8x8, partitions, B-RD and lookahead are
still absent. Next levers, in expected order: I4x4 directional search in
IDR/P (the mode search already computes per-4x4 SATD), 8x8 partitions in
paired paths, and a true RD intra-vs-inter comparison using quantized
residual + CABAC bit estimates.
