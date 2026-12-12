cmake_minimum_required(VERSION 3.21)
project(predict_lossless LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(shader_spv "${CMAKE_CURRENT_BINARY_DIR}/predict_lossless.spv")
add_custom_command(OUTPUT "${shader_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/predict_lossless.comp" -o "${shader_spv}"
    DEPENDS predict_lossless.comp VERBATIM)

add_executable(predict_lossless_parity predict_lossless_parity.cpp "${shader_spv}")
target_link_libraries(predict_lossless_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(predict_lossless_parity)
target_compile_features(predict_lossless_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME predict_lossless_parity
         COMMAND predict_lossless_parity "${shader_spv}")
