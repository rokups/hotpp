# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# hot_add_script_modules: build script modules (the module form) with the tool hotc.
#
#   hot_add_script_modules(TARGET name SCRIPTS a.hot b.hot
#                          [INCLUDES dir...] [FLAGS cxxflag...] [DEPENDS file...]
#                          [OUT_DIR dir] [AFTER target] [HOST target] [HOTC_ARGS arg...])
#
# The function makes one custom target "name". The target makes the library
# OUT_DIR/<script name>.g<n><suffix> for each script. The suffix is CMAKE_SHARED_MODULE_SUFFIX
# (.so, or .dll on Windows). OUT_DIR defaults to ${CMAKE_BINARY_DIR}/hot_scripts. Load such a
# library with hot::module_from_library. The variable HOT_SCRIPTS_<TARGET>_LIBRARIES gets the paths.
# HOTC_ARGS are extra arguments for hotc. The generation is 1; the option --gen n in HOTC_ARGS
# sets another one (the tests build later generations this way).
# FLAGS are compile flags (--cxxflag). The generations of one class share a slot file in OUT_DIR.
# Build generation 2 after generation 1: give AFTER the target of generation 1.
# HOST is the executable that loads the libraries. On Windows each library DLL links the import
# library of HOST (hotc --host-implib), so HOST builds first. Other systems ignore HOST.
# The compiler of the libraries is HOT_SCRIPT_COMPILER (default: CMAKE_CXX_COMPILER). A
# non-empty HOT_HOTC_TARGET or HOT_SCRIPT_SYSROOT gives hotc --target or --sysroot.
# The hotc call always has the include dir of Hot++ (HOT_INCLUDE_DIR) as the first -I.
# INCLUDES come after it. The target "TARGET_migrate" (not in "all") runs "hotc --migrate --check".
# HotScripts.cmake includes this file. The function uses its helpers.
function(hot_add_script_modules)
    cmake_parse_arguments(A "" "TARGET;OUT_DIR;AFTER;HOST" "SCRIPTS;INCLUDES;FLAGS;DEPENDS;HOTC_ARGS" ${ARGN})
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "hot_add_script_modules: unknown arguments: ${A_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT A_TARGET OR NOT A_SCRIPTS)
        message(FATAL_ERROR "hot_add_script_modules needs TARGET and SCRIPTS")
    endif()
    set(A_GEN 1)
    list(FIND A_HOTC_ARGS --gen gen_at)
    if(NOT gen_at EQUAL -1)
        math(EXPR gen_at "${gen_at} + 1")
        list(GET A_HOTC_ARGS ${gen_at} A_GEN)
    endif()

    # The format library of "${...}". The backend of hotc adds the fmt include directory and the define.
    hot_effective_cxx_standard(std_num "")
    hot_format_library(format_lib ${std_num})
    set(fmt_flags "")
    if(format_lib STREQUAL "fmt")
        hot_provide_fmt()
        get_property(fmt_dir GLOBAL PROPERTY HOT_FMT_INCLUDE_DIR)
        set(fmt_flags -DFMT_HEADER_ONLY)
        if(fmt_dir)
            list(APPEND fmt_flags -I${fmt_dir})
        endif()
    endif()

    set(scripts "")
    foreach(s ${A_SCRIPTS})
        get_filename_component(abs ${s} ABSOLUTE)
        list(APPEND scripts ${abs})
    endforeach()
    # The include dir of Hot++ comes first. A caller does not need to pass it in INCLUDES.
    set(args -I ${HOT_INCLUDE_DIR})
    # The target and the sysroot of the parse and of the modules (a cross build, for example MinGW).
    if(HOT_HOTC_TARGET)
        list(APPEND args --target ${HOT_HOTC_TARGET})
    endif()
    if(HOT_SCRIPT_SYSROOT)
        list(APPEND args --sysroot ${HOT_SCRIPT_SYSROOT})
    endif()
    # The compiler of the modules. Default: the build compiler.
    set(script_cxx "${HOT_SCRIPT_COMPILER}")
    if(NOT script_cxx)
        set(script_cxx "${CMAKE_CXX_COMPILER}")
    endif()
    # hotc at build time takes a Clang resource directory. It does not search PATH. The module compiler
    # also gets it, so it comes from that compiler, and only when it is Clang.
    if(script_cxx STREQUAL CMAKE_CXX_COMPILER)
        set(script_is_clang OFF)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            set(script_is_clang ON)
        endif()
    else()
        # An explicit HOT_SCRIPT_COMPILER. Only its file name tells the compiler kind.
        get_filename_component(script_cxx_name "${script_cxx}" NAME)
        set(script_is_clang OFF)
        if(script_cxx_name MATCHES "clang")
            set(script_is_clang ON)
        endif()
    endif()
    if(script_is_clang)
        _hot_resource_dir(res_dir "${script_cxx}")
        if(res_dir)
            list(APPEND args --resource-dir ${res_dir})
        endif()
    endif()
    foreach(i ${A_INCLUDES})
        list(APPEND args -I ${i})
    endforeach()
    foreach(f ${A_FLAGS})
        list(APPEND args --cxxflag ${f})
    endforeach()
    list(APPEND args --std=c++${std_num})
    # The view type of "T[]". The default "hot" needs no flag.
    if(HOT_VIEW_TYPE STREQUAL "std")
        list(APPEND args --view=std)
    endif()

    if(NOT A_OUT_DIR)
        set(A_OUT_DIR ${CMAKE_BINARY_DIR}/hot_scripts)
    endif()
    set(outputs "")
    foreach(s ${A_SCRIPTS})
        get_filename_component(stem ${s} NAME_WLE)
        list(APPEND outputs ${A_OUT_DIR}/${stem}.g${A_GEN}${CMAKE_SHARED_MODULE_SUFFIX})
    endforeach()
    # The translate step and the migrate target share these arguments, so they cannot drift.
    set(hotc_args --cxx ${script_cxx} ${args} ${A_HOTC_ARGS})
    add_custom_target(${A_TARGET}_migrate
        COMMAND hot::hotc --migrate --check ${scripts} ${hotc_args}
        COMMENT "hotc --migrate --check (${A_TARGET})" VERBATIM)
    # Windows: a module DLL links the import library of the host, so it reaches the runtime
    # symbols of the host. So the host builds first.
    set(host_depends "")
    set(host_args_hotc "")
    if(A_HOST AND WIN32)
        set(host_args_hotc --host-implib $<TARGET_LINKER_FILE:${A_HOST}>)
        set(host_depends ${A_HOST})
    endif()
    # hotc writes a depfile: the headers and the imported scripts that the translation read. Only
    # the Ninja and the Makefile generators support DEPFILE. The policy CMP0116 NEW makes the
    # depfile path rules the same for both generators. The depfile path is absolute anyway.
    if(POLICY CMP0116)
        cmake_policy(SET CMP0116 NEW)
    endif()
    set(depfile_args "")
    set(depfile_opts "")
    if(CMAKE_GENERATOR MATCHES "^Ninja|^Unix Makefiles" AND NOT CMAKE_VERSION VERSION_LESS 3.20)
        list(GET outputs 0 first_output)
        set(depfile ${first_output}.d)
        set(depfile_args --depfile ${depfile})
        set(depfile_opts DEPFILE ${depfile})
    endif()
    add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${A_OUT_DIR}
        COMMAND hot::hotc ${scripts} --out-dir ${A_OUT_DIR}
                ${hotc_args} ${host_args_hotc} --gen ${A_GEN} ${depfile_args}
        ${depfile_opts}
        DEPENDS hot::hotc ${scripts} ${A_DEPENDS} ${host_depends}
        COMMENT "hotc: generation ${A_GEN} of ${A_SCRIPTS}"
        VERBATIM)
    # Windows with HOST: the host cannot depend on the target (a cycle), so a full build makes it.
    set(all_arg "")
    if(host_depends)
        set(all_arg ALL)
    endif()
    add_custom_target(${A_TARGET} ${all_arg} DEPENDS ${outputs})
    if(A_AFTER)
        add_dependencies(${A_TARGET} ${A_AFTER})
    endif()
    set(HOT_SCRIPTS_${A_TARGET}_LIBRARIES ${outputs} PARENT_SCOPE)
    # The language server gets a script host with the same scripts, includes and flags.
    hot_script_host(NAME ${A_TARGET} SCRIPTS ${scripts}
                    INCLUDES ${A_INCLUDES} FLAGS ${A_FLAGS} ${fmt_flags})
endfunction()
