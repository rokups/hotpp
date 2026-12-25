# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# hot_add_mod: build a mod library for a shipped game with the mod SDK of the game.
#
#   hot_add_mod(NAME mod SDK dir ROOT dir GLOBS pattern... [EXCLUDE pattern...]
#               [OUT_DIR dir] [HOST_IMPLIB file] [DEPENDS target...])
#
# SDK is the folder "hot/sdk" of the game: compile_flags.txt and the packed headers
# (hotscript_pack_headers), hot_aot_identity.txt, hot_aot_slots.txt and hot_aot_preludes/ (hotc --aot). The files
# must exist at build time only. ROOT and GLOBS select the scripts with the glob rule of
# hot_add_scripts. The unit name of a script is its path relative to ROOT without ".hot".
# A unit that the game has replaces the game script through its override slots. Each other unit
# adds a script. The function makes the target "name" (in "all"). The target writes
# OUT_DIR/<name>/mod.json and one library for all units: OUT_DIR/<name>/<name>.so (.dll on
# Windows). One call is one group of scripts and one library. OUT_DIR defaults to ${CMAKE_BINARY_DIR}/mods. Copy the folder <name> to the
# folder "mods" of the game. DEPENDS: targets that make the SDK (an in-tree test).
# The tool is HOT_HOTC_EXECUTABLE, else the target hot::hotc. The compiler is HOT_SCRIPT_COMPILER,
# else CMAKE_CXX_COMPILER. On Linux and macOS this is clang++ (or g++).
# Windows: HOST_IMPLIB is the import library of the game (hotc --host-implib), and cl.exe or
# clang-cl compiles. shortcut: the Windows branch is not verified, no Windows build ran it.
# When SDK/compile_flags.txt exists at configure time, the function also writes the hot-ls host
# file ${HOT_HOSTS_DIR}/<name>.json with the include folders of the pack.
function(hot_add_mod)
    cmake_parse_arguments(A "" "NAME;SDK;ROOT;OUT_DIR;HOST_IMPLIB" "GLOBS;EXCLUDE;DEPENDS" ${ARGN})
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "hot_add_mod: unknown arguments: ${A_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT A_NAME OR NOT A_SDK OR NOT A_ROOT OR NOT A_GLOBS)
        message(FATAL_ERROR "hot_add_mod needs NAME, SDK, ROOT and GLOBS")
    endif()
    get_filename_component(root "${A_ROOT}" ABSOLUTE)
    get_filename_component(sdk "${A_SDK}" ABSOLUTE)
    if(NOT A_OUT_DIR)
        set(A_OUT_DIR ${CMAKE_BINARY_DIR}/mods)
    endif()
    set(mod_dir ${A_OUT_DIR}/${A_NAME})
    # The same scan and the same glob rule as hot_add_scripts.
    file(GLOB_RECURSE all RELATIVE "${root}" CONFIGURE_DEPENDS "${root}/*.hot" "${root}/*.cpp")
    set(scripts "")
    set(units "")
    set(outputs ${mod_dir}/mod.json ${mod_dir}/${A_NAME}${CMAKE_SHARED_MODULE_SUFFIX})
    foreach(rel ${all})
        set(take OFF)
        foreach(p ${A_GLOBS})
            _hot_glob_regex(re "${p}")
            if(rel MATCHES "${re}")
                set(take ON)
            endif()
        endforeach()
        foreach(p ${A_EXCLUDE})
            _hot_glob_regex(re "${p}")
            if(rel MATCHES "${re}")
                set(take OFF)
            endif()
        endforeach()
        if(take)
            string(REGEX REPLACE "\\.hot$" "" unit "${rel}")
            list(APPEND scripts "${root}/${rel}")
            list(APPEND units "${unit}")
        endif()
    endforeach()
    if(NOT scripts)
        message(FATAL_ERROR "hot_add_mod: no script in ${root} matches ${A_GLOBS} (mod ${A_NAME})")
    endif()
    if(HOT_HOTC_EXECUTABLE)
        get_filename_component(hotc "${HOT_HOTC_EXECUTABLE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        set(hotc_dep "${hotc}")
    else()
        set(hotc "$<TARGET_FILE:hot::hotc>")
        set(hotc_dep hot::hotc)
    endif()
    set(cxx "${HOT_SCRIPT_COMPILER}")
    if(NOT cxx)
        set(cxx "${CMAKE_CXX_COMPILER}")
    endif()
    # The depfile has the SDK files and the headers of the scripts. A file of it can be absent at configure
    # time. shortcut: only the Ninja and the Makefile generators support DEPFILE; with another generator,
    # an SDK update needs a rebuild of the target.
    set(depfile_args "")
    set(depfile_opts "")
    if(CMAKE_GENERATOR MATCHES "^Ninja|^Unix Makefiles" AND NOT CMAKE_VERSION VERSION_LESS 3.20)
        if(POLICY CMP0116)
            cmake_policy(SET CMP0116 NEW)
        endif()
        set(depfile ${CMAKE_CURRENT_BINARY_DIR}/${A_NAME}_mod.d)
        set(depfile_args "-DDEPFILE=${depfile}")
        set(depfile_opts DEPFILE ${depfile})
    endif()
    add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${CMAKE_COMMAND} "-DNAME=${A_NAME}" "-DSDK=${sdk}" "-DSCRIPTS=${scripts}" "-DUNITS=${units}"
                "-DHOTC=${hotc}" "-DCXX=${cxx}" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/${A_NAME}_mod"
                "-DMOD_DIR=${mod_dir}" "-DSUFFIX=${CMAKE_SHARED_MODULE_SUFFIX}" "-DHOST_IMPLIB=${A_HOST_IMPLIB}"
                ${depfile_args}
                -P ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/HotModBuild.cmake
        DEPENDS ${hotc_dep} ${scripts} ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/HotModBuild.cmake ${A_DEPENDS}
        ${depfile_opts}
        COMMENT "hot_add_mod: ${A_NAME} (${units})"
        VERBATIM)
    add_custom_target(${A_NAME} ALL DEPENDS ${outputs})
    if(A_DEPENDS)
        add_dependencies(${A_NAME} ${A_DEPENDS})
    endif()
    # hot-ls: the include folders of the pack, when the SDK exists already.
    if(EXISTS "${sdk}/compile_flags.txt")
        _hot_mod_sdk_flags("${sdk}" includes flags std)
        hot_script_host(NAME ${A_NAME} SCRIPT_DIRS ${root} INCLUDES ${includes} FLAGS ${flags})
    endif()
endfunction()

# The -I folders (absolute), the -D flags and the C++ standard number of SDK/compile_flags.txt.
function(_hot_mod_sdk_flags sdk out_includes out_flags out_std)
    file(STRINGS "${sdk}/compile_flags.txt" lines)
    set(includes "")
    set(flags "")
    set(std 17)
    foreach(l ${lines})
        if(l MATCHES "^-I(.+)$")
            list(APPEND includes "${sdk}/${CMAKE_MATCH_1}")
        elseif(l MATCHES "^-D")
            list(APPEND flags "${l}")
        elseif(l MATCHES "^-std=[a-z]+\\+\\+([0-9]+)$")
            set(std ${CMAKE_MATCH_1})
        endif()
    endforeach()
    set(${out_includes} ${includes} PARENT_SCOPE)
    set(${out_flags} ${flags} PARENT_SCOPE)
    set(${out_std} ${std} PARENT_SCOPE)
endfunction()
