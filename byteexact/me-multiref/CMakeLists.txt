cmake_minimum_required(VERSION 3.21)
project(me_multiref LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(spv "${CMAKE_CURRENT_BINARY_DIR}/me_multiref.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/me_multiref.comp" -o "${spv}"
    DEPENDS me_multiref.comp VERBATIM)

add_executable(me_multiref_parity me_multiref_parity.cpp "${spv}")
target_link_libraries(me_multiref_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(me_multiref_parity)
target_compile_features(me_multiref_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME me_multiref_parity
         COMMAND me_multiref_parity "${spv}")
