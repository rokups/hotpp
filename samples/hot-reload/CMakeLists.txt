# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# The sample hot-reload: a full reload with AOT code. The program loads a changed script after a reset.
# This file works in the Hot++ build (add_subdirectory) and as a separate project.
cmake_minimum_required(VERSION 3.20)
project(hot_sample_hot_reload CXX)

# The Hot++ source tree. A separate build uses it. The Hot++ build already has the targets.
# An empty HOT_ROOT means: use the installed SDK (find_package(Hot), CMAKE_PREFIX_PATH).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../CMakeLists.txt")
    set(HOT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "The Hot++ source tree. Empty: use the installed SDK")
else()
    set(HOT_ROOT "" CACHE PATH "The Hot++ source tree. Empty: use the installed SDK")
endif()
if(NOT TARGET hot::hotc)
    if(HOT_ROOT)
        add_subdirectory(${HOT_ROOT} hot)
    else()
        find_package(Hot REQUIRED)
    endif()
endif()

if(NOT TARGET hot::backend)
    message(STATUS "sample_hot_reload: skipped (this Hot++ has no target hot::backend)")
    return()
endif()

# The AOT table has script/den.hot and script/wolf.hot. script/wolf_v2.hot is the changed source of the unit
# wolf. It is not in the table: the program compiles it at run time.
set(target sample_hot_reload)
add_executable(${target} main.cpp)
# hot_add_host links the AOT library and hot::backend (make_default_backend and the loader) and
# exports the symbols that the generation modules need. HOT_SCRIPT_DIR is the folder script.
hot_add_host(TARGET ${target} MODE AOT_RELOAD SCRIPTS script/den.hot script/wolf.hot
             INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} DEPENDS Creature.h)

enable_testing()
add_test(NAME ${target} COMMAND ${target} ${CMAKE_CURRENT_SOURCE_DIR}/script)
# The output must have the lines of the AOT code, then the lines of the changed code. The stderr lines
# of the runtime ([script] ...) can come between them: the order of the two streams depends on the
# buffers of the system (wine). Other lines cannot come between them.
set(l "(\\[script\\][^\n]*\n)*")
set_tests_properties(${target} PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[v1\\][^\n]*\n${l}[^\n]*\\[v1\\][^\n]*\n${l}[^\n]*\\[v2\\][^\n]*\n${l}[^\n]*\\[v2\\]")
