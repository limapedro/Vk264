# cabac-arith (U01) — x264 CABAC arithmetic coder, byte-exact

Upstream owned file: `x264-vulkan/common/cabac.c` (+ tables in
`x264-vulkan/common/tables.c`). Reference shader audited:
`x264-vulkan/vulkan/cabac.comp`.

## Coverage audit vs existing `cabac.comp`

Already byte-exact in the existing shader (verified there by
`verifyCabac` in `dct_parity.cpp`): `cabac_putbyte`, `cabac_encode_renorm`,
`x264_cabac_encode_decision_c`, `x264_cabac_encode_bypass_c`,
`x264_cabac_encode_ue_bypass`, `x264_cabac_encode_terminal_c`,
`x264_cabac_encode_flush`, the `x264_cabac_init` per-context formula
(`clamp(((m*qp)>>4)+n,1,126)` → `(min(s,127-s)<<1)|(s>>6)`), and the
`x264_cabac_encode_init_core` constants `low=0, range=0x1fe, queue=-9,
outstanding=0`.

What the existing shader does **not** provide (ported here):

- No standalone arithmetic-only entry point: the coder is fused into a
  545-line syntax shader (residual/intra/mvd/cbp/qp-delta ops, 160-op and
  768-byte fixture caps, syntax lookup tables). This unit isolates the
  state machine so it can be verified independently of syntax.
- Slice-type→model mapping is host-side there (`model` is already the
  combined 0..3 index; the parity host maps I→0, else `model+1`). Here the
  mapping `sliceType==SLICE_TYPE_I ? 0 : model+1` is in-shader, exactly as
  in `x264_cabac_context_init` (cabac.c:48-51).
- `x264_cabac_encode_init` is implicit there (`Coder(0,0x1fe,-9,0,1)`, slot
  0 = preceding slice-header byte). Here it is explicit in the contract:
  `p_data = bytes+1`, stream position starts at 1, carry writes `p[-1]`.
- Its `putByte` carry write is guarded (`position <= maxBytes`, skipped
  when `carry==0`) and masks with `&255`. Numerically equivalent for the
  only reachable carries (0/1), but not textually the C
  `cb->p[-1] += carry`. This shader keeps the C structure with a
  `position>0` guard only (position can never be 0 after init-core).
- `x264_cabac_pos` (inline in `cabac.h`, not cabac.c) is not a shader
  function anywhere; it is derivable host-side from the exposed outputs:
  `pos = (position-1 + outstanding)*8 + queue`.

Ported functions (all in `cabac_arith.comp`, copied logic from
`cabac.comp` stripped of syntax ops):
`x264_cabac_init` (per-context formula), `x264_cabac_context_init`
(models I/PB0/PB1/PB2, 460 or 1024 contexts), `x264_cabac_encode_init_core`,
`x264_cabac_encode_init` (contract), `cabac_putbyte`, `cabac_encode_renorm`,
`x264_cabac_encode_decision_c`, `x264_cabac_encode_bypass_c`,
`x264_cabac_encode_ue_bypass`, `x264_cabac_encode_terminal_c`,
`x264_cabac_encode_flush`.

## Buffer / push layout contract

One dispatch, `groupsX=1`, `local_size_x=1` (one invocation owns the
sequence). Bindings (`vector<vector<uint32_t>>`, bindings 0..4 used):

| b | content |
|---|---|
| 0 | tables: `contextInit[4][1024][2]` (0=I,1..3=PB0..2), `rangeLps[64][4]`, `transition[128][2]`, `renormShift[64]`, as int32 words |
| 1 | `state[1024]` uint8 contexts (context-init overwrites first 460/1024) |
| 2 | ops, 3×int32 each: decision(0): ctx,bit · bypass(1): negatedBit(−1/0) · ue_bypass(2): expBits,val · terminal(3) |
| 3 | `bytes[8192]` uint8; index 0 = preceding slice-header byte, stream starts at 1 |
| 4 | out: `low, range, queue, outstanding, position` (position includes slot 0) |

Push constants (7 uint32 words): `qp, sliceType, model, chroma444, frame,
count, finish`. `finish!=0` runs `x264_cabac_encode_flush` with
`h->i_frame = frame`. Caps: 1024 ops, 8192 bytes (fixtures stay far below).

## Fixtures (`cabac_arith_parity.cpp`, exit 0 iff all pass)

