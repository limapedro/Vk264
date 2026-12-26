# Explicit B L0/L1 prediction component

`shaders/b_prediction.glsl` predicts from explicit per-partition L0/L1 motion
records. L0 uses the existing match slots; L1 uses an appended 9-entry-per-MB
region after the existing Vectors history and direct records. The region does
not change any established history/direct offset. Ordered reference metadata
supplies reference addresses and implicit bipred weights.

`shaders/history.glsl` serializes explicit B L0/L1/BI records, including
`B_L0_L0`, `B_L1_L1`, `B_BI_BI`, `B_8x8`, and 16x8/8x16 type combinations.
The production residual path uses this helper only when the explicit-B mode
flags are present; the constrained legacy/direct paths remain unchanged.

The standalone GPU harness reuses the real history accessors and writer with a
small synthetic reference fixture. It covers L0-only, L1-only, bipred weighting,
invalid-list fallback, partition and chroma slot selection, appended L1
addressing, and packed history records. Current result: **25 checks, 0
failures** on the AMD Radeon RX 7600.

This is component evidence, not B motion-analysis/RD, CAVLC/CABAC B syntax,
multi-B/BREF integration, default-medium parity, or full preset parity. No
production motion-analysis stage emits the explicit-B flags yet.

## Build and run

```sh
cmake -S byteexact/b-prediction -B build/parity/b-prediction -G "Visual Studio 18 2026" -A x64
cmake --build build/parity/b-prediction --config Release -j2
ctest --test-dir build/parity/b-prediction -C Release --output-on-failure
```
