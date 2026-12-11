# U15 — ratecontrol (encoder/ratecontrol.c)

Byte-exact port of the x264 rate-control core to a single-invocation Vulkan
compute shader, with a golden C-reference parity driver.

## Audit of the pre-existing shader

`x264-vulkan/vulkan/rate_control.comp` (1253 bytes, read-only) is **not** a
port of `encoder/ratecontrol.c` at all. It is a bespoke GOP-budget heuristic
for the vk264-style backend in `dct_parity.cpp` (~line 5058–5061, struct
`RateState{interQp,idrQp,bitDebt,budget,gop,fps,gopPosition,actualBits}`):

- allocates a per-GOP bit budget, spreads IDR surplus over inter frames,
  corrects with a `bitDebt` term, then steps QP by
  `clamp(round(k*log2(actual/aim)), -limit, limit)`.
- None of x264's machinery is present: no `cplxr_sum`/`wanted_bits_window`,
  no `qscale2bits`, no rceq model (`get_qscale`), no VBV buffer model
  (`buffer_fill_final[_min]`, `update_vbv_plan`, `vbv_pass1`), no
  `lmin/lmax/lstep` clipping, no `accum_p_qp`, no predictors
  (`predict_size`/`update_predictor`), no CRF rate-factor.
- It is built (`x264-vulkan/vulkan/CMakeLists.txt:182`) but has **no parity
  case** anywhere (grep: only the build rule and the `dct_parity.cpp`
  reference above). Its state is also not the x264 state, so it cannot be
  verified against upstream semantics; it is left untouched per campaign
  rules. This unit supersedes its *logic* for the x264 path; the integrator
  decides whether the vk264 backend keeps the heuristic.

## Ported scope (this unit: `ratecontrol.comp`)

Single invocation (`local_size_x=1`, one workgroup) owns the entire
sequential RC state and loops over all frames in order — matching x264's
serial semantics exactly (candidate/order/tie rules preserved).

Ported, with upstream line references (snapshot `x264-vulkan/encoder/ratecontrol.c`):

| Function | Lines | Notes |
|---|---|---|
| `qp2qscale` / `qscale2qp` | 203–210 | float-returning, as in C |
| `qscale2bits` | 216–223 | driver C ref only (2-pass/B-planned paths excluded on GPU, see gaps) |
| `predict_size` / `update_predictor` | 2109–2134 | float arithmetic, mirrored op-for-op incl. `var<10` early-out and coeff clipping |
| `accum_p_qp_update` | 1410–1420 | |
| `x264_ratecontrol_start` (core) | 1432–1538 | VBV plan, `buffer_rate` recompute, ABR estimate, CQP branch (incl. C int/int truncation for kept-as-ref B), `i_force_qp`, clip to `[qp_min,qp_max]` |
| `rate_estimate_qscale` 1-pass | 2545–2662 | short-term complexity (`short_term_cplxsum/count`), `get_qscale`, ABR overflow modulation, I-frame `accum_p_qp` rule, asymmetric `lstep` clipping, CRF first-frame rule |
| `rate_estimate_qscale` B branch | 2421–2476 | `q0/q1/dt0/dt1` interpolation, `ip/pb_offset`, `pred_b_from_p` planned size, MinCR clamp |
| `get_qscale` (non-mbtree) | 2003–2035 | `pow(blurred,1-qcompress)`, `tex+mv==0` fallback (no `last_rceq` update) |
| `clip_qscale` 1-pass | 2242–2263 | incl. `rate_factor_max_increment` lmax tightening |
| `vbv_pass1` no-lookahead | 2266–2397 | reactive branch + P-frame B-minigop space check; lookahead loop excluded by fixture (`i_lookahead=0`) |
| `update_vbv_plan` | 2217–2239 | single-thread form |
| `update_vbv` | 2137–2192 | exact int64 (see below), filler insertion, underflow clamp-to-zero, no-filler min-clamp |
| `x264_ratecontrol_end` (core) | 1915–1948 | `cplxr_sum`/`wanted_bits_window` with `cbr_decay`, B-frame `pred_b_from_p` update, filler accounting |
| `x264_ratecontrol_qp` | 1748–1752 | `clip((int)(qpm+0.5), qp_min, qp_max)` |

