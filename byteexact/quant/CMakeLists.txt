cmake_minimum_required(VERSION 3.21)
project(quant_parity LANGUAGES CXX)

# CPU-only parity driver: shader quantize/dequantize are scalar per-coefficient
# integer formulas (see README.md). No Vulkan dependency.
add_executable(quant_parity quant_parity.cpp)
target_compile_features(quant_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME quant_parity COMMAND quant_parity)
