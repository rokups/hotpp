# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# The tests of the type model: stubs to C++ storage types.
add_executable(unit_translator_types_tests
    carrier_override_tests.cpp
    cpp_form_tests.cpp
    default_handle_type_tests.cpp
    entries_type_model_tests.cpp
    inherited_handle_type_tests.cpp
    intrusive_handle_type_tests.cpp
    scoped_rule_type_tests.cpp
    script_class_type_tests.cpp
    std_entries_tests.cpp
    type_model_tests.cpp
    wrapper_types_tests.cpp)
target_link_libraries(unit_translator_types_tests PRIVATE hotc_lib GTest::gtest_main)
target_include_directories(unit_translator_types_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/translator ${PROJECT_SOURCE_DIR}/tests ${CLANG_C_INCLUDE_DIR})
target_compile_definitions(unit_translator_types_tests PRIVATE HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
hot_gtest(unit_translator_types_tests)
