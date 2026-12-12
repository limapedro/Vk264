# quant parity (Asuka Wave 2)

Proves the scalar formulas in `shaders/transform.glsl` (`quantize` /
`dequantize`) reproduce upstream flat-CQM table generation +
`QUANT_ONE` / `dequant_4x4` exactly:

- Upstream: `x264-master/common/set.c` SHIFT/DIV (:28-29), scale tables
  (:31-48), deadzone (:81-83), per-QP mf/bias generation (:164-185);
  `common/quant.c` QUANT_ONE (:50-57), dequant_4x4 (:112-128).
  Flat lists only (scaling list = 16), matching our SPS.
- Shader side transcribed in the driver; the functions are scalar integer
  ops with no parallelism, so CPU transcription + stream tests (decode
  clean, recon==decoder, PSNR sanity) are the verification strategy.
  DC forms use upstream `mf>>1, bias<<1` (macroblock.c:219,313,425).

Covers: all QP 0..51, all 16 positions, all 4 CQM lists (intra flag tied
to list), coefficients -9000..9000, levels -3000..3000.

Build/run standalone:

    cmake -S byteexact/quant -B build-quant && cmake --build build-quant
    ./build-quant/quant_parity   # expect fails=0
