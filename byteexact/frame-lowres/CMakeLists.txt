cmake_minimum_required(VERSION 3.21)
project(frame_lowres LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(frame_lowres_spv "${CMAKE_CURRENT_BINARY_DIR}/frame_lowres.spv")
add_custom_command(OUTPUT "${frame_lowres_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/frame_lowres.comp" -o "${frame_lowres_spv}"
    DEPENDS frame_lowres.comp VERBATIM)

add_executable(frame_lowres_parity frame_lowres_parity.cpp "${frame_lowres_spv}")
target_link_libraries(frame_lowres_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(frame_lowres_parity)
target_compile_features(frame_lowres_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME frame_lowres_parity
         COMMAND frame_lowres_parity "${frame_lowres_spv}")
