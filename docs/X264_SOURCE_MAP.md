# x264 master source map (reference tree for v0.3 Asuka)

Extracted from `x264-master.zip` into `x264-master/` (gitignored reference copy;
not part of the build). This is upstream x264 master — the ground truth for the
v0.3 byte-exact migration. Note: `x264-vulkan/` is a fork and differs from this
tree (verified by hash on common/base.c, encoder/cabac.c, encoder/analyse.c,
encoder/ratecontrol.c). All v0.3 citations use this tree.

173 C/H files. Owner = migration subsystem (see docs/V03_ASUKA_PLAN.md).

| File | Lines | Owner |
|---|---:|---|
| `autocomplete.c` | 408 | support/out-of-scope for parity |
| `common/aarch64/asm-offsets.c` | 56 | asm reference only (C fallback is truth) |
| `common/aarch64/asm-offsets.h` | 39 | asm reference only (C fallback is truth) |
| `common/aarch64/bitstream.h` | 32 | S7 entropy/bitstream |
| `common/aarch64/dct.h` | 103 | S4 transform/quant/trellis |
| `common/aarch64/deblock.h` | 61 | S6 deblock |
| `common/aarch64/mc-c.c` | 356 | S2 ME/MC/mvpred |
| `common/aarch64/mc.h` | 32 | S2 ME/MC/mvpred |
| `common/aarch64/pixel.h` | 164 | S2 ME/MC/mvpred |
| `common/aarch64/predict-c.c` | 116 | S5 intra prediction |
| `common/aarch64/predict.h` | 119 | S5 intra prediction |
| `common/aarch64/quant.h` | 95 | S4 transform/quant/trellis |
| `common/arm/bitstream.h` | 32 | S7 entropy/bitstream |
| `common/arm/dct.h` | 70 | S4 transform/quant/trellis |
| `common/arm/deblock.h` | 58 | S6 deblock |
| `common/arm/mc-c.c` | 366 | S2 ME/MC/mvpred |
| `common/arm/mc.h` | 32 | S2 ME/MC/mvpred |
| `common/arm/pixel.h` | 160 | S2 ME/MC/mvpred |
| `common/arm/predict-c.c` | 108 | S5 intra prediction |
| `common/arm/predict.h` | 105 | S5 intra prediction |
| `common/arm/quant.h` | 71 | S4 transform/quant/trellis |
| `common/base.c` | 1567 | S8 RC/headers/frame mgmt |
| `common/base.h` | 339 | S8 RC/headers/frame mgmt |
| `common/bitstream.c` | 166 | S7 entropy/bitstream |
| `common/bitstream.h` | 309 | S7 entropy/bitstream |
| `common/cabac.c` | 184 | S7 entropy/bitstream |
| `common/cabac.h` | 126 | S7 entropy/bitstream |
| `common/common.c` | 44 | S8 RC/headers/frame mgmt |
| `common/common.h` | 813 | S8 RC/headers/frame mgmt |
| `common/cpu.c` | 550 | support/out-of-scope for parity |
| `common/cpu.h` | 56 | support/out-of-scope for parity |
| `common/dct.c` | 1150 | S4 transform/quant/trellis |
| `common/dct.h` | 77 | S4 transform/quant/trellis |
| `common/deblock.c` | 851 | S6 deblock |
| `common/frame.c` | 898 | S1 slicetype/lookahead |
| `common/frame.h` | 297 | S1 slicetype/lookahead |
| `common/loongarch/dct.h` | 95 | S4 transform/quant/trellis |
| `common/loongarch/deblock.h` | 54 | S6 deblock |
| `common/loongarch/mc-c.c` | 406 | S2 ME/MC/mvpred |
| `common/loongarch/mc.h` | 196 | S2 ME/MC/mvpred |
| `common/loongarch/pixel-c.c` | 259 | asm reference only (C fallback is truth) |
| `common/loongarch/pixel.h` | 335 | S2 ME/MC/mvpred |
| `common/loongarch/predict-c.c` | 106 | S5 intra prediction |
| `common/loongarch/predict.h` | 150 | S5 intra prediction |
| `common/loongarch/quant.h` | 96 | S4 transform/quant/trellis |
| `common/macroblock.c` | 1926 | support/out-of-scope for parity |
| `common/macroblock.h` | 463 | support/out-of-scope for parity |
| `common/mc.c` | 784 | S2 ME/MC/mvpred |
| `common/mc.h` | 345 | S2 ME/MC/mvpred |
| `common/mips/dct-c.c` | 526 | asm reference only (C fallback is truth) |
| `common/mips/dct.h` | 64 | S4 transform/quant/trellis |
| `common/mips/deblock-c.c` | 2011 | S6 deblock |
| `common/mips/deblock.h` | 52 | S6 deblock |
| `common/mips/macros.h` | 1952 | asm reference only (C fallback is truth) |
| `common/mips/mc-c.c` | 3696 | S2 ME/MC/mvpred |
| `common/mips/mc.h` | 32 | S2 ME/MC/mvpred |
| `common/mips/pixel-c.c` | 1491 | asm reference only (C fallback is truth) |
| `common/mips/pixel.h` | 228 | S2 ME/MC/mvpred |
| `common/mips/predict-c.c` | 608 | S5 intra prediction |
| `common/mips/predict.h` | 66 | S5 intra prediction |
| `common/mips/quant-c.c` | 631 | asm reference only (C fallback is truth) |
| `common/mips/quant.h` | 52 | S4 transform/quant/trellis |
| `common/mvpred.c` | 607 | S2 ME/MC/mvpred |
| `common/opencl/x264-cl.h` | 132 | support/out-of-scope for parity |
| `common/opencl.c` | 722 | support/out-of-scope for parity |
| `common/opencl.h` | 809 | support/out-of-scope for parity |
| `common/osdep.c` | 108 | support/out-of-scope for parity |
| `common/osdep.h` | 555 | support/out-of-scope for parity |
| `common/pixel.c` | 1648 | S2 ME/MC/mvpred |
| `common/pixel.h` | 160 | S2 ME/MC/mvpred |
| `common/ppc/dct.c` | 820 | S4 transform/quant/trellis |
| `common/ppc/dct.h` | 70 | S4 transform/quant/trellis |
| `common/ppc/deblock.c` | 295 | S6 deblock |
| `common/ppc/deblock.h` | 34 | S6 deblock |
| `common/ppc/mc.c` | 1393 | S2 ME/MC/mvpred |
| `common/ppc/mc.h` | 32 | S2 ME/MC/mvpred |
| `common/ppc/pixel.c` | 1635 | S2 ME/MC/mvpred |
| `common/ppc/pixel.h` | 32 | S2 ME/MC/mvpred |
| `common/ppc/ppccommon.h` | 336 | asm reference only (C fallback is truth) |
| `common/ppc/predict.c` | 275 | S5 intra prediction |
| `common/ppc/predict.h` | 34 | S5 intra prediction |
| `common/ppc/quant.c` | 547 | S4 transform/quant/trellis |
| `common/ppc/quant.h` | 46 | S4 transform/quant/trellis |
| `common/predict.c` | 1073 | S5 intra prediction |
| `common/predict.h` | 160 | S5 intra prediction |
| `common/quant.c` | 888 | S4 transform/quant/trellis |
| `common/quant.h` | 75 | S4 transform/quant/trellis |
| `common/rectangle.c` | 58 | support/out-of-scope for parity |
| `common/rectangle.h` | 160 | support/out-of-scope for parity |
| `common/set.c` | 383 | S8 RC/headers/frame mgmt |
| `common/set.h` | 186 | S8 RC/headers/frame mgmt |
| `common/tables.c` | 2570 | S4 transform/quant/trellis |
| `common/tables.h` | 102 | support/out-of-scope for parity |
| `common/threadpool.c` | 159 | support/out-of-scope for parity |
| `common/threadpool.h` | 47 | support/out-of-scope for parity |
| `common/vlc.c` | 100 | S7 entropy/bitstream |
| `common/win32thread.c` | 365 | support/out-of-scope for parity |
| `common/win32thread.h` | 81 | support/out-of-scope for parity |
| `common/x86/bitstream.h` | 64 | S7 entropy/bitstream |
| `common/x86/dct.h` | 249 | S4 transform/quant/trellis |
| `common/x86/deblock.h` | 146 | S6 deblock |
| `common/x86/mc-c.c` | 1143 | S2 ME/MC/mvpred |
| `common/x86/mc.h` | 33 | S2 ME/MC/mvpred |
| `common/x86/pixel.h` | 623 | S2 ME/MC/mvpred |
| `common/x86/predict-c.c` | 620 | S5 intra prediction |
| `common/x86/predict.h` | 256 | S5 intra prediction |
| `common/x86/quant.h` | 278 | S4 transform/quant/trellis |
| `common/x86/util.h` | 259 | asm reference only (C fallback is truth) |
| `encoder/analyse.c` | 3895 | S3 mode decision/RD |
| `encoder/analyse.h` | 55 | S3 mode decision/RD |
| `encoder/api.c` | 199 | support/out-of-scope for parity |
| `encoder/cabac.c` | 1239 | S7 entropy/bitstream |
| `encoder/cavlc.c` | 722 | S7 entropy/bitstream |
| `encoder/encoder.c` | 4603 | S8 RC/headers/frame mgmt |
| `encoder/lookahead.c` | 250 | S1 slicetype/lookahead |
| `encoder/macroblock.c` | 1425 | S3 mode decision/RD |
| `encoder/macroblock.h` | 215 | S3 mode decision/RD |
| `encoder/me.c` | 1355 | S2 ME/MC/mvpred |
| `encoder/me.h` | 111 | S2 ME/MC/mvpred |
| `encoder/ratecontrol.c` | 3134 | S8 RC/headers/frame mgmt |
| `encoder/ratecontrol.h` | 87 | support/out-of-scope for parity |
| `encoder/rdo.c` | 1184 | S3 mode decision/RD |
| `encoder/set.c` | 913 | S8 RC/headers/frame mgmt |
| `encoder/set.h` | 71 | S8 RC/headers/frame mgmt |
| `encoder/slicetype-cl.c` | 782 | S1 slicetype/lookahead |
| `encoder/slicetype-cl.h` | 44 | S1 slicetype/lookahead |
| `encoder/slicetype.c` | 2036 | S1 slicetype/lookahead |
| `example.c` | 141 | support/out-of-scope for parity |
| `extras/avisynth_c.h` | 1769 | support/out-of-scope for parity |
| `extras/cl.h` | 1209 | support/out-of-scope for parity |
| `extras/cl_platform.h` | 1268 | support/out-of-scope for parity |
| `extras/getopt.c` | 1065 | support/out-of-scope for parity |
| `extras/getopt.h` | 179 | support/out-of-scope for parity |
| `extras/intel_dispatcher.h` | 46 | support/out-of-scope for parity |
| `extras/inttypes.h` | 285 | support/out-of-scope for parity |
| `extras/stdint.h` | 203 | support/out-of-scope for parity |
| `filters/filters.c` | 150 | support/out-of-scope for parity |
| `filters/filters.h` | 40 | support/out-of-scope for parity |
| `filters/video/cache.c` | 151 | support/out-of-scope for parity |
| `filters/video/crop.c` | 139 | support/out-of-scope for parity |
| `filters/video/depth.c` | 261 | support/out-of-scope for parity |
| `filters/video/fix_vfr_pts.c` | 136 | support/out-of-scope for parity |
| `filters/video/internal.c` | 60 | support/out-of-scope for parity |
| `filters/video/internal.h` | 34 | support/out-of-scope for parity |
| `filters/video/resize.c` | 612 | support/out-of-scope for parity |
| `filters/video/select_every.c` | 158 | support/out-of-scope for parity |
| `filters/video/source.c` | 84 | support/out-of-scope for parity |
| `filters/video/video.c` | 83 | support/out-of-scope for parity |
| `filters/video/video.h` | 63 | support/out-of-scope for parity |
| `input/avs.c` | 564 | support/out-of-scope for parity |
| `input/ffms.c` | 223 | support/out-of-scope for parity |
| `input/input.c` | 274 | support/out-of-scope for parity |
| `input/input.h` | 158 | support/out-of-scope for parity |
| `input/lavf.c` | 274 | support/out-of-scope for parity |
| `input/raw.c` | 206 | support/out-of-scope for parity |
| `input/thread.c` | 142 | support/out-of-scope for parity |
| `input/timecode.c` | 459 | support/out-of-scope for parity |
| `input/y4m.c` | 370 | support/out-of-scope for parity |
| `output/flv.c` | 358 | support/out-of-scope for parity |
| `output/flv_bytestream.c` | 153 | support/out-of-scope for parity |
| `output/flv_bytestream.h` | 139 | support/out-of-scope for parity |
| `output/matroska.c` | 221 | support/out-of-scope for parity |
| `output/matroska_ebml.c` | 513 | support/out-of-scope for parity |
| `output/matroska_ebml.h` | 52 | support/out-of-scope for parity |
| `output/mp4.c` | 348 | support/out-of-scope for parity |
| `output/mp4_lsmash.c` | 429 | support/out-of-scope for parity |
| `output/output.h` | 51 | support/out-of-scope for parity |
| `output/raw.c` | 69 | support/out-of-scope for parity |
| `tools/checkasm.c` | 3081 | support/out-of-scope for parity |
| `x264.c` | 2101 | support/out-of-scope for parity |
| `x264.h` | 1025 | S8 RC/headers/frame mgmt |
| `x264cli.h` | 106 | support/out-of-scope for parity |
| `x264dll.c` | 54 | support/out-of-scope for parity |
