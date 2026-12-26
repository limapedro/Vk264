# rd-pixels — CPU real-pixel P16 and intra RD producer/oracle

This directory is a new, standalone CPU-only milestone for the vendored
**x264-vulkan c24e06c2 / core 164** snapshot (`UPSTREAM-REVISION`
`c24e06c2e184345ceb33eb20a15d1024d9fd3497`).  It does not edit the encoder,
shaders, existing byteexact units, or any GPU state, and it starts no Vulkan or
GPU job.

It is a constrained real-pixel oracle, **not** a claim of complete x264 `fast`
preset parity.

## Verified profile

The first oracle is pinned to the following profile:

| Item | Pinned behavior |
| --- | --- |
| Pixel format | 8-bit, progressive 4:2:0 |
| Candidate | one whole `P_L0` / `D_16x16` macroblock |
| References | one to three ordered L0 references; selected by `reference` |
| MV | quarter-pel luma MV; `mvp` is used for MVD syntax |
| QP | fixed luma QP 0..51; standard 4:2:0 chroma QP mapping, offset zero |
| Transform | 4x4 only; no 8x8 transform |
| Quantizer | flat scaling lists (16), x264 default deadzone values |
| Trellis | disabled (the subme=6 non-trellis path) |
| DCT decimation | enabled, including luma and chroma decimation paths |
| Weighted prediction | disabled |
| Psy | disabled with `--no-psy`; chroma lambda2 offset is 256 |
| Deblock RDO | disabled; no deblocking is performed |
| Entropy | CAVLC and CABAC, CABAC init model 0 / 460 contexts |

The scalar algorithms are translated from the vendored C paths in
`x264-vulkan/common/mc.c`, `common/dct.c`, `common/quant.c`, `common/set.c`,
`encoder/macroblock.c`, and `encoder/rdo.c`.  The existing
`byteexact/rd-cost` entropy writer and `rd_cost_mb_from_ssd` adapter are compiled
read-only and used for the final syntax/RD connection.  The full vendored
`x264_t` macroblock encoder is not compiled into this small standalone unit.

### Psy and deblock distinctions (important)

* In this snapshot, `--psy-rd 0:0` changes `f_psy_rd` but **does not clear
  `analyse.b_psy`**.  `mb_analyse_init_qp` in `encoder/analyse.c` still selects
  `x264_chroma_lambda2_offset_tab` when `b_psy` is one, even if `i_psy_rd` is
  zero at subme=6.  Therefore `--psy-rd 0:0` is **not** equivalent to this
  oracle's `--no-psy` profile.  Supporting that other profile requires
  implementing the table/index calculation explicitly; it is not silently
  assumed here.
* `encoder/analyse.c` sets `b_deblock_rdo` only for subme>=9 (and when deblocking
  is not disabled).  Subme=6 therefore has `b_deblock_rdo=0`; `encoder/rdo.c`
  would not call deblocking on this path.  This unit performs no deblocking and
  computes SSD directly from the reconstructed planes.

## Data flow

For one input candidate, `produce_p16_rd` performs:

1. Validate unpadded 16x16 Y and 8x8 U/V source planes and one to three explicit
   reference planes.
2. Motion compensate the selected reference:
   * the snapshot's six-tap half-pel filters, `hpel_ref0/1` selection, and
     quarter-pel averaging for luma;
   * the 4:2:0 1/8-chroma-pel bilinear path for U and V.
3. Form source-minus-prediction residuals and the 4x4 DCT in x264's
   8x8-group-major luma block order.
4. Quantize with the flat-CQM/deadzone tables, scan quantized coefficients for
   entropy, dequantize the natural-order blocks, and inverse transform/add them
   to the prediction with 8-bit clipping.
5. Apply the pinned non-trellis DCT-decimation and chroma DC-only/early-
   termination logic.  The canonical `MbState` contains scan-order coefficients,
   CBP, and the 0/1 NNZ cache values used by CABAC.  `P16Input::initial_nnz`
   optionally supplies the surrounding cache in `cache_index(scan8)` layout;\r
   the current MB's entries are cleared before encoding.  Use `0x80` for\r
   unavailable x264 neighbours when reproducing a real frame's entropy contexts.\r
6. Measure SSD from the actual source and reconstructed planes.  With the
   pinned no-psy offset 256, the chroma contribution is exactly
   `((U_SSD + V_SSD) * 256 + 128) >> 8`, i.e. the unweighted sum for integer
   SSD inputs.
7. Observe CAVLC and CABAC on independent `MbState` copies, then call
   `rd_cost_mb_from_ssd` for the requested mode with `lambda2_for_qp(QP)`.

