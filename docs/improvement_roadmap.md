# Vk264 improvement roadmap

> **2026-12-11 audit addendum:** `docs/REPO_AUDIT.md` supersedes this
> file's header status ("HEAD `0451b2d` plus local uncommitted fixes" is
> stale) and ranks the open blockers. This document remains the
> experiment evidence trail; entries below describe the state at their
> date, including B-frame work that is conformant but not yet
> reconstruction-exact.

## Quality-gap decomposition vs x264-slow (2026-12-11, Hangover 1920x1012@60, QP30 fixed)

Goal: vk264 preset `slow` ≈ x264 `slow` quality at higher speed. Measured
gap at matched rate: −1.3 to −2.8 VMAF and −3.2 to −6.2 dB PSNR-Y across
four clips (harness `results/preset-throughput`, `bench-*`). Decomposition
at fixed QP30 on Hangover (vk264 2628 kb/s vs x264-slow 1134 kb/s):

- **Entropy (CABAC vs CAVLC): the single biggest chunk.** x264 with
  `-coder 0` (CAVLC) costs 1475 kb/s (+30%) at −0.34 dB Y. vk264 gap to
  x264-CAVLC remains 1.8× bits — prediction/mode decisions.
- **Subpel ME**: x264 subme=0 loses 1.87 dB Y at ~same bits; vk264's
  subpel on/off is worth only 0.59 dB. vk264 ME is luma-only SATD with
  neighbor-seeded candidates; x264 slow = hex search + subme 8 +
  chroma_me. Preset escalation (search 32, SATD 8, ref 16) recovers
  only −3% bits in vk264, so candidate count is not the bottleneck.
- **Rate control allocation is NOT the main gap**: two-pass (α=0.6,
  matched achieved rate) gains ~+0.3–0.5 VMAF over default ABR;
  smooth-ABR is a wash (+0.06). ABR accuracy is fine (5.6–6.5 Mb/s at
  6.0 target).
- **B-frames as-is are harmful**: vk264 `--bframes 1` at QP30 costs
  7759 kb/s (3× the I/P bitrate) — direct-only B with borrowed anchor QP
  and no RD. x264 ablation `bframes=0` is ~neutral on this content, so
  B-frames are not where x264's advantage lives here.
- **Chroma is disproportionately weak** (gap ~2 dB wider than luma;
  e.g. −9.4 dB U on 1776405664582). Fixes landed: PPS
  `chroma_qp_index_offset=-2` with matching shader mapping (+0.18/+0.21
  dB U/V at QP30, recon byte-exact), chroma SATD term in `spatial.comp`
  finalist scoring (+0.15/+0.11 dB U/V at identical bits), fractional-pel
  prediction/refinement for older references in `older_references.comp`
  (~neutral on Hangover — newest ref usually wins; kept for
  occlusion/repeat content).
- **Not the problem**: I-frame tools (vk264 IDRs total 42 KB vs x264
  keys 83 KB), GOP length/scenecut (x264 `scenecut=0,keyint=300`:
  −0.13 dB Y), weighted prediction (~0), psy-RD (x264 *spends* bits for
  it), AQ/partitions/deblock variants (measured ≤0.2 dB or negative).

Next lever, in order: (1) integrate CABAC entropy into the native
pipeline using the byte-exact U01 (`common/cabac.c`) + U08
(`encoder/cabac.c` inter/B syntax) shaders from `byteexact/` — worth
~30% bits here; (2) strengthen subpel ME (chroma-aware refinement is
started; partition-level subpel SATD à la subme 8 remains); (3) true
RD mode decisions with reconstruction for finalists. The x264-vulkan
backend (`--backend vulkan`) is not a shortcut: its CAVLC path measured
VMAF 88.2 and its CABAC path is nondeterministic/corrupt at 1080p.

**CABAC integration status (resolved 2026-12-12, default on slow/veryslow):**
streams now decode clean in FFmpeg and are pixel-identical to the CAVLC
path (same decisions/coefficients, entropy only). The divergence was a
stack of derivation bugs, found by bisecting with a faithful Python
transliteration of FFmpeg's CABAC decoder plus constructive wrap tests:
(1) `cabacBypass` sign mask - passing plain `1` added 1 instead of
`range` (x264 convention is 0/-1); (2) AC neighbour nnz used raster
block order instead of scan8 2x2-grouped stream order, and coefficient
reads ignored `lumaOrder[]`; (3) chroma AC neighbours treated Cb+Cr as
one 2x4 plane instead of per-plane; (4) sig/last bins were coded for
the implicit final coefficient (x264 WRITE_SIGMAP codes none);
(5) coefficients must be read in zigzag scan order; (6) inter 4x4 loop
tested cbp bit `b` instead of `b>>2` and used raw nnz counts as ctx
offsets; (7) mb_skip ctx inverted (neighbour *not* skipped increments);
(8) packed neighbour CBP bit8 must be 0 for inter neighbours;
(9) ref-index bins must gate on per-slice activeRefs
(`slices[slot].y & 31`, mb_flags max-ref+1), not frame-level
availableReferences() - mismatch desynced every multi-ref P slice;
(10) `cabacBypassLut` entries >=8 were mistranscribed decimals
(129920 vs x264 0x1fd00=130304, etc.) - only magnitudes >=256 (ue_bypass
k>=8, low QP) were affected; (11) pairedPredictor diagonal fallback:
intra top-right neighbour must fall back to top-left MV.
Hangover 600f @~5.6 Mb/s matched-bitrate: CABAC (p-slice-rows 2,
default for slow) VMAF 95.45 / PSNR-Y 49.76 @5558 kb/s vs CAVLC
94.77 / 49.81 @5657 and x264-slow 96.19 / 53.27 @5655 - CABAC halves
the VMAF gap (~-18% BD-rate vs CAVLC) at ~1.7x x264-slow wall-clock
(6.6 s vs 11.2 s per 600 frames). Remaining gap to x264-slow is
luma mode/subpel decisions (PSNR-Y), the next lever below. `--cabac 0`
opts out; OBS plugin path still uses CAVLC.

