---
layout: default
title: Hosts with hot_add_host
nav_order: 38
group: CMake
---

## `hot_add_host`

```
hot_add_host(TARGET name [MODE AOT|AOT_RELOAD] [OPTIMIZED|NO_OPTIMIZE] SCRIPTS a.hot b.hot
             [INCLUDES dir...] [DEPENDS file...] [PRELUDES file...]
             [FLAGS flag...] [HOTC_ARGS arg...])
```

This is the call that most hosts need. Make your program with `add_executable` first. Then call `hot_add_host` with the same name. The call links the Hot++ target that the mode needs, sets `ENABLE_EXPORTS` when the mode needs it, and sets up the scripts. It uses `hot_add_scripts` with `ROOT` inside: the root is the folder of the first script, and the paths below it are the patterns. Call it after `add_subdirectory` of Hot++.

Each script compiles ahead of time. The two modes differ only in the backend: `AOT_RELOAD` has one, `AOT` has none.

### Keywords

| Keyword | Default | Meaning |
|---|---|---|
| `TARGET` | none, required | The program target. It must exist before the call. |
| `MODE` | `AOT_RELOAD` | `AOT_RELOAD` (AOT code with a backend) or `AOT` (AOT code without a backend). See the next table. |
| `OPTIMIZED` | off | A flag. It builds optimized AOT code: a call from the host into a script is as fast as a native virtual call, and the code cannot be overridden or reloaded. It works only with `MODE AOT`. See [Optimized AOT](embedding-backends.html#optimized-aot). |
| `NO_OPTIMIZE` | off | A flag. The code stays plain AOT code also with `HOT_SCRIPT_OPTIMIZED`. It works only with `MODE AOT`. |
| `SCRIPTS` | none, required | The script files (`.hot` or `.cpp`). Each script must be below the folder of the first script. A relative path is relative to the current source folder. |
| `INCLUDES` | empty | Include folders. The program, `hotc` and the language server get them. Use absolute paths. |
| `DEPENDS` | empty | More files that the build depends on, for example your headers. The build does not track the headers of a script by itself. |
| `PRELUDES` | empty | Prelude files for `hotc --prelude`. |
| `FLAGS` | empty | Flags for `hotc`. |
| `HOTC_ARGS` | empty | More arguments for `hotc`. |

A word that is not a keyword, a missing `TARGET` or `SCRIPTS`, an unknown `MODE`, and `OPTIMIZED` or `NO_OPTIMIZE` with `MODE AOT_RELOAD` stop the configure step with an error. The error for `OPTIMIZED` is: `hot_add_host: OPTIMIZED and NO_OPTIMIZE work only with MODE AOT. An optimized AOT library has no slots, so no override and no reload is possible`.

### Modes

| Mode | What the build does | What the call links and sets | At run time |
|---|---|---|---|
| `AOT_RELOAD` | `hotc` translates the scripts to C++. The build makes the static library `<TARGET>_scripts`. The override files are not in `SCRIPTS`. | The program links `<TARGET>_scripts` and `hot::backend` (not `hot::aot`) and gets `ENABLE_EXPORTS`. A development build also gets the define `HOT_SCRIPT_DIR`, the folder of the first script. | The program starts with `Loader::load_aot(hot::aot_table)`. Then a backend compiles an override of one script at run time, and `Loader::revert_unit` goes back to the AOT code. The host needs a compiler for the override. See [AOT with run-time overrides](embedding-backends.html#aot-with-run-time-overrides). |
| `AOT` | `hotc` translates the scripts to C++ as in `AOT_RELOAD`. | The program links `<TARGET>_scripts` and `hot::aot` (`PRIVATE`). The library links only `hot::runtime_core`. | No loader. No compiler. The scripts are in the binary. |

`MODE AOT_RELOAD` needs the target `hot::backend`. A Hot++ build with `HOT_ENABLE_CLANG_FILES=OFF` and `HOT_ENABLE_JIT=OFF` has none, and the configure step stops with an error.

```cmake
add_executable(game main.cpp)
hot_add_host(TARGET game
             SCRIPTS script/player.hot script/boss.hot
             INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/engine DEPENDS engine/Actor.h)
```

In each mode the program also gets `INCLUDES` as private include folders.

With `HOT_PORTABLE` `ON` and `MODE AOT_RELOAD`, the call does not define `HOT_SCRIPT_DIR`, because that is a build path. Instead it copies the Hot++ headers to `hot/include` next to the program after each build. The host finds them there at run time. See [Portable binaries](cmake-sdk.html#portable-binaries). Give the script folder to the host in another way, for example with an argument.

Use `hot_add_scripts` directly when you need more control: patterns, `EXCLUDE`, embedded documents, or a table without a program target. Use `hot_add_script_modules` for script libraries that a backend or `hot::module_from_library` loads. The page [Script functions](cmake-scripts.html) describes both.
