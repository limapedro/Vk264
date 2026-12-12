cmake_minimum_required(VERSION 3.21)
project(cavlc_parity_unit LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)

enable_testing()

set(SPVS "")
foreach(comp IN ITEMS cavlc_packet.comp cavlc_syntax.comp)
  set(spv "${CMAKE_CURRENT_BINARY_DIR}/${comp}.spv")
  add_custom_command(OUTPUT "${spv}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/${comp}" -o "${spv}"
    DEPENDS "${comp}" VERBATIM)
  list(APPEND SPVS "${spv}")
endforeach()

add_executable(cavlc_parity cavlc_parity.cpp ${SPVS})
target_link_libraries(cavlc_parity PRIVATE Vulkan::Vulkan)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(cavlc_parity)
target_compile_features(cavlc_parity PRIVATE cxx_std_17)

add_test(NAME cavlc_parity
  COMMAND cavlc_parity
          "${CMAKE_CURRENT_BINARY_DIR}/cavlc_syntax.comp.spv"
          "${CMAKE_CURRENT_BINARY_DIR}/cavlc_packet.comp.spv")