## Reference artifact — user-reported quality failure (2026-11-28)

Source clip: `C:\Users\multi\Videos\2026-11-28 05-56-44.mp4`
(1920x1080, 60 fps, 2404 frames, 40.07 s). Re-encoded by vk264 at a 6000
kbit/s target to `C:\Users\multi\Videos\2026-11-28 05-56-44-vk264-6000.mp4`
(6041 kb/s measured). User feedback: visible block separation, colour
distortion and an extreme low-bitrate look; "x264 superfast might look better".
This clip is the reference for all further quality work. Rate accuracy alone
is not a passing result — visual parity at matched bitrate is the goal.

**Our-stream bin dump (2026-11-28):** `tools/dump_our_bins.py` adapted the
FFmpeg-accurate decoder to our header (POC type 2, 8-bit frame_num,
idr_pic_id, `slice_qp_delta=4`) and decoded our opt-in CABAC stream. Decoded
MB0 bins still disagree with the shader's intended bins (ctx6=1 vs 0,
cbf=1 vs 0), so either residual decisions or byte placement diverge; no fix
established. Encoder untouched, `check.py` 13/13.

**x264 bitstream bin-dump attempt (2026-11-28):** added
`tools/dump_x264_bins.py` to decode x264's CABAC slice directly. The slice
header parser now matches `trace_headers` exactly (`slice_qp_delta -3` at
PPS init QP 26), but the Python arithmetic-decoder port is not yet faithful
to FFmpeg's `ff_init_cabac_decoder` scaling, so its bin output is unusable.
Still blocked on a byte-accurate x264 bin list for MB 1.

**More x264 CABAC syntax order findings (2026-11-28):** x264
`encoder/cabac.c:981` writes `cabac_qp_delta` BEFORE the residual blocks, and
`cabac_block_residual_dc_cbf` writes a cbf bin (base ctx 85+2·top+left) before
the luma-DC significance map. Both were missing/misordered in our shader and
are now corrected, together with the I16 ctx0 neighbour context. The opt-in
flat-frame stream still fails at MB 1 0, so further per-bin divergence remains;
enable wiring stays gated off.

**CABAC coder proven byte-identical to x264 (2026-11-28):** compiled x264's
`common/cabac.c` into a standalone target (`tools/cabac_ref`) with a minimal
stub and generated tables, and ran the exact GPU-captured MB0/MB1 bins through
both coders. Output matched byte-for-byte: `fd530c6fbe`, with identical
post-MB0 context states (ctx3=66, ctx4=118, ctx6=115, ctx7=116, ctx9=106,
ctx10=127, ctx105=109). So the arithmetic coder, context init and state
transitions are correct; the remaining divergence is which bins our shader
feeds for MB1 (binarization choice), not the coder.

**CABAC boundary test (2026-11-28):** a single 16x16 flat frame (one I16 MB)
with the opt-in CABAC path decodes cleanly (`-err_detect explode` exit 0),
while a 320x180 flat frame fails at MB 1 0. So MB0 syntax, context init and
the arithmetic coder are correct; the remaining divergence is specifically in
neighbour-dependent context for the second macroblock. Probing ctx0=5 did not
help. Enable wiring reverted; `check.py` 13/13.

**x264-lib differential blocked (2026-11-28):** attempted to call x264's
exported `x264_cabac_encode_decision_c` from a standalone harness, but
`x264_vulkan_backend.lib` is a single monolithic object containing
`dct_parity.obj`, so linking pulls in Vulkan/CRT dependencies and crashes
before main. The GPU bin capture remains the usable differential source;
enable wiring stays gated off.

**Second CABAC divergence found (2026-11-28):** GPU bin capture showed MB0
emitting 22 bins including four CBP-luma bins (ctx 76) and one chroma-CBP bin
(ctx 77), but x264 `encoder/cabac.c:966-971` skips `cabac_cbp_luma/chroma`
for I16x16 (CBP is already in mb_type). Removing those bins for intra MBs is
committed; the flat-frame stream still failed at MB 1, so a third divergence
remains. Enable wiring stays gated off.

**CABAC context-init precedence bug found (2026-11-28):** GPU bin capture
showed `cabacStates[3] = 2` after init although x264 gives 44 at QP30. Cause:
GLSL parsed `(a*qp) >> 4 + b` as `(a*qp) >> (4+b)` (negative shift); x264 has
`((a*qp)>>4)+b`. After adding explicit parentheses the captured state became
44 and the flat-frame decode advanced from `MB 0 0` to `MB 1 0` (still
`top block unavailable for requested intra mode`). Enable wiring reverted;
default `check.py` 13/13.

**CABAC failure localised to first MB type bin (2026-11-28):** an opt-in
CABAC encode of a completely flat 320x180/2f grey frame (all I16 DC blocks)
fails immediately with `left block unavailable for requested intra mode` at
MB 0 0. Since flat frames have no residual and no motion, the divergence is
in the I16 `mb_type` bin/context state itself, not residual coding. Reverted
the enable wiring again; `check.py` 13/13.

