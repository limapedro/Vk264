# U12 set-sei — SEI writing + scaling-list generation (byte-exact)

Unit dir for the gaps in `x264-vulkan/encoder/set.c` and
`x264-vulkan/common/set.c` that `x264-vulkan/vulkan/parameters.comp`
does not already cover. Standalone: own CMake project, own parity
driver, one sequential compute invocation per case.

## Audit vs existing shaders

`x264-vulkan/vulkan/INVENTORY.md` (line 53) marks `encoder/set.c`
`scaling_list_write`, `x264_sps_write`, `x264_pps_write` byte-exact via
`parameters.comp` + `bit_writer.glsl`. Verified by reading
`parameters.comp`: it ports SPS/PPS writing (incl. crop shifts, VUI,
HRD block, SAR table) and `scaling_list_write` (def-list/JVT/run-length
logic, with `parent = list-2` for chroma lists, equivalent to the C
expression). It does **not** port:

- any SEI writer (`x264_sei_write` and all payload builders) — the
  whole `x264_sei_*_write` family plus `x264_filler_write`;
- scaling-list *generation*: `x264_sps_init_scaling_list` (FLAT/JVT/
  CUSTOM preset selection, `transpose()`, zero-entry → JVT fallback)
  and the JM-file parser `cqm_parse_jmlist` / `x264_cqm_parse_file`
  in `common/set.c` (`x264_scaling_list_parse` does not exist under
  that name in this snapshot);
- the *inputs* to the SPS/PPS writers: crop-rectangle derivation
  (`x264_sps_init_reconfigurable`), the scalar SPS/VUI derivations in
  `x264_sps_init` (profile/level selection itself stays host-side:
  it is pure config logic whose outputs `parameters.comp` already
  consumes as SPS fields);
- `x264_validate_levels`;
- `x264_cqm_init` quantisation-matrix generation (dequant/quant/
  unquant/bias tables from the scaling lists) in `common/set.c`.

`decoded_picture_hash` does not exist in this snapshot (no such SEI
type in `common/base.h`, no writer in `encoder/set.c`) — nothing to
port. `x264.sei` user payloads (`x264_sei_payload_t`, API-level) enter
through `x264_sei_write` in `encoder/encoder.c:3706` and are covered
by the generic mode below.

## What is ported (`set_sei.comp`, modes via push constant)

Single invocation (`local_size_x = 1`); all functions are sequential
bit-writer/integer routines. Bit-writer pattern copied from
`bit_writer.glsl` into `set_sei_bitwriter.glsl`, generalised to two
byte sinks (private scratch = builder `tmp_buf`, storage buffer =
outer writer) because every builder in `encoder/set.c` writes an
inner `bs_t q` then calls `x264_sei_write` on the outer writer.

