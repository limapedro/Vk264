# Canonical x264 P16 search oracle

This isolated CPU oracle compares `byteexact/fast-search` with the vendored
x264 C implementation on identical real pixels and motion-cost tables. It is a
component test, not a full preset or bitstream parity claim.

## What is checked

- P16 HEX searches at subme=6 and subme=7.
- Three ordered L0 references, per-reference `refCost`, shared half-pel
  threshold adjustment, early termination, and strict-`<` winner selection.
- SAD and SATD subpel modes, predictors, configurable HEX ranges, MV, cost,
  `costMv` on normal returns, and the public `searchP16` API.
- The canonical side calls `x264_me_search_ref` directly through the existing
  upstream `dct_parity.cpp` fixture translation unit. The fast side uses the
  same `mc_luma`, x264 SAD/SATD functions, predictors, limits, and cost table.

The canonical C audit also establishes that subme=7 has `i_mbrd=1`: the later
`x264_me_refine_qpel_rd` path starts at subme=8. This oracle therefore covers
the P16 ME schedule only; macroblock RD, chroma ME, partitions, intra analysis,
rate control, entropy coding, and full medium streams remain separate work.

## Build and run

From the repository root:

```sh
cmake -S byteexact/fast-search-x264 -B build/parity/fast-search-x264 \
  -G "Visual Studio 18 2026" -A x64
cmake --build build/parity/fast-search-x264 --config Release -j2
build/parity/fast-search-x264/Release/fast_search_x264_oracle.exe
ctest --test-dir build/parity/fast-search-x264 -C Release --output-on-failure
```

The project reuses generated upstream fixture includes from
`build/x264-vulkan/vulkan`; build the main repository first if that directory
does not exist. No production encoder files are changed by this oracle.

Verified in this worktree:

```text
fast_search_x264_oracle: 8 cases, 3 references each, all comparisons passed
fast_search_cpu: PASS checks=437 groups=6 deterministicSweepCases=24
```
