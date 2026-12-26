cmake_minimum_required(VERSION 3.21)
project(x264_rd_cost_cpu LANGUAGES CXX)

# Standalone CPU reference harness.  Deliberately no Vulkan, shader, Python,
# or x264-library dependency: the generated table header is checked in.
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(x264_rd_cost_cpu STATIC rd_cost.cpp)
target_include_directories(x264_rd_cost_cpu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(x264_rd_cost_cpu PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(x264_rd_cost_cpu PRIVATE /W4)
else()
    target_compile_options(x264_rd_cost_cpu PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(rd_cost_cpu_test test_rd_cost.cpp)
    target_link_libraries(rd_cost_cpu_test PRIVATE x264_rd_cost_cpu)
    target_compile_features(rd_cost_cpu_test PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(rd_cost_cpu_test PRIVATE /W4)
    else()
        target_compile_options(rd_cost_cpu_test PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME rd_cost_cpu_test COMMAND rd_cost_cpu_test)
endif()