For a non-first macroblock, `P16Input::initial_mb` can supply the complete
surrounding `MbState` (neighbour NNZ/ref/MVD caches, CBP and QP history), and
`P16Input::initial_cabac` can supply the CABAC context captured before the RD
size calculation.  Current source, reference, MV, and QP still come from the
scalar candidate fields.  If these optionals are absent, the original
first-MB defaults and `initial_nnz` behavior are unchanged.

A canonical core-164 frame-1/MB-1 replay was checked with this interface using
the CABAC-specific decoded reference and captured history.  It matched SSD
`197/166/166/529`, CBP `0/2`, CABAC fixed-point bits `37649`, bit cost `1334`,
and RD cost `1863`.  The same generalized replay also matched frame-1/MB-2
CAVLC (`SSD 223/133/133/489`, `247` raw bits, RD `2729`) and CABAC
(`SSD 265/133/133/531`, fixed-point bits `37912`, RD `1874`).  Frame-2 refs=2
replays matched MB 0 (CAVLC `1066`/`531`/`5882`, CABAC `1066`/`136768`/`5912`)
and MB 1 (CAVLC `359`/`210`/`2264`, CABAC `396`/`38704`/`1767`), where each
triplet is total SSD/raw entropy bits/RD cost and the reference list was
`[frame 1, frame 0]`.  These are single-MB oracle results, not full-stream or
`fast`-preset parity; replay artifacts remain under ignored
`build/parity/rd-oracle-output/`.

A medium-oriented refs=3 checkpoint also matched canonical core-164 replays.
Frame 3/MB 0 used reference list `[frame 2, frame 1, frame 0]` and matched SSD
`1027`, CAVLC `235` raw bits/RD `3159`, and CABAC `56985` f8 bits/RD `3046`.
For a nonzero third-reference index, frame 3/MB 53 matched CAVLC at QP 20
(SSD `682`, `640` raw bits, bit cost `3655`, RD `4337`) and CABAC at QP 22
(SSD `827`, `124495` f8 bits, bit cost `4411`, RD `5238`), both with `ref=2`
and `fref=3`.  These remain single-MB producer/oracle checkpoints, not
full-stream or medium-preset parity; artifacts are under ignored
`build/parity/medium-profile/`.

The result contains prediction and reconstructed planes, the canonical
`MbState`, CBP/NNZ diagnostics, per-plane and total SSD, both entropy
observations, and the selected `RdCostResult`.

### Strict MB 1 intra replay

`intra_mb1_replay_test.cpp` is a self-contained regression for frame 0/MB 1 of
the 194x130 six-frame fixture.  Its embedded source, prediction, NNZ/history,
and CABAC state come from instrumented core-164 runs whose streams matched the
clean references (CAVLC SHA-256 `9513379c...`, CABAC SHA-256 `89ea4140...`).
The replay checks both entropy modes and both intra candidates:

| Mode | Candidate | SSD | CBP | RD bit cost | RD cost |
| --- | --- | ---: | ---: | ---: | ---: |
| CAVLC | I16x16 | 177 | 15/2 | 3361 | 3538 |
| CAVLC | I4x4 | 280 | 15/2 | 3288 | 3568 |
| CABAC | I16x16 | 177 | 15/2 | 2441 | 2618 |
| CABAC | I4x4 | 280 | 15/2 | 2218 | 2498 |

The I4 chroma input is captured immediately before `x264_mb_encode_chroma`.
The earlier pre-RD debug buffer can contain the preceding I16 reconstruction;
using it would incorrectly zero the I4 chroma residual.  This is a component
replay only, not production or full-medium parity.

### P-skip probe

`probe_p16_skip(input, skip_mv)` is the standalone scalar counterpart of
`x264_macroblock_probe_skip` for one non-bidirectional 8-bit 4:2:0 P16
candidate.  It always uses reference zero and the supplied, already-clipped
skip MV; it does not perform the surrounding ME cost test or mutate encoder
state.  The result retains the luma decimation score, per-plane chroma SSD,
DC-nonzero/early-exit diagnostics, and AC decimation scores in addition to the
final `skip` decision.  This makes threshold and early-rejection behavior
testable without claiming full macroblock analysis.

A real-pixel replay against the canonical core-164 static-frame stream also
passed at frame 1/MB 53, QP 22, skip MV `(0,0)`: `skip=true`, luma score `0`,
chroma SSD `72/72`, and no DC or AC rejection.  The decoded reference and
source were read from the generated artifacts under ignored
`build/parity/fast-subme7/`; this is a probe checkpoint, not full-stream
parity.

### Plane and border contract

