# Standalone project for the mc-weighted unit (common/mc.c weighted paths).
# Build in an isolated dir, e.g. %TEMP%\bx-mc-weighted; see README.md.
cmake_minimum_required(VERSION 3.21)
project(mc_weighted LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(mc_weighted_spv "${CMAKE_CURRENT_BINARY_DIR}/mc_weighted.spv")
add_custom_command(OUTPUT "${mc_weighted_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/mc_weighted.comp" -o "${mc_weighted_spv}"
    DEPENDS mc_weighted.comp VERBATIM)

add_executable(mc_weighted_parity mc_weighted_parity.cpp "${mc_weighted_spv}")
target_link_libraries(mc_weighted_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(mc_weighted_parity)
target_compile_features(mc_weighted_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME mc_weighted_parity
         COMMAND mc_weighted_parity "${mc_weighted_spv}")
