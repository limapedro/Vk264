# B direct prediction stage

`shaders/b_direct.comp` and `shaders/direct_math.glsl` implement progressive
x264 spatial and temporal direct MV prediction over the motion-history records
added to the encoder's Vectors SSBO.  The stage writes one B_DIRECT record per
macroblock with per-4x4 refs/MVs and an availability flag.  The constrained
B-wave path interleaves direct prediction and residual per skewed wave so
current-frame neighbors are final; the legacy path remains post-residual.

The standalone `b_direct_test.comp` uses the same math and packed history layout
with a small read-only fixture.  `b_direct_parity.cpp` checks 211 output words
across temporal scaling and negative rounding, unmapped references, spatial
median prediction, `col_zero_flag`, unavailable neighbors, and 8x8 partition
sampling.  Current result: **211 checks, 0 failures** on the AMD Radeon RX 7600.

This is a direct-prediction component, not a complete B encoder.  B L0/L1/BI
motion compensation, residual averaging, CAVLC/CABAC B syntax, RD decisions,
interlaced/MBAFF handling, and full-stream parity remain open.

## Upstream-C oracle

The root `dct_parity` harness now extracts the actual `mvpred.c` direct-B
routines and `x264_macroblock_bipred_init` from the vendored x264 source.  It
runs those routines on the same fixtures as `b_direct_test.comp` and compares
availability, partition, quadrant refs, and every per-4x4 MV.  The current
result is **13 direct-B cases, 0 failures**, plus **14 bipred POC cases**
(including 9 non-32 weights) and packed-metadata equality.  The existing
`x264_motion_bidir_parity` test also passes **448 bidirectional refinements**
with upstream vectors and scratch pixels.

```sh
cmake --build build --config Release -j2
ctest --test-dir build -C Release -R '^x264_b_direct_upstream_parity$' --output-on-failure
ctest --test-dir build -C Release -R '^x264_motion_bidir_parity$' --output-on-failure
```

This is component evidence only; it does not establish full B-frame or preset
parity.

## Build and run

```sh
cmake -S byteexact/b-direct -B build/parity/b-direct -G "Visual Studio 18 2026" -A x64
cmake --build build/parity/b-direct --config Release -j2
ctest --test-dir build/parity/b-direct -C Release --output-on-failure
```
