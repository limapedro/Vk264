cmake_minimum_required(VERSION 3.21)
project(rd_pixels_gpu LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)
set(CMAKE_CXX_EXTENSIONS OFF)

set(rd_pixels_gpu_spv "${CMAKE_CURRENT_BINARY_DIR}/rd_pixels_gpu.spv")
add_custom_command(OUTPUT "${rd_pixels_gpu_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "-I${CMAKE_CURRENT_SOURCE_DIR}/../../shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/rd_pixels_gpu.comp" -o "${rd_pixels_gpu_spv}"
    DEPENDS rd_pixels_gpu.comp
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/rdcost.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/transform.glsl"
    VERBATIM)

set(analyse_spv "${CMAKE_CURRENT_BINARY_DIR}/analyse.spv")
add_custom_command(OUTPUT "${analyse_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/../analyse/analyse.comp" -o "${analyse_spv}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../analyse/analyse.comp"
    VERBATIM)

add_executable(rd_pixels_gpu_test
    rd_pixels_gpu_test.cpp
    ../rd-pixels/rd_pixels.cpp
    ../rd-cost/rd_cost.cpp
    "${rd_pixels_gpu_spv}"
    "${analyse_spv}")
target_include_directories(rd_pixels_gpu_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../rd-pixels"
    "${CMAKE_CURRENT_SOURCE_DIR}/../rd-cost")
target_link_libraries(rd_pixels_gpu_test PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(rd_pixels_gpu_test)
target_compile_features(rd_pixels_gpu_test PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(rd_pixels_gpu_test PRIVATE /W4)
else()
    target_compile_options(rd_pixels_gpu_test PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME rd_pixels_gpu_parity
    COMMAND rd_pixels_gpu_test "${rd_pixels_gpu_spv}" "${analyse_spv}")