**CABAC wiring attempt (2026-11-28):** attempted an opt-in native CABAC path
(PPS `entropy_coding_mode_flag=1`, `cabac_init_idc` in slice header,
`cabac.comp` dispatch, CABAC bytes appended into the parallel RBSP slot,
`slice_offsets` CABAC branch). FFmpeg trace_headers confirmed two header
rules: `cabac_init_idc` is parsed immediately **before** `slice_qp_delta`
(after ref_pic_list_modification / dec_ref_pic_marking), not after the
deblocking fields; after correcting that, the stream still failed with
`top block unavailable for requested intra mode -1` on MB 1 0 — the I16
header/residual binarization is not yet conformant. Reverted the enable
wiring so the shipping CAVLC path stays valid; `check.py` 13/13 restored.

**More ruled-out levers (2026-11-28):** fixed-QP 26 on the reference segment:
`--p-slice-rows 1` 7281 kb/s (references/deblock forced), rows 2 6594, rows 4
6485 — multi-slice headers cost only ~100 kb/s. `--partitions 1` (8x8 inter)
8058 kb/s with PSNR-Y 43.22 vs 43.66 for CAVLC 16x16 — worse. At QP26
6485 kb/s vk264 PSNR-Y 43.66 is only 0.14 dB behind x264-slow at 5985 kb/s;
the remaining gap is chroma and CABAC/RDO efficiency.

**Compression-efficiency floor (2026-11-28):** matched-rate streams have
mean slice QP 28.25 (vk264) vs 25.12 (x264-slow) — x264 needs ~3 QP fewer
steps for the same 5985 kb/s, i.e. ~25% better coding efficiency. Fixed-QP
bitrate curve on this clip: QP20 9754, QP26 6485, QP30 4902, QP34 3634,
QP38 2376, QP44 1305 kb/s — so at QP34 ~3.6 Mb/s is spent on syntax (slice
headers, mb_type, MVD) rather than residual. CAVLC is the bottleneck;
x264-slow's CABAC/RDO is what lets it spend that budget on coefficients.

**Chroma QP mapping solved, but not the cause (2026-11-28):** FFmpeg builds
`chroma_qp_table[i] = ff_h264_chroma_qp[clip(i + offset)]` — the offset is
applied BEFORE the qP→qPC table lookup. Implementing
`q = clamp(qp-2); qPC = q<30 ? q : chromaMap[q-30]` with PPS offset -2 restores
byte-exact recon parity at every QP 24-51 and check.py 13/13. But at matched
rate (5986 vs 5985 kb/s) it changes only U 44.73→44.99, V 44.55→44.68 dB and
VMAF 94.822→94.799. Offset -6 is worse (U 44.21); narrower chroma inter
deadzone is worse; deblock-off is worse (U 43.31). x264-slow has no chroma
mean bias either (both <0.06), but chroma noise std 0.68 vs vk264 1.15 dB.
x264-slow varies slice QP -3..10 per frame while vk264 is constant 33.
Conclusion: the 5.6 dB chroma gap is RD/entropy quality, not QP placement.
B+8 QP offset still costs 9.7 Mb/s on this clip. CABAC and adaptive frame QP
remain the structural work.

**x264-slow gap localised to chroma (2026-11-28):** 600f 1080p60 segment at
matched rate (vk264 5974 kb/s, x264-slow 5985 kb/s), VMAF 94.822 vs 96.547.
Per-plane PSNR at frame 600: vk264 Y 43.20 / U 44.73 / V 44.55, x264-slow
Y 43.80 / U **50.30** / V **50.25**. The luma gap is only 0.6 dB; chroma is
~5.6 dB behind. x264-slow signals `chroma_qp_index_offset=-2` (vk264 uses 0),
but enabling that here breaks encoder/decoder chroma recon parity at QPs with
certain qPC residues (a latent chroma-DC dequant bug); attempts with table and
raw qPC mappings failed at qp 30-48. Reverted. B frames are not a fix: at
fixed QP 26 they double bitrate (12638 vs 6485 kb/s). `--preset veryslow`
saves 2% bits but loses 0.01 VMAF. CABAC (x264-slow) vs CAVLC (vk264) and the
chroma QP/DC path are the remaining structural work.

**Root cause found (2026-11-28):** the ABR controller let IDR QP drift to 37
(initialQp 33), and I16x16 DC quantisation at that QP reconstructs dark flat
16x16 blocks ~14 levels too dark (frame 241, source 37-38 -> coded 23-25).
Fixed QP 26 reconstructs the same frame at 45.9 dB vs 35.3 dB. Capping IDR QP
at `initialQp - 6` in both the duplicate-cadence model and the legacy
controller raises that frame to 44.1 dB. 600-frame 1080p60 A/B at ~5.86 Mb/s:
VMAF 94.144 -> **94.733**, worst frame 85.33 -> 87.71; x264-superfast scored
94.978 at 6.10 Mb/s. Non-B check.py 13/13, ctest 45/46, B recon parity pass,
25 fps ABR 6285 kb/s @6000. CABAC remains a separate ~5% efficiency gap
(x264-superfast uses CABAC, vk264 CAVLC). — ranked by effort vs expected VMAF gain

