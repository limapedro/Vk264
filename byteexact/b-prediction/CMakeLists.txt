cmake_minimum_required(VERSION 3.20)
project(b_prediction LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(b_prediction_spv "${CMAKE_CURRENT_BINARY_DIR}/b_prediction_test.spv")
add_custom_command(OUTPUT "${b_prediction_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "-I${CMAKE_CURRENT_SOURCE_DIR}/../../shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/b_prediction_test.comp" -o "${b_prediction_spv}"
    DEPENDS b_prediction_test.comp
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/history.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders/b_prediction.glsl"
    VERBATIM)

add_executable(b_prediction_parity b_prediction_parity.cpp "${b_prediction_spv}")
target_link_libraries(b_prediction_parity PRIVATE Vulkan::Vulkan)
target_compile_features(b_prediction_parity PRIVATE cxx_std_17)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(b_prediction_parity)

enable_testing()
add_test(NAME b_prediction_parity COMMAND b_prediction_parity "${b_prediction_spv}")
