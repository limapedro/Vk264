cmake_minimum_required(VERSION 3.21)
project(ratecontrol_unit LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(spv "${CMAKE_CURRENT_BINARY_DIR}/ratecontrol.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/ratecontrol.comp" -o "${spv}"
    DEPENDS ratecontrol.comp VERBATIM)

add_executable(ratecontrol_parity ratecontrol_parity.cpp "${spv}")
target_link_libraries(ratecontrol_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(ratecontrol_parity)
target_compile_features(ratecontrol_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME ratecontrol_parity
         COMMAND ratecontrol_parity "${spv}")