Status: HEAD `0451b2d` plus the local rate-control/artifact fixes described in
section 1a. This document is the single source of truth for what
has been measured, what has landed, what was tried and rejected, and what is
worth doing next. Every number below comes from a command in
`docs/quality_baseline.md`, this file, or the retained sub-agent reports under
`C:\Users\multi\AppData\Local\Temp\opencode\`.

## 1. Where we are now (measured)

GTX 1660 SUPER, Vulkan compute-shader H.264 encoder, CAVLC, I/P only,
5 refs, radius 24, paired 2-row P slices, whole-frame IDR, no B-frames,
no CABAC, no trellis/RDO, no MB-tree, no lookahead.

### Throughput (1080p, 300 frames, 6000 kb/s, `--gop 125 --qp 14`)
| Metric | Value |
|---|---:|
| Encode loop | 132–140 fps (after PR #515 ring) |
| End-to-end process | 93–103 fps (median ~99) |
| GPU stage sum | 6.5–7.2 ms/frame |
| IDR residual (single keyframe) | 1.9 ms (28x faster since PR #513) |
| Entropy | ~0.08 ms/frame |

### Quality on the 25 fps game clip (300f, `--gop 125 --qp 14`, VMAF v0)
| Rate | vk264 | x264-slow | NVENC P5 |
|---|---:|---:|---:|
| 6000 | VMAF 96.15, PSNR 47.42, 6178 kb/s | 97.99 | 97.46 |
| 8000 | VMAF 97.11, PSNR 48.64, 8129 kb/s | 98.31 | 97.87 |

### Quality on the user's 1080p60 desktop-capture content
`python harness/benchmark.py --input build/obs_new_src.yuv --out build/matrix_<br> --width 1920 --height 1080 --fps 60 --frames 300 --bitrate <br> --gop 120 --encoders vk264-medium x264-medium nvenc-p5 --vmaf`

| Target | vk264 ABR | x264-medium | NVENC P5 | vk264 fixed-QP ceiling |
|---:|---:|---:|---:|---:|
| 2000 | 18.64 Mb/s, VMAF 96.63 ❌ | 2.07 Mb/s, **84.31** | 1.93 Mb/s, 80.19 | 1.95 Mb/s, 68.86 |
| 4000 | 20.79 Mb/s, VMAF 96.93 ❌ | 4.15 Mb/s, **91.21** | 3.85 Mb/s, 89.11 | 4.14 Mb/s, 87.18 |
| 6000 | 20.93 Mb/s, VMAF 96.98 ❌ | 6.22 Mb/s, **93.39** | 5.78 Mb/s, 91.77 | 6.15 Mb/s, 92.13 |
| 8000 | 21.05 Mb/s, VMAF 97.00 ❌ | 8.19 Mb/s, **94.58** | 7.70 Mb/s, 93.54 | 7.65 Mb/s, 93.66 |

vk264 process fps in this matrix: 107–116 fps (target-independent).

Re-run with the merged `harness/matrix.py` and x264-slow instead of medium
(`build/matrix_baseline_full/matrix.json`), same source and flags:

| Target | vk264-slow | x264-slow | NVENC P5 |
|---:|---:|---:|---:|
| 2000 | 18.59 Mb/s, 96.64 | 2.07 Mb/s, **84.66** | 1.93 Mb/s, 80.19 |
| 4000 | 20.51 Mb/s, 96.90 | 4.11 Mb/s, **91.48** | 3.85 Mb/s, 89.11 |
| 6000 | 20.75 Mb/s, 96.95 | 6.12 Mb/s, **93.65** | 5.78 Mb/s, 91.77 |
| 8000 | 20.83 Mb/s, 96.96 | 8.16 Mb/s, **94.76** | 7.70 Mb/s, 93.54 |

vk264 loop fps 149–160 on this content; x264-slow process 75–105 fps.

**Dominant problem: the ABR controller, not the codec.** Fixed QP is within
~1 VMAF of x264 at 6000/8000, but ABR limit-cycles at QP 18/22 and never
converges to the QP 28 needed for 8000 on this content.

---

## 1a. Rate-control and blocking fixes (2026-11-28, local uncommitted)

Four sub-agents audited rate control, deblocking/block artifacts, the literature,
and the build/test baseline. Concrete fixes landed in the working tree:

| Fix | Evidence / result |
|---|---|
| Offline planner: per-frame bit/QP curve from the two probes replaces one global exponential; QP-51 frames stay at 51 in dithering; slope fit uses the complex quartile; duplicate frames pinned to the same QP | 120f 1080p60 `latest_src.yuv` @6000: planned 1,500,000 B vs achieved 1,565,556 B (6262 kb/s, +4.4%); previously 6291 kb/s with constant QP. Tiny 2f clip no longer reads uninitialised ring slots (`drainAll` now drains `min(ringSlots, frameCount)`). |
| CLI ABR without `--qp` starts at QP 14, matching OBS; OBS no longer clamps ABR-SMOOTH where the CLI deliberately does not | `vk264 smoke 2f --bitrate 100` reports `initial_qp:14`. |
| Flat-DC intra candidate enabled at QP 14-19 (was QP>=20) | Conformant; recon parity 13/13. On the tested clips no dark flat QP<20 blocks, so no aggregate change - keep for the reported Warzone dark-region case. |
| Zero-motion skip penalised on source edges (BS stays spec-correct); deblock mode 1 forced to mode 2 on one-row/partition slices; subgroup optimisation guarded for non-32-lane GPUs | Conservative penalty 0.004. A 0.03 penalty was measured and rejected: VMAF 59.46 -> 57.88 on `latest_src`. Default 2-row/4-row path unchanged in seam metric (h 3.449 -> 3.460, v 3.308 -> 3.332).
| Harness: `matrix.py` forwards all two-pass flags; `summary.json` labels two-pass/smoothed ABR correctly | `harness/benchmark.py --twopass 1` now self-describes. |

Visual-artifact experiments (2026-11-28 late): the user's 6000 kbit/s
recording `2026-11-28 07-57-08.mp4` was measured directly: chroma seam ratio
1.87, luma seam 1.15–1.17, and a strong rate correlation (the low-rate second
had chroma seam 2.75 and gradient 3.51 versus 1.22/8.18 in the high-rate
second). Two zero-cost conformant levers were implemented and rejected:
(a) chroma-only AC dead zone (x264 uses ~half the luma bias) gave VMAF
90.841→90.845 @6000 and chroma MAE 1.0632→1.0642 — no visible change;
(b) signalled deblock alpha/beta offsets broken out into `aq` bits gave
non-zero reconstructed pictures that FFmpeg's decoder reproduced differently
(recon mismatch on 363k+ luma pixels), so it was reverted rather than shipped.
Both are recorded here as failed, not available knobs. The visual deficit is
therefore rate/prediction structure, not a chroma-table or deblock-signalling
bug; closing it requires the scope decision taken above (B/lookahead,
reconstruction RD), not another small shader tweak.

Quality-parity investigation (2026-11-28 evening): matched-rate A/B on
`obs_master600.yuv` (600f 1080p60) with the new CBR-like build gives vk264
7425 kb/s / VMAF 93.998 / PSNR-Y 42.66 vs x264-slow 7586 / 96.66 / 47.34 and
x264-veryslow 7275 / 96.68 / 47.20 — **−2.62 VMAF** at matched rate, **+21.8%
BD-rate**. x264-veryslow is only +0.01 VMAF over slow here. 66% of the
frame-summed VMAF deficit sits in frames 180-359 (a high-motion burst); the
deficit is VIF-scale0 fine detail (0.809 vs 0.889), not blocking. vk264 spends
*more* bits on hard frames (56 kB vs 14 kB) and still loses; correlation of
VMAF gap with bit difference is −0.134, so bit reallocation cannot fix it. The
rank-1 untried conformant lever — exact CAVLC VLC-length bit cost in the
existing RD decisions (no reconstruction loop) — was implemented and measured:
A/B at 6000 gave VMAF 90.841 → 90.783 (−0.058) and at 8000 93.998 → 93.879
(−0.119), with PSNR-Y +0.04…+0.08 dB. Killed and reverted per the +0.3 gate.
Conclusion: within the current I/P CAVLC architecture the remaining conformant
levers total at most +0.4…+0.9 VMAF; real parity requires B-frames/lookahead
and reconstruction-domain RD, which need a dual-reference ABI, host DPB
reorder, and relaxing the 100 fps gate.

B conformance FIXED (2026-11-29): the multi-GOP recon mismatch was caused by
re-emitting an IDR at every GOP boundary. FFmpeg clears its DPB and resets
frame_num on each IDR, while the B schedule kept a monotonic frame_num and
POC — producing "Frame num gap" dummy references (or "Missing reference
picture" when frame_num was reset to 0). B streams now emit a single IDR at
frame 0; later GOP boundaries are ordinary P anchors with continuous
frame_num and POC, and B list0/list1 follow POC order. Verified byte-exact
recon on 320x180 6/12/13/30f, 640x360 12f, gop 5/6/8 and qp 30/40/51;
`ffmpeg -err_detect explode` exit 0, pict_type I B P B P P. Also passes with
fast/veryslow presets, `--ref 2`, `--subpel 0` and `--deblock 0`; earlier
`--subpel 0` failures were GOP-boundary artifacts. Non-B check.py 13/13 and
ctest 45/46 (only the known x264_cavlc_packet_parity failure).

Pixel-level B probe (2026-11-29): at the mismatch coordinates (80..96, row 0)
of the 320x180 fixture, encoder B3 samples equal encoder P4 samples, and
FFmpeg B3 samples equal FFmpeg P4 samples. The divergence therefore originates
in P4's own prediction/reconstruction (P4_enc 170 vs P4_dec 172 at x=80), not
in the B prediction path. Integer-only motion (`--subpel 0`) reduces the
mismatch to 339/341/415 on frames 3/4/5 but does not reach parity.

Anchors-unfiltered probe (2026-11-29): for B-enabled streams, skipping the
in-loop filter on all non-IDR anchors (signalled per slice) reduces the B
fixture's frame 3/4/5 luma mismatches from 470/456/480 to 313/313/313 while
frames 0-2 stay byte-exact and decode remains clean. Parity still fails, so
the remaining error is in B's predicted samples, not anchor filtering alone.
Kept as the better WIP state; non-B check.py 13/13.

B-only filter-off probe (2026-11-29): signalling IDC=1 for B slices and
skipping B deblock dispatch (with alpha/beta fields correctly omitted) gives
per-frame luma mismatches 0/0/0/456/456/480 on the 320x180/6f fixture, versus
0/0/0/470/456/480 with B filtering on. Global deblock-off gives 0/0/0/0/0/48.
Therefore B3's own filter accounts for only ~14 pixels; the remaining ~456
pixels are in P4's deblocked reconstruction, which B3 references as list0.
Reverted; non-B check.py 13/13.

B conformance probes (2026-11-29): `--ref 1` makes the B stream undecodable
(DPB underflow), and `--subpel 0` still fails recon at frame 3 (240,73),
decoder 102 / shader 101. Combined with list0/deblock probes, B3 divergence
is not explained by reference count, subpel interpolation, list order or the
B slice filter; it remains an unresolved encoder/decoder prediction-state
mismatch. Non-B `check.py` 13/13 throughout.

B deb-lock propagation (2026-11-29): with the corrected list0 mapping, the
320x180/6f fixture's frames 3, 4 and 5 have nearly identical luma difference
maps, all starting at (79,0) (470/456/480 pixels, max diff 138/156/150).
Global `--deblock 0` removes the mismatch for frames 0-4, so B3's filtered
samples are the origin and later P pictures inherit them. The B-only
filter-off probe had already shown the B slice filter itself is not the cause;
the discrepancy is in how BS/filtered samples are produced at the first B
picture that references a deblocked P4 anchor.

B list0 mapping fixed (2026-11-29): instrumented B encode showed the host
schedule pointed list0 at the wrong recon slot (B1 -> slot 1, B3 -> slot 2).
FFmpeg builds B list0 in decode order, so it must be the anchor encoded just
before the B picture. After fixing, the 320x180/6f fixture decodes cleanly
(`-err_detect explode` exit 0) and frames 0-2 are byte-exact; frame 3 still has
470 luma mismatches with deblocking on, but global `--deblock 0` makes frames
0-4 exact (only frame 5 with 48 pixels). Remaining divergence is in the
deblocked P4 reference used by B3. Non-B check.py 13/13.

B reference-list probe (2026-11-29): switching B prediction from list0 to
list1 moved the first recon mismatch to frame 1 (0,0), decoder 114 / shader
56, i.e. badly wrong. Combined with the deblock probes, this confirms the
decoder uses list0 (past anchor) for these B slices and the residual mismatch
is in the exact deblocked reference samples / MVC derivation, not list order.
Reverted; non-B check.py 13/13.

B3 recon mismatch isolation (2026-11-29, feat/bframes-lookahead): with the
320x180/6f fixture, disabling deblocking globally (`--deblock 0`) makes frames
0-4 byte-exact and leaves only frame 5 with 48 luma mismatches, proving the
residual B3/B4 mismatch goes through the deblock/reference path. Signalling
`disable_deblocking_filter_idc=1` on B slices and skipping their deblock
dispatch (guard: alpha/beta fields must be omitted for IDC 1) did NOT restore
parity (frame 3 still 456 luma mismatches), so the difference is in the
reference samples used for B prediction, not the B slice filter. Reverted;
non-B `check.py` remains 13/13.

Rate-control follow-up (2026-11-28 evening): the OBS path stayed on the legacy
controller because `RateState` (a storage buffer) was never zero-initialized;
Vulkan left `dupMode` undefined so the model latch never engaged. Fixed by
making it host-visible and memsetting it. ABR-SMOOTH additionally bypassed the
model via its EMA branch; the EMA is now disabled at >=50 fps. A fixed anchor
band of +/-2 QP pinned hard content to QP 32 and left a noisy 1080p60 clip at
10.3 Mb/s against an 8 Mb/s target; the band is now widened and shifted by
accumulated rate debt. Verified by driving OBS over obs-websocket with a
1920x1080 canvas and a synthetic bimodal high-bitrate clip, 18 s recordings:
CBR-like 8.042 Mb/s, ABR-SMOOTH 8.040 Mb/s, ABR 8.047 Mb/s at an 8000 target
(+/-0.6%). CLI on the original capture master: 7.448 Mb/s (-6.9%). check.py
13/13, ctest 45/46. Three upstream projects were forked and studied
(`limapedro/bc250-encoding-decoding-fix`, `limapedro/x264-GPU-accelerated`,
`limapedro/pixelforge`); none offers a path to veryslow parity, but the BC-250
still/moving model and the x264-GPU candidate-generation pattern informed this
fix. NVENC-style exact CBR is impossible without filler NALs and HRD SEI, so
the new OBS mode is labelled CBR-like.

OBS packaging (2026-11-28): both plugins rebuilt and installed into `dist/`.
`obs-vk264` now exposes deblock mode (2 default / 1 within-slice / 0 off) and
the flat-DC intra toggle as artifact A/B controls; the Effective readout logs
both plus the real ABR starting QP. Missing/old saved keys default to
full-frame deblocking and flat-intra on. `obs-vk264` ABR now also starts at QP 14.
The stale `dist/obs-vk264/bin/64bit/obs-vk264.dll` was refreshed so both the
portable (root DLL) and system-wide layouts carry the new code. libobs smoke
tests: 240 submitted / 240 encoded packets, exit 0 for both plugins.

Measured A/B against a clean HEAD worktree, 300f 1080p25 @6000, `--gop 125 --qp 14`:
baseline 6172.0 kb/s / PSNR-Y 47.4476 / VMAF 96.179, patched 6174.7 kb/s /
47.4523 / 96.177. ctest 45/46 (only the pre-existing `x264_cavlc_packet_parity`),
`check.py` 13/13. The honest conclusion is unchanged: the remaining block
pattern is prediction/RD structure, not a deblocking bug, and closing it needs
B-frames/CABAC/trellis/RDO or finer partitions - all previously measured and
blocked. Do not retry AQ, psy-RD, trellis/QNS, cplxblur, or large skip penalties.

---

## 2. Ranked work list

Ranking key: **E** = implementation effort (S/M/L/XL), **G** = expected VMAF
gain at matched rate, **R** = risk to speed/conformance. "Landed" items are
kept for provenance.

| # | Item | E | G | R | Status / evidence |
|---:|---|---|---|---|---|
| 1 | **Adaptive QP floor to break the 18/22 limit cycle** | S | up to +4 at 6000 (fixes 21 Mb/s -> 6 Mb/s) | low | **CONFIRMED BLOCKED (13 variants, all reverted).** obs_new_src is 30->60 fps duplicated capture: ~25% of frames are 4x `aim`, the rest ~1/20 of it, so per-frame `rateRatio` is the wrong signal. Best variant v6 held +/-5% only on isolated cases and cost >10 VMAF on yt_forza/porsche. 25fps guard always passed. See results in `...\abfix2\measure\`. Fixed floor 18 (PR #516) remains the best rate-accuracy compromise |
| 2 | **Gate/rollback the fixed floor if it regresses hard content** | S | protects +4 above | none | fallback if #1 fails: floor only when `actual < aim` for N frames |
| 3 | **Content-adaptive preset selection (x264 autotuning analogue)** | S–M | +0.3–0.8 | low | published −11.6% BD-rate / +2.32 BD-VMAF on x264-veryslow (Disney 2024); our CLI knobs already expose preset; cheap host-side heuristic from preloaded SAD |
| 4 | **Per-frame QP plan from preloaded source complexity (qcomp)** | M | +0.3–2.9 on ABR-broken clips | medium | tested 12 arms: fixed exponents failed rate on 6 masters; needs adaptive calibration (#1) first |
| 5 | **Syntax overhead reduction (fewer P-slices, 4-byte start codes, AUD removal)** | M | +0.05 dB (~0.05 VMAF) | medium | 4-row P slices LANDED (PR #524, +8-9% process fps, VMAF +0.02-0.03). Remaining items deferred: frame_num 4-bit needs frame_num wrap that risks POC-type-2 ordering; 3-byte start codes / AUD / deblock-flag / slice_type savings total only ~0.45% at 25fps / ~1.1% at 60fps at fixed QP, and ABR re-spends nearly all of it (<0.01 VMAF). Not worth decode risk right now |
| 6 | **Coefficient trellis/QNS with pruned bit counts** | M–L | +0.2–0.4 VMAF (x264 trellis ablation -0.650 when removed; our exact-CAVLC prototype +0.344) | medium | **CONFIRMED BLOCKED (6 variants, all reverted byte-identically).** Best variant V3: +0.035 VMAF / +0.016 dB with +0.726 ms residual (budget +0.5 ms) and -15 process fps. Full x264-style V1: -0.439 VMAF and +1.744 ms. Fixed-QP diagnostics: variants move along the existing RD curve (+0.1-0.31 dB for +1-10% bits) rather than improving it. Pruned decisions cannot recover the earlier +0.344 VMAF exact-RD gain without the full CAVLC state modelling that costs too much |
| 7 | **Block-level λ / perceptual (saliency/VIF) bit allocation** | M | +0.3–1.0 (published) | medium | per-MB VMAF-feature-driven QP; no AQ (measured negative); needs per-MB QP signalling in our syntax |
| 8 | **Cheap learned/neural post-filter (H.264-conformant)** | L | +1–3 (if allowed to change decode path) | high | 516 MAC/px post-filter cited as only way past 95 without structure; would not be decodable by standard H.264 players unless applied outside bitstream |
| 9 | **8x8 adaptive transform** | L | +0.15 | high | tried; decode breakage and entropy regression; would need full syntax path |
| 10 | **CABAC** | XL | +0.55 VMAF (veryslow ablation -0.552) +3% bits | very high | arithmetic state `low/range/queue/outstanding` + 460 contexts threaded through every bin; carry can retroactively edit previous byte (`cabac.c:53-181`). Only slice boundaries reset state (`encoder.c:2791-2804`); measured slice-parallel prototype ~23 fps, 14 us/MB, 117 ms/whole-frame IDR. Frame-parallel CABAC needs a new DPB/lookahead path; CPU-CABAC hybrid would add PCIe round-trip and serial bin stream, while x264-slow on this 12-core CPU already does 75-105 fps full encode. Not viable under 100 fps gate. |
| 11 | **B-frames + lookahead + MB-tree** | XL | +0.5–0.69 | very high | needs dual-reference ABI, host DPB reorder, slicetype analysis; without lookahead B-frames LOSE 0.64 VMAF |
| 12 | **AQ / psy-RD** | S | **negative** (−0.14 to −0.22) | low | tested and reverted; do not retry |

### Already landed (provenance, byte-identical where marked)
- PR #513: IDR residual wavefront, 52–67 ms -> 1.9 ms, byte-identical.
- PR #514: spatial SAD over 64 lanes, 1.22 -> 1.09 ms, byte-identical.
- PR #515: command-buffer/fence ring + threaded input preload, loop 119 -> 132–140 fps, process 89 -> ~99 fps, byte-identical.
- PR #516: QP floor 18 at >=50 fps, easy content 23.75 -> 5.86 Mb/s at -0.70 VMAF.
- PR #511: OBS ABR starting-QP clamp.
- PR #510: portable OBS DLL layout; PR #509: Vk264/H.264 plugin; PR #517: effective-settings logging.

### Explicitly rejected (do not repeat without new evidence)
larger debt window, wider aim cap, asymmetric clamp, step damping/faster gain,
two-sided GOP-scaled controller, qcomp fixed exponents, QP ceiling 30/38,
proportional/windowed controllers, exact-CAVLC RD at old speed budget,
I4x4, 8x8 inter partitions, AQ, psy-RD, chroma QP offset, ipratio offset,
SATD finalists, older-ref subpel, MV penalty, deblock variants, low/high AC
divisor splits, more refs, veryslow preset as default.

---

## 3. Measurement protocol for every step

```
python harness/benchmark.py --input <master.yuv> --out <results> \
  --width 1920 --height 1080 --fps {25|60} --frames 300 \
  --bitrate {2000|4000|6000|8000} --gop {125|120|300} --qp 14 \
  --encoders vk264-slow x264-slow nvenc-p5 --vmaf
