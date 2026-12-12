cmake_minimum_required(VERSION 3.21)
project(aq_parity LANGUAGES NONE)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    enable_testing()
    add_test(NAME aq_parity
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/aq_parity.py)
endif()
