cmake_minimum_required(VERSION 3.21)
project(rd_pixels_cpu LANGUAGES C CXX)

# Standalone CPU-only real-pixel P16 producer/oracle.  The existing rd-cost
# source is compiled read-only from its own directory; no parent CMake file or
# Vulkan target is changed.
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
set(RD_COST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../rd-cost")

function(rd_pixels_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(rd_pixels_c_oracle_lib STATIC c_oracle.c)
target_include_directories(rd_pixels_c_oracle_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(rd_pixels_c_oracle_lib PUBLIC c_std_99)
rd_pixels_enable_warnings(rd_pixels_c_oracle_lib)

add_library(rd_pixels_cpu STATIC
    rd_pixels.cpp
    "${RD_COST_DIR}/rd_cost.cpp"
)
target_include_directories(rd_pixels_cpu PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RD_COST_DIR}"
)
target_compile_features(rd_pixels_cpu PUBLIC cxx_std_17)
rd_pixels_enable_warnings(rd_pixels_cpu)

include(CTest)
if(BUILD_TESTING)
    add_executable(rd_pixels_cpu_test rd_pixels_test.cpp)
    target_link_libraries(rd_pixels_cpu_test PRIVATE
        rd_pixels_cpu
        rd_pixels_c_oracle_lib
    )
    target_compile_features(rd_pixels_cpu_test PRIVATE cxx_std_17)
    rd_pixels_enable_warnings(rd_pixels_cpu_test)
    add_test(NAME rd_pixels_cpu COMMAND rd_pixels_cpu_test)

    add_executable(rd_pixels_c_oracle c_oracle_main.c)
    target_link_libraries(rd_pixels_c_oracle PRIVATE rd_pixels_c_oracle_lib)
    target_compile_features(rd_pixels_c_oracle PRIVATE c_std_99)
    rd_pixels_enable_warnings(rd_pixels_c_oracle)
    add_test(NAME rd_pixels_c_oracle_smoke COMMAND rd_pixels_c_oracle)

    add_executable(rd_pixels_mb1_replay_test intra_mb1_replay_test.cpp)
    target_link_libraries(rd_pixels_mb1_replay_test PRIVATE rd_pixels_cpu)
    target_compile_features(rd_pixels_mb1_replay_test PRIVATE cxx_std_17)
    rd_pixels_enable_warnings(rd_pixels_mb1_replay_test)
    add_test(NAME rd_pixels_mb1_replay COMMAND rd_pixels_mb1_replay_test)
endif()
