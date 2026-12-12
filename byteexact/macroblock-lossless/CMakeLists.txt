cmake_minimum_required(VERSION 3.21)
project(macroblock_lossless LANGUAGES CXX)
find_package(Vulkan REQUIRED COMPONENTS glslc)
set(spv "${CMAKE_CURRENT_BINARY_DIR}/macroblock_lossless.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/macroblock_lossless.comp" -o "${spv}"
    DEPENDS macroblock_lossless.comp VERBATIM)
add_executable(macroblock_lossless_parity macroblock_lossless_parity.cpp "${spv}")
target_link_libraries(macroblock_lossless_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(macroblock_lossless_parity)
target_compile_features(macroblock_lossless_parity PRIVATE cxx_std_17)
enable_testing()
add_test(NAME macroblock_lossless_parity
         COMMAND macroblock_lossless_parity "${spv}")
