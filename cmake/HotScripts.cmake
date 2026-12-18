# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# hot_add_scripts: compile scripts with the tool hotc. There are two modes.
#
#   hot_add_scripts(TARGET name SCRIPTS a.hot b.hot
#                   [INCLUDES dir...] [FLAGS cxxflag...] [DEPENDS file...]
#                   [OUT_DIR dir] [AFTER target] [HOST target] [HOTC_ARGS arg...])
#   hot_add_scripts(TARGET name SCRIPTS a.hot b.hot AOT [OPTIMIZED]
#                   [INCLUDES dir...] [PRELUDES file...] [FLAGS hotc-flag...]
#                   [DEPENDS file...] [OUT_DIR dir] [HOTC_ARGS arg...]
#                   [HOST_TARGET target] [PRELUDE_SUFFIX suffix])
#   hot_add_scripts(TARGET program ROOT dir GLOBS pattern... [EXCLUDE pattern...] [PRELUDES file...]
#                   [EMBEDDED_DIRS dir...] [OPTIMIZED] [the other options of the AOT mode, except UNIT_ROOT])
#
# The ROOT form is the AOT mode for one program. It makes the AOT library "program_scripts" and links
# it into "program". The scripts are the files below ROOT that match a GLOBS pattern and no EXCLUDE
# pattern. A pattern matches the path below ROOT: "*" matches each character, also "/", and "?"
# matches one character. CMake scans ROOT again at each build (CONFIGURE_DEPENDS). The unit name is
# the path below ROOT. No match is valid: the table then has no script. With PRELUDE_SUFFIX, a match
# that ends with the suffix is a prelude. The prelude order is: these preludes sorted by path, then
# PRELUDES. The table (include/hot/aot.h) holds the patterns and the prelude names. A program links
# one table, so a second ROOT call for the same program is an error. ROOT and SCRIPTS in one call
# are an error.
# The defaults of hot_register_script_defaults apply: RUNTIME_TARGET, PRELUDE_SUFFIX, and the default
# preludes, which go first in the prelude order. PARSE_TARGET and HOST_TARGET default to the program.
# The library gets the usage requirements of the program and of the libraries that it links.
# EMBEDDED_DIRS hold documents of the type of hot_register_embedded_type. The function writes one hot-ls
# host with the name of the program: the script dirs are ROOT and EMBEDDED_DIRS, with the prelude suffix
# and the embedded rule. This host also exists for a table with no script.
# MIGRATION-TEMP: the SCRIPTS forms stay until the old modes go (doc/plan-single-aot-mode.md, step 8).
#
# The function also calls hot_script_host with the name TARGET. The host has the scripts
# and the INCLUDES. In the default mode it has the FLAGS too. The language server uses
# the host for completion.
#
# Default mode (no AOT): the function only runs hotc. It makes one custom target "name".
# The target makes the library OUT_DIR/<script name>.g<n><suffix> for each script. The suffix is
# CMAKE_SHARED_MODULE_SUFFIX (.so, or .dll on Windows). OUT_DIR
# defaults to ${CMAKE_BINARY_DIR}/hot_scripts. Load such a library with
# hot::module_from_library. The variable HOT_SCRIPTS_<TARGET>_LIBRARIES gets the paths.
# HOTC_ARGS are extra arguments for hotc, in both modes. The generation is 1; the option
# --gen n in HOTC_ARGS sets another one (the tests build later generations this way).
# FLAGS are compile flags (--cxxflag). The generations of one class
# share a slot file in OUT_DIR. Build generation 2 after generation 1: give AFTER the
# target of generation 1.
# HOST is the executable that loads the libraries. On Windows each library DLL links the import
# library of HOST (hotc --host-implib), so HOST builds first. Other systems ignore HOST.
# The compiler of the libraries is HOT_SCRIPT_COMPILER (default: CMAKE_CXX_COMPILER). A
# non-empty HOT_HOTC_TARGET or HOT_SCRIPT_SYSROOT gives hotc --target or --sysroot, in both modes.
#
# The target "TARGET_migrate" (not in "all") runs "hotc --migrate --check" on SCRIPTS.
#
# In both modes, the hotc call always has the include dir of Hot++ (HOT_INCLUDE_DIR) as the
# first -I. INCLUDES come after it.
#
# AOT mode (design M7): the function runs "hotc --aot" and makes the static library "name"
# from the generated C++. The library defines hot::aot_table (include/hot/aot.h). It links
# hot_runtime_core (PUBLIC). A program that also links hot::aot has no loader, no reload and
# no Clang. A program that links the loader can call Loader::load_aot(hot::aot_table).
# INCLUDES are the include dirs of the translator and of the compile. FLAGS are flags
# for hotc. OUT_DIR defaults to ${CMAKE_BINARY_DIR}/hot_aot/<name>. AOT mode has no AFTER
# and always uses generation 1. PRELUDES is only for AOT mode.
# The unit name of a script is its name without ".hot": a ".cpp" script keeps ".cpp". UNIT_ROOT
# makes it the path below the root. A script that ends with ".cpp.hot" is an error. PARSE_TARGET gives hotc the include dirs and the compile definitions of a target
# (--includes-file, --defines-file, one file for each configuration). RUNTIME_TARGET is linked
# instead of hot::runtime_core. With a multi-config generator OUT_DIR gets the part $<CONFIG>.
# OPTIMIZED (AOT mode only) passes "--aot-optimized" to hotc. An optimized AOT library has no
# slots, so no override and no reload is possible.
#
# The cache option HOT_SCRIPT_MODE of the Hot++ build (AOT or AOT_OPTIMIZED) sets HOT_SCRIPT_AOT.
# Then each call acts as if it has AOT, and AOT_OPTIMIZED also adds OPTIMIZED. A call without AOT
# then loses AFTER, HOST and "--gen N" of HOTC_ARGS. Its FLAGS become compile options of the
# library. The generated code gets the define __HOTPP_AOT__. The hosts of hot_add_host with a
# mode other than AOT keep their mode and their scripts.
#
# String interpolation "${...}": the C++ standard picks the format library at build time
# (cmake/HotFormat.cmake). The standard comes from hot_effective_cxx_standard: the property
# CXX_STANDARD of the target, else CMAKE_CXX_STANDARD, else the Hot++ default 17.
# A standard less than 20 selects fmt. C++20 and later select std::format, unless the CMake
# option HOT_USE_FMT is ON. With fmt, the function gets fmt (HOT_FMT_PROVIDER: an installed
# package, else CPM.cmake, by default) and gives the compile the fmt include directory.
# In AOT mode the library "name" links the target hot_fmt (fmt). There is no runtime switch.
# The include dir of Hot++. It is relative to this file, so it works in a consumer project.
# It is an internal cache variable, so a project that uses add_subdirectory sees it in every scope.
# The installed package config (HotConfig.cmake) sets the variable first. Then this file keeps it.
if(NOT DEFINED HOT_INCLUDE_DIR)
    get_filename_component(_hot_include_dir "${CMAKE_CURRENT_LIST_DIR}/../include" ABSOLUTE)
    set(HOT_INCLUDE_DIR "${_hot_include_dir}" CACHE INTERNAL "The include dir of Hot++")
endif()

# HOT_HOTC_EXECUTABLE (cache variable): the path of a prebuilt hotc that runs on the build host.
# The AOT step runs hotc on the host, also in a cross build (web, iOS, Android, UWP). When the
# variable is set, the AOT custom command runs this file and depends on it. The project does
# not use the target hot::hotc. When it is not set and the build is a cross build with no
# target hot::hotc, hot_add_scripts stops with an error. The variable wins over the target in AOT
# mode only. The mode without AOT still runs hot::hotc. The file must exist at build time. See doc/cmake-scripts.md, "Cross builds".
set(HOT_HOTC_EXECUTABLE "" CACHE FILEPATH "Prebuilt hotc that runs on the build host (AOT mode, cross builds)")

# Sets the variable named by "out" to the Clang resource directory of the compiler "cxx".
# It uses CLANG_RESOURCE_DIR if set. Else it asks "cxx" (Clang only). Empty if unknown.
# A Windows compiler (.exe) on a different build host is not asked. Its path is not a host path.
function(_hot_resource_dir out cxx)
    set(dir "${CLANG_RESOURCE_DIR}")
    if(NOT dir AND NOT MSVC AND NOT (cxx MATCHES "\\.exe$" AND NOT CMAKE_HOST_WIN32))
        execute_process(COMMAND ${cxx} -print-resource-dir
                        OUTPUT_VARIABLE dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

# Sets "out" to one regular expression that matches a path when one of the glob patterns matches it.
# The glob rule of the AOT table (include/hot/aot.h): "*" matches each character, also "/", and "?"
# matches one character. Each other character matches only itself.
function(_hot_glob_regex out)
    set(alts "")
    foreach(p ${ARGN})
        string(REGEX REPLACE "([][\\\\.^$|()+])" "\\\\\\1" p "${p}")
        string(REPLACE "*" ".*" p "${p}")
        string(REPLACE "?" "." p "${p}")
        list(APPEND alts "${p}")
    endforeach()
    list(JOIN alts "|" alts)
    set(${out} "^(${alts})$" PARENT_SCOPE)
endfunction()

# hot_register_script_defaults(RUNTIME_TARGET target PRELUDES file... PRELUDE_SUFFIX suffix)
#
# The defaults of each ROOT call of hot_add_scripts. A host library (for example Core.HotScript) calls
# it one time. RUNTIME_TARGET and PRELUDE_SUFFIX apply when the call does not give them. PRELUDES go
# first in the prelude order: these preludes, the sorted user preludes, then the PRELUDES of the call.
# The environment hash depends on this order.
function(hot_register_script_defaults)
    cmake_parse_arguments(A "" "RUNTIME_TARGET;PRELUDE_SUFFIX" "PRELUDES" ${ARGN})
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "hot_register_script_defaults: unknown arguments: ${A_UNPARSED_ARGUMENTS}")
    endif()
    set(preludes "")
    foreach(p ${A_PRELUDES})
        get_filename_component(abs "${p}" ABSOLUTE)
        list(APPEND preludes "${abs}")
    endforeach()
    set_property(GLOBAL PROPERTY HOT_DEFAULT_RUNTIME_TARGET "${A_RUNTIME_TARGET}")
    set_property(GLOBAL PROPERTY HOT_DEFAULT_PRELUDES "${preludes}")
    set_property(GLOBAL PROPERTY HOT_DEFAULT_PRELUDE_SUFFIX "${A_PRELUDE_SUFFIX}")
