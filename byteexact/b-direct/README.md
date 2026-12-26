# B direct prediction stage

`shaders/b_direct.comp` and `shaders/direct_math.glsl` implement progressive
x264 spatial and temporal direct MV prediction over the motion-history records
added to the encoder's Vectors SSBO.  The stage writes one B_DIRECT record per
macroblock with per-4x4 refs/MVs and an availability flag.  It runs after
residual, when current-frame neighbor history is final.

The standalone `b_direct_test.comp` uses the same math and packed history layout
with a small read-only fixture.  `b_direct_parity.cpp` checks 211 output words
across temporal scaling and negative rounding, unmapped references, spatial
median prediction, `col_zero_flag`, unavailable neighbors, and 8x8 partition
sampling.  Current result: **211 checks, 0 failures** on the AMD Radeon RX 7600.

This is a direct-prediction component, not a complete B encoder.  B L0/L1/BI
motion compensation, residual averaging, CAVLC/CABAC B syntax, RD decisions,
interlaced/MBAFF handling, and full-stream parity remain open.

## Build and run

```sh
cmake -S byteexact/b-direct -B build/parity/b-direct -G "Visual Studio 18 2026" -A x64
cmake --build build/parity/b-direct --config Release -j2
ctest --test-dir build/parity/b-direct -C Release --output-on-failure
```