Initialisation (`x264_ratecontrol_new` subset + `x264_ratecontrol_init_reconfigurable`,
lines 638–741, 744–860) is **executed by the driver in C** (verbatim snippets)
and the resulting state words (config + mutable accumulators, double-single
encoded) are handed to the shader identically for both sides. The shader
does recompute `buffer_size_scaled = cpb_size_unscaled × i_time_scale`
(push `initScaled=1`) with its exact 32×32→64 multiplier and that product is
exercised by every VBV frame. Porting the whole `new()` initialiser into the
shader is *not* claimed (see gaps).

### Float-exactness analysis

`ratecontrol.c` is double-heavy (`cplxr_sum`, `last_rceq`, `accum_p_*`,
`lmin/lmax/lstep`, `buffer_fill`, `rate_factor_constant`, …) but many
intermediates are `float` (`qp2qscale`, `predict_size`, predictors,
`rate_estimate_qscale` return type). GLSL/Vulkan fp32 has no fp64 guarantee,
so the port uses:

- **Double-single (two-float) arithmetic** (~47-bit mantissa) for every
  C-`double` quantity: Dekker-split multiply, two-sum add, 3-term quotient
  division, `ds_from_int` exact splitting.
- **DS transcendentals**: `ds_log` via mantissa decomposition + atanh series
  (t≤1/3, 21 odd terms) + `k·ln2` (ln2 hi/lo split); `ds_exp` via argument
  reduction by `k·ln2` + Taylor series + exact power-of-two scaling;
  `ds_pow(x,y)=exp(y·log x)`; `ds_sqrt` via `exp(½log x)`.
- **Plain float** where C is float (`predictor_t`, `predict_size`,
  `update_predictor`, `qp2qscale_f`/`qscale2qp_f` results are rounded to
  float exactly as the C signatures dictate; the *arguments* are converted
  DS→float the same way C converts double→float).
- **Exact integer** where C is integer: `update_vbv` buffer arithmetic is
  int64 in C → emulated with 32-bit hi/lo limbs in GLSL (add/sub,
  32×32→64 unsigned multiply, base-256 divmod by `time_scale*8` for the
  filler count, signed hi-limb compares). Bits/refill/underflow/overflow/
  filler are therefore bit-exact by construction, not approximately.

**What is exact:** all integer outputs every frame — per-frame QP
(`x264_ratecontrol_qp`), `buffer_fill_final`, `buffer_fill_final_min`
(scaled bits), filler bytes. Fixture result: **2630 frames, 10 scenarios,
0 integer mismatches** (see below).

**What diverges (measured, max over all 2630 frames, driver output):**

```
qpm_abs=0.000517368  qp_novbv_abs=0.000517368  qscale_rel=5.97588e-05
cplxr_rel=1.52852e-06  wanted_rel=2.37756e-06
```

i.e. the float QP path agrees to ~5×10⁻⁴ QP worst-case (dominated by
float-`powf`/`log2f` rounding differences in `qp2qscale`/`qscale2qp` and
float predictor contraction, which no fp32 shader can reproduce bit-for-bit
against libm), qscale to ~6×10⁻⁵ relative, and the long double-single
accumulators (`cplxr_sum`, `wanted_bits_window`) to ~10⁻⁶ relative after
260–300 frames. No frame crossed a `.5` rounding boundary in these
fixtures, so integer QP stayed exact; that is an empirical property of the
fixtures, **not** a proof for all inputs — a future fixture landing within
~5×10⁻⁴ QP of a half-integer boundary will QP-flip. Bit-exact float
replication of libm `powf/log2f/pow` on GPU fp32 is not achievable; the
driver reports the divergence honestly instead of faking parity, per the
unit brief. The driver exits non-zero iff an *integer* output differs.

## Buffer layout

All bindings are `uint32` word arrays via `byteexact::Gpu`
(`vector<vector<uint32_t>>`, bindings 0..7; unused → dummy).

