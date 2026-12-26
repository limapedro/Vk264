cmake_minimum_required(VERSION 3.21)
project(fast_rd_cpu LANGUAGES CXX)

# Standalone CPU-only integration harness.  The two committed units are
# compiled from their existing directories; no existing CMake file is changed.
set(CMAKE_CXX_EXTENSIONS OFF)

set(FAST_SEARCH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../fast-search")
set(RD_COST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../rd-cost")

add_library(fast_rd_cpu STATIC
    fast_rd.cpp
    "${FAST_SEARCH_DIR}/fast_search.cpp"
    "${RD_COST_DIR}/rd_cost.cpp"
)
target_include_directories(fast_rd_cpu PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${FAST_SEARCH_DIR}"
    "${RD_COST_DIR}"
)
target_compile_features(fast_rd_cpu PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(fast_rd_cpu PRIVATE /W4)
else()
    target_compile_options(fast_rd_cpu PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(fast_rd_cpu_test fast_rd_test.cpp)
    target_link_libraries(fast_rd_cpu_test PRIVATE fast_rd_cpu)
    target_compile_features(fast_rd_cpu_test PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(fast_rd_cpu_test PRIVATE /W4)
    else()
        target_compile_options(fast_rd_cpu_test PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME fast_rd_cpu COMMAND fast_rd_cpu_test)
endif()