`rd_pixels::Plane` stores a visible image plus an explicitly allocated border.
`at(x,y)` uses visible coordinates; negative coordinates address the border.
The border is caller-owned and is bounds-checked.  `make_edge_replicated` is a
convenience for constructing test/reference input; it is not a claim to reproduce
all x264 frame-border expansion cases.  A reference must contain every sample
needed by its MV and filters, otherwise an exception is thrown rather than
inventing pixels.

## Files

* `rd_pixels.hpp` — public plane, reference, prediction, profile, and producer
  API.
* `rd_pixels.cpp` — scalar MC, transform/quantization/reconstruction, CBP/NNZ,
  SSD, and rd-cost connection.
* `rd_pixels_internal.hpp` — test-only entry points for side-by-side primitive
  oracle checks.
* `c_oracle.h`, `c_oracle.c` — independent C11 scalar oracle for MC, DCT/IDCT,
  scan, quantization, dequantization, and decimation scoring.
* `c_oracle_main.c` — standalone deterministic, self-checking C-oracle golden printer.
* `rd_pixels_test.cpp` — deterministic primitive, golden, branch, profile, and
  boundary tests.
* `intra_mb1_replay_test.cpp` — strict later-MB CAVLC/CABAC intra replay.
* `intra_mb1_fixture.hpp` — shared captured MB 1 planes and entropy history.
* `CMakeLists.txt` — standalone C/C++ build; no Vulkan dependency.
* `.gitignore` — keeps `.build/` and compiler artifacts out of version control.

`byteexact/CMakeLists.txt` and all other existing build files are intentionally
unchanged; this unit remains standalone until the integrator reviews it.

## Build and test (CPU only)

From the repository root, with CMake:

```sh
cmake -S byteexact/rd-pixels -B byteexact/rd-pixels/.build/cmake
cmake --build byteexact/rd-pixels/.build/cmake --config Release --parallel
ctest --test-dir byteexact/rd-pixels/.build/cmake -C Release --output-on-failure
```

With the LLVM tools used for this worktree, a direct compiler build is also
sufficient (all outputs stay in the ignored `.build/` directory):

```sh
mkdir -p byteexact/rd-pixels/.build
CLANG='/c/Program Files/LLVM/bin/clang.exe'
CLANGXX='/c/Program Files/LLVM/bin/clang++.exe'
"$CLANG" -std=c11 -O2 -Wall -Wextra -Wpedantic \
  -I byteexact/rd-pixels -c byteexact/rd-pixels/c_oracle.c \
  -o byteexact/rd-pixels/.build/c_oracle.o
"$CLANGXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic \
  -I byteexact/rd-pixels -I byteexact/rd-cost \
  byteexact/rd-pixels/rd_pixels.cpp byteexact/rd-cost/rd_cost.cpp \
  byteexact/rd-pixels/rd_pixels_test.cpp \
  byteexact/rd-pixels/.build/c_oracle.o \
  -o byteexact/rd-pixels/.build/rd_pixels_test.exe
byteexact/rd-pixels/.build/rd_pixels_test.exe
```

The standalone C oracle can be built and run separately:

```sh
CLANG='/c/Program Files/LLVM/bin/clang.exe'
"$CLANG" -std=c11 -O2 -Wall -Wextra -Wpedantic \
  -I byteexact/rd-pixels byteexact/rd-pixels/c_oracle.c \
  byteexact/rd-pixels/c_oracle_main.c \
  -o byteexact/rd-pixels/.build/c_oracle.exe
byteexact/rd-pixels/.build/c_oracle.exe
```

A normal C11/C++17 compiler installation can be substituted for the LLVM paths.

## Exact verification performed

The direct GCC and MSVC/CMake builds produced:

```text
rd_pixels_cpu: PASS checks=914 failures=0 groups=9
```

CTest result:

```text
2/2 tests passed, 0 tests failed
```

The second test is the standalone C-oracle smoke executable.  Its deterministic
output in both builds was:

```text
rd_pixels_c_oracle: block_hash=0c54fb85 mc_hash=4fbea55d
```

A separate instrumented copy of the pinned core-164 source also verified one
real frame-1 MB-0 P16 candidate (MV `(-12,4)`, MVP `(0,0)`, QP 22, one ref).
With the decoded reference border and unavailable-neighbour NNZ markers
supplied explicitly, the producer matched the canonical SSD and both entropy
paths: luma/chroma/total SSD `500/398/898`, CAVLC `518` raw bits and RD `5596`,
and CABAC `131275` f8 bits and RD `5549`.

The direct GCC build emitted one pre-existing aggressive-loop-optimization
warning in `byteexact/rd-cost/rd_cost.cpp`.  The MSVC build emitted only the two
pre-existing C4458 member-hiding warnings in that file; it was not modified.

Coverage includes:

