cmake_minimum_required(VERSION 3.21)
project(set_sei LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(set_sei_spv "${CMAKE_CURRENT_BINARY_DIR}/set_sei.spv")
add_custom_command(OUTPUT "${set_sei_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/set_sei.comp" -o "${set_sei_spv}"
            "-I${CMAKE_CURRENT_SOURCE_DIR}"
    DEPENDS set_sei.comp set_sei_bitwriter.glsl VERBATIM)

add_executable(set_sei_parity set_sei_parity.cpp "${set_sei_spv}")
target_link_libraries(set_sei_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(set_sei_parity)
target_compile_features(set_sei_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME set_sei_parity COMMAND set_sei_parity "${set_sei_spv}")
