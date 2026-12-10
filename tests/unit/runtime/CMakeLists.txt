# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# Unit tests of the runtime header. They need no backend and no script.
add_executable(unit_runtime_tests
    checked_ptr_tests.cpp
    cross_module_tests.cpp
    coalesce_tests.cpp
    enum_name_tests.cpp
    container_ops_tests.cpp
    deref_tests.cpp
    optional_like_tests.cpp
    null_always_on_tests.cpp
    noexcept_result_tests.cpp
    runtime_checks_tests.cpp
    migration_tests.cpp
    loader_reset_tests.cpp
    loader_unit_tests.cpp
    module_state_tests.cpp
    intrusive_handle_tests.cpp
    weak_handle_tests.cpp
    weak_registry_tests.cpp
    shell_tests.cpp
    inline_value_tests.cpp
    log_text_tests.cpp
    file_watcher_tests.cpp
    entry_counter_tests.cpp
    scratch_tests.cpp
    paths_tests.cpp
    trace_tests.cpp
    new_shared_tests.cpp
    clone_state_tests.cpp
    value_operator_tests.cpp
    abstract_called_tests.cpp
    iface_tests.cpp
    in_tests.cpp
    command_line_tests.cpp
    task_tests.cpp
    scheduler_tests.cpp
    arith_tests.cpp
    length_tests.cpp
    span_tests.cpp
    foreach_tests.cpp
    process_tests.cpp
    view_type_tests.cpp
    object_cache_tests.cpp
    begin_load_tests.cpp
    iface_compat_tests.cpp
    embedded_script_tests.cpp
    run_compiles_tests.cpp
    type_record_tests.cpp
    ${PROJECT_SOURCE_DIR}/tests/engine/Object.cpp)
target_link_libraries(unit_runtime_tests PRIVATE hot_runtime engine_harness GTest::gtest_main)
target_include_directories(unit_runtime_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
# The program that the tests of run_process (support/process.h) start.
add_executable(process_probe process_probe_main.cpp)
add_dependencies(unit_runtime_tests process_probe)
target_compile_definitions(unit_runtime_tests PRIVATE PROCESS_PROBE_PATH="$<TARGET_FILE:process_probe>")
# The task tests need C++20 coroutines. The rest of the project stays C++17.
set_target_properties(unit_runtime_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
hot_gtest(unit_runtime_tests)