C reference: cabac.c functions and tables.c tables copied verbatim into
the driver (minimal stubs like `tools/cabac_ref/`; one deviation:
`CHROMA444` is a runtime variable so both the 460- and 1024-context paths
run from one `x264_cabac_init` table build). Comparison per case: all
1024 state bytes, all 8192 output bytes (incl. sentinel slot 0),
`low/range/queue/outstanding/position`.

| category | cases | notes |
|---|---|---|
| context_init | 416 | 4 slice/model combos × QP 0..51 × chroma444 0/1 |
| random | 600 | fixed seed `0xCA8AC01`, mixed decision/bypass/ue/terminal, random QP/model/frame, optional flush |
| carry_stress | 12 | 1024× bypass−1 (flush/no-flush), 0xFF-run→0→1 carry propagation, all-0 bypass, same-ctx decisions, terminal×512, ue max/zero runs, alternating last-context |
| flush_partial | 260 | flush after every prefix length 0..64 × 4 patterns (bypass−1/0, decision, terminal) |
| ue_bypass | 180 | exp_bits 0..8 × 20 vals, filtered to valid lut domain (`0<=k-exp<=15`), varied partial-queue prefixes |
| decision_walk | 16 | 400 same-ctx decisions on ctx {0,1,2,3,60,61,459}×bit, plus ctx1023 (444) |
| **total** | **1484** | |

Result on this machine (VS 2026 / Vulkan SDK 1.4.363):
`cabac_arith: total_cases=1484 failures=0 PASS`, exit 0; ctest 1/1 passed.

## Build / run

```
cmake -S byteexact/cabac-arith -B %TEMP%\bx-cabac-arith -G "Visual Studio 18 2026"
cmake --build %TEMP%\bx-cabac-arith --config Release
%TEMP%\bx-cabac-arith\Release\cabac_arith_parity.exe %TEMP%\bx-cabac-arith\cabac_arith.spv
```

If the exe dies with `0xC0000135` (no `vulkan-1.dll` in System32),
prepend `C:\Program Files\Blender Foundation\Blender 5.0\blender.shared`
to PATH for that shell. The driver retries a failed dispatch once.

## Integration snippet (for the integrator)

Stage name: `cabac_arith`; suggested dispatch name in `dct_parity.cpp`:
`cabac_arith` (case label alongside existing `cabac`), or fold fixtures
into `verifyCabac` as an additional arith-only section.

CMake (in `x264-vulkan/vulkan/CMakeLists.txt` `stages` list, following the
existing pattern):

```cmake
# stages list += cabac_arith.comp  ->  cabac_arith.spv
```

The shader is self-contained (no `#include`), named entry `main`,
`local_size_x=1`, bindings 0..4 as above, so it can be added to the
existing harness-style dispatch without the `byteexact` harness: allocate
the five buffers, push the 7 words, dispatch 1×1×1, read back binding 4
plus state/bytes. For production use the syntax ops from `cabac.comp`
remain the integration path; this shader's value is the independently
verified state machine and its fixture driver, which can be `#include`d
or invoked as a sub-test.

## Known gaps / limits

- Sequential by construction: 1 invocation, ≤1024 ops, ≤8192 bytes per
  dispatch. Host must size the C-side buffer identically (slot-0
  convention); the shader truncates writes past 8192 while C would write
  out of bounds — fixtures never approach this.
- `x264_cabac_encode_flush` contains `i_low <<= -i_queue`, a negative
  shift if the queue is positive after the two putbytes — UB in C too.
  The identical expression is used (same as `cabac.comp`) and matches on
  all 1484 fixtures on this driver; no fixture hits a divergent path.
- Signed-overflow behaviour of `i_low` shifts matches MSVC/GLSL practice
  on this machine (wrap); this is exercised heavily by the random and
  carry fixtures.
- `ue_bypass` is only tested in the domain x264 actually uses
  (`k-exp_bits ∈ [0,15]`, so `bypass_lut` is in bounds); outside it the C
  code reads out of bounds and there is no defined behaviour to match.
- Syntax-level CABAC (residual, mb_type, mvd, …) is out of scope here;
  it lives in `cabac.comp` and is U08 (`cabac-syntax`) territory.
- `p_end` is never consulted by any of these C functions (no bounds
  checks in cabac.c), so the shader does not model it either.