endfunction()

# hot_register_embedded_type(SUFFIX suffix PREFIX_FILE file HANDLERS_FILE file [UNIT_PREFIX prefix])
#
# A document type with embedded scripts, for example ".rml" (RmlUI). The EMBEDDED_DIRS of hot_add_scripts
# hold such documents. A document with code is a unit: "<dir>/<path><suffix>" has the unit name
# "<UNIT_PREFIX>/<path><suffix>", as the script source of the run time names it. The build runs
# "hotc --mask-embedded" with PREFIX_FILE and "--handlers HANDLERS_FILE" on each document, so the text
# and the hash agree with the run time. The hot-ls host gets the rule too.
#   * CMake must know the unit list at configure time, and hotc writes no file for a document with no code.
#     So a text check (_hot_embedded_has_code) selects the documents. Each document is a configure
#     dependency, and the scan runs again at each build. The check can select a document that hotc then
#     rejects (a rare case). The build step (HotMaskEmbedded.cmake) then stops with a message that names it.
#   * The units must be below one root, so a staging folder (<binary dir>/<program>_aot_stage) gets a copy
#     of each script (configure_file, so a change runs CMake again), and hotc writes the masked units in it.
# shortcut: one type for each build, register a second suffix when a project needs two.
function(hot_register_embedded_type)
    cmake_parse_arguments(A "" "SUFFIX;PREFIX_FILE;HANDLERS_FILE;UNIT_PREFIX" "" ${ARGN})
    if(A_UNPARSED_ARGUMENTS OR NOT A_SUFFIX OR NOT A_PREFIX_FILE OR NOT A_HANDLERS_FILE)
        message(FATAL_ERROR "hot_register_embedded_type needs SUFFIX, PREFIX_FILE and HANDLERS_FILE")
    endif()
    get_property(old GLOBAL PROPERTY HOT_EMBEDDED_SUFFIX)
    if(old AND NOT old STREQUAL A_SUFFIX)
        message(FATAL_ERROR "hot_register_embedded_type: the type ${old} is registered. Only one type is possible")
    endif()
    get_filename_component(prefix "${A_PREFIX_FILE}" ABSOLUTE)
    get_filename_component(handlers "${A_HANDLERS_FILE}" ABSOLUTE)
    set_property(GLOBAL PROPERTY HOT_EMBEDDED_SUFFIX "${A_SUFFIX}")
    set_property(GLOBAL PROPERTY HOT_EMBEDDED_PREFIX_FILE "${prefix}")
    set_property(GLOBAL PROPERTY HOT_EMBEDDED_HANDLERS_FILE "${handlers}")
    set_property(GLOBAL PROPERTY HOT_EMBEDDED_UNIT_PREFIX "${A_UNIT_PREFIX}")
endfunction()

# Sets "out" to TRUE when the document "file" has script code or a handler expression. The check reads
# <script> elements and "on*" attributes of an XML document.
function(_hot_embedded_has_code out file)
    file(READ "${file}" text)
    string(TOLOWER "${text}" text)
    # Remove the XML comments. A regex with a repeated group can crash CMake on a long comment,
    # so this is a loop. An unterminated comment ends at the end of the text, as in hotc.
    set(clean "")
    while(TRUE)
        string(FIND "${text}" "<!--" comment_begin)
        if(comment_begin EQUAL -1)
            string(APPEND clean "${text}")
            break()
        endif()
        string(SUBSTRING "${text}" 0 ${comment_begin} head)
        string(APPEND clean "${head}")
        math(EXPR comment_body "${comment_begin} + 4")
        string(SUBSTRING "${text}" ${comment_body} -1 text)
        string(FIND "${text}" "-->" comment_end)
        if(comment_end EQUAL -1)
            break()
        endif()
        math(EXPR comment_end "${comment_end} + 3")
        string(SUBSTRING "${text}" ${comment_end} -1 text)
    endwhile()
    set(text "${clean}")
    set(has_code FALSE)
    string(REGEX MATCHALL "<script([ \t\r\n][^>]*)?>" tags "${text}")
    foreach(tag ${tags})
        if(NOT tag MATCHES "src")
            set(has_code TRUE)
        endif()
    endforeach()
    # A tag with "src" is a unit only when the body has code.
    if(text MATCHES "<script[ \t\r\n][^>]*src[^>]*>[ \t\r\n]*[^ \t\r\n<]")
        set(has_code TRUE)
    endif()
    # A handler expression (an "on*" attribute without the prefix "sound:" or "event:") gets a stub
    # in the inline unit, also in a document without a script block. The name rule is the rule of
    # hot::append_handler_stubs: "on" and at least one more character. The regex is a cheap filter:
    # it also selects a handler in a comment or in text, and then the mask step writes an empty unit.
    # shortcut: only the start of the value counts, so "sound:a.wav; Foo()" in a document without
    # a script block is not selected and Foo() gets no stub; use a hotc scan here when this is needed.
    if(NOT has_code)
        string(REGEX MATCHALL "[ \t\r\n]on[^ \t\r\n=/>\"']+[ \t\r\n]*=[ \t\r\n]*(\"[^\"]*\"|'[^']*')"
            handlers "${text}")
        foreach(handler ${handlers})
            if(NOT handler MATCHES "=[ \t\r\n]*[\"'][ \t]*(sound|event):"
                AND handler MATCHES "=[ \t\r\n]*[\"'][^\"']*[^ \t\r\n\"']")
                set(has_code TRUE)
            endif()
        endforeach()
    endif()
    set(${out} ${has_code} PARENT_SCOPE)
endfunction()

