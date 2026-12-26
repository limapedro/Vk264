cmake_minimum_required(VERSION 3.21)
project(fast_search_cpu LANGUAGES CXX)

add_executable(fast_search_test
    fast_search.cpp
    fast_search_test.cpp
)
target_compile_features(fast_search_test PRIVATE cxx_std_17)

enable_testing()
add_test(NAME fast_search_cpu COMMAND fast_search_test)