| mode | upstream function(s) | notes |
|---|---|---|
| 0 | `x264_sei_write` | generic: payload type/size 255-runs, payload bytes, RBSP trailing; `startByte` exercises `bs_realign` after a flushed prefix |
| 1 | `x264_sei_recovery_point_write` | SEI type 6 |
| 2 | `x264_sei_buffering_period_write` | SEI type 0 |
| 3 | `x264_sei_pic_timing_write` | SEI type 1; `num_clock_ts[]` table copied; pic_struct 0..9 incl. the `-1` wrap |
| 4 | `x264_sei_frame_packing_write` | SEI type 45 |
| 5 | `x264_sei_mastering_display_write` | SEI type 137 |
| 6 | `x264_sei_content_light_level_write` | SEI type 144 |
| 7 | `x264_sei_alternative_transfer_write` | SEI type 147 |
| 8 | `x264_filler_write` | incl. filler=0 (trailing+flush only) |
| 9 | `x264_sei_dec_ref_pic_marking_write` | SEI type 7, mmco list |
| 10 | `x264_sei_avcintra_umid_write` | fixed 497-byte payload |
| 11 | `x264_sei_avcintra_vanc_write` | returns −1 for len<0 or >6000 (`ostat[0]`) |
| 12 | `x264_sei_version_write` payload construction | uuid + prefix + opts + NUL, `strlen+1`; NULL opts → −1. `x264_param2string()` output and the `sprintf` prefix (X264_BUILD/VERSION/GPL are configure-generated) are fixture inputs — see gaps |
| 13 | `x264_sps_init_scaling_list` (+ `transpose`) | FLAT/JVT/CUSTOM; output 8 lists × 64 words (zero-padded past len) |
| 14 | `cqm_parse_jmlist` + `x264_cqm_parse_file` | comment stripping, U/V suffix, first-coef-0 → JVT, bad/short coef errors; `ostat[0]` = aggregate `b_error`, per-list rets in `ostat[1..8]`; lists sentinel-init 0xEE so partial writes on error paths compare exactly |
| 15 | `scaling_list_write` | standalone re-verification of the `parameters.comp` logic (end-to-end: generation → write). Fixture flushes after the call; production code must not (caller continues the SPS/PPS) |
| 16 | `x264_sps_init_reconfigurable` | crop rect + `b_crop` + aspect-ratio presence |
| 17 | scalar derivations of `x264_sps_init` (lines 147–242) | reorder/max_dec/num_ref (incl. keyint=1 zeroing, pyramid-strict subtraction), log2 frame-num/POC, overscan/vidformat/fullrange/colour clamps + defaults, signal-type/chroma-loc/timing, bitstream-restriction + log2 MV lengths (integer `findMSB` ≡ `(int)log2f`) |
| 18 | `x264_validate_levels` | level table copied from `common/tables.c`; unknown level idc falls through to the zero terminator row, as in C |
| 19 | `x264_cqm_init` MF tables | dequant4/8, quant4/8 (uint16-truncated, bias from pre-truncation `j`), unquant4/8 (uint64), bias/bias0 for all QP 0..51; `ostat[0..2]` = max_qp_err/max_chroma_qp_err/min_qp_err. Excludes `nr_offset_emergency` and the QP-range adjustment tail — see gaps |

Output convention: `ostat[0]` = return code where applicable,
`ostat[1]` = final outer-writer byte position (bitstream modes).

## Parity driver (`set_sei_parity.cpp`)

C references copied from `encoder/set.c`, `common/set.c`,
`common/bitstream.h` (WORD_SIZE==8 path; `x264_ue_size_tab` lifted
verbatim into `ue_tab.inc`), `common/tables.c`,
`common/macroblock.h`, with minimal stubs. Documented adaptations:

- `CHROMA444` compile-time macro → runtime flag in the parse-file copy.
- `x264_sei_version_write`: `x264_param2string()` + `sprintf` prefix
  are fixture inputs; payload construction copied verbatim.
- `x264_validate_levels`, SPS scalar derivations, `x264_cqm_init`:
  copied statements over flat locals/arrays (full-layout output).
- Buffers are 4-aligned (`ALIGNED_4` upstream); the WORD_SIZE==8
  `bs_write` flush is written via its big-endian-branch formula
  `cur_bits >> (32 - i_left)`, which is what upstream's
  `endian_fix64(cur_bits << i_left)` truncated-to-32-bits store
  computes on little-endian (verified against the debug case).

Fixtures compare the **entire** output buffer (including untouched
slots and, for realign cases, the flushed prefix bytes) plus status
words. Counts (723 total, all passing):

