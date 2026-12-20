# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# The tests of the cache of hotc::TranslatorSession.
add_executable(unit_translator_session_tests
    session_cache_tests.cpp
    session_disk_tests.cpp
    session_facts_cache_tests.cpp)
target_link_libraries(unit_translator_session_tests PRIVATE hotc_lib GTest::gtest_main)
target_include_directories(unit_translator_session_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/translator ${PROJECT_SOURCE_DIR}/tests ${CLANG_C_INCLUDE_DIR})
target_compile_definitions(unit_translator_session_tests PRIVATE HOT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
hot_gtest(unit_translator_session_tests)
