cmake_minimum_required(VERSION 3.21)
project(b_direct LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(b_direct_spv "${CMAKE_CURRENT_BINARY_DIR}/b_direct_test.spv")
add_custom_command(OUTPUT "${b_direct_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "-I${CMAKE_CURRENT_SOURCE_DIR}/../../shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/b_direct_test.comp" -o "${b_direct_spv}"
    DEPENDS b_direct_test.comp
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/direct_math.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/history.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/reference_metadata.glsl"
            VERBATIM)

add_executable(b_direct_parity b_direct_parity.cpp "${b_direct_spv}")
target_link_libraries(b_direct_parity PRIVATE Vulkan::Vulkan)
target_compile_features(b_direct_parity PRIVATE cxx_std_17)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(b_direct_parity)

enable_testing()
add_test(NAME b_direct_parity COMMAND b_direct_parity "${b_direct_spv}")
