cmake_minimum_required(VERSION 3.21)
project(rdo_trellis LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

set(rdo_spv "${CMAKE_CURRENT_BINARY_DIR}/rdo_trellis.spv")
add_custom_command(OUTPUT "${rdo_spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/rdo_trellis.comp" -o "${rdo_spv}"
    DEPENDS rdo_trellis.comp VERBATIM)

add_executable(rdo_trellis_parity rdo_trellis_parity.cpp "${rdo_spv}")
target_link_libraries(rdo_trellis_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(rdo_trellis_parity)
target_compile_features(rdo_trellis_parity PRIVATE cxx_std_17)

enable_testing()
add_test(NAME rdo_trellis_parity COMMAND rdo_trellis_parity "${rdo_spv}")
