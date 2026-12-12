cmake_minimum_required(VERSION 3.21)
project(cabac_arith LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(spv "${CMAKE_CURRENT_BINARY_DIR}/cabac_arith.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/cabac_arith.comp" -o "${spv}"
    DEPENDS cabac_arith.comp VERBATIM)

add_executable(cabac_arith_parity cabac_arith_parity.cpp "${spv}")
target_link_libraries(cabac_arith_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(cabac_arith_parity)
target_compile_features(cabac_arith_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME cabac_arith_parity
         COMMAND cabac_arith_parity "${spv}")