- **Binding 0 — state (160 words).** Config words 0–63 (`b_abr`, `b_vbv`,
  `b_vbv_min_rate`, method, qp limits/step, `nmb`, `qp_constant[P/B/I]`,
  factors, DS pairs for `ip/pb_offset`, `fps`, `bitrate`, `rate_tolerance`,
  `qcompress`, `cbr_decay`, `buffer_size`, `vbv_max_rate`, `buffer_rate`,
  `rate_factor_constant`, `lmin/lmax[3]`, `lstep`, `time_scale`,
  `num_units_in_tick`, raw VBV bitrate/size, filler/annexb/avcintra flags,
  VBV kbit params, `abr_init_qp`, …) and mutable state 64–128 (DS
  `cplxr_sum` 64, `wanted_bits_window` 66, `last_rceq` 68,
  `short_term_*` 70/72, `last_qscale` 74, `last_qscale_for[3]` 76–81,
  `accum_p_qp/norm` 82/84, ints 86–89, `qp_novbv/qpm/qpa_rc` floats
  90–92, DS `buffer_fill` 93, `frame_size_planned` 95,
  `frame_size_maximum` 97, int64 `filler_bits_sum` 99,
  `stat_bytes` 101, `buffer_fill_final` 103, `buffer_fill_final_min` 105,
  `buffer_size_scaled` 107, predictors 109–128). DS = pair of float-bit
  words `(hi, lo)`, `hi=(float)d`, `lo=(float)(d-hi)`.
- **Binding 1 — frames (stride 48/frame).** `pict_type, satd, bits,
  cpb_duration, f_duration(float), frame_size_maximum(DS), overhead,
  force_qp, i_bframes, b_q0, b_q1, b_dt0, b_dt1, b_flags` (bits:
  1/2 ref-is-I, 4/8 ref-is-BREF, 16 kept-as-ref, 32 last-minigop-B),
  `ref_satd`, `planned_cpb_duration[16]` (words 16–31).
- **Binding 2 — outputs (stride 20/frame).** `qp_int, qpm, qp_novbv,
  qscale_ret` (floats), `buffer_fill_final` (lo,hi), `buffer_fill_final_min`
  (lo,hi), `filler`, DS `cplxr_sum`, DS `last_rceq`, DS `buffer_fill`,
  DS `frame_size_planned`, DS `wanted_bits_window`, `qpa_rc`.
- **Push constants:** `{nFrames, initScaled}`.

`frame_size_maximum` is a per-frame fixture *input* (both sides consume the
same DS value): the driver computes the `x264_ratecontrol_start` MinCR
formula (lines 1470–1491, `level<60` constants, fixture `mbps/mincr`) in C.
`satd` stands in for `x264_rc_analyse_slice()` and `bits` is the scripted
actual frame size — actual encoding is outside this unit, exactly as the
brief specifies ("bits arrays, complexities").

## Fixtures & results

10 scenarios × 240–300 frames = **2630 frames ≥ 240**, deterministic LCG:

| scenario | path | frames | notable coverage (C-ref counters) |
|---|---|---|---|
| ABR-steady-novbv | ABR | 260 | qp=0 clamp ×96, satd=0 ×2 |
| ABR-VBV-steady | ABR+VBV | 300 | overflow+filler ×288 |
| CRF-VBV-clamps | CRF+VBV, qp∈[10,40], RF-max-inc | 260 | overflow ×253 |
| CQP-mixed-force | CQP, forced QP, kept-B | 240 | odd-sum int/int B-QP (2nd CQP scen.) |
| ABR-VBV-edges-nofiller | tiny VBV, spikes/zeros | 260 | **underflow ×8**, overflow-clamp ×221, qp 0 ×29 / 51 ×4 |
| ABR-VBV-filler-overflow | tiny satd stretches | 260 | filler ×259 |
| ABR-VBV-Bheavy | PBBP…, minigop predictor | 300 | filler ×296 |
| CRF-qcompress1-novbv | CRF, `qcompress=1` | 250 | first-frame CRF branch skipped |
| ABR-VBV-minrate | `b_vbv_min_rate=1` | 260 | filler ×250 |
| CQP-VBV-forced0-51 | CQP qp=0 + VBV | 240 | qp=0 ×140 |

