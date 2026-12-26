cmake_minimum_required(VERSION 3.21)
project(fast_search_x264_oracle LANGUAGES CXX)

find_package(Vulkan REQUIRED)

set(ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(UPSTREAM_DIR "${ROOT_DIR}/x264-vulkan/vulkan")
set(UPSTREAM_BUILD_DIR "${ROOT_DIR}/build/x264-vulkan/vulkan")

# dct_parity.cpp is the existing upstream x264 C fixture translation unit.  It
# has no main function; including it gives this isolated oracle the same C
# routines and fixture layout without changing the production backend.
add_executable(fast_search_x264_oracle
    oracle.cpp
    "${ROOT_DIR}/byteexact/fast-search/fast_search.cpp"
)
target_compile_features(fast_search_x264_oracle PRIVATE cxx_std_17)
target_include_directories(fast_search_x264_oracle PRIVATE
    "${ROOT_DIR}"
    "${UPSTREAM_DIR}"
    "${UPSTREAM_BUILD_DIR}"
    "${ROOT_DIR}/byteexact/fast-search"
)
target_compile_definitions(fast_search_x264_oracle PRIVATE
    X264_VULKAN_SHADER_DIR="${UPSTREAM_BUILD_DIR}"
)
target_link_libraries(fast_search_x264_oracle PRIVATE Vulkan::Vulkan)
include("${ROOT_DIR}/cmake/Vk264VulkanRuntime.cmake")
vk264_deploy_vulkan_runtime(fast_search_x264_oracle)

if(MSVC)
    target_compile_options(fast_search_x264_oracle PRIVATE /W4 /Zc:preprocessor)
else()
    target_compile_options(fast_search_x264_oracle PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME fast_search_x264_oracle COMMAND fast_search_x264_oracle)
