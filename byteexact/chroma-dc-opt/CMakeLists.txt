cmake_minimum_required(VERSION 3.21)
project(chroma_dc_opt_parity LANGUAGES NONE)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    enable_testing()
    add_test(NAME chroma_dc_opt_parity
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/chroma_dc_opt_parity.py)
endif()
