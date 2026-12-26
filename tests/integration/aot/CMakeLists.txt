# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# Each test program has the ctest label "aot" or "aot-opt". The CI selects the tests with the
# label: ctest -L '^aot$' or ctest -L '^aot-opt$'. The registry tests of the two variants run the
# same test source. ctest sets test properties by name, so the names must differ: the optimized
# registry tests have the name prefix "opt/". The parity test builds both variants and compares
# them, so it has the label "aot-opt".

# aot_demo has the C++ of a script in the binary. It links hot_aot and not hot_runtime, so it has
# no loader, no migration, no dlopen and no Clang. Actor.cpp and Util.cpp are the engine.
hot_add_scripts(TARGET aot_demo_scripts SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_demo.hot
                    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                    DEPENDS ${HOT_HEADERS})
add_executable(aot_demo aot_demo_main.cpp ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(aot_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(aot_demo PRIVATE aot_demo_scripts hot::aot)

# AOT compilation tests (S12, design M7).
#  integration_aot_parity_tests: links the loader. It runs the same demo with the loader and
#    with the AOT program aot_demo, and checks that aot_demo has no loader or Clang symbol.
#  integration_aot_registry_tests: links only hot_aot and AOT scripts (no loader).
if(TARGET hot_backend)
    add_executable(integration_aot_parity_tests aot_parity_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Object.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_parity_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    # aot_demo_scripts links only the core: Loader::load_aot takes the table (no hot_aot here).
    target_link_libraries(integration_aot_parity_tests PRIVATE aot_demo_scripts hot_backend GTest::gtest_main)
    set_target_properties(integration_aot_parity_tests PROPERTIES ENABLE_EXPORTS ON)
    add_dependencies(integration_aot_parity_tests aot_demo)
    target_compile_definitions(integration_aot_parity_tests PRIVATE
        HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        AOT_DEMO_PATH="$<TARGET_FILE:aot_demo>")
    # The folder of the LLVM tools (llvm-nm, llvm-readobj, llvm-pdbutil) for the Windows symbol checks.
    # It is the "bin" folder of the LLVM release that has libclang.dll. It can be empty: the test then
    # searches PATH.
    if(HOT_LIBCLANG_DLL)
        get_filename_component(_hot_llvm_tools_dir "${HOT_LIBCLANG_DLL}" DIRECTORY)
        hot_c_string(_hot_llvm_tools_dir_c "${_hot_llvm_tools_dir}")
        target_compile_definitions(integration_aot_parity_tests PRIVATE HOT_LLVM_TOOLS_DIR="${_hot_llvm_tools_dir_c}")
    endif()
    hot_gtest(integration_aot_parity_tests PROPERTIES LABELS aot-opt)
endif()

# Two scripts in one AOT library: the demo and the module variables.
hot_add_scripts(TARGET aot_registry_scripts
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_demo.hot ${PROJECT_SOURCE_DIR}/tests/scripts/module_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_registry_tests aot_registry_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_registry_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(integration_aot_registry_tests PRIVATE aot_registry_scripts hot::aot GTest::gtest_main)
# HOT_SCRIPT_OPTIMIZED makes aot_registry_scripts optimized. The test then expects an optimized table.
if(HOT_SCRIPT_OPTIMIZED)
    target_compile_definitions(integration_aot_registry_tests PRIVATE AOT_EXPECT_OPTIMIZED=1)
endif()
hot_gtest(integration_aot_registry_tests PROPERTIES LABELS aot)

# Loader::load_aot and Backend::seed_slots: the loader, a backend and the AOT scripts in one
# program. The scripts library links only the core of the runtime.
if(TARGET hot_backend)
    add_executable(integration_aot_load_tests aot_load_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_load_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(integration_aot_load_tests PRIVATE aot_registry_scripts hot_backend hot_clang_backend GTest::gtest_main)
    set_target_properties(integration_aot_load_tests PROPERTIES ENABLE_EXPORTS ON)
    target_compile_definitions(integration_aot_load_tests PRIVATE HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    hot_gtest(integration_aot_load_tests PROPERTIES LABELS aot)
endif()

# Override and revert of one AOT unit at run time: two units, the loader and a backend.
# An override needs the slots of the AOT unit. HOT_SCRIPT_OPTIMIZED makes this target
# optimized, and optimized AOT code has no slots, so that build has no such test.
if(TARGET hot_backend AND NOT HOT_SCRIPT_OPTIMIZED)
    hot_add_scripts(TARGET aot_override_scripts
        SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/override_a_v1.hot ${PROJECT_SOURCE_DIR}/tests/scripts/override_b_v1.hot
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    add_executable(integration_aot_override_tests aot_override_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_override_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(integration_aot_override_tests PRIVATE aot_override_scripts hot_backend GTest::gtest_main)
    set_target_properties(integration_aot_override_tests PROPERTIES ENABLE_EXPORTS ON)
    target_compile_definitions(integration_aot_override_tests PRIVATE HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    hot_gtest(integration_aot_override_tests PROPERTIES LABELS aot)
endif()

# A script method calls a protected non-virtual member of the native base (friend state struct).
if(TARGET hot_backend)
hot_add_scripts(TARGET aot_friend_scripts
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/friend_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_friend_tests aot_friend_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_friend_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
target_link_libraries(integration_aot_friend_tests PRIVATE aot_friend_scripts hot_backend GTest::gtest_main)
set_target_properties(integration_aot_friend_tests PROPERTIES ENABLE_EXPORTS ON)
hot_gtest(integration_aot_friend_tests PROPERTIES LABELS aot)
endif()

# A script passes a field of a native value type to a native "T*" parameter (HOT-68).
if(TARGET hot_backend)
hot_add_scripts(TARGET aot_addrof_scripts
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/addrof_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_addrof_tests aot_addrof_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_addrof_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
target_link_libraries(integration_aot_addrof_tests PRIVATE aot_addrof_scripts hot_backend GTest::gtest_main)
set_target_properties(integration_aot_addrof_tests PROPERTIES ENABLE_EXPORTS ON)
hot_gtest(integration_aot_addrof_tests PROPERTIES LABELS aot)
endif()

# The alive check of a raw pointer parameter: a freed object throws in the script (alive_flow.h).
if(TARGET hot_backend)
hot_add_scripts(TARGET aot_alive_scripts
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/weak_local_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_alive_tests aot_alive_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Object.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_alive_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
target_link_libraries(integration_aot_alive_tests PRIVATE aot_alive_scripts hot_backend GTest::gtest_main)
set_target_properties(integration_aot_alive_tests PROPERTIES ENABLE_EXPORTS ON)
hot_gtest(integration_aot_alive_tests PROPERTIES LABELS aot)
endif()

# The pin and the guard of a "ref" local in plain and in optimized AOT code (design 06, "Pin", and foreach.h).
if(TARGET hot_backend)
foreach(variant "" _opt)
    set(optimized)
    if(variant)
        set(optimized OPTIMIZED)
        set(names TEST_PREFIX opt/ PROPERTIES LABELS aot-opt)
    else()
        set(names PROPERTIES LABELS aot)
    endif()
    hot_add_scripts(TARGET aot_pin${variant}_scripts ${optimized}
        SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/borrow_ref_v1.hot ${PROJECT_SOURCE_DIR}/tests/scripts/ref_guard.hot
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    add_executable(integration_aot_pin${variant}_tests aot_pin_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_pin${variant}_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
    target_link_libraries(integration_aot_pin${variant}_tests PRIVATE aot_pin${variant}_scripts hot_backend GTest::gtest_main)
    set_target_properties(integration_aot_pin${variant}_tests PROPERTIES ENABLE_EXPORTS ON)
    hot_gtest(integration_aot_pin${variant}_tests ${names})
endforeach()
endif()

# The module attribute [implicit_base("RefBase")] (HOT-159) in an AOT library. The script has a script
# interface, so HOT_SCRIPT_OPTIMIZED has no such test.
if(TARGET hot_backend AND NOT HOT_SCRIPT_OPTIMIZED)
hot_add_scripts(TARGET aot_implicit_base_scripts
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/implicit_base_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_implicit_base_tests aot_implicit_base_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Object.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_implicit_base_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
target_link_libraries(integration_aot_implicit_base_tests PRIVATE aot_implicit_base_scripts hot_backend GTest::gtest_main)
set_target_properties(integration_aot_implicit_base_tests PROPERTIES ENABLE_EXPORTS ON)
hot_gtest(integration_aot_implicit_base_tests PROPERTIES LABELS aot)
endif()

# Optimized AOT (MODE AOT OPTIMIZED): the same scripts, built with "hotc --aot-optimized". The
# optimized libraries have no slots, so the loader cannot override or reload them.
# aot_demo_opt runs the demo like aot_demo. The parity test compares the two outputs.
hot_add_scripts(TARGET aot_demo_opt_scripts OPTIMIZED SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_demo.hot
                    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                    DEPENDS ${HOT_HEADERS})
add_executable(aot_demo_opt aot_demo_main.cpp ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(aot_demo_opt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(aot_demo_opt PRIVATE aot_demo_opt_scripts hot::aot)
if(TARGET integration_aot_parity_tests)
    add_dependencies(integration_aot_parity_tests aot_demo_opt)
    target_compile_definitions(integration_aot_parity_tests PRIVATE AOT_DEMO_OPT_PATH="$<TARGET_FILE:aot_demo_opt>")
endif()

# The registry tests and the load tests with the optimized library of two scripts.
hot_add_scripts(TARGET aot_registry_opt_scripts OPTIMIZED
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_demo.hot ${PROJECT_SOURCE_DIR}/tests/scripts/module_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_registry_opt_tests aot_registry_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_registry_opt_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(integration_aot_registry_opt_tests PRIVATE AOT_EXPECT_OPTIMIZED=1)
target_link_libraries(integration_aot_registry_opt_tests PRIVATE aot_registry_opt_scripts hot::aot GTest::gtest_main)
hot_gtest(integration_aot_registry_opt_tests TEST_PREFIX opt/ PROPERTIES LABELS aot-opt)

# The ROOT form of hot_add_scripts: the glob filter, EXCLUDE, the user preludes and the table fields.
# The second program gets no match, so its table has no script.
foreach(variant "" _empty)
    set(globs "*.hot")
    set(more EXCLUDE "sub/sk?p.hot" PRELUDE_SUFFIX ".prelude.hot")
    set(empty_def "")
    if(variant STREQUAL "_empty")
        set(globs "none/*.hot")
        set(more "")
        set(empty_def AOT_GLOBS_EMPTY=1)
    endif()
    add_executable(integration_aot_globs${variant}_tests aot_globs_tests.cpp)
    hot_add_scripts(TARGET integration_aot_globs${variant}_tests ROOT ${PROJECT_SOURCE_DIR}/tests/scripts/aot_globs
        GLOBS ${globs} ${more} DEPENDS ${HOT_HEADERS})
    target_compile_definitions(integration_aot_globs${variant}_tests PRIVATE ${empty_def})
    target_link_libraries(integration_aot_globs${variant}_tests PRIVATE hot::aot GTest::gtest_main)
    hot_gtest(integration_aot_globs${variant}_tests TEST_PREFIX globs${variant}/ PROPERTIES LABELS aot)
endforeach()

# An optimized unit with [fn_invoker] keeps its function table. The other units stay as before:
# the CTest "aot_keep_other_units_equal" compares their generated files with the registry target.
hot_add_scripts(TARGET aot_keep_scripts OPTIMIZED
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_demo.hot ${PROJECT_SOURCE_DIR}/tests/scripts/module_v1.hot
        ${PROJECT_SOURCE_DIR}/tests/scripts/aot_keep_base.hot ${PROJECT_SOURCE_DIR}/tests/scripts/aot_keep.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_keep_table_tests aot_keep_table_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_keep_table_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(integration_aot_keep_table_tests PRIVATE aot_keep_scripts hot::aot GTest::gtest_main)
hot_gtest(integration_aot_keep_table_tests TEST_PREFIX opt/ PROPERTIES LABELS aot-opt)
# The other units generate the same files as in the registry target. The #line lines hold the file path, so the script normalizes the directory.
foreach(stem aot_demo module_v1)
    add_test(NAME opt/aot_keep_other_units_equal_${stem}
        COMMAND ${CMAKE_COMMAND}
            -DA=${CMAKE_BINARY_DIR}/hot_aot/aot_registry_opt_scripts/$<CONFIG>/${stem}.aot.cpp
            -DB=${CMAKE_BINARY_DIR}/hot_aot/aot_keep_scripts/$<CONFIG>/${stem}.aot.cpp
            -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_generated.cmake)
    set_tests_properties(opt/aot_keep_other_units_equal_${stem} PROPERTIES LABELS aot-opt)
endforeach()
# The status line of hotc: a run with the same inputs prints the unit that keeps its table.
_hot_resource_dir(aot_keep_res_dir "${CMAKE_CXX_COMPILER}")
set(aot_keep_list ${CMAKE_CURRENT_BINARY_DIR}/aot_keep_status_scripts.txt)
file(WRITE ${aot_keep_list}
    "${PROJECT_SOURCE_DIR}/tests/scripts/aot_demo.hot\n${PROJECT_SOURCE_DIR}/tests/scripts/aot_keep_base.hot\n${PROJECT_SOURCE_DIR}/tests/scripts/aot_keep.hot\n")
add_test(NAME opt/aot_keep_status_line
    COMMAND hot::hotc --aot --aot-optimized --scripts-file ${aot_keep_list}
        --out-dir ${CMAKE_CURRENT_BINARY_DIR}/aot_keep_status_out -I ${PROJECT_SOURCE_DIR}/tests/engine -I ${HOT_INCLUDE_DIR}
        --resource-dir ${aot_keep_res_dir})
set_tests_properties(opt/aot_keep_status_line PROPERTIES LABELS aot-opt
    PASS_REGULAR_EXPRESSION "hotc: optimized AOT keeps the function table of 1 unit\\(s\\): aot_keep\n")

if(TARGET hot_backend)
    add_executable(integration_aot_opt_load_tests aot_opt_load_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_opt_load_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(integration_aot_opt_load_tests PRIVATE aot_registry_opt_scripts hot_backend GTest::gtest_main)
    set_target_properties(integration_aot_opt_load_tests PROPERTIES ENABLE_EXPORTS ON)
    hot_gtest(integration_aot_opt_load_tests PROPERTIES LABELS aot-opt)
endif()

# The cover script has the cases that the demo lacks: a noexcept override, a const virtual that
# the shell forwards, an interface base, and a script virtual through a base handle. The parity
# test builds it as plain AOT (aot_cover) and as optimized AOT (aot_cover_opt) and compares the output.
foreach(variant "" _opt)
    set(opt_keyword "")
    if(variant STREQUAL "_opt")
        set(opt_keyword OPTIMIZED)
    endif()
    hot_add_scripts(TARGET aot_cover${variant}_scripts ${opt_keyword}
        SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_cover.hot ${PROJECT_SOURCE_DIR}/tests/scripts/aot_cover_cpp.cpp
        ${PROJECT_SOURCE_DIR}/tests/scripts/aot_opt_fields.hot
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    add_executable(aot_cover${variant} aot_cover_main.cpp ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(aot_cover${variant} PRIVATE ${PROJECT_SOURCE_DIR}/tests/engine)
    target_link_libraries(aot_cover${variant} PRIVATE aot_cover${variant}_scripts hot::aot)
    if(TARGET integration_aot_parity_tests)
        add_dependencies(integration_aot_parity_tests aot_cover${variant})
    endif()
endforeach()
if(TARGET integration_aot_parity_tests)
    target_compile_definitions(integration_aot_parity_tests PRIVATE
        AOT_COVER_PATH="$<TARGET_FILE:aot_cover>"
        AOT_COVER_OPT_PATH="$<TARGET_FILE:aot_cover_opt>")
endif()

# Step 1 of doc/plan-single-aot-mode.md: the unit name of a ".cpp" script, the compile flags and the class size of the AOT code against a run-time override.
# A plain AOT table has the slots that the override needs, so the optimized build has no such test.
if(TARGET hot_backend AND NOT HOT_SCRIPT_OPTIMIZED)
    hot_add_scripts(TARGET aot_step1_scripts
        SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/config_probe.cpp
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    add_executable(integration_aot_step1_facts_tests aot_step1_facts_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_step1_facts_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
    target_link_libraries(integration_aot_step1_facts_tests PRIVATE aot_step1_scripts hot_backend GTest::gtest_main)
    set_target_properties(integration_aot_step1_facts_tests PROPERTIES ENABLE_EXPORTS ON)
    target_compile_definitions(integration_aot_step1_facts_tests PRIVATE HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    hot_gtest(integration_aot_step1_facts_tests PROPERTIES LABELS aot)
endif()

# Script interfaces in loader-less AOT code (design 41b, B5): the registry builds the id tables.
# HOT_SCRIPT_OPTIMIZED makes this AOT target optimized. hotc does not compile script
# interfaces in the optimized AOT mode, so that build has no such test.
if(NOT HOT_SCRIPT_OPTIMIZED)
    hot_add_scripts(TARGET aot_iface_scripts SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/iface_v1.hot
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    add_executable(integration_aot_iface_tests aot_iface_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_iface_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(integration_aot_iface_tests PRIVATE aot_iface_scripts hot::aot GTest::gtest_main)
    hot_gtest(integration_aot_iface_tests PROPERTIES LABELS aot)

    # A script interface of an imported unit: two units, the importer implements and calls it.
    hot_add_scripts(TARGET aot_iface_units_scripts
        SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/aot_iface_units/aot_shape_lib.hot
                ${PROJECT_SOURCE_DIR}/tests/scripts/aot_iface_units/aot_shape_user.hot
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    # aot_iface_header_tests.cpp is host code: it includes aot_shape_lib.iface.h and uses its types.
    add_executable(integration_aot_iface_units_tests aot_iface_units_tests.cpp aot_iface_header_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_iface_units_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(integration_aot_iface_units_tests PRIVATE aot_iface_units_scripts hot::aot GTest::gtest_main)
    hot_gtest(integration_aot_iface_units_tests PROPERTIES LABELS aot)
    if(TARGET hot_backend)
        # The loader reads the fine interface data of the AOT table (equal to the translator data).
        add_executable(integration_aot_iface_units_load_tests aot_iface_units_tests.cpp
            ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
            ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
        target_include_directories(integration_aot_iface_units_load_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
        target_compile_definitions(integration_aot_iface_units_load_tests PRIVATE AOT_IFACE_LOADER=1
            HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        target_link_libraries(integration_aot_iface_units_load_tests PRIVATE aot_iface_units_scripts hot_backend
            GTest::gtest_main)
        set_target_properties(integration_aot_iface_units_load_tests PROPERTIES ENABLE_EXPORTS ON)
        hot_gtest(integration_aot_iface_units_load_tests TEST_PREFIX load/ PROPERTIES LABELS aot)
    endif()

    # HOT-225: a virtual call on a class of an import that the importer does not derive.
    set(_hot_vcall ${PROJECT_SOURCE_DIR}/tests/scripts/aot_vcall_units)
    hot_add_scripts(TARGET aot_vcall_units_scripts
        SCRIPTS ${_hot_vcall}/aot_vbase.hot ${_hot_vcall}/aot_vtoy.hot ${_hot_vcall}/aot_vkeeper.hot
        INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
        DEPENDS ${HOT_HEADERS})
    add_executable(integration_aot_vcall_units_tests aot_vcall_units_tests.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
        ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
    target_include_directories(integration_aot_vcall_units_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(integration_aot_vcall_units_tests PRIVATE aot_vcall_units_scripts hot::aot GTest::gtest_main)
    hot_gtest(integration_aot_vcall_units_tests PROPERTIES LABELS aot)
endif()

# Two scripts as two units (modules step 6): "new", a field, a method, a module variable and an
# overloaded free function of another unit. The same tests run with AotRegistry (hot::aot) and
# with Loader::load_aot. The chain has three units: UnitApp derives from UnitMid, UnitMid from
# UnitBase. The importers include the interface headers (<name>.iface.h) of their imports.
# The variant "_opt" is optimized AOT code. HOT_SCRIPT_OPTIMIZED makes the plain variant
# optimized too, so its tests then expect optimized code.
set(_hot_unit_scripts
    ${PROJECT_SOURCE_DIR}/tests/scripts/aot_units/aot_unit_base.hot
    ${PROJECT_SOURCE_DIR}/tests/scripts/aot_units/aot_unit_app.hot)
set(_hot_chain_scripts
    ${PROJECT_SOURCE_DIR}/tests/scripts/aot_units/aot_unit_base.hot
    ${PROJECT_SOURCE_DIR}/tests/scripts/aot_units/aot_unit_mid.hot
    ${PROJECT_SOURCE_DIR}/tests/scripts/aot_units/aot_unit_app_parent_chain.hot)
foreach(set_name units units_chain)
    foreach(variant "" _opt)
        set(opt_keyword "")
        set(expect_opt "")
        set(label aot)
        if(variant STREQUAL "_opt")
            set(opt_keyword OPTIMIZED)
            set(label aot-opt)
        endif()
        if(variant STREQUAL "_opt" OR HOT_SCRIPT_OPTIMIZED)
            set(expect_opt AOT_EXPECT_OPTIMIZED=1)
        endif()
        set(chain_def "")
        set(scripts ${_hot_unit_scripts})
        if(set_name STREQUAL "units_chain")
            set(chain_def AOT_UNITS_CHAIN=1)
            set(scripts ${_hot_chain_scripts})
        endif()
        set(name ${set_name}${variant})
        hot_add_scripts(TARGET aot_${name}_scripts ${opt_keyword} SCRIPTS ${scripts}
            INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
            DEPENDS ${HOT_HEADERS})
        add_executable(integration_aot_${name}_tests aot_units_tests.cpp
            ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
            ${PROJECT_SOURCE_DIR}/tests/engine/Object.cpp
            ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
        target_include_directories(integration_aot_${name}_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/engine)
        target_compile_definitions(integration_aot_${name}_tests PRIVATE ${chain_def} ${expect_opt})
        target_link_libraries(integration_aot_${name}_tests PRIVATE aot_${name}_scripts hot::aot GTest::gtest_main)
        if(TARGET hot_backend)
            add_executable(integration_aot_${name}_load_tests aot_units_tests.cpp
                ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
                ${PROJECT_SOURCE_DIR}/tests/engine/Object.cpp
                ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
            target_include_directories(integration_aot_${name}_load_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/engine
                ${PROJECT_SOURCE_DIR}/tests)
            target_compile_definitions(integration_aot_${name}_load_tests PRIVATE AOT_UNITS_LOADER=1 ${chain_def}
                ${expect_opt} HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
            target_link_libraries(integration_aot_${name}_load_tests PRIVATE aot_${name}_scripts hot_backend
                GTest::gtest_main)
            set_target_properties(integration_aot_${name}_load_tests PROPERTIES ENABLE_EXPORTS ON)
        endif()
        hot_gtest(integration_aot_${name}_tests TEST_PREFIX ${name}/ PROPERTIES LABELS ${label})
        if(TARGET hot_backend)
            hot_gtest(integration_aot_${name}_load_tests TEST_PREFIX ${name}_load/ PROPERTIES LABELS ${label})
        endif()
    endforeach()
endforeach()

# The symbol check of an optimized build on Linux: no compiler, no process start, no file watch.
# The loader stays for mod libraries (ALLOW_LOADER).
if(HOT_SCRIPT_OPTIMIZED AND NOT HOT_AOT_ONLY_FORCED AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(HOT_NM nm REQUIRED)
    find_program(HOT_LDD ldd REQUIRED)
    add_test(NAME optimized_symbols
        COMMAND ${CMAKE_COMMAND} -DNM=${HOT_NM} -DLDD=${HOT_LDD} -DALLOW_LOADER=ON
            -DRUNTIME_LIB=$<TARGET_FILE:hot_runtime> -DAOT_DEMO=$<TARGET_FILE:aot_demo>
            "-DAOT_OBJECTS=$<TARGET_FILE:aot_demo_scripts>;$<TARGET_FILE:hot_aot>"
            -P ${PROJECT_SOURCE_DIR}/tests/check_aot_only_symbols.cmake)
    set_tests_properties(optimized_symbols PROPERTIES LABELS "aot;optimized")
endif()

# The symbol check of a forced AOT-only build on Linux (tests/check_aot_only_symbols.cmake).
if(HOT_AOT_ONLY_FORCED AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(HOT_NM nm REQUIRED)
    find_program(HOT_LDD ldd REQUIRED)
    add_test(NAME aot_only_symbols
        COMMAND ${CMAKE_COMMAND} -DNM=${HOT_NM} -DLDD=${HOT_LDD}
            -DRUNTIME_LIB=$<TARGET_FILE:hot_runtime> -DAOT_DEMO=$<TARGET_FILE:aot_demo>
            "-DAOT_OBJECTS=$<TARGET_FILE:aot_demo_scripts>;$<TARGET_FILE:hot_aot>"
            -P ${PROJECT_SOURCE_DIR}/tests/check_aot_only_symbols.cmake)
    set_tests_properties(aot_only_symbols PROPERTIES LABELS "aot;aot-only")
    add_dependencies(aot_demo hot_runtime)

    # The negative proof: the check must fail on a strong and on a weak forbidden name.
    foreach(kind strong weak)
        add_library(aot_only_bad_${kind} STATIC aot_only_bad_${kind}.cpp)
        add_test(NAME aot_only_symbols_rejects_${kind}
            COMMAND ${CMAKE_COMMAND} -DNM=${HOT_NM} -DLDD=${HOT_LDD}
                -DRUNTIME_LIB=$<TARGET_FILE:aot_only_bad_${kind}> -DAOT_DEMO=$<TARGET_FILE:aot_demo>
                -P ${PROJECT_SOURCE_DIR}/tests/check_aot_only_symbols.cmake)
        # The output must name the symbol. A script error or a missing file does not pass.
        if(kind STREQUAL "strong")
            set(_hot_reject_name dlopen)
        else()
            set(_hot_reject_name popen)
        endif()
        set_tests_properties(aot_only_symbols_rejects_${kind} PROPERTIES LABELS "aot;aot-only"
            PASS_REGULAR_EXPRESSION "needs forbidden symbols: .*${_hot_reject_name}")
    endforeach()
endif()

# The generated C++ must build without a warning, also with -Wall -Wextra. -Werror makes the build
# of this target fail on a warning. warn_free.hot has one part for each kind of warning that the
# generator once produced: the layout table of a value struct, the slot table, the field table, a
# base(...) call that uses a constructor parameter alone, and a lambda with and without a capture.
if(NOT MSVC)
    hot_add_scripts(TARGET warn_free_scripts
                    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/warn_free.hot
                    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                    DEPENDS ${HOT_HEADERS})
    target_compile_options(warn_free_scripts PRIVATE -Wall -Wextra -Werror)
endif()

# A script calls "x?.M<T>()" on a native pointer: the AOT C++ needs ".template".
if(TARGET hot_backend)
hot_add_scripts(TARGET aot_safe_template_scripts
    SCRIPTS ${PROJECT_SOURCE_DIR}/tests/scripts/safe_template_v1.hot
    INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
    DEPENDS ${HOT_HEADERS})
add_executable(integration_aot_safe_template_tests aot_safe_template_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Actor.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Util.cpp)
target_include_directories(integration_aot_safe_template_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/tests/engine)
target_link_libraries(integration_aot_safe_template_tests PRIVATE aot_safe_template_scripts hot_backend GTest::gtest_main)
set_target_properties(integration_aot_safe_template_tests PROPERTIES ENABLE_EXPORTS ON)
hot_gtest(integration_aot_safe_template_tests PROPERTIES LABELS aot)
endif()
