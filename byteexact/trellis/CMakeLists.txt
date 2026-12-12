cmake_minimum_required(VERSION 3.21)
project(trellis44_parity LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(spv "${CMAKE_CURRENT_BINARY_DIR}/trellis44_test.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/trellis44_test.comp" -o "${spv}"
    DEPENDS trellis44_test.comp "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/trellis.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/rdcost.glsl" VERBATIM)

add_executable(trellis44_parity trellis44_parity.cpp "${spv}")
target_link_libraries(trellis44_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(trellis44_parity)
target_compile_features(trellis44_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME trellis44_parity COMMAND trellis44_parity "${spv}")