Run (2026-12-11, this machine): shader compiles clean with
`glslc --target-env=vulkan1.1 -O`; driver prints
`TOTAL frames=2630 scenarios=10 integer_mismatches=0` + float divergence
above and `PASS`, exit 0. (First run without the Blender DLL dir died
`0xC0000135`; re-run with it prepended to PATH passed — transient env issue
only, per campaign rule 5.)

## Build & run

```powershell
cmake -S byteexact/ratecontrol -B "$env:TEMP\bx-ratecontrol"
cmake --build "$env:TEMP\bx-ratecontrol" --config Release
$env:PATH="C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;"+$env:PATH
& "$env:TEMP\bx-ratecontrol\Release\ratecontrol_parity.exe" "$env:TEMP\bx-ratecontrol\ratecontrol.spv"
```

## Integration snippet (for the integrator)

```cmake
# x264-vulkan/vulkan/CMakeLists.txt stages list (or byteexact/CMakeLists.txt)
set(ratecontrol "${CMAKE_CURRENT_BINARY_DIR}/ratecontrol.spv")
add_custom_command(OUTPUT "${ratecontrol}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/ratecontrol.comp" -o "${ratecontrol}"
    DEPENDS ratecontrol.comp VERBATIM)
list(APPEND shaders "${ratecontrol}")
```
Plus a dispatch/`verifyRateControl` case in `dct_parity.cpp` feeding the
same 3-binding layout (state/frames/out) with one workgroup. The existing
`rate_control.comp`/`rate_control.spv` name is kept distinct
(`ratecontrol.spv`) to avoid colliding with the vk264 heuristic until the
integrator retires it.

## Gaps (explicitly not ported)

- **2-pass**: `init_pass2`, `vbv_pass2`, `find/fix_underflow`,
  `count_expected_bits`, the `b_2pass` branches of `rate_estimate_qscale`,
  `get_diff_limited_q`, `clip_qscale`'s logistic branch, `qscale2bits` on
  GPU. (C ref in driver keeps `qscale2bits` verbatim for reference.)
- **Threads**: `i_thread_frames>1` paths in `update_vbv_plan`/
  `rate_estimate_qscale`, `x264_threads_*_ratecontrol`,
  `x264_thread_sync_ratecontrol`, sliced-thread row RC.
- **Lookahead VBV** (`i_lookahead>0` loop in `vbv_pass1`) — fixtures pin it 0;
  the reactive branch is ported.
- **Row MB RC** (`x264_ratecontrol_mb`, `predict_row_size*`): fixtures run
  constant qpm per frame, so `qpa_rc = qpm·nmb/nmb`; the C ref does the same
  (documented simplification in the driver). With row RC on, qpm would be
  row-varying and this unit's QP would diverge from a row-RC reference.
- **AQ / MB-tree** (`x264_adaptive_quant_frame`, mbtree read/rescale),
  `x264_ratecontrol_mb_qp`, zones (`get_zone`, force-qp/bitrate-factor zones
  in start/estimate), NAL-HRD timing (`x264_hrd_fullness`, SEI arrival-time
  math in `_end`), stat-file I/O, `x264_ratecontrol_summary/delete`.
- **Shader-side `x264_ratecontrol_new`** initialiser (driver-side C init is
  shared bit-identical state; only `buffer_size_scaled` is recomputed in
  shader). The transcendentals inside init (`pow(7e5,qcompress)` etc.) are
  therefore not parity-tested as shader code — they are tested indirectly
  via the DS values they produce in state words 64+.
- **Float bit-exactness** vs libm `pow/powf/log/log2f/sqrt` (see analysis):
  integer outputs exact on all fixtures; float paths carry the measured
  residue. A pathological input within ~5×10⁻⁴ QP of a half-integer can
  flip the integer QP — inherent to fp32 GPU arithmetic, documented rather
  than hidden.
