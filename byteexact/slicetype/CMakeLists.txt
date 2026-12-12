cmake_minimum_required(VERSION 3.21)
project(slicetype_unit LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(spv "${CMAKE_CURRENT_BINARY_DIR}/slicetype.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/slicetype.comp" -o "${spv}"
    DEPENDS slicetype.comp VERBATIM)

add_executable(slicetype_parity slicetype_parity.cpp "${spv}")
target_link_libraries(slicetype_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(slicetype_parity)
target_compile_features(slicetype_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME slicetype_parity
         COMMAND slicetype_parity "${spv}")
