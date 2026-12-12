cmake_minimum_required(VERSION 3.21)
project(pixel_scores LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(pixel_scores_spv "${CMAKE_CURRENT_BINARY_DIR}/pixel_scores.spv")
add_custom_command(OUTPUT "${pixel_scores_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/pixel_scores.comp" -o "${pixel_scores_spv}"
    DEPENDS pixel_scores.comp VERBATIM)

add_executable(pixel_scores_parity pixel_scores_parity.cpp "${pixel_scores_spv}")
target_link_libraries(pixel_scores_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(pixel_scores_parity)
target_compile_features(pixel_scores_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME pixel_scores_parity COMMAND pixel_scores_parity "${pixel_scores_spv}")