* 96 C-vs-C++ primitive cases (six residual patterns, eight QPs, luma/chroma
  quantizer categories), comparing DCT, IDCT, scan, quantization,
  dequantization, nonzero status, and decimation score.
* 28 C-vs-C++ MC cases covering positive, negative, aligned, half-pel, and
  quarter-pel MVs for luma and chroma.
* Whole-macroblock golden values, including exact plane/coefficient/entropy
  hashes, CAVLC RBSP bytes, CABAC state hashes, SSD, and RD rounding.
* Zero-residual, early chroma DC-only, QP 0/51, luma-decimation, one/two/three
  reference, deterministic-repeat, profile, invalid-input, explicit
  initial-NNZ/unavailable-neighbour, P-skip probe threshold/early-exit, and
  canonical MB 0 I16/I4 intra-RD checks.

Representative golden case (the same fixture is in `rd_pixels_test.cpp`):
patterned source, two references, selected reference 1, MV `(5,-3)`, MVP
`(1,1)`, QP 26:

```text
CBP luma/chroma = 15/2
SSD Y/U/V/total = 8056/1661/2087/11804
CAVLC bits = 2226; CABAC f8 bits = 612808
RD cost CAVLC/CABAC = 62680/66515
reconstruction hashes Y/U/V = 18e4394f/73c4f5bc/d4506cb8
```

The zero-residual case has SSD 0, CAVLC 17 bits, CABAC 5501 f8 bits, and RD
costs 389/491.  The QP 51 case exercises luma decimation with CBP luma 8 and
SSD 2214290.

## Intra RD pixel producer

`produce_intra_rd` is a separate constrained I-slice producer for the canonical
core-164 MB 0 replay.  It supports I16x16 and I4x4 with explicit source and
prediction planes, optional initial `MbState`/CABAC state, flat 4:2:0 quantization,
DCT/IDCT, DCT decimation, chroma DC handling, and the existing CAVLC/CABAC RD
adapters.  It does not perform intra mode search or select predictions on its
own; the fixture supplies the captured canonical predictions and modes.

The permanent `intra_mb0_fixture.inc` contains the real 194x130 frame-0 source
planes and the captured I4 predictions.  The regression checks SSD, CBP,
entropy-relevant coefficients, CAVLC/CABAC bit costs, and RD for both entropy
modes.  Coefficient comparison uses the canonical NNZ mask: stale transform
scratch contents in zero-NNZ blocks are not encoded and are deliberately not
hashed.  For 4:2:0 chroma DC, the semantic hash covers the four coded
coefficients, not unused storage slots.

Verified MB 0 values at QP 19 and `lambda2=1161`:

```text
I16: SSD Y/U/V/total = 198/55/55/308
     CAVLC bits/RD = 3873/4181
     CABAC f8 bits/RD = 170910/3336
I4:  SSD Y/U/V/total = 268/55/55/378
     CAVLC bits/RD = 3442/3820
     CABAC f8 bits/RD = 137007/2805
```

The standalone suite reports `rd_pixels_cpu: PASS checks=960 failures=0`.
This is a component oracle, not production shader integration or full medium
parity; the production `intra_rd` decision layer remains a separate milestone.

## Remaining boundaries / next work

This milestone deliberately does **not** provide:

* MV search, MVP prediction, reference-index cost, lambda-scaled MVD cost, or
  connection to `fast-search`'s synthetic cost model.  MVD and reference syntax
  are present in `MbState`, but those lambda terms are not added to `rd.cost`.
* P16x8/P8x16/P8x8, sub-8x8/sub-4x4 partitions, production skip-probe
  integration, intra mode search/PCM selection, or final mode selection.
* Weighted prediction, psy RD/trellis, 8x8 transform, custom scaling matrices
  or deadzones, high bit depths, other chroma formats, or interlaced/field MC.
* Full x264 frame-border expansion, automatic preceding-macroblock neighbour
  history, CABAC init-IDC variation, complete macroblock cache side effects, rate
  control, NAL escaping, or a complete slice/bitstream.  The refs=3 nonzero-index
  replay uses interior MBs; partial bottom-MB filtered-border replay remains
  unverified.
* A compiled full vendored `x264_t` macroblock path or byte-exact fast-preset
  output.  The C oracle is an independent scalar primitive oracle; the golden
  whole-MB values verify this constrained implementation, not full encoder
  parity.

To graduate toward `fast-rd`, the next steps are to supply real per-reference
predictors and distortion to the search, replace its explicit SSD with this
measured reconstruction SSD, and add the remaining partition/intra RD candidates
and complete neighbour/history state.  No such parity claim is made here.

The vendored x264 source is GPL-licensed; see `x264-vulkan/COPYING` for the
license applicable to the translated algorithms.
