# The configure errors of the ROOT form of hot_add_scripts (doc/plan-single-aot-mode.md, step 4).
# Run it with "cmake -P". Variables (-D): ROOT, CASE. The test passes when the error text appears.
#   CASE=both: ROOT and SCRIPTS in one call.
#   CASE=twice: a second ROOT call for the same program. Also needs WORK and CXX. The script
#     configures a small project in WORK and prints the error of that configure step.
#   CASE=defaults: hot_register_script_defaults, hot_register_embedded_type and EMBEDDED_DIRS. Also needs
#     WORK and CXX. The script stops with an error when the units, the prelude order or the host are wrong.
#     With HOTC (the path of hotc) the script also builds the table, with a document that has no code.
if(CASE STREQUAL "both")
    include(${ROOT}/cmake/HotScripts.cmake)
    hot_add_scripts(TARGET game ROOT ${ROOT}/tests/scripts/aot_globs GLOBS "*.hot"
                    SCRIPTS ${ROOT}/tests/scripts/aot_globs/a.hot)
    return()
endif()
if(CASE STREQUAL "defaults")
    file(REMOVE_RECURSE ${WORK})
    file(WRITE ${WORK}/src/main.cpp "int main() { return 0; }\n")
    file(WRITE ${WORK}/src/core.prelude.hot "\n")
    file(WRITE ${WORK}/src/p.hot "/* prefix */")
    file(WRITE ${WORK}/src/s.hot "\n")
    file(WRITE ${WORK}/src/ui/m.rml "<rml><head><script>void Go() {}</script></head><body onclick=\"Go()\"/></rml>\n")
    file(WRITE ${WORK}/src/ui/plain.rml "<rml><body/></rml>\n")
    file(WRITE ${WORK}/src/CMakeLists.txt "cmake_minimum_required(VERSION 3.20)
project(defaults CXX)
set(CMAKE_CXX_STANDARD 20)
include(${ROOT}/cmake/HotFormat.cmake)
include(${ROOT}/cmake/HotScripts.cmake)
add_library(rt INTERFACE)
target_include_directories(rt INTERFACE ${ROOT}/include)
add_executable(game main.cpp)
hot_register_script_defaults(RUNTIME_TARGET rt PRELUDES core.prelude.hot PRELUDE_SUFFIX .prelude.hot)
hot_register_embedded_type(SUFFIX .rml PREFIX_FILE p.hot HANDLERS_FILE s.hot UNIT_PREFIX UI)
hot_add_scripts(TARGET game ROOT ${ROOT}/tests/scripts/aot_globs GLOBS \"*.hot\" EXCLUDE \"sub/*\" EMBEDDED_DIRS ui)
")
    if(NOT HOTC)
        set(HOTC ${WORK}/no-hotc)
    endif()
    # The test reads the rules of a single-configuration generator. The default on Windows is not one.
    set(gen "")
    if(WIN32)
        set(gen -G Ninja)
    endif()
    execute_process(COMMAND ${CMAKE_COMMAND} ${gen} -S ${WORK}/src -B ${WORK}/build -DCMAKE_CXX_COMPILER=${CXX}
                            -DHOT_HOTC_EXECUTABLE=${HOTC} -DHOT_HOSTS_DIR=${WORK}/build/hosts
                    RESULT_VARIABLE code ERROR_VARIABLE err OUTPUT_QUIET)
    if(NOT code EQUAL 0)
        message(FATAL_ERROR "The configure step failed: ${err}")
    endif()
    file(READ ${WORK}/build/hot_aot/game_scripts/scripts.txt units)
    # The list has the source paths. Each document is a unit, also one with no code.
    set(globs "${ROOT}/tests/scripts/aot_globs")
    if(NOT units STREQUAL "${globs}/a.hot\ta\n${WORK}/src/ui/m.rml\tUI/m.rml\n${WORK}/src/ui/plain.rml\tUI/plain.rml\n")
        message(FATAL_ERROR "The units are wrong: ${units}")
    endif()
    file(GLOB_RECURSE rules ${WORK}/build/CMakeFiles/game_scripts.dir/build.make ${WORK}/build/build.ninja)
    file(READ "${rules}" rules)
    if(NOT rules MATCHES "--prelude [^ ]*core\\.prelude\\.hot --prelude [^ ]*rules\\.prelude\\.hot"
       OR NOT rules MATCHES "--aot-prelude-name core\\.prelude\\.hot --aot-prelude-name rules\\.prelude\\.hot")
        message(FATAL_ERROR "The Core prelude is not the first prelude")
    endif()
    if(NOT rules MATCHES "--embedded-suffix \\.rml --embedded-prefix [^ ]*p\\.hot --embedded-handlers [^ ]*s\\.hot")
        message(FATAL_ERROR "The AOT step has no embedded rule")
    endif()
    file(READ ${WORK}/build/hosts/game.json json)
    foreach(expect "\"scriptDirs\": [\"${ROOT}/tests/scripts/aot_globs\",\"${WORK}/src/ui\"]"
                   "\"preludeSuffix\": \".prelude.hot\"" "\"suffix\": \".rml\"" "\"prefixFile\": \"p.hot\"")
        string(FIND "${json}" "${expect}" at)
        if(at EQUAL -1)
            message(FATAL_ERROR "The host has no ${expect}: ${json}")
        endif()
    endforeach()
    if(EXISTS ${HOTC})
        execute_process(COMMAND ${CMAKE_COMMAND} --build ${WORK}/build --target game_scripts
                        RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE out)
        if(NOT code EQUAL 0 OR NOT EXISTS ${WORK}/build/hot_aot/game_scripts/UI/plain.rml.aot.cpp)
            message(FATAL_ERROR "The build of the table failed: ${out}")
        endif()
    endif()
    return()
endif()
file(REMOVE_RECURSE ${WORK})
file(WRITE ${WORK}/src/main.cpp "int main() { return 0; }\n")
file(WRITE ${WORK}/src/CMakeLists.txt "cmake_minimum_required(VERSION 3.20)
project(twice CXX)
set(CMAKE_CXX_STANDARD 20)
include(${ROOT}/cmake/HotFormat.cmake)
include(${ROOT}/cmake/HotScripts.cmake)
add_executable(game main.cpp)
hot_add_scripts(TARGET game ROOT ${ROOT}/tests/scripts/aot_globs GLOBS \"*.hot\")
hot_add_scripts(TARGET game ROOT ${ROOT}/tests/scripts/aot_globs GLOBS \"sub/*\")
")
# A prebuilt hotc path: the project needs no hotc target, and the configure step does not run hotc.
execute_process(COMMAND ${CMAKE_COMMAND} -S ${WORK}/src -B ${WORK}/build -DCMAKE_CXX_COMPILER=${CXX}
                        -DHOT_HOTC_EXECUTABLE=${WORK}/no-hotc
                ERROR_VARIABLE err OUTPUT_QUIET)
message("${err}")
