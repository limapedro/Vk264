cmake_minimum_required(VERSION 3.21)
project(mvpred_b LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(mvpred_b_spv "${CMAKE_CURRENT_BINARY_DIR}/mvpred_b.spv")
add_custom_command(OUTPUT "${mvpred_b_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/mvpred_b.comp" -o "${mvpred_b_spv}"
    DEPENDS mvpred_b.comp VERBATIM)

add_executable(mvpred_b_parity mvpred_b_parity.cpp "${mvpred_b_spv}")
target_link_libraries(mvpred_b_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(mvpred_b_parity)
target_compile_features(mvpred_b_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME mvpred_b_parity COMMAND mvpred_b_parity "${mvpred_b_spv}")
