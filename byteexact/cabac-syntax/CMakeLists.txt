cmake_minimum_required(VERSION 3.21)
project(cabac_syntax LANGUAGES CXX)
find_package(Vulkan REQUIRED COMPONENTS glslc)
set(spv "${CMAKE_CURRENT_BINARY_DIR}/cabac_syntax.spv")
add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/cabac_syntax.comp" -o "${spv}"
    DEPENDS cabac_syntax.comp VERBATIM)
add_executable(cabac_syntax_parity cabac_syntax_parity.cpp "${spv}")
target_link_libraries(cabac_syntax_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(cabac_syntax_parity)
target_compile_features(cabac_syntax_parity PRIVATE cxx_std_17)
enable_testing()
add_test(NAME cabac_syntax_parity COMMAND cabac_syntax_parity "${spv}")
