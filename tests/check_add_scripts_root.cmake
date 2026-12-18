# The configure errors of the ROOT form of hot_add_scripts (doc/plan-single-aot-mode.md, step 4).
# Run it with "cmake -P". Variables (-D): ROOT, CASE. The test passes when the error text appears.
#   CASE=both: ROOT and SCRIPTS in one call.
#   CASE=twice: a second ROOT call for the same program. Also needs WORK and CXX. The script
#     configures a small project in WORK and prints the error of that configure step.
if(CASE STREQUAL "both")
    include(${ROOT}/cmake/HotScripts.cmake)
    hot_add_scripts(TARGET game ROOT ${ROOT}/tests/scripts/aot_globs GLOBS "*.hot"
                    SCRIPTS ${ROOT}/tests/scripts/aot_globs/a.hot)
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
