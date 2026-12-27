# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# ------------------------------------------------------------ Precompiled scripts
# The test integration_backend_tests loads the libraries. On Windows they link its import library.
# Without a run-time backend (HOT_SCRIPT_OPTIMIZED), this test does not exist.
set(pre_host "")
if(HOT_BUILD_TRANSLATOR AND TARGET hot_backend)
    set(pre_host HOST integration_backend_tests)
endif()
hot_add_script_modules(TARGET pre_gen1 ${pre_host} SCRIPTS player_v1.hot
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS})
hot_add_script_modules(TARGET pre_gen2 ${pre_host} HOTC_ARGS --gen 2 SCRIPTS player_v2.hot AFTER pre_gen1
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS})
hot_add_script_modules(TARGET pre_native1 ${pre_host} SCRIPTS native_std_v1.hot AFTER pre_gen2
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS} ${PROJECT_SOURCE_DIR}/tests/engine/Util.h)
hot_add_script_modules(TARGET pre_native2 ${pre_host} HOTC_ARGS --gen 2 SCRIPTS native_std_v2.hot AFTER pre_native1
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS} ${PROJECT_SOURCE_DIR}/tests/engine/Util.h)
hot_add_script_modules(TARGET pre_handle1 ${pre_host} SCRIPTS handle_v1.hot AFTER pre_native2
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS} ${PROJECT_SOURCE_DIR}/tests/engine/Weapon.h)
hot_add_script_modules(TARGET pre_handle2 ${pre_host} HOTC_ARGS --gen 2 SCRIPTS handle_v2.hot AFTER pre_handle1
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS} ${PROJECT_SOURCE_DIR}/tests/engine/Weapon.h)
hot_add_script_modules(TARGET pre_handle3 ${pre_host} HOTC_ARGS --gen 3 SCRIPTS handle_v1.hot AFTER pre_handle2
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS} ${PROJECT_SOURCE_DIR}/tests/engine/Weapon.h)
hot_add_script_modules(TARGET pre_cpp1 ${pre_host} SCRIPTS cpp_player_v1.cpp AFTER pre_handle3
                       INCLUDES ${PROJECT_SOURCE_DIR}/tests/engine
                       FLAGS ${HOT_CXXFLAGS_LIST} DEPENDS ${HOT_HEADERS})

# The .cpp scripts are standard C++. A normal build compiles them without hotc.
# Each generation has its own library, because both define Player and the module variable total.
# Generation 1 has no hot-reload aids. The script includes no hot header. The engine headers
# include hot/runtime/export.h (HOT_EXPORT), so the target has the hot include directory.
add_library(cpp_scripts_plain1 OBJECT cpp_player_v1.cpp)
target_include_directories(cpp_scripts_plain1 PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/tests/engine)
target_compile_features(cpp_scripts_plain1 PRIVATE cxx_std_17)

# Generation 2 still has the aids HOT_ALIAS and onReload. A normal build needs the header for them.
# The option -include works in GCC and in Clang (MSVC: /FI). SHELL: keeps the two words together.
add_library(cpp_scripts_plain2 OBJECT cpp_player_v2.cpp)
target_include_directories(cpp_scripts_plain2 PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/tests/engine)
if(MSVC)
    target_compile_options(cpp_scripts_plain2 PRIVATE /FIhot/script.h)
else()
    target_compile_options(cpp_scripts_plain2 PRIVATE "SHELL:-include hot/script.h")
endif()
target_compile_features(cpp_scripts_plain2 PRIVATE cxx_std_17)
