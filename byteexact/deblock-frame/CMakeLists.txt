cmake_minimum_required(VERSION 3.21)
project(deblock_frame_sched LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(shader_spv "${CMAKE_CURRENT_BINARY_DIR}/deblock_frame_sched.spv")
add_custom_command(OUTPUT "${shader_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/deblock_frame_sched.comp" -o "${shader_spv}"
    DEPENDS deblock_frame_sched.comp VERBATIM)

add_executable(deblock_frame_sched_parity deblock_frame_sched_parity.cpp "${shader_spv}")
target_link_libraries(deblock_frame_sched_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(deblock_frame_sched_parity)
target_compile_features(deblock_frame_sched_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME deblock_frame_sched_parity
         COMMAND deblock_frame_sched_parity "${shader_spv}")
