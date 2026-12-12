cmake_minimum_required(VERSION 3.21)
project(analyse_unit LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(spv "${CMAKE_CURRENT_BINARY_DIR}/analyse.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/analyse.comp" -o "${spv}"
    DEPENDS analyse.comp VERBATIM)

add_executable(analyse_parity analyse_parity.cpp "${spv}")
target_link_libraries(analyse_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(analyse_parity)
target_compile_features(analyse_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME analyse_parity
         COMMAND analyse_parity "${spv}")