# The EMBEDDED_DIRS part of the ROOT form (hot_register_embedded_type). It reads the variables of
# hot_add_scripts and sets A_SCRIPTS, A_UNIT_ROOT and A_EMBEDDED_DIRS there.
function(_hot_add_embedded_units)
    get_property(suffix GLOBAL PROPERTY HOT_EMBEDDED_SUFFIX)
    get_property(prefix_file GLOBAL PROPERTY HOT_EMBEDDED_PREFIX_FILE)
    get_property(stub_file GLOBAL PROPERTY HOT_EMBEDDED_HANDLERS_FILE)
    get_property(unit_prefix GLOBAL PROPERTY HOT_EMBEDDED_UNIT_PREFIX)
    if(NOT suffix)
        message(FATAL_ERROR "hot_add_scripts: EMBEDDED_DIRS needs hot_register_embedded_type (target ${game})")
    endif()
    if(unit_prefix)
        string(APPEND unit_prefix "/")
    endif()
    set(stage "${CMAKE_CURRENT_BINARY_DIR}/${game}_aot_stage")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${prefix_file}")
    if(HOT_HOTC_EXECUTABLE)
        get_filename_component(hotc_cmd "${HOT_HOTC_EXECUTABLE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        set(hotc_dep "${hotc_cmd}")
    elseif(CMAKE_CROSSCOMPILING AND NOT TARGET hot::hotc)
        message(FATAL_ERROR "hot_add_scripts: EMBEDDED_DIRS needs a hotc that runs on the build host. "
            "Pass its path: -DHOT_HOTC_EXECUTABLE=/path/to/hotc")
    else()
        set(hotc_cmd $<TARGET_FILE:hot::hotc>)
        set(hotc_dep hot::hotc)
    endif()
    # The scripts go to the staging folder with the same relative path.
    set(staged "")
    foreach(file ${A_SCRIPTS})
        file(RELATIVE_PATH rel "${root}" "${file}")
        configure_file("${file}" "${stage}/${rel}" COPYONLY)
        list(APPEND staged "${stage}/${rel}")
    endforeach()
    set(step "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/HotMaskEmbedded.cmake")
    set(dirs "")
    foreach(dir ${A_EMBEDDED_DIRS})
        get_filename_component(dir "${dir}" ABSOLUTE)
        list(APPEND dirs "${dir}")
        file(GLOB_RECURSE docs CONFIGURE_DEPENDS "${dir}/*${suffix}")
        list(SORT docs)
        foreach(file ${docs})
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
            _hot_embedded_has_code(has_code "${file}")
            if(NOT has_code)
                continue()
            endif()
            file(RELATIVE_PATH rel "${dir}" "${file}")
            set(masked "${stage}/${unit_prefix}${rel}.hot")
            get_filename_component(masked_dir "${masked}" DIRECTORY)
            add_custom_command(OUTPUT "${masked}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${masked_dir}"
                COMMAND ${CMAKE_COMMAND} -DHOTC=${hotc_cmd} -DDOC=${file} -DPREFIX=${prefix_file}
                    -DHANDLERS=${stub_file} -DOUT=${masked} -P "${step}"
                DEPENDS ${hotc_dep} "${file}" "${prefix_file}" "${stub_file}" "${step}"
                COMMENT "hotc --mask-embedded: ${unit_prefix}${rel}"
                VERBATIM)
            list(APPEND staged "${masked}")
        endforeach()
    endforeach()
    set(A_SCRIPTS ${staged} PARENT_SCOPE)
    set(A_UNIT_ROOT "${stage}" PARENT_SCOPE)
    set(A_EMBEDDED_DIRS ${dirs} PARENT_SCOPE)
endfunction()

# The ROOT form: the scripts library "lib" gets the usage requirements of the program "game": the include
# folders, defines and options, also of the libraries that the program links. The library is static and does
# not need the libraries at link time. A link item that is not a target (a linker flag such as
# -Wl,--whole-archive) is not copied. A target is not linked: a copy of it in the link line of the program
# can give duplicate symbols.
function(_hot_copy_usage_requirements game lib)
    get_target_property(game_libs ${game} LINK_LIBRARIES)
    foreach(game_lib IN LISTS game_libs)
        if(TARGET "${game_lib}")
            if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
                target_link_libraries(${lib} PRIVATE "$<COMPILE_ONLY:${game_lib}>")
            else()
                target_link_libraries(${lib} PRIVATE ${game_lib})
            endif()
        endif()
    endforeach()
    target_include_directories(${lib} PRIVATE $<TARGET_PROPERTY:${game},INCLUDE_DIRECTORIES>)
    target_compile_definitions(${lib} PRIVATE $<TARGET_PROPERTY:${game},COMPILE_DEFINITIONS>)
    target_compile_options(${lib} PRIVATE $<TARGET_PROPERTY:${game},COMPILE_OPTIONS>)
    set_target_properties(${lib} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(${game} PRIVATE ${lib})
endfunction()

function(hot_add_scripts)
    cmake_parse_arguments(A "AOT;OPTIMIZED" "TARGET;ROOT;OUT_DIR;AFTER;HOST;UNIT_ROOT;PARSE_TARGET;RUNTIME_TARGET;HOST_TARGET;PRELUDE_SUFFIX" "SCRIPTS;GLOBS;EXCLUDE;EMBEDDED_DIRS;INCLUDES;PRELUDES;FLAGS;DEPENDS;HOTC_ARGS" ${ARGN})
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "hot_add_scripts: unknown arguments: ${A_UNPARSED_ARGUMENTS}")
    endif()
    if(DEFINED A_ROOT AND DEFINED A_SCRIPTS)
        message(FATAL_ERROR "hot_add_scripts: ROOT and SCRIPTS exclude each other (target ${A_TARGET})")
    endif()
    # The ROOT form: the program A_TARGET links the AOT library ${A_TARGET}_scripts. The scripts are the
    # files below ROOT that match a GLOBS pattern and no EXCLUDE pattern.
    set(game "")
    set(prelude_names "")
    if(DEFINED A_ROOT)
        if(NOT A_TARGET OR NOT A_GLOBS)
            message(FATAL_ERROR "hot_add_scripts: ROOT needs TARGET and GLOBS")
        endif()
        if(NOT TARGET ${A_TARGET})
            message(FATAL_ERROR "hot_add_scripts: the target ${A_TARGET} does not exist")
        endif()
        foreach(o UNIT_ROOT AFTER HOST)
            if(DEFINED A_${o})
                message(FATAL_ERROR "hot_add_scripts: ${o} does not work with ROOT (target ${A_TARGET})")
            endif()
        endforeach()
        get_property(table TARGET ${A_TARGET} PROPERTY HOT_AOT_TABLE)
        if(table)
            message(FATAL_ERROR "hot_add_scripts: the target ${A_TARGET} has the AOT table ${table} already. "
                "A program links one table, so give all patterns to one call")
        endif()
        # The defaults of hot_register_script_defaults. An argument of the call wins.
        get_property(default_preludes GLOBAL PROPERTY HOT_DEFAULT_PRELUDES)
        foreach(o RUNTIME_TARGET PRELUDE_SUFFIX)
            if(NOT A_${o})
                get_property(A_${o} GLOBAL PROPERTY HOT_DEFAULT_${o})
            endif()
        endforeach()
        # The scripts use the headers of the program: the parse and the hot-ls host get its options.
        foreach(o PARSE_TARGET HOST_TARGET)
            if(NOT A_${o})
                set(A_${o} ${A_TARGET})
            endif()
        endforeach()
        foreach(p ${default_preludes})
            get_filename_component(n "${p}" NAME)
            list(APPEND prelude_names "${n}")
        endforeach()
        get_filename_component(root "${A_ROOT}" ABSOLUTE)
        # The scan lists all files. The glob rule of the table filters them, so CMake and the run time agree.
        file(GLOB_RECURSE found CONFIGURE_DEPENDS LIST_DIRECTORIES false RELATIVE "${root}" "${root}/*")
        list(SORT found)
        _hot_glob_regex(include_re ${A_GLOBS})
        _hot_glob_regex(exclude_re ${A_EXCLUDE})
        _hot_glob_regex(prelude_re "*${A_PRELUDE_SUFFIX}")
        set(A_SCRIPTS "")
        set(user_preludes "")
        foreach(rel ${found})
            if(NOT rel MATCHES "${include_re}" OR (A_EXCLUDE AND rel MATCHES "${exclude_re}"))
                continue()
            endif()
            if(A_PRELUDE_SUFFIX AND rel MATCHES "${prelude_re}")
                list(APPEND user_preludes "${root}/${rel}")
                list(APPEND prelude_names "${rel}")
            else()
                list(APPEND A_SCRIPTS "${root}/${rel}")
            endif()
        endforeach()
        # The prelude order of the environment hash: the sorted user preludes, then PRELUDES. The name of
        # a prelude is its path below ROOT, else its file name.
        foreach(p ${A_PRELUDES})
            get_filename_component(abs "${p}" ABSOLUTE)
            file(RELATIVE_PATH rel "${root}" "${abs}")
            if(rel MATCHES "^\\.\\./" OR IS_ABSOLUTE "${rel}")
                get_filename_component(rel "${abs}" NAME)
            endif()
            list(APPEND prelude_names "${rel}")
        endforeach()
        set(host_preludes ${default_preludes} ${A_PRELUDES})
        set(A_PRELUDES ${default_preludes} ${user_preludes} ${A_PRELUDES})
        set(game ${A_TARGET})
        set(A_TARGET ${A_TARGET}_scripts)
        set(A_UNIT_ROOT "${root}")
        set(A_AOT ON)
        set_property(TARGET ${game} PROPERTY HOT_AOT_TABLE ${A_TARGET})
        if(A_EMBEDDED_DIRS)
            _hot_add_embedded_units()
        endif()
    elseif(NOT A_TARGET OR NOT A_SCRIPTS)
        message(FATAL_ERROR "hot_add_scripts needs TARGET and ROOT or SCRIPTS")
    elseif(DEFINED A_GLOBS OR DEFINED A_EXCLUDE OR DEFINED A_EMBEDDED_DIRS)
        message(FATAL_ERROR "hot_add_scripts: GLOBS, EXCLUDE and EMBEDDED_DIRS work only with ROOT (target ${A_TARGET})")
    endif()
    if(A_OPTIMIZED AND NOT A_AOT)
        message(FATAL_ERROR "hot_add_scripts: OPTIMIZED works only with AOT (target ${A_TARGET})")
    endif()
    # The global AOT mode (HOT_SCRIPT_MODE AOT or AOT_OPTIMIZED). Each call acts as if it has AOT,
    # and OPTIMIZED in the mode AOT_OPTIMIZED. hot_add_host sets _hot_keep_mode for a host that
    # keeps a reload mode, and _hot_keep_slots for AOT code that the program overrides at run time.
    set(forced_flags "")
    if(HOT_SCRIPT_AOT AND NOT A_AOT AND NOT _hot_keep_mode)
        set(A_AOT ON)
        if(DEFINED A_AFTER)
            message(STATUS "hot_add_scripts: HOT_SCRIPT_MODE=${HOT_SCRIPT_MODE} drops AFTER ${A_AFTER} (target ${A_TARGET})")
            unset(A_AFTER)
        endif()
        if(DEFINED A_HOST)
            message(STATUS "hot_add_scripts: HOT_SCRIPT_MODE=${HOT_SCRIPT_MODE} drops HOST ${A_HOST} (target ${A_TARGET})")
            unset(A_HOST)
        endif()
        # hotc --aot has no generation. "--gen N" goes out of HOTC_ARGS.
        list(FIND A_HOTC_ARGS --gen gen_at)
        if(NOT gen_at EQUAL -1)
            list(REMOVE_AT A_HOTC_ARGS ${gen_at})
            list(REMOVE_AT A_HOTC_ARGS ${gen_at})
        endif()
        # FLAGS are the flags of the module compile. The AOT code compiles in the static library,
        # so the flags become compile options of the library. hotc --aot does not take them.
        set(forced_flags ${A_FLAGS})
        set(A_FLAGS "")
    endif()
    if(HOT_SCRIPT_AOT_OPTIMIZED AND A_AOT AND NOT A_OPTIMIZED AND NOT _hot_keep_slots)
        set(A_OPTIMIZED ON)
    endif()
    if(A_AOT)
        if(DEFINED A_AFTER)
            message(FATAL_ERROR "hot_add_scripts: AFTER does not work with AOT (target ${A_TARGET})")
        endif()
        if(DEFINED A_HOST)
            message(FATAL_ERROR "hot_add_scripts: HOST does not work with AOT (target ${A_TARGET})")
        endif()
    else()
        set(A_GEN 1)
        list(FIND A_HOTC_ARGS --gen gen_at)
        if(NOT gen_at EQUAL -1)
            math(EXPR gen_at "${gen_at} + 1")
            list(GET A_HOTC_ARGS ${gen_at} A_GEN)
        endif()
        if(A_PRELUDES)
            message(FATAL_ERROR "hot_add_scripts: PRELUDES works only with AOT (target ${A_TARGET})")
        endif()
        foreach(o UNIT_ROOT PARSE_TARGET RUNTIME_TARGET HOST_TARGET PRELUDE_SUFFIX)
            if(A_${o})
                message(FATAL_ERROR "hot_add_scripts: ${o} works only with AOT (target ${A_TARGET})")
            endif()
        endforeach()
    endif()

    # The unit name is the name below UNIT_ROOT (else the file name) without ".hot". The output names
    # come from it. Two scripts with the same unit name clash. The check is case-insensitive.
    if(A_UNIT_ROOT)
        get_filename_component(unit_root ${A_UNIT_ROOT} ABSOLUTE)
    endif()
    set(seen_units "")
    set(seen_scripts "")
    set(units "")
    foreach(s ${A_SCRIPTS})
        get_filename_component(abs ${s} ABSOLUTE)
        if(A_UNIT_ROOT)
            file(RELATIVE_PATH unit ${unit_root} ${abs})
            if(unit MATCHES "^\\.\\./" OR unit STREQUAL ".." OR IS_ABSOLUTE "${unit}")
                message(FATAL_ERROR "hot_add_scripts: the script ${abs} is not below UNIT_ROOT ${unit_root} (target ${A_TARGET})")
            endif()
        else()
            get_filename_component(unit ${s} NAME)
        endif()
        if(unit MATCHES "\\.cpp\\.hot$")
            message(FATAL_ERROR "hot_add_scripts: the script '${s}' ends with .cpp.hot. Use .cpp or .hot (target ${A_TARGET})")
        endif()
        string(REGEX REPLACE "\\.hot$" "" unit "${unit}")
        string(TOLOWER "${unit}" unit_key)
        list(FIND seen_units "${unit_key}" seen_at)
        if(NOT seen_at EQUAL -1)
            list(GET seen_scripts ${seen_at} seen_script)
            message(FATAL_ERROR "hot_add_scripts: the scripts '${seen_script}' and '${s}' have the same unit name '${unit}' (target ${A_TARGET})")
        endif()
        list(APPEND seen_units "${unit_key}")
        list(APPEND seen_scripts "${s}")
        list(APPEND units "${unit}")
    endforeach()

    # The format library of "${...}".
    hot_effective_cxx_standard(std_num "")
    hot_format_library(format_lib ${std_num})
    set(fmt_flags "")
    set(fmt_includes "")
    if(format_lib STREQUAL "fmt")
        hot_provide_fmt()
        get_property(fmt_dir GLOBAL PROPERTY HOT_FMT_INCLUDE_DIR)
        set(fmt_flags -DFMT_HEADER_ONLY)
        if(fmt_dir)
            list(APPEND fmt_flags -I${fmt_dir})
            set(fmt_includes ${fmt_dir})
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
    # The compiler of the precompiled modules. Default: the build compiler.
    set(script_cxx "${HOT_SCRIPT_COMPILER}")
    if(NOT script_cxx)
        set(script_cxx "${CMAKE_CXX_COMPILER}")
    endif()
    # hotc at build time takes a Clang resource directory. It does not search PATH. This option
    # is build-time only. It does not go into a host binary. The AOT mode only parses, so it
    # takes the directory of the build compiler. The precompiled mode also gives the directory
    # to the module compiler. There it comes from that compiler, and only when it is Clang.
    if(A_AOT)
        _hot_resource_dir(res_dir "${CMAKE_CXX_COMPILER}")
    else()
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
        set(res_dir "")
        if(script_is_clang)
            _hot_resource_dir(res_dir "${script_cxx}")
        endif()
    endif()
    if(res_dir)
        list(APPEND args --resource-dir ${res_dir})
    endif()
    foreach(i ${A_INCLUDES})
        list(APPEND args -I ${i})
    endforeach()

    set(format_args --std=c++${std_num})
    # The view type of "T[]". The default "hot" needs no flag.
    if(HOT_VIEW_TYPE STREQUAL "std")
        list(APPEND format_args --view=std)
    endif()

    # hotc writes a depfile: the headers and the imported scripts that the translation read. Only
    # the Ninja and the Makefile generators support DEPFILE. The policy CMP0116 NEW makes the
    # depfile path rules the same for both generators. The depfile path is absolute anyway.
    if(POLICY CMP0116)
        cmake_policy(SET CMP0116 NEW)
    endif()
    set(use_depfile FALSE)
    if(CMAKE_GENERATOR MATCHES "^Ninja|^Unix Makefiles" AND NOT CMAKE_VERSION VERSION_LESS 3.20)
        set(use_depfile TRUE)
    endif()
    set(depfile_args "")
    set(depfile_opts "")

    if(A_AOT)
        if(NOT A_OUT_DIR)
            set(A_OUT_DIR ${CMAKE_BINARY_DIR}/hot_aot/${A_TARGET})
        endif()
        # A multi-config generator builds many configurations in one tree: each one has its own
        # files, because the defines and the include dirs can differ.
        get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
        if(multi_config)
            set(A_OUT_DIR ${A_OUT_DIR}/$<CONFIG>)
        endif()
        # The list file of hotc: one line for each script, "PATH<TAB>UNIT".
        set(scripts_list ${A_OUT_DIR}/scripts.txt)
        set(scripts_content "")
        foreach(abs unit IN ZIP_LISTS scripts units)
            string(APPEND scripts_content "${abs}\t${unit}\n")
        endforeach()
        file(GENERATE OUTPUT ${scripts_list} CONTENT "${scripts_content}")
        list(LENGTH scripts scripts_count)
        # PARSE_TARGET: the include dirs and the defines of the target are the parse options of hotc.
        # The lists are files of the build tree, one entry for each line, for each configuration.
        set(parse_args "")
        set(parse_files "")
        if(A_PARSE_TARGET)
            if(NOT TARGET ${A_PARSE_TARGET})
                message(FATAL_ERROR "hot_add_scripts: PARSE_TARGET ${A_PARSE_TARGET} is not a target (target ${A_TARGET})")
            endif()
            set(parse_inc ${A_OUT_DIR}/parse_includes.txt)
            set(parse_def ${A_OUT_DIR}/parse_defines.txt)
            file(GENERATE OUTPUT ${parse_inc}
                CONTENT "$<JOIN:$<TARGET_PROPERTY:${A_PARSE_TARGET},INCLUDE_DIRECTORIES>,\n>\n")
            file(GENERATE OUTPUT ${parse_def}
                CONTENT "$<JOIN:$<TARGET_PROPERTY:${A_PARSE_TARGET},COMPILE_DEFINITIONS>,\n>\n")
            set(parse_args --includes-file ${parse_inc} --defines-file ${parse_def})
            set(parse_files ${parse_inc} ${parse_def})
        endif()
        set(sources "")
        set(iface_headers "")
        foreach(unit ${units})
            list(APPEND sources ${A_OUT_DIR}/${unit}.aot.cpp)
            # The interface header of the script: the TUs of the importers include it.
            list(APPEND iface_headers ${A_OUT_DIR}/${unit}.iface.h)
        endforeach()
        set(registry ${A_OUT_DIR}/hot_aot_registry.cpp)
        foreach(p ${A_PRELUDES})
            get_filename_component(abs ${p} ABSOLUTE)
            list(APPEND args --prelude ${abs})
        endforeach()
        set(optimized_args "")
        if(A_OPTIMIZED)
            set(optimized_args --aot-optimized)
        endif()
        # The table fields of the ROOT form: the patterns and the prelude names.
        set(table_args "")
        foreach(p ${A_GLOBS})
            list(APPEND table_args --aot-include "${p}")
        endforeach()
        foreach(p ${A_EXCLUDE})
            list(APPEND table_args --aot-exclude "${p}")
        endforeach()
        foreach(n ${prelude_names})
            list(APPEND table_args --aot-prelude-name "${n}")
        endforeach()
        if(use_depfile)
            set(depfile ${registry}.d)
            set(depfile_args --depfile ${depfile})
            set(depfile_opts DEPFILE ${depfile})
        endif()
        # The tool runs on the build host. A prebuilt hotc (HOT_HOTC_EXECUTABLE) replaces the target.
        if(HOT_HOTC_EXECUTABLE)
            # A relative path is relative to the top source dir. The file must exist at build time,
            # not at configure time, so another build can make it.
            get_filename_component(hotc_path "${HOT_HOTC_EXECUTABLE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
            set(hotc_cmd "${hotc_path}")
            set(hotc_dep "${hotc_path}")
        elseif(CMAKE_CROSSCOMPILING AND NOT TARGET hot::hotc)
            message(FATAL_ERROR "hot_add_scripts: this is a cross build and the target ${A_TARGET} needs a hotc "
                "that runs on the build host. Build hotc in a native build and pass its path: "
                "-DHOT_HOTC_EXECUTABLE=/path/to/hotc")
        else()
            set(hotc_cmd hot::hotc)
            set(hotc_dep hot::hotc)
        endif()
        # The translate step and the migrate target share these arguments, so they cannot drift.
        set(hotc_args ${parse_args} ${args} ${A_FLAGS} ${format_args} ${A_HOTC_ARGS})
        add_custom_target(${A_TARGET}_migrate
            COMMAND ${hotc_cmd} --migrate --check ${scripts} ${hotc_args}
            COMMENT "hotc --migrate --check (${A_TARGET})" VERBATIM)
        add_custom_command(
            OUTPUT ${sources} ${registry} ${iface_headers}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${A_OUT_DIR}
            COMMAND ${hotc_cmd} --aot ${optimized_args} ${table_args} --scripts-file ${scripts_list} --out-dir ${A_OUT_DIR} ${hotc_args} ${depfile_args}
            ${depfile_opts}
            DEPENDS ${hotc_dep} ${scripts} ${scripts_list} ${A_PRELUDES} ${parse_files} ${A_DEPENDS}
            COMMENT "hotc --aot: ${A_TARGET} (${scripts_count} scripts)"
            USES_TERMINAL
            VERBATIM)
        # The interface headers are sources too, so the library depends on them.
        add_library(${A_TARGET} STATIC ${sources} ${registry} ${iface_headers})
        # Host code that links the library can include the interface headers (<unit name>.iface.h).
        target_include_directories(${A_TARGET} INTERFACE ${A_OUT_DIR})
        # The library needs only the core. The program picks hot::aot (no loader) or the loader
        # (hot::backend; Loader::load_aot takes hot::aot_table). It never links both.
        # RUNTIME_TARGET: a program that already links the shared runtime gets no second copy.
        if(A_RUNTIME_TARGET)
            target_link_libraries(${A_TARGET} PUBLIC ${A_RUNTIME_TARGET})
        else()
            target_link_libraries(${A_TARGET} PUBLIC hot::runtime_core)
        endif()
        if(forced_flags)
            target_compile_options(${A_TARGET} PRIVATE ${forced_flags})
        endif()
        # hotc does not take -D, so the define of the global AOT mode goes to the compile of the
        # generated code.
        if(HOT_SCRIPT_AOT)
            target_compile_definitions(${A_TARGET} PRIVATE __HOTPP_AOT__)
        endif()
        # The symbols of the generated code stay inside the program. A run-time generation of the
        # same script (a library that a backend makes) defines the same names (Hero_record,
        # Hero_Shell). Without hidden symbols the dynamic linker binds the library to the AOT code.
        if(NOT MSVC)
            target_compile_options(${A_TARGET} PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden)
            # A signed overflow wraps in a script. The compiler must not use it as undefined behavior.
            target_compile_options(${A_TARGET} PRIVATE -fwrapv)
        endif()
        # The generated code uses the format library that the effective standard selects (std::format
        # from C++20). The library gets this standard as a minimum. A higher standard of the
        # consumer stays, and a consumer that links the library gets the minimum too.
        target_compile_features(${A_TARGET} PUBLIC cxx_std_${std_num})
        if(format_lib STREQUAL "fmt")
            target_link_libraries(${A_TARGET} PUBLIC hot_fmt)
        endif()
        # The generated code has parameters that a script does not use.
        if(MSVC)
            target_compile_options(${A_TARGET} PRIVATE /wd4100)
        else()
            target_compile_options(${A_TARGET} PRIVATE -Wno-unused-parameter)
        endif()
        target_include_directories(${A_TARGET} PUBLIC ${A_INCLUDES})
        # The language server gets a script host with the same scripts and includes.
        # HOST_TARGET gives the defines, options and include dirs of that target to the host.
        # PRELUDES and PRELUDE_SUFFIX give the preludes.
        set(host_args "")
        if(A_HOST_TARGET)
            list(APPEND host_args TARGET ${A_HOST_TARGET})
        endif()
        if(A_PRELUDE_SUFFIX)
            list(APPEND host_args PRELUDE_SUFFIX ${A_PRELUDE_SUFFIX})
        endif()
        if(game)
            # The ROOT form: one host for the program. hot-ls finds new files in the script dirs, and it
            # finds the user preludes with the suffix. The other preludes are scripts of the host too.
            if(NOT A_PRELUDE_SUFFIX)
                set(host_preludes ${A_PRELUDES})
            endif()
            if(A_EMBEDDED_DIRS)
                get_property(e_suffix GLOBAL PROPERTY HOT_EMBEDDED_SUFFIX)
                get_property(e_prefix GLOBAL PROPERTY HOT_EMBEDDED_PREFIX_FILE)
                list(APPEND host_args EMBEDDED_SUFFIX ${e_suffix} EMBEDDED_PREFIX_FILE ${e_prefix})
            endif()
            hot_script_host(NAME ${game} SCRIPT_DIRS ${root} ${A_EMBEDDED_DIRS} SCRIPTS ${host_preludes}
                            INCLUDES ${A_INCLUDES} ${fmt_includes} PRELUDES ${host_preludes} ${host_args})
            _hot_copy_usage_requirements(${game} ${A_TARGET})
        elseif(scripts)
            # A table with no script has no host: hot_script_host needs a script.
            hot_script_host(NAME ${A_TARGET} SCRIPTS ${scripts} INCLUDES ${A_INCLUDES} ${fmt_includes}
                            PRELUDES ${A_PRELUDES} ${host_args})
        endif()
        return()
    endif()

    if(NOT A_OUT_DIR)
        set(A_OUT_DIR ${CMAKE_BINARY_DIR}/hot_scripts)
    endif()
    set(outputs "")
    foreach(s ${A_SCRIPTS})
        get_filename_component(stem ${s} NAME_WLE)
        list(APPEND outputs ${A_OUT_DIR}/${stem}.g${A_GEN}${CMAKE_SHARED_MODULE_SUFFIX})
    endforeach()
    # The backend of hotc adds the fmt include directory and the define to the compile.
    set(all_flags ${A_FLAGS} ${fmt_flags})
    foreach(f ${A_FLAGS})
        list(APPEND args --cxxflag ${f})
    endforeach()
    list(APPEND args ${format_args})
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
    if(use_depfile)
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
                    INCLUDES ${A_INCLUDES} FLAGS ${all_flags} PRELUDES ${A_PRELUDES})
endfunction()

# hot_export_host: the Windows part of a host executable t with ENABLE_EXPORTS ON. The script
# modules (DLLs) reach the host symbols through the import library of t. Other systems: no-op.
# - Only the HOT_EXPORT symbols are exports (hot/runtime/export.h). The build does not export
#   all symbols. A native class or function of the host that a script uses needs HOT_EXPORT.
# - The static library hot::runtime_core has the ABI of the generated code (threads, registry,
#   errors). The link takes all its objects (whole archive), so each HOT_EXPORT symbol of it is
#   an export, also when t does not use it. The objects of hot::runtime and hot::aot come in
#   through the calls of t: a host links only one of the two, and they define the same symbols.
# - After each build the import library goes next to the executable. The clang files backend
#   finds it there (ClangFilesOptions::host_import_library) and links each module DLL with it.
function(hot_export_host t)
    if(NOT WIN32)
        return()
    endif()
    get_target_property(done ${t} HOT_IMPORT_LIBRARY_COPY)
    if(done)
        return()
    endif()
    set_target_properties(${t} PROPERTIES HOT_IMPORT_LIBRARY_COPY ON)
    if(MSVC)
        target_link_options(${t} PRIVATE "/WHOLEARCHIVE:$<TARGET_LINKER_FILE:hot::runtime_core>")
    else()
        target_link_options(${t} PRIVATE
            "-Wl,--whole-archive,$<TARGET_LINKER_FILE:hot::runtime_core>,--no-whole-archive")
    endif()
    add_custom_command(TARGET ${t} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_LINKER_FILE:${t}> $<TARGET_FILE_DIR:${t}>
        COMMENT "Copy the import library of ${t} next to it"
        VERBATIM)
endfunction()

# hot_add_host: set up the scripts of one host program. The target must exist before the call.
#
#   hot_add_host(TARGET t [MODE AOT|AOT_RELOAD|HOT_RELOAD|PRECOMPILED] [OPTIMIZED|NO_OPTIMIZE] SCRIPTS a.hot b.hot
#                [INCLUDES dir...] [DEPENDS file...] [PRELUDES file...] [FLAGS flag...]
#                [HOTC_ARGS arg...])
#
# MODE defaults to HOT_RELOAD. The options have the meaning that they have in hot_add_scripts.
#   AOT:         hot_add_scripts makes the static library ${t}_scripts. The target t links it.
#                OPTIMIZED (only with MODE AOT) builds optimized AOT code: hot_add_scripts gets
#                AOT OPTIMIZED. The library has no slots, so no override and no reload is possible.
#   AOT_RELOAD:  AOT and run-time overrides in one program. hot_add_scripts makes the static library
#                ${t}_scripts as in MODE AOT. The target t links it and hot::backend (not hot::aot),
#                and exports its symbols. The program calls Loader::load_aot(hot::aot_table), then
#                overrides a script with the backend, and reverts it with Loader::revert_unit.
#                HOT_SCRIPT_DIR (the directory of the first script) is a development define, as in
#                HOT_RELOAD. A portable build copies the include dir as in HOT_RELOAD. The mode
#                fails at configure time when the target hot::backend does not exist (a build
#                with HOT_ENABLE_CLANG_FILES=OFF and HOT_ENABLE_JIT=OFF). MODE HOT_RELOAD
#                fails in the same way.
#   PRECOMPILED: hot_add_scripts makes the script libraries with the target ${t}_scripts. The
#                target t links hot::runtime, exports its symbols and depends on ${t}_scripts.
#                The libraries go to ${CMAKE_BINARY_DIR}/hot_scripts/${t}, so two hosts do not clash.
#                The variable HOT_SCRIPTS_${t}_LIBRARIES gets the library paths. On Windows the
#                libraries link the import library of t, so ${t}_scripts depends on t and is in ALL.
#   HOT_RELOAD:  the target t links hot::backend and exports its symbols. A development build
#                gets the define HOT_SCRIPT_DIR (the directory of the first script). A portable
#                build (HOT_PORTABLE) holds no build path. It copies the include dir of Hot++ to
#                <directory of t>/hot/include after the build, where default_paths() finds it.
# In every mode, INCLUDES are include dirs of the target t. The macros of the script mode come from
# tests/CMakeLists.txt, not from this function.
# HOT_SCRIPT_MODE AOT or AOT_OPTIMIZED (HOT_SCRIPT_AOT): MODE AOT gets OPTIMIZED in AOT_OPTIMIZED.
# The other modes stay, because their programs call the backend or the loader.
# NO_OPTIMIZE (only with MODE AOT): the host stays plain AOT in the mode AOT_OPTIMIZED.
function(hot_add_host)
    cmake_parse_arguments(H "OPTIMIZED;NO_OPTIMIZE" "TARGET;MODE" "SCRIPTS;INCLUDES;DEPENDS;PRELUDES;FLAGS;HOTC_ARGS" ${ARGN})
    if(H_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "hot_add_host: unknown arguments: ${H_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT H_TARGET OR NOT H_SCRIPTS)
        message(FATAL_ERROR "hot_add_host needs TARGET and SCRIPTS")
    endif()
    if(NOT TARGET ${H_TARGET})
        message(FATAL_ERROR "hot_add_host: the target ${H_TARGET} does not exist")
    endif()
    if(NOT H_MODE)
        set(H_MODE HOT_RELOAD)
    endif()
    if(NOT H_MODE STREQUAL "AOT" AND NOT H_MODE STREQUAL "AOT_RELOAD" AND NOT H_MODE STREQUAL "HOT_RELOAD"
       AND NOT H_MODE STREQUAL "PRECOMPILED")
        message(FATAL_ERROR "hot_add_host: MODE must be AOT, AOT_RELOAD, HOT_RELOAD or PRECOMPILED. It is: ${H_MODE}")
    endif()
    if(H_OPTIMIZED AND NOT H_MODE STREQUAL "AOT")
        message(FATAL_ERROR "hot_add_host: OPTIMIZED works only with MODE AOT. An optimized AOT library "
                "has no slots, so no override and no reload is possible (target ${H_TARGET})")
    endif()
    if(H_OPTIMIZED AND H_NO_OPTIMIZE)
        message(FATAL_ERROR "hot_add_host: OPTIMIZED and NO_OPTIMIZE exclude each other (target ${H_TARGET})")
    endif()
    if(H_MODE STREQUAL "AOT_RELOAD" AND NOT TARGET hot::backend)
        message(FATAL_ERROR "hot_add_host: MODE AOT_RELOAD needs a backend (the target hot::backend), "
                "because the program compiles overrides at run time. This Hot++ has no backend. "
                "Use MODE AOT, or use a Hot++ build or SDK that has a backend (target ${H_TARGET})")
    endif()
    if(H_MODE STREQUAL "HOT_RELOAD" AND NOT TARGET hot::backend)
        message(FATAL_ERROR "hot_add_host: MODE HOT_RELOAD needs a backend (the target hot::backend), "
                "because the program compiles scripts at run time. This Hot++ has no backend. "
                "Use MODE AOT or PRECOMPILED, or use a Hot++ build or SDK that has a backend "
                "(HOT_ENABLE_CLANG_FILES or HOT_ENABLE_JIT) (target ${H_TARGET})")
    endif()
    # The global AOT mode (HOT_SCRIPT_MODE AOT or AOT_OPTIMIZED). A host with MODE AOT gets
    # OPTIMIZED in the mode AOT_OPTIMIZED. The program of a host with a different mode calls the
    # backend or the loader, and hot::aot has neither. So such a host keeps its mode.
    if(HOT_SCRIPT_AOT)
        if(H_MODE STREQUAL "AOT")
            if(H_NO_OPTIMIZE)
                # hot_add_scripts sees this variable of this scope.
                set(_hot_keep_slots ON)
            elseif(HOT_SCRIPT_AOT_OPTIMIZED)
                set(H_OPTIMIZED ON)
            endif()
        else()
            message(STATUS "hot_add_host: HOT_SCRIPT_MODE=${HOT_SCRIPT_MODE} keeps MODE ${H_MODE}, "
                    "because the program needs a backend or the loader (target ${H_TARGET})")
            # hot_add_scripts sees these variables of this scope.
            set(_hot_keep_mode ON)
            set(_hot_keep_slots ON)
        endif()
    endif()
    set(t ${H_TARGET})
    # The AOT modes use the ROOT form: the root is the folder of the first script, and the paths below it
    # are the patterns.
    list(GET H_SCRIPTS 0 first_script)
    get_filename_component(first_abs ${first_script} ABSOLUTE)
    get_filename_component(script_dir ${first_abs} DIRECTORY)
    set(script_globs "")
    foreach(s ${H_SCRIPTS})
        get_filename_component(abs ${s} ABSOLUTE)
        file(RELATIVE_PATH rel ${script_dir} ${abs})
        if(H_MODE MATCHES "^AOT" AND (rel MATCHES "^\\.\\./" OR IS_ABSOLUTE "${rel}" OR NOT EXISTS ${abs}))
            message(FATAL_ERROR "hot_add_host: the script ${abs} does not exist below the folder of the first "
                "script ${script_dir} (target ${t})")
        endif()
        list(APPEND script_globs ${rel})
    endforeach()
    set(common_args "")
    if(H_INCLUDES)
        list(APPEND common_args INCLUDES ${H_INCLUDES})
    endif()
    if(H_DEPENDS)
        list(APPEND common_args DEPENDS ${H_DEPENDS})
    endif()
    if(H_FLAGS)
        list(APPEND common_args FLAGS ${H_FLAGS})
    endif()
    if(H_HOTC_ARGS)
        list(APPEND common_args HOTC_ARGS ${H_HOTC_ARGS})
    endif()

    if(H_MODE STREQUAL "AOT")
        set(prelude_args "")
        if(H_PRELUDES)
            set(prelude_args PRELUDES ${H_PRELUDES})
        endif()
        set(optimized_args "")
        if(H_OPTIMIZED)
            set(optimized_args OPTIMIZED)
        endif()
        hot_add_scripts(TARGET ${t} ROOT ${script_dir} GLOBS ${script_globs} ${optimized_args} ${common_args}
                        ${prelude_args})
        target_link_libraries(${t} PRIVATE hot::aot)
    elseif(H_MODE STREQUAL "PRECOMPILED")
        if(H_PRELUDES)
            message(FATAL_ERROR "hot_add_host: PRELUDES works only with MODE AOT or AOT_RELOAD (target ${t})")
        endif()
        hot_add_scripts(TARGET ${t}_scripts OUT_DIR ${CMAKE_BINARY_DIR}/hot_scripts/${t} HOST ${t}
                        SCRIPTS ${H_SCRIPTS} ${common_args})
        target_link_libraries(${t} PRIVATE hot::runtime)
        set_target_properties(${t} PROPERTIES ENABLE_EXPORTS ON)
        hot_export_host(${t})
        # Windows: the scripts link the import library of t (HOST), so they build after t. The
        # target ${t}_scripts is then in ALL.
        if(NOT WIN32)
            add_dependencies(${t} ${t}_scripts)
        endif()
        set(HOT_SCRIPTS_${t}_LIBRARIES ${HOT_SCRIPTS_${t}_scripts_LIBRARIES} PARENT_SCOPE)
    else()
        # HOT_RELOAD and AOT_RELOAD. Both link the backend and export the symbols of the program.
        if(H_MODE STREQUAL "AOT_RELOAD")
            set(prelude_args "")
            if(H_PRELUDES)
                set(prelude_args PRELUDES ${H_PRELUDES})
            endif()
            # The scripts are AOT code. The program links the library and hot::backend, not hot::aot.
            # It starts with Loader::load_aot(hot::aot_table). Then it overrides units at run time.
            hot_add_scripts(TARGET ${t} ROOT ${script_dir} GLOBS ${script_globs} ${common_args} ${prelude_args})
            target_link_libraries(${t} PRIVATE hot::backend)
        else()
            if(H_PRELUDES)
                message(FATAL_ERROR "hot_add_host: PRELUDES works only with MODE AOT or AOT_RELOAD (target ${t})")
            endif()
            target_link_libraries(${t} PRIVATE hot::backend)
            hot_script_host(NAME ${t} TARGET ${t} SCRIPTS ${H_SCRIPTS} ${common_args})
        endif()
        set_target_properties(${t} PROPERTIES ENABLE_EXPORTS ON)
        hot_export_host(${t})
        if(HOT_PORTABLE)
            add_custom_command(TARGET ${t} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory ${HOT_INCLUDE_DIR} $<TARGET_FILE_DIR:${t}>/hot/include
                COMMENT "Copy the Hot++ include directory next to ${t}"
                VERBATIM)
        else()
            target_compile_definitions(${t} PRIVATE HOT_SCRIPT_DIR="${script_dir}")
        endif()
    endif()
    target_include_directories(${t} PRIVATE ${H_INCLUDES})
endfunction()

# hot_script_host: describe a script host for the language server hot-ls.
#
#   hot_script_host(NAME name [TARGET target] [SCRIPT_DIRS dir...] [SCRIPTS file...]
#                   [INCLUDES dir...] [FLAGS flag...] [PRELUDES file...] [PRELUDE_SUFFIX suffix]
#                   [EMBEDDED_SUFFIX suffix EMBEDDED_PREFIX_FILE file [EMBEDDED_TAG tag]])
#
# EMBEDDED_SUFFIX (for example ".rml") declares one embedded rule: hot-ls reads a file with this
# suffix as a document with embedded scripts. EMBEDDED_PREFIX_FILE is the prefix file of the
# virtual script and is required with EMBEDDED_SUFFIX. The function writes its absolute path.
# EMBEDDED_TAG is the tag of the script elements and defaults to "script". The JSON file has
# the rule in the array "embedded". Without EMBEDDED_SUFFIX the JSON file has no such key.
#
# PRELUDES names the prelude files that the host gives to the translator at run time. hot-ls
# gives them to each script of the host, so it knows the stubs and the attributes of the host.
# PRELUDE_SUFFIX (for example ".prelude.hot") names the user preludes of a host that finds them
# in its script dirs at run time. hot-ls searches the SCRIPT_DIRS for files with this suffix at
# each analysis, sorts them by path and gives them after PRELUDES. So a new file works at once.
# The function writes the JSON file ${HOT_HOSTS_DIR}/<name>.json when CMake generates
# the build system. It does not build anything. The language server reads the file.
# The cache variable HOT_HOSTS_DIR defaults to ${CMAKE_SOURCE_DIR}/.cache/hot/hosts.
#
# The include dirs, defines and options of TARGET are in the file. They include the
# usage requirements of the linked libraries. The include dir of Hot++ (HOT_INCLUDE_DIR) is
# always the first include dir. Then come the include dirs of the target, then INCLUDES. FLAGS
# come after the options of the target. A UTILITY target has no such lists, so the function
# skips them. A relative path in SCRIPT_DIRS, SCRIPTS, INCLUDES or PRELUDES is relative to the current
# source directory.
#
# The defines, the options and the include dirs of the target can have any character that a
# path or a flag can have, such as a quote or a backslash. A generator expression cannot
# escape such a character for JSON. So the function writes them to three side files, one entry
# on each line: ${HOT_HOSTS_DIR}/<name>.defines, <name>.options and <name>.includes. The JSON
# file names them in "definesFile", "optionsFile" and "includesFile". A line needs no escape.
# The .includes file has the raw value of the property INCLUDE_DIRECTORIES of the target. A
# relative entry is relative to the source directory of the target. The JSON file has this
# directory in "sourceDir", and hot-ls resolves the relative entries with it.
# The explicit INCLUDES, FLAGS, SCRIPT_DIRS and SCRIPTS go into the JSON file with a full JSON
# escape. They must be plain values: a generator expression in them has no effect.
#
# The side file ${HOT_HOSTS_DIR}/<name>.roots has the source roots of the whole build. The JSON
# file names it in "sourceRootsFile". Each line is an absolute path. A line with the prefix "!"
# is a SYSTEM dir (a directory with the property SYSTEM). hot-ls edits a header outside the
# workspace folders only when it is below a source root and not below a SYSTEM dir. The binary dir
# is in the JSON file ("binaryDir"), and so is the top source dir ("topSourceDir", CMAKE_SOURCE_DIR).
# hot-ls never edits a header below the binary dir, unless the binary dir equals the top source dir
# or is above it.
# The roots come from the source dirs that CMake read, starting at CMAKE_SOURCE_DIR (the property
# SUBDIRECTORIES). A dir below CMAKE_BINARY_DIR is skipped, unless CMAKE_BINARY_DIR equals CMAKE_SOURCE_DIR or is above it (an in-source build skips nothing). A dir below an earlier root is not
# written. A SYSTEM dir is written with "!" and CMake does not enter its subdirectories. The
# function _hot_host_write_source_roots runs once, when CMake ends the top CMakeLists.txt
# (cmake_language DEFER). It writes a file only when the text changes.
#
# Two limits remain. Both come from the line format and from the CMake lists:
#  - A path with a newline cannot be written in a line. hot-ls reads it as two paths.
#  - A path with a semicolon is a CMake list separator. CMake splits such a path in two
#    entries in INCLUDES and in the property, and the two parts are not real paths.
set(HOT_HOSTS_DIR "${CMAKE_SOURCE_DIR}/.cache/hot/hosts" CACHE PATH
    "Directory for the script host files that hot-ls reads")

# Make a text safe inside a JSON string. Also make it safe for file(GENERATE CONTENT): a "$"
# would start a generator expression, so the function writes it as "$<1:$>".
function(_hot_host_escape out text)
    string(REPLACE "\\" "\\\\" text "${text}")
    string(REPLACE "\"" "\\\"" text "${text}")
    string(REPLACE "\n" "\\n" text "${text}")
    string(REPLACE "\r" "\\r" text "${text}")
    string(REPLACE "\t" "\\t" text "${text}")
    # The other control characters (1 to 31) become \u00XX.
    set(hex "0123456789abcdef")
    foreach(n RANGE 1 31)
        string(ASCII ${n} ch)
        string(FIND "${text}" "${ch}" pos)
        if(NOT pos EQUAL -1)
            math(EXPR hi "${n} / 16")
            math(EXPR lo "${n} % 16")
            string(SUBSTRING "${hex}" ${hi} 1 h)
            string(SUBSTRING "${hex}" ${lo} 1 l)
            string(REPLACE "${ch}" "\\u00${h}${l}" text "${text}")
        endif()
    endforeach()
    string(REPLACE "$" "$<1:$>" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# Make the JSON array text from a list of strings. An empty list gives [].
function(_hot_host_json_array out)
    set(text "")
    set(sep "")
    foreach(i IN LISTS ARGN)
        _hot_host_escape(e "${i}")
        string(APPEND text "${sep}\"${e}\"")
        set(sep ",")
    endforeach()
    set(${out} "[${text}]" PARENT_SCOPE)
endfunction()

# Writes the .roots file of each host. It runs once, deferred to the end of the top CMakeLists.txt.
function(_hot_host_write_source_roots)
    get_property(names GLOBAL PROPERTY HOT_HOST_NAMES)
    if(NOT names)
        return()
    endif()
    cmake_path(NORMAL_PATH CMAKE_BINARY_DIR OUTPUT_VARIABLE bin)
    cmake_path(NORMAL_PATH CMAKE_SOURCE_DIR OUTPUT_VARIABLE top)
    # A dir below the build dir is skipped, unless the build dir equals the top source dir or is
    # above it (an in-source build). Then the sources are in the build dir and nothing is skipped.
    cmake_path(IS_PREFIX bin "${top}" NORMALIZE bin_holds_top)
    set(skip_bin TRUE)
    if(bin_holds_top)
        set(skip_bin FALSE)
    endif()
    set(roots "")
    set(text "")
    set(queue "${CMAKE_SOURCE_DIR}")
    while(queue)
        list(POP_FRONT queue dir)
        cmake_path(NORMAL_PATH dir OUTPUT_VARIABLE norm)
        set(in_bin FALSE)
        if(skip_bin)
            cmake_path(IS_PREFIX bin "${norm}" NORMALIZE in_bin)
        endif()
        if(in_bin)
            continue()
        endif()
        set(system FALSE)
        get_property(system DIRECTORY "${dir}" PROPERTY SYSTEM)
        if(system)
            string(APPEND text "!${norm}\n")
        else()
            set(covered FALSE)
            foreach(r IN LISTS roots)
                cmake_path(IS_PREFIX r "${norm}" NORMALIZE covered_by)
                if(covered_by)
                    set(covered TRUE)
                    break()
                endif()
            endforeach()
            if(NOT covered)
                list(APPEND roots "${norm}")
                string(APPEND text "${norm}\n")
            endif()
            get_property(subs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
            list(APPEND queue ${subs})
        endif()
    endwhile()
    foreach(n IN LISTS names)
        set(file "${HOT_HOSTS_DIR}/${n}.roots")
        set(old "")
        if(EXISTS "${file}")
            file(READ "${file}" old)
        endif()
        if(NOT old STREQUAL text)
            file(WRITE "${file}" "${text}")
        endif()
    endforeach()
endfunction()

function(hot_script_host)
    cmake_parse_arguments(A "" "NAME;TARGET;PRELUDE_SUFFIX;EMBEDDED_SUFFIX;EMBEDDED_PREFIX_FILE;EMBEDDED_TAG" "SCRIPT_DIRS;SCRIPTS;INCLUDES;FLAGS;PRELUDES" ${ARGN})
    if(NOT A_NAME OR (NOT A_SCRIPT_DIRS AND NOT A_SCRIPTS))
        message(FATAL_ERROR "hot_script_host needs NAME and SCRIPT_DIRS or SCRIPTS")
    endif()
    if(A_EMBEDDED_SUFFIX AND NOT A_EMBEDDED_PREFIX_FILE)
        message(FATAL_ERROR "hot_script_host: EMBEDDED_SUFFIX needs EMBEDDED_PREFIX_FILE")
    endif()
    set(use_target FALSE)
    if(A_TARGET)
        if(NOT TARGET ${A_TARGET})
            message(FATAL_ERROR "hot_script_host: the target ${A_TARGET} does not exist")
        endif()
        get_target_property(type ${A_TARGET} TYPE)
        if(NOT type STREQUAL "UTILITY")
            set(use_target TRUE)
        endif()
    endif()

    # The array texts. The paths stay as they are. A relative path is relative to sourceDir,
    # and hot-ls resolves it.
    set(includes "${HOT_INCLUDE_DIR}")
    list(APPEND includes ${A_INCLUDES})
    _hot_host_json_array(j_dirs ${A_SCRIPT_DIRS})
    _hot_host_json_array(j_scripts ${A_SCRIPTS})
    _hot_host_json_array(j_includes ${includes})
    _hot_host_json_array(j_flags ${A_FLAGS})
    _hot_host_json_array(j_preludes ${A_PRELUDES})

    if(use_target)
        set(t ${A_TARGET})
        # One entry on each line. A literal newline joins the entries.
        set(nl "\n")
        set(side_defines
            "$<JOIN:$<REMOVE_DUPLICATES:$<FILTER:$<TARGET_PROPERTY:${t},COMPILE_DEFINITIONS>,EXCLUDE,^$>>,${nl}>${nl}")
        set(side_options
            "$<JOIN:$<REMOVE_DUPLICATES:$<FILTER:$<TARGET_PROPERTY:${t},COMPILE_OPTIONS>,EXCLUDE,^$>>,${nl}>${nl}")
        set(side_includes
            "$<JOIN:$<FILTER:$<TARGET_PROPERTY:${t},INCLUDE_DIRECTORIES>,EXCLUDE,^$>,${nl}>${nl}")
        # CMake evaluates a $<COMPILE_LANGUAGE:...> of the target once for each enabled language.
        # The scripts are C++. So the C++ values go to the file of the JSON, and each other
        # language writes its own file "<name>.<lang>.<kind>", which hot-ls does not read.
        set(lang "$<$<NOT:$<COMPILE_LANGUAGE:CXX>>:.$<COMPILE_LANGUAGE>>")
        # A multi-config generator evaluates each file once for each configuration. The values can
        # differ, and CMake rejects that. hot-ls reads one file, so write only the first configuration.
        set(side_cond "")
        get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
        if(multi_config AND CMAKE_CONFIGURATION_TYPES)
            list(GET CMAKE_CONFIGURATION_TYPES 0 first_config)
            set(side_cond CONDITION "$<CONFIG:${first_config}>")
        endif()
        file(GENERATE OUTPUT "${HOT_HOSTS_DIR}/${A_NAME}${lang}.defines" CONTENT "${side_defines}" ${side_cond})
        file(GENERATE OUTPUT "${HOT_HOSTS_DIR}/${A_NAME}${lang}.options" CONTENT "${side_options}" ${side_cond})
        file(GENERATE OUTPUT "${HOT_HOSTS_DIR}/${A_NAME}${lang}.includes" CONTENT "${side_includes}" ${side_cond})
    endif()

    # One deferred call writes the .roots files of all hosts.
    set_property(GLOBAL APPEND PROPERTY HOT_HOST_NAMES "${A_NAME}")
    get_property(roots_scheduled GLOBAL PROPERTY HOT_HOST_ROOTS_SCHEDULED)
    if(NOT roots_scheduled)
        set_property(GLOBAL PROPERTY HOT_HOST_ROOTS_SCHEDULED TRUE)
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _hot_host_write_source_roots)
    endif()

    _hot_host_escape(e_name "${A_NAME}")
    _hot_host_escape(e_bin "${CMAKE_BINARY_DIR}")
    _hot_host_escape(e_src "${CMAKE_CURRENT_SOURCE_DIR}")
    _hot_host_escape(e_top "${CMAKE_SOURCE_DIR}")
    _hot_host_escape(e_cxx "${CMAKE_CXX_COMPILER}")
    _hot_host_escape(e_suffix "${A_PRELUDE_SUFFIX}")
    set(res "")
    if(DEFINED CLANG_RESOURCE_DIR)
        set(res "${CLANG_RESOURCE_DIR}")
    endif()
    _hot_host_escape(e_res "${res}")

    set(json "{\n")
    string(APPEND json "  \"version\": 1,\n")
    string(APPEND json "  \"name\": \"${e_name}\",\n")
    string(APPEND json "  \"binaryDir\": \"${e_bin}\",\n")
    string(APPEND json "  \"sourceDir\": \"${e_src}\",\n")
    string(APPEND json "  \"topSourceDir\": \"${e_top}\",\n")
    string(APPEND json "  \"compiler\": \"${e_cxx}\",\n")
    # The language standard of the scripts. The generated code needs C++17 only, so the scripts
    # use the standard of the consuming target. Without a target, the effective standard
    # (hot_effective_cxx_standard) applies, as in the build of the scripts.
    hot_effective_cxx_standard(std_num "")
    if(use_target)
        set(std_num "$<IF:$<BOOL:$<TARGET_PROPERTY:${A_TARGET},CXX_STANDARD>>,$<TARGET_PROPERTY:${A_TARGET},CXX_STANDARD>,${std_num}>")
    endif()
    string(APPEND json "  \"std\": \"c++${std_num}\",\n")
    string(APPEND json "  \"resourceDir\": \"${e_res}\",\n")
    string(APPEND json "  \"scriptDirs\": ${j_dirs},\n")
    string(APPEND json "  \"scripts\": ${j_scripts},\n")
    string(APPEND json "  \"includeDirs\": ${j_includes},\n")
    string(APPEND json "  \"preludes\": ${j_preludes},\n")
    string(APPEND json "  \"preludeSuffix\": \"${e_suffix}\",\n")
    if(A_EMBEDDED_SUFFIX)
        set(tag "script")
        if(A_EMBEDDED_TAG)
            set(tag "${A_EMBEDDED_TAG}")
        endif()
        cmake_path(ABSOLUTE_PATH A_EMBEDDED_PREFIX_FILE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            OUTPUT_VARIABLE prefix_file)
        # Inside sourceDir the path is written relative to it. Outside, it stays absolute.
        cmake_path(IS_PREFIX CMAKE_CURRENT_SOURCE_DIR "${prefix_file}" NORMALIZE in_source)
        if(in_source)
            cmake_path(RELATIVE_PATH prefix_file BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        endif()
        _hot_host_escape(e_esuffix "${A_EMBEDDED_SUFFIX}")
        _hot_host_escape(e_etag "${tag}")
        _hot_host_escape(e_eprefix "${prefix_file}")
        string(APPEND json "  \"embedded\": [{\"suffix\": \"${e_esuffix}\", \"tag\": \"${e_etag}\", \"prefixFile\": \"${e_eprefix}\"}],\n")
    endif()
    string(APPEND json "  \"sourceRootsFile\": \"${e_name}.roots\",\n")
    string(APPEND json "  \"defines\": [],\n")
    if(use_target)
        string(APPEND json "  \"definesFile\": \"${e_name}.defines\",\n")
        string(APPEND json "  \"optionsFile\": \"${e_name}.options\",\n")
        string(APPEND json "  \"includesFile\": \"${e_name}.includes\",\n")
    endif()
    string(APPEND json "  \"flags\": ${j_flags}\n")
    string(APPEND json "}\n")
    file(GENERATE OUTPUT "${HOT_HOSTS_DIR}/${A_NAME}.json" CONTENT "${json}")
endfunction()