| mode | cases | coverage |
|---|---|---|
| 0 generic SEI | 170 | 16 types × 10 sizes grid (141 after skip rule) + 9 prefix/realign + 20 random fuzz |
| 1 recovery | 8 | cnt 0..2^20 |
| 2 buffering | 8 | HRD on/off, delay len 0/5/16/32, −1 delay |
| 3 pic_timing | 21 | pic_struct 0..9 × HRD, empty payload |
| 4 frame_packing | 16 | packing 0..7 × frame parity |
| 5 mastering | 6 | zero/max/random |
| 6 content light | 4 | zero/max/mixed |
| 7 alt transfer | 7 | 0,1,4,8,13,255,−1 |
| 8 filler | 12 | 0..1000 × prefix on/off |
| 9 dec_ref marking | 6 | frame/field × 0/1/3 mmco |
| 10 umid | 3 | prefix variants |
| 11 vanc | 10 | len −1,0,1,19,20,21,100,497,6000,6001 |
| 12 version | 5 | incl. empty/long opts, NULL opts |
| 13 scaling init | 6 | FLAT/JVT/CUSTOM random/zero-fallback/all-zero/255 |
| 14 JM parse | 16 | full 444/420, empty, first-0→JVT, bad 0/256/300, 255 ok, short+next-INT, short-EOF, U/V suffix, comment+negative, whitespace, truncated 8×8 |
| 15 scaling write | 48 | idx 0..7 × {jvt, flat, random, chroma=luma, const-tail, high} |
| 16 crop reconfig | 14 | random dims/crops/SAR incl. ≤0 |
| 17 SPS scalars | 212 | directed pyramid/keyint grid + 200 random |
| 18 validate levels | 141 | every level idc + 7 directed + 120 random |
| 19 CQM MF | 10 | flat/jvt/random/ones/255 × chroma 400/420/422/444 × transform on/off, deadzones 0..32 |

## Build / run

```bat
cmake -S byteexact/set-sei -B %TEMP%\bx-set-sei -G "Visual Studio 18 2026" -A x64
cmake --build %TEMP%\bx-set-sei --config Release
rem if the exe dies with 0xC0000135, prepend the Blender shared dir:
set PATH=C:\Program Files\Blender Foundation\Blender 5.0\blender.shared;%PATH%
%TEMP%\bx-set-sei\Release\set_sei_parity.exe %TEMP%\bx-set-sei\set_sei.spv
rem -> set_sei_parity: 723/723 cases passed   (exit 0)
```

Verified on this machine (VS 2026 generator; VS 2022 is not installed
here). Shader compiles clean under `glslc --target-env=vulkan1.1 -O`.

## Integration snippet (integrator)

Graduation mirrors `parameters`: add `set_sei` to the stage list in
`x264-vulkan/vulkan/CMakeLists.txt` (`set_sei.comp` +
`set_sei_bitwriter.glsl`), then a `verifySetSei` case in
`dct_parity.cpp` dispatching modes 0–19 with the layouts above.
In production the builders must run against the *shared* outer
`bs_t` reservation: they append to whatever byte position the
encoder's output writer is at (`startByte` + preloaded flushed
prefix), which is exactly the realign path fixtures exercise.
Mode 15 must not flush in production (SPS/PPS writing continues).

## Gaps / not ported

- `x264_param2string()` (in `encoder/encoder.c`) and the version-SEI
  `sprintf` format (configure-generated `X264_VERSION`, `HAVE_GPL`):
  mode 12 takes their combined output as input. Port when the
  encoder.c unit lands, or keep host-side (it is pure string code).
- `x264_sps_init` profile/level/constraint-set selection and the HRD
 rate-control initialisation (`x264_ratecontrol_init_reconfigurable`):
  config logic owned by other units; mode 17 covers the scalar
  derivations and takes profile/constraint_set3 as inputs.
- `x264_cqm_init` tail: `nr_offset_emergency` (uses `double pow()` —
  GLSL float `pow` is not proven bit-identical to C `double pow`)
  and the QP-range adjustment (needs `chroma_qp_table`, profile,
  CABAC/lossless state). Mode 19 outputs the three error trackers
  the adjustment consumes, so the tail can be added host-side or in
  a follow-up mode without changing the MF tables.
- `x264_cqm_delete`: pointer bookkeeping only, no data output.
- `x264_cqm_parse_file` file I/O (`x264_slurp_file`): host-side; the
  buffer parser (mode 14) is the ported part. Note the C parser's
  `sscanf("%d")` overflow behaviour for >10-digit coefficients is
  implementation-defined; the shader accumulates mod 2^32 (normal
  fixtures ≤3 digits unaffected). Fixtures avoid overflow inputs.
- AVC-Intra UMID/VANC in C `memcpy` 16+4 bytes unconditionally into
  the payload buffer (relies on caller len ≥ 20 for cleanliness);
  the shader replicates the copies into its 8192-byte scratch, so
  len<20 fixtures still match the emitted payload bytes byte-exactly.
