# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# Build step of hot_add_scripts (EMBEDDED_DIRS, hot_register_embedded_type). Run it with cmake -P and the
# variables HOTC, DOC, PREFIX, HANDLERS and OUT. It runs "hotc --mask-embedded --handlers" and checks the result.
# hotc writes no file for a document with no script block and no handler expression. The configure
# step selects a document by a regex on the raw text, so it can select such a document (for example a
# handler in a comment or in text content). Then this step writes a unit with the prefix only and no
# error. The AOT step needs a file for each listed unit. The unit has no function and does nothing.
# The run-time script source has no text for it, so the AOT code (empty) runs.
execute_process(COMMAND "${HOTC}" --mask-embedded "${DOC}" "${PREFIX}" -o "${OUT}" --handlers "${HANDLERS}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    file(REMOVE "${OUT}")
    message(FATAL_ERROR "hot_add_scripts: hotc --mask-embedded failed for ${DOC} (exit code ${result})")
endif()
if(NOT EXISTS "${OUT}")
    file(READ "${PREFIX}" prefix)
    string(REGEX REPLACE "\r?\n$" "" prefix "${prefix}")
    file(WRITE "${OUT}" "${prefix}")
    message(STATUS "hot_add_scripts: ${DOC} has no script code and no handler: the unit is empty")
endif()
