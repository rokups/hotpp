# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# The engine (Actor.h and others) is part of the tests. The runtime does not add its
# headers, so all targets below get this include dir.
include_directories(${PROJECT_SOURCE_DIR}/tests/engine)
# __HOTPP_AOT_OPTIMIZED__ marks HOT_SCRIPT_OPTIMIZED: the AOT code has no slots, so an override of an
# AOT unit fails.
if(HOT_SCRIPT_OPTIMIZED)
    add_compile_definitions(__HOTPP_AOT_OPTIMIZED__)
endif()
# Only HOT_EXPORT exports a symbol. The test fails when a CMake file exports all symbols.
add_test(NAME no_export_all_symbols
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_no_export_all.cmake)
# A script library that hotc does not build allows undefined symbols on macOS only.
add_test(NAME module_link_options
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_module_link.cmake)
# A script name that ends with ".cpp.hot" stops the configure step.
add_test(NAME hot_add_scripts_cpp_hot_name
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_cpp_hot_name.cmake)
set_tests_properties(hot_add_scripts_cpp_hot_name PROPERTIES PASS_REGULAR_EXPRESSION "ends[^a-z]+with[^a-z]+\\.cpp\\.hot") # CMake breaks a long line
# The ROOT form of hot_add_scripts: ROOT with SCRIPTS, and a second table for one program, stop the configure step.
add_test(NAME hot_add_scripts_root_and_scripts
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DCASE=both -P ${CMAKE_CURRENT_SOURCE_DIR}/check_add_scripts_root.cmake)
set_tests_properties(hot_add_scripts_root_and_scripts PROPERTIES PASS_REGULAR_EXPRESSION "ROOT and SCRIPTS exclude each other")
add_test(NAME hot_add_scripts_one_table
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DCASE=twice -DWORK=${CMAKE_CURRENT_BINARY_DIR}/add_scripts_one_table
        -DCXX=${CMAKE_CXX_COMPILER} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_add_scripts_root.cmake)
set_tests_properties(hot_add_scripts_one_table PROPERTIES PASS_REGULAR_EXPRESSION "has the AOT table game_scripts already")
# The defaults, the embedded type and the one host of the ROOT form. With hotc the test also builds the table.
set(_hot_defaults_hotc "")
if(TARGET hotc)
    set(_hot_defaults_hotc -DHOTC=$<TARGET_FILE:hotc>)
endif()
add_test(NAME hot_add_scripts_defaults
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DCASE=defaults -DWORK=${CMAKE_CURRENT_BINARY_DIR}/add_scripts_defaults
        -DCXX=${CMAKE_CXX_COMPILER} ${_hot_defaults_hotc} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_add_scripts_root.cmake)
# A change of one script runs hotc for that unit and its importers only, then the registry.
find_program(HOT_NINJA ninja)
if(TARGET hotc AND HOT_NINJA)
    add_test(NAME hot_add_scripts_incremental
        COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/add_scripts_incremental
            -DCXX=${CMAKE_CXX_COMPILER} -DHOTC=$<TARGET_FILE:hotc> -DCONFIG=$<CONFIG>
            "-DAOT_LIBS=$<TARGET_FILE:hot_aot>|$<TARGET_FILE:hot_runtime_core>"
            "-DAOT_DEFS=$<JOIN:$<TARGET_PROPERTY:hot_runtime_core,INTERFACE_COMPILE_DEFINITIONS>,|>"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/check_add_scripts_incremental.cmake)
    # shortcut: no Windows run. A mod DLL needs clang++ and the import library of a host; add them when Windows mods are supported.
    if(NOT WIN32)
        add_test(NAME hot_add_mod_rebuild
            COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/add_mod
                -DCXX=${CMAKE_CXX_COMPILER} -DHOTC=$<TARGET_FILE:hotc> -DGENERATOR=Ninja
                -P ${CMAKE_CURRENT_SOURCE_DIR}/check_add_mod.cmake)
        find_program(HOT_MAKE make)
        if(HOT_MAKE)
            add_test(NAME hot_add_mod_rebuild_make
                COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/add_mod_make
                    -DCXX=${CMAKE_CXX_COMPILER} -DHOTC=$<TARGET_FILE:hotc> "-DGENERATOR=Unix Makefiles"
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_add_mod.cmake)
        endif()
    endif()
endif()
# hot_script_host writes the embedded rule of a host.
add_test(NAME host_embedded
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/host_embedded
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_host_embedded.cmake)
# HOT-143: lambda.h compiles with g++ for a lambda without captures.
find_program(HOT_GXX g++)
if(HOT_GXX AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME lambda_header_gcc
        COMMAND ${HOT_GXX} -std=c++20 -fsyntax-only -I ${PROJECT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/check_lambda_gcc.cpp)
endif()
# The tests. Each folder has its own CMakeLists.txt.
add_subdirectory(engine)
# The scripts need hotc (hot::hotc). A cross build has it only with HOT_HOST_HOTC.
if(TARGET hotc)
    add_subdirectory(scripts)
endif()
add_subdirectory(unit/runtime)
if(HOT_BUILD_TRANSLATOR)
    add_subdirectory(unit/translator)
endif()
if(NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(unit/python)
endif()
if(HOT_BUILD_TRANSLATOR)
    add_subdirectory(golden)
    add_subdirectory(integration)
endif()
