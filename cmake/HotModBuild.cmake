# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# The build step of hot_add_mod (HotMod.cmake). Run it with "cmake -P".
# Variables (-D): NAME, SDK, SCRIPTS, UNITS, HOTC, CXX, WORK, MOD_DIR, SUFFIX, HOST_IMPLIB.
# It reads the SDK at build time, runs "hotc" in build mode and writes MOD_DIR/<NAME>SUFFIX and MOD_DIR/mod.json.
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/HotMod.cmake)

foreach(f compile_flags.txt hot_aot_identity.txt hot_aot_slots.txt)
    if(NOT EXISTS "${SDK}/${f}")
        message(FATAL_ERROR "hot_add_mod: the mod SDK ${SDK} has no ${f}. Build the mod SDK of the game first.")
    endif()
endforeach()
_hot_mod_sdk_flags("${SDK}" includes flags std)
file(STRINGS "${SDK}/hot_aot_identity.txt" identity)
foreach(l ${identity})
    if(l MATCHES "^([a-z_]+) (.+)$")
        set(id_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
endforeach()

# A mod library is generation 2: it loads in one batch after the AOT code (generation 1). The slot
# file starts as the slot manifest of the game, so a replaced class keeps the AOT slot numbers.
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
file(COPY_FILE "${SDK}/hot_aot_slots.txt" "${WORK}/slots.txt")
set(args --cxx "${CXX}" --std=c++${std} --gen 2 --out-dir "${WORK}" --slots "${WORK}/slots.txt"
    --sdk-identity "${SDK}/hot_aot_identity.txt" --mod-library "${WORK}/${NAME}${SUFFIX}")
foreach(i ${includes})
    list(APPEND args -I "${i}")
endforeach()
foreach(f ${flags})
    list(APPEND args --cxxflag "${f}")
endforeach()
foreach(u ${UNITS})
    list(APPEND args --unit-name "${u}")
endforeach()
# The preludes of the game, in the order of its env hash (the names start with the index).
file(GLOB preludes "${SDK}/hot_aot_preludes/*")
list(SORT preludes)
foreach(p ${preludes})
    list(APPEND args --prelude "${p}")
endforeach()
if(HOST_IMPLIB)
    list(APPEND args --host-implib "${HOST_IMPLIB}")
endif()
# The ABI version is the one of the hotc that builds the library, not the one of the game SDK.
execute_process(COMMAND "${HOTC}" --print-abi OUTPUT_VARIABLE hotc_abi RESULT_VARIABLE abi_code)
string(STRIP "${hotc_abi}" hotc_abi)
if(NOT abi_code EQUAL 0 OR NOT hotc_abi MATCHES "^[0-9]+$")
    message(FATAL_ERROR "hot_add_mod: ${HOTC} gives no ABI version (--print-abi)")
endif()
execute_process(COMMAND "${HOTC}" ${SCRIPTS} ${args} RESULT_VARIABLE code)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "hot_add_mod: hotc failed for the mod ${NAME}")
endif()

# The mod folder: one library for all units and mod.json. mod.json is the one place for the
# name, the library, the units, the build identity, the env hash, the platform and the ABI version.
file(REMOVE_RECURSE "${MOD_DIR}")
set(json "{}")
string(JSON json SET "${json}" name "\"${NAME}\"")
string(JSON json SET "${json}" build_id "\"${id_build_id}\"")
string(JSON json SET "${json}" env_hash "\"${id_env_hash}\"")
string(JSON json SET "${json}" platform "\"${id_platform}\"")
string(JSON json SET "${json}" abi "${hotc_abi}")
string(JSON json SET "${json}" library "\"${NAME}${SUFFIX}\"")
string(JSON json SET "${json}" units "[]")
set(n 0)
foreach(u ${UNITS})
    string(JSON json SET "${json}" units ${n} "\"${u}\"")
    math(EXPR n "${n} + 1")
endforeach()
file(MAKE_DIRECTORY "${MOD_DIR}")
file(COPY_FILE "${WORK}/${NAME}${SUFFIX}" "${MOD_DIR}/${NAME}${SUFFIX}")
file(WRITE "${MOD_DIR}/mod.json" "${json}\n")
