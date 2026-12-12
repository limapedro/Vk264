# Byte-exact x264 -> Vulkan port campaign.
#
# INTEGRATOR-OWNED FILE. Unit agents must NOT edit this file; each unit
# lives in byteexact/<unit>/ with its own standalone CMakeLists.txt for
# isolated development. The integrator wires verified units in here (and
# into x264-vulkan/vulkan/CMakeLists.txt + dct_parity.cpp when a unit
# graduates into the existing backend).
cmake_minimum_required(VERSION 3.21)
project(byteexact_harness LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(selftest_spv "${CMAKE_CURRENT_BINARY_DIR}/selftest.spv")
add_custom_command(OUTPUT "${selftest_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/harness/selftest.comp" -o "${selftest_spv}"
    DEPENDS harness/selftest.comp VERBATIM)

add_executable(byteexact_selftest harness/selftest.cpp "${selftest_spv}")
target_link_libraries(byteexact_selftest PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(byteexact_selftest)
target_compile_features(byteexact_selftest PRIVATE cxx_std_17)

enable_testing()
add_test(NAME byteexact_harness_selftest
         COMMAND byteexact_selftest "${selftest_spv}")

# All 16 campaign units (each keeps its standalone CMakeLists; nested
# project() calls are intentional so units also build on their own).
foreach(unit IN ITEMS cabac-arith pixel-scores predict-lossless mc-weighted
                      mvpred-b deblock-frame cavlc cabac-syntax
                      macroblock-lossless me-multiref frame-lowres set-sei
                      analyse rdo-trellis ratecontrol slicetype quant rdo-costs decimate aq chroma-dc-opt trellis)
    add_subdirectory(${unit})
endforeach()
