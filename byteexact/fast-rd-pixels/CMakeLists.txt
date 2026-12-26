cmake_minimum_required(VERSION 3.21)
project(fast_rd_pixels_cpu LANGUAGES C CXX)

# Standalone CPU-only integration harness.  Existing unit sources are compiled
# read-only from their own directories; no parent build file is changed.
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

set(RD_PIXELS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../rd-pixels")
set(FAST_SEARCH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../fast-search")
set(FAST_RD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../fast-rd")
set(RD_COST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../rd-cost")

function(fast_rd_pixels_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(fast_rd_pixels_c_oracle_lib STATIC c_oracle.c)
target_include_directories(fast_rd_pixels_c_oracle_lib PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_compile_features(fast_rd_pixels_c_oracle_lib PUBLIC c_std_99)
fast_rd_pixels_enable_warnings(fast_rd_pixels_c_oracle_lib)
if(NOT MSVC)
    target_link_libraries(fast_rd_pixels_c_oracle_lib PUBLIC m)
endif()

add_library(fast_rd_pixels_cpu STATIC
    fast_rd_pixels.cpp
    "${RD_PIXELS_DIR}/rd_pixels.cpp"
    "${FAST_SEARCH_DIR}/fast_search.cpp"
    "${FAST_RD_DIR}/fast_rd.cpp"
    "${RD_COST_DIR}/rd_cost.cpp"
)
target_include_directories(fast_rd_pixels_cpu PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RD_PIXELS_DIR}"
    "${FAST_SEARCH_DIR}"
    "${FAST_RD_DIR}"
    "${RD_COST_DIR}"
)
target_compile_features(fast_rd_pixels_cpu PUBLIC cxx_std_17)
fast_rd_pixels_enable_warnings(fast_rd_pixels_cpu)

include(CTest)
if(BUILD_TESTING)
    add_executable(fast_rd_pixels_cpu_test fast_rd_pixels_test.cpp)
    target_link_libraries(fast_rd_pixels_cpu_test PRIVATE
        fast_rd_pixels_cpu
        fast_rd_pixels_c_oracle_lib
    )
    target_compile_features(fast_rd_pixels_cpu_test PRIVATE cxx_std_17)
    fast_rd_pixels_enable_warnings(fast_rd_pixels_cpu_test)
    add_test(NAME fast_rd_pixels_cpu COMMAND fast_rd_pixels_cpu_test)
endif()
