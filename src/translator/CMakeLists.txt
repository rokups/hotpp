# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# The translator library hotc_lib. It needs libclang (C API) from the system.
# The tool hotc (src/tools) uses it. The root file sets CLANG_RESOURCE_DIR.
# First choice: the target libclang of the Clang CMake package (a JIT build has it already).
# The package must have the same major version as the clang that sets CLANG_RESOURCE_DIR. Else
# the library and the resource folder do not match, and the fallback below is used.
# The resource folder is <prefix>/lib/clang/<major>, and the package is in <prefix>/lib/cmake/clang.
set(_hot_res_major "")
if(CLANG_RESOURCE_DIR)
    get_filename_component(_hot_res_name "${CLANG_RESOURCE_DIR}" NAME)
    if(_hot_res_name MATCHES "^[0-9]+")
        string(REGEX MATCH "^[0-9]+" _hot_res_major "${_hot_res_name}")
    endif()
endif()
# HOT_LIBCLANG_NO_PACKAGE (cmake/HotDownloadLlvm.cmake): the LLVM release has no usable package.
if(NOT TARGET libclang AND NOT HOT_LIBCLANG_NO_PACKAGE)
    # LLVMConfig.cmake probes C headers, so the C language must be on for the search.
    get_property(_hot_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
    if(NOT "C" IN_LIST _hot_languages)
        enable_language(C)
    endif()
    set(_hot_clang_hints "")
    if(CLANG_RESOURCE_DIR)
        set(_hot_clang_hints HINTS "${CLANG_RESOURCE_DIR}/../../cmake/clang")
    endif()
    find_package(Clang CONFIG QUIET ${_hot_clang_hints})
endif()
set(_hot_use_package OFF)
if(TARGET libclang)
    set(_hot_use_package ON)
    if(_hot_res_major AND Clang_VERSION)
        string(REGEX MATCH "^[0-9]+" _hot_pkg_major "${Clang_VERSION}")
        if(NOT _hot_pkg_major STREQUAL _hot_res_major)
            message(STATUS "libclang: the Clang package is version ${Clang_VERSION}, but the compiler has "
                "resource folder ${_hot_res_major}. The package is not used.")
            set(_hot_use_package OFF)
        endif()
    endif()
endif()
if(_hot_use_package)
    set(HOT_LIBCLANG_TARGET libclang)
    set(HOT_LIBCLANG_FROM_PACKAGE ON CACHE INTERNAL "The build links the libclang target")
    get_target_property(_hot_libclang_file libclang LOCATION)
    find_path(CLANG_C_INCLUDE_DIR clang-c/Index.h HINTS ${CLANG_INCLUDE_DIRS} ${LLVM_INCLUDE_DIRS} REQUIRED)
    message(STATUS "libclang: target libclang of the Clang package (${_hot_libclang_file})")
else()
    # Fallback: no usable Clang package. Search the library and the header. A cache value (a
    # preset, the command line or cmake/HotDownloadLlvm.cmake) wins over the search.
    find_library(CLANG_C_LIBRARY NAMES clang libclang REQUIRED)
    find_path(CLANG_C_INCLUDE_DIR clang-c/Index.h REQUIRED)
    set(HOT_LIBCLANG_TARGET ${CLANG_C_LIBRARY})
    set(HOT_LIBCLANG_FROM_PACKAGE OFF CACHE INTERNAL "The build links the libclang target")
    set(_hot_libclang_file "${CLANG_C_LIBRARY}")
    message(STATUS "libclang: ${CLANG_C_LIBRARY}")
endif()
# The major version of libclang in this build. HotConfig.cmake compares it with the package of the consumer.
if(_hot_use_package AND Clang_VERSION)
    string(REGEX MATCH "^[0-9]+" _hot_build_major "${Clang_VERSION}")
else()
    set(_hot_build_major "${_hot_res_major}")
endif()
set(HOT_LIBCLANG_VERSION_MAJOR "${_hot_build_major}" CACHE INTERNAL "The major version of libclang in this build")
# The root file reads these for the SDK package config (HotConfig.cmake).
set(HOT_LIBCLANG_FILE "${_hot_libclang_file}" CACHE INTERNAL "The libclang file of this build")
add_library(hotc_lib STATIC hotc_lib.cpp vfs.cpp file_time.cpp emit.cpp lower.cpp types.cpp check.cpp const_infer.cpp nullcheck.cpp await_ptr.cpp alive_flow.cpp borrow_flow.cpp lint.cpp migrate.cpp migrate_bang.cpp migrate_access.cpp migrate_class.cpp migrate_interop.cpp migrate_borrow.cpp migrate_iface.cpp refs.cpp lambda_key.cpp file_stamps.cpp probe.cpp session.cpp session_disk.cpp diag_rewrite.cpp surface_types.cpp cpp_form.cpp unsafe_gates.cpp
    parser/script_grammar.cpp parser/cpp_frontend.cpp parser/generics.cpp
    parser/expression_grammar.cpp parser/statement_grammar.cpp parser/type_grammar.cpp)
# The build id of the translator (hotc::translator_build_id): a hash of the translator sources
# and of the public headers. A custom command makes it again when one of these files changes.
file(GLOB_RECURSE _hot_id_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
    "${PROJECT_SOURCE_DIR}/include/hot/*.h")
list(REMOVE_ITEM _hot_id_sources "${CMAKE_CURRENT_SOURCE_DIR}/build_id.cpp")
list(JOIN _hot_id_sources "\n" _hot_id_list)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/translator_sources.txt" CONTENT "${_hot_id_list}\n")
set(_hot_id_header "${CMAKE_CURRENT_BINARY_DIR}/generated/translator_build_id.h")
add_custom_command(OUTPUT "${_hot_id_header}"
    COMMAND ${CMAKE_COMMAND} -DLIST=${CMAKE_CURRENT_BINARY_DIR}/translator_sources.txt
        -DROOT=${PROJECT_SOURCE_DIR} -DOUT=${_hot_id_header} -P ${PROJECT_SOURCE_DIR}/cmake/HotTranslatorBuildId.cmake
    DEPENDS ${_hot_id_sources} "${PROJECT_SOURCE_DIR}/cmake/HotTranslatorBuildId.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/translator_sources.txt"
    COMMENT "Computing the translator build id" VERBATIM)
target_sources(hotc_lib PRIVATE build_id.cpp "${_hot_id_header}")
set_source_files_properties(build_id.cpp PROPERTIES OBJECT_DEPENDS "${_hot_id_header}")
target_include_directories(hotc_lib PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# A new libclang changes the parse, so the id also has the path of the library. build_id.cpp
# adds the change time and the size of the file at run time.
hot_c_string(HOT_LIBCLANG_FILE_C "${HOT_LIBCLANG_FILE}")
target_compile_definitions(hotc_lib PRIVATE HOT_LIBCLANG_FILE_PATH="${HOT_LIBCLANG_FILE_C}")
target_include_directories(hotc_lib PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_include_directories(hotc_lib PRIVATE ${CLANG_C_INCLUDE_DIR})
# The export holds no path of libclang. HotConfig.cmake finds the library for the consumer.
target_link_libraries(hotc_lib PUBLIC $<BUILD_INTERFACE:${HOT_LIBCLANG_TARGET}>)
target_link_libraries(hotc_lib PRIVATE $<BUILD_INTERFACE:foonathan::lexy::core>)
# hot_runtime has hot::mingw_target_flags (command_line.cpp) for the parse of a MinGW target.
target_link_libraries(hotc_lib PUBLIC hot_runtime)
target_link_libraries(hotc_lib PRIVATE ${CMAKE_DL_LIBS}) # dladdr: the stamp of the libclang file
# The translator builds with the standard of the project (default C++17). The parse of the native
# headers uses the standard of the host (HOT_CXX_STANDARD, include/hot/config.h).
hot_effective_cxx_standard(HOT_HOST_CXX_STANDARD hot_runtime_core)
target_compile_definitions(hotc_lib PRIVATE HOT_CXX_STANDARD=${HOT_HOST_CXX_STANDARD})
if(HOT_PORTABLE)
    # A portable build holds no build path. The empty value means: the caller or libclang decides.
    target_compile_definitions(hotc_lib PRIVATE HOT_RESOURCE_DIR="")
else()
    hot_c_string(CLANG_RESOURCE_DIR_C "${CLANG_RESOURCE_DIR}")
    target_compile_definitions(hotc_lib PRIVATE HOT_RESOURCE_DIR="${CLANG_RESOURCE_DIR_C}")
    # The target and the sysroot of the parse: the same as for the script modules. An empty value
    # adds no flag (the default of libclang).
    hot_c_string(HOT_PARSE_SYSROOT_C "${HOT_SCRIPT_SYSROOT}")
    target_compile_definitions(hotc_lib PRIVATE HOT_PARSE_TARGET="${HOT_HOTC_TARGET}"
        HOT_PARSE_SYSROOT="${HOT_PARSE_SYSROOT_C}")
endif()
# HOT_TRANSLATOR_OPTIMIZE: a Debug build compiles the translator with optimization and keeps the
# debug information. An unoptimized translator is about 4 times slower, and each script translate
# runs in it. Other configurations are not changed. Set the option OFF for a sanitizer run, for
# coverage or to step through the translator in a debugger.
option(HOT_TRANSLATOR_OPTIMIZE "Compile the translator with optimization in Debug builds" ON)
if(HOT_TRANSLATOR_OPTIMIZE)
    if(MSVC)
        # The run-time checks of the Debug flags do not work with /O2.
        string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        target_compile_options(hotc_lib PRIVATE "$<$<CONFIG:Debug>:/O2>")
    else()
        target_compile_options(hotc_lib PRIVATE "$<$<CONFIG:Debug>:-O2>")
    endif()
endif()
add_library(hot::hotc_lib ALIAS hotc_lib)

# The DLL of libclang (Windows, HOT_LIBCLANG_DLL from cmake/HotDownloadLlvm.cmake). The loader finds it
# beside the executable, so the build copies it to the folder of hotc.exe, hot-ls.exe and the tests.
# All of them link hotc_lib, so the copy occurs before their link.
if(HOT_LIBCLANG_DLL)
    add_custom_target(hot_libclang_dll
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:hotc>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HOT_LIBCLANG_DLL}" "$<TARGET_FILE_DIR:hotc>"
        COMMENT "Copy libclang.dll to the folder of the executables"
        VERBATIM)
    add_dependencies(hotc_lib hot_libclang_dll)
    if(HOT_INSTALL)
        install(FILES "${HOT_LIBCLANG_DLL}" DESTINATION ${CMAKE_INSTALL_BINDIR})
        # The compiler headers of the release (stddef.h and others). The parse needs them. The
        # SDK has them in lib/clang/<major>/include. libclang.dll in bin/ finds this folder itself,
        # and HotConfig.cmake gives it to hotc. Only the headers go in: the libraries are not needed.
        if(HOT_CLANG_RESOURCE_DIR)
            get_filename_component(_hot_res_name "${HOT_CLANG_RESOURCE_DIR}" NAME)
            install(DIRECTORY "${HOT_CLANG_RESOURCE_DIR}/include"
                DESTINATION ${CMAKE_INSTALL_LIBDIR}/clang/${_hot_res_name})
        endif()
    endif()
endif()