```
Acceptance gates: VMAF >= baseline +0.3 OR PSNR +0.3 dB at matched rate;
achieved bitrate within +/-5%; loop >=100 fps; process >=85 fps; ctest
45/46 (only pre-existing `x264_cavlc_packet_parity`); `check.py` 13/13;
`ffmpeg -err_detect explode` clean.

Masters: `build/native1080_300.yuv` (25fps game), `build/obs_new_src.yuv`
(user's hard 1080p60 capture), `build/obs_capture_src.yuv` (easy capture),
and `C:\Users\multi\AppData\Local\Temp\opencode\corpus\masters\*.yuv`.

## 3a. Cumulative improvement (evidence trail)

| Change | Before | After | PR |
|---|---:|---:|---:|
| Parallel CAVLC slice assembly | entropy 9.84 ms/f, loop 49 fps | 0.09 ms/f, loop 88-91 fps | #494 |
| YUV preload (host) | loop 88 -> 100-108 | (superseded by ring) | #495 |
| IDR QP clamp / ABR start | 640p 48.13 dB | 51.35 dB | #489 |
| Inter AC rounding 6->3 @25fps | VMAF 95.390 | 96.149 | #501, #505 |
| 5 s default GOP | VMAF 95.390 | 95.719 (+8 fps) | #503 |
| ABR debt clamp @25fps | VMAF 95.719 | 96.149 | #505 |
| IDR residual wavefront | 52-67 ms/keyframe | 1.9 ms | #513 |
| Spatial SAD over 64 lanes | 1.22 ms | 1.09 ms | #514 |
| Host ring + threaded preload | loop 119, process 89 | loop 132-140, process 93-103 | #515 |
| 60 fps QP floor 18 (easy content) | 23.75 Mb/s, VMAF 97.40 | 5.86 Mb/s, VMAF 96.69 | #516 |
| 4-row P slices | 34 slices, 91.6/101.0 fps | 17 slices, 98.9/110.2 fps | #524 |

Net on 25 fps game clip: VMAF 95.390 -> 96.179 @6000; loop 49 -> 137 fps.
OBS plugin built and verified at each ABI change (PRs #509-#512, #517).

## 3b. Ceiling on the user's 1080p60 capture content

Fixed QP28 (`vk264-medium`, no ABR) on `obs_new_src.yuv`: **7646.8 kb/s,
VMAF 92.372** (slow preset: 7485.8 kb/s / 92.376). The baseline ABR at
21 Mb/s reaches VMAF 96.996. Therefore **VMAF >=95 at 8 Mb/s is impossible on
this clip with the current codec** — the ~4.6-point drop is inherent to the
toolset, not the controller. The controller can at best trade rate accuracy
for a smaller quality loss; 13 adaptive-floor variants confirmed this.

## 3b-extra: x264/NVENC rate-control study (2026-11-27)

Two literature studies are in limapedro/Vk264-CABAC-Lab:

otes/RC_X264_DEEP.md (exact 1-pass ABR formulas from
encoder/ratecontrol.c) and 
otes/RC_NVENC_DEEP.md (VBV/token-bucket,
feedforward complexity, 1-2 s windows). The key lesson: x264's integral is
QP-normalised (cplxr_sum += bits*qscale/blurred^0.4) and driven by
QP-independent complexity; our controller integrates raw bits and is
therefore unstable on bimodal capture.

Several host-side ports were prototyped from those formulas (faithful x264
integral, calibrated rate factor, duplicate pinning, token bucket, cumulative
mean-rate) and **all failed** when integrated: rates 13-60 Mb/s at 6000/8000
targets on the two capture clips. All prototypes were reverted; the parent
tree is clean and the opt-in QP-32 cap from PR #535 remains the shipped
behaviour. This is an honest open blocker: rate control needs a calibrated
QP-independent complexity signal at runtime, which our thumbnail SAD does
not provide on this content.

## 3c. Parity scope decision (lab `notes/PARITY_ROADMAP.md`)

The definitive x264-slow parity study is in the sibling lab repo
`limapedro/Vk264-CABAC-Lab`, `notes/PARITY_ROADMAP.md`. Its measured
conclusion:

- The 1080p60 gap is **structural**, not a parameter: on the user's brief
  capture, vk264 fixed QP40 = 8.55 Mb/s / VMAF **76.38** vs x264-slow
  **86.3** (~9.9 VMAF). On `obs_new_src.yuv`, vk264 fixed-QP ceiling
  92.37 @7.65 Mb/s vs x264-slow 94.76 @8 Mb/s.
- Realistic ceiling without a structural rewrite: **~93–94 game / ~76–80
  capture**. Stacking the best conformant ≤2 ms ideas gives only +0.4…+0.9
  VMAF, and x264 tool gains are non-additive.
- CABAC is user-excluded; B-frames need a dual-reference ABI + DPB reorder;
  frame-parallel N=8 gives 60–68 fps, N=16 at best 105–120 fps with ~3.8 GiB
  scratch and N-frame RC lag that breaks bitstream identity.
- Phases 0–2 (measurement hygiene, cheap conformant decisions, offline QP
  plan) fit the current 100 fps gate. Phase 3 (structural) requires an
  explicit decision to relax the speed gate or change hardware.

This is a **scope gate**, not a technical blocker we can tune away.

## 4. Open items at time of writing
Two sub-agents are still running and must be evaluated before items #1/#3
are finalised:
- `ses_de2d0752affe5g5VSsbM249e0J`: adaptive QP floor prototype.
- `ses_de2c9edcfffexLMoKYnhDpeaoA`: x264-veryslow exact tool ablation on the
  user's content.

Completed and already folded into the ranking:
- `ses_de2c9edcfffexLMoKYnhDpeaoA`: x264-veryslow exact tool ablation on the
  user's content (`obs_new_src.yuv`, 300f/1080p60, 6000k, VMAF v0.6.1):
  medium 93.426 @6155 kb/s -> veryslow 93.984 @5829 kb/s (+0.558). Removing
  one tool from veryslow costs: mode-RD/subme -0.863, trellis -0.650,
  CABAC -0.552, B-frames -0.411, 8x8dct -0.210, MB-tree -0.166, refs -0.147;
  disabling AQ GAINS +0.241. Individual gains are non-additive (+0.279 vs
  +0.558 actual). Only parallel-shader-transferable piece: coefficient-level
  trellis/QNS, bounded at +0.2-0.4 VMAF.
- `ses_de2ca16fdffeETOw8RAliZVe0T`: state-of-the-art codec math/tricks survey
  (notes at `...\stateoftheart\RESEARCH.md`): even stacking feasible ideas
  gives ~+1.5 VMAF (93.5–94), not 95; warns that Netflix VMAF v1 (June 2026)
  can move scores 1–3 points and that some published VMAF gains are
  sharpening/VIF exploits.
