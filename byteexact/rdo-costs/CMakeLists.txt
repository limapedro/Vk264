cmake_minimum_required(VERSION 3.21)
project(rdo_costs LANGUAGES NONE)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    enable_testing()
    add_test(NAME rdo_costs_parity
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/rdcost_parity.py)
endif()
