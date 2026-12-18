---
layout: default
title: Script functions
nav_order: 39
group: CMake
---

## `hot_add_scripts`

`hot_add_scripts` is the lower-level call. `hot_add_host` calls it.

```
hot_add_scripts(TARGET name SCRIPTS a.hot b.hot
                [INCLUDES dir...] [FLAGS cxxflag...] [DEPENDS file...]
                [OUT_DIR dir] [AFTER target] [HOTC_ARGS arg...])
hot_add_scripts(TARGET name SCRIPTS a.hot b.hot AOT [OPTIMIZED]
                [INCLUDES dir...] [PRELUDES file...] [FLAGS hotc-flag...]
                [DEPENDS file...] [OUT_DIR dir] [UNIT_ROOT dir] [PARSE_TARGET target]
                [RUNTIME_TARGET target] [HOST_TARGET target] [PRELUDE_SUFFIX suffix] [HOTC_ARGS arg...])
hot_add_scripts(TARGET program ROOT dir GLOBS pattern... [EXCLUDE pattern...] [PRELUDES file...]
                [EMBEDDED_DIRS dir...] [OPTIMIZED] [the other keywords of the AOT mode, except UNIT_ROOT])
hot_register_script_defaults(RUNTIME_TARGET target PRELUDES file... PRELUDE_SUFFIX suffix)
hot_register_embedded_type(SUFFIX suffix PREFIX_FILE file HANDLERS_FILE file [UNIT_PREFIX prefix])
```

The function runs `hotc` at build time. It has two modes. `AOT` selects the second mode. The function also calls `hot_script_host` with the name `TARGET`, so the language server knows the scripts. Call it after `add_subdirectory` of Hot++.

### Keywords

| Keyword | Default | Meaning | Path rule |
|---|---|---|---|
| `TARGET` | none, required | The name of the target. In the default mode it is a custom target. In AOT mode it is a static library. | none |
| `SCRIPTS` | none, required | The script files. A file is a `.hot` script or a `.cpp` script (see [C++ scripts](cpp-scripts.html)). The extension selects the parser. | A relative path is relative to the current source folder. The function makes it absolute. |
| `AOT` | off | A flag. It selects the AOT mode. | none |
| `OPTIMIZED` | off | A flag. It works only with `AOT`. It builds optimized AOT code: a call from the host into a script is as fast as a native virtual call, and the code cannot be overridden or reloaded (see [Optimized AOT](embedding-backends.html#optimized-aot)). `OPTIMIZED` without `AOT` stops with an error: `hot_add_scripts: OPTIMIZED works only with AOT`. | none |
| `INCLUDES` | empty | Include folders. `hotc` gets each one as `-I`. In AOT mode the library also gets them as `PUBLIC` include folders. The language server host gets them too. | Use an absolute path. The function passes the text to `hotc` as it is, and the custom command runs in the current build folder. The AOT include folders and the host file read a relative path from the current source folder. |
| `PRELUDES` | empty | Prelude files for `hotc --prelude`. They work only with `AOT`. The default mode stops with an error. | A relative path is relative to the current source folder. |
| `FLAGS` | empty | In the default mode: compile flags for the scripts (`--cxxflag`). In AOT mode: flags for `hotc`. | none |
| `DEPENDS` | empty | More files that the build depends on. | A relative path is relative to the current source folder (the rule of `add_custom_command`). |
| `OUT_DIR` | default mode: `${CMAKE_BINARY_DIR}/hot_scripts`. AOT: `${CMAKE_BINARY_DIR}/hot_aot/<name>`. | The output folder. | Use an absolute path. A relative path is relative to the current build folder, and then `HOT_SCRIPTS_<TARGET>_LIBRARIES` has relative paths. |
| `UNIT_ROOT` | none | A folder. It works only with `AOT`. Each script gets the unit name `<path below the folder, without the extension>`, for example `Game/Game`. The name goes in the second column of `OUT_DIR/scripts.txt`. The unit names then equal the names at run time. A script outside the folder is an error. | A relative path is relative to the current source folder. |
| `PARSE_TARGET` | none | A target. It works only with `AOT`. The include folders (`INCLUDE_DIRECTORIES`) and the definitions (`COMPILE_DEFINITIONS`) of the target go to `hotc --aot` as `--includes-file` and `--defines-file`. The files are `OUT_DIR/parse_includes.txt` and `OUT_DIR/parse_defines.txt`, one entry for each line, and the command depends on them. | The properties of the target only. The usage requirements of the targets that it links are not included: list them in `INCLUDES`. |
| `RUNTIME_TARGET` | `hot::runtime_core` | A target. It works only with `AOT`. The library links this target (`PUBLIC`) instead of `hot::runtime_core`. Use it when the program already links the shared runtime. | none |
| `HOST_TARGET` | none | A target. It works only with `AOT`. The language server host `name` gets the definitions, the options and the include folders of this target (the files `name.defines`, `name.options` and `name.includes`), as `hot_script_host(TARGET ...)` does. Without it the host has only `INCLUDES`. | The target must exist when the call runs. |
| `PRELUDE_SUFFIX` | none | A suffix, for example `.prelude.hot`. It works only with `AOT`. It goes to the host as `preludeSuffix`. `PRELUDES` go to the host too. | none |
| `AFTER` | none | A target that must build first. It works only in the default mode. AOT mode stops with an error. | none |
| `HOTC_ARGS` | empty | More arguments for `hotc`, in both modes. | none |

The `hotc` call always has the include folder of Hot++ (`HOT_INCLUDE_DIR`) as the first `-I`. You do not need to put it in `INCLUDES`.

The function checks its arguments. A word that is not a keyword stops the configure step with `hot_add_scripts: unknown arguments: ...`.

### The ROOT form

`ROOT` selects the AOT mode for one program. `TARGET` is then the program, and the target must exist. The function makes the static library `<program>_scripts` and links it into the program (`PRIVATE`). `hot_add_host` uses this form for `MODE AOT` and `MODE AOT_RELOAD`. It gives the folder of the first script as `ROOT` and the paths below it as `GLOBS`.

| Keyword | Default | Meaning |
|---|---|---|
| `ROOT` | none | The script root. CMake scans all files below it with `CONFIGURE_DEPENDS`, so a new file runs the configure step again. A relative path is relative to the current source folder. |
| `GLOBS` | none, required | The include patterns. A script is a file below `ROOT` that matches one pattern. |
| `EXCLUDE` | empty | The exclude patterns. A file that matches one is not a script. |
| `EMBEDDED_DIRS` | empty | Folders with documents of the registered embedded type (see below). |
| `PARSE_TARGET`, `HOST_TARGET` | the program | The parse of `hotc` and the hot-ls host get the options of this target. |

A pattern matches the path below `ROOT`. `*` matches each character, also `/`. `?` matches one character. Each other character matches only itself. For example, `*.hot` matches `a.hot` and `sub/b.hot`.

The unit name of a script is its path below `ROOT` without `.hot`. With `PRELUDE_SUFFIX`, a match that ends with the suffix is a prelude, not a script. The prelude order is: the default preludes, these preludes sorted by path, then `PRELUDES`. The environment hash depends on this order.

The library gets the include folders, the definitions and the compile options of the program. It also gets the usage requirements of each target that the program links at the time of the call. It does not link these targets.

The function writes one hot-ls host with the name of the program. Its script folders are `ROOT` and `EMBEDDED_DIRS`. It has the prelude suffix, the preludes and the embedded rule. The host also exists for a table with no script. Do not call `hot_script_host` for the same scripts.

`hot_register_script_defaults` stores defaults for each `ROOT` call. A library that hosts the scripts (for example `Core.HotScript`) calls it one time. `RUNTIME_TARGET` and `PRELUDE_SUFFIX` apply when the call does not give them. The default `PRELUDES` go first in the prelude order. Their names in the table are their file names.

`hot_register_embedded_type` registers one document type with embedded scripts, for example `.rml`. A document below an `EMBEDDED_DIRS` folder with the suffix is a unit when a text check finds code: a `<script>` element with a body, or an `on*` handler attribute. The unit name of `<dir>/<path><suffix>` is `<UNIT_PREFIX>/<path><suffix>`. The build runs `hotc --mask-embedded <document> <PREFIX_FILE> --handlers <HANDLERS_FILE>` on each such document. With `EMBEDDED_DIRS`, the scripts are copied to `<binary dir>/<program>_aot_stage`, because all units must be below one root. A second type with a different suffix stops the configure step.

No match is valid. The program then has a table with no script.

The table (`hot::AotTable`, `include/hot/aot.h`) holds the include patterns, the exclude patterns and the prelude names. The name of a prelude is its path below `ROOT`, else its file name. `hotc --aot` gets them with `--aot-include`, `--aot-exclude` and `--aot-prelude-name`. Build `hotc` and the run time from the same commit.

The run time uses the same fields. `hot::aot_glob_match` applies the glob rule. A host loads a new file only when it matches an include pattern and no exclude pattern. It uses a user prelude only when the table names it. `Core.HotScript` does this in `ScriptSystem::AcceptSourceFile`.

These calls stop the configure step:

- `ROOT` and `SCRIPTS` in one call: `hot_add_scripts: ROOT and SCRIPTS exclude each other`.
- A second `ROOT` call for the same program: `hot_add_scripts: the target <program> has the AOT table <program>_scripts already`. A program links one table.
- `GLOBS`, `EXCLUDE` or `EMBEDDED_DIRS` without `ROOT`.
- `EMBEDDED_DIRS` without `hot_register_embedded_type`.

### The migrate target

`hot_add_scripts(<name> ...)` adds the target `<name>_migrate`. It runs `hotc --migrate --check` on the scripts with the same includes. It is not part of `all`. It fails when a script needs a rewrite. See [`hotc --migrate`](tools.html#hotc---migrate).

### What the custom command depends on

The custom command depends on these items:

- the target `hotc`: a new build of the tool runs the command again;
- every file in `SCRIPTS`;
- every file in `DEPENDS`;
- in AOT mode, every file in `PRELUDES`.

`hotc` writes a depfile (`--depfile`) with the files that the translation read. The native headers that a script includes with `using "X.h";` are dependencies. A script that another script imports with `using "parent.hot";` is also a dependency. The system headers, such as the headers of the standard library, are not dependencies. A change of one of these files runs `hotc` again. The depfile needs the Ninja generator or a Makefile generator. With another generator, list these files in `DEPENDS`. `DEPENDS` is for other files that the command needs.

### Default mode

The default mode calls `hot_add_script_modules` (`cmake/HotScriptModules.cmake`). That function takes the keywords `TARGET`, `SCRIPTS`, `INCLUDES`, `FLAGS`, `DEPENDS`, `OUT_DIR`, `AFTER`, `HOST` and `HOTC_ARGS`. It builds the libraries of the module form, also in an AOT build. Call it directly for libraries that a program loads with `hot::module_from_library`. `HotScripts.cmake` includes the file.

The function makes one custom target `name`. The target makes the library `OUT_DIR/<script name>.g<n>.so` for each script. The script name is the file name without the last extension. `wolf.hot` gives `wolf.g1.so`. The command also writes the generated `.cpp` files and the slot file `OUT_DIR/slots.txt` there. Load a library with `hot::module_from_library`.

Each library gets the compile flags `-fPIC -shared -g -Werror=return-type` and the standard from the section [The C++ standard and the format library](cmake-options.html#the-c-standard-and-the-format-library). The compiler is `CMAKE_CXX_COMPILER`. `hotc` adds no `-O` flag and does not read `CMAKE_CXX_FLAGS`. Give the flags of the host in `FLAGS`.

Two scripts in one call must have different names (the file name without the extension). Else `hotc` stops with `two scripts have the name ...`.

The stem rule also applies to `.cpp` scripts. A `foo.hot` and a `foo.cpp` in one call have the same stem `foo`. The configure step fails with an error that names both scripts. The `hotc` output of a `.cpp` script is named `<input>.cpp`, for example `foo.cpp.cpp`. The backends keep the stem rule, for example `foo.g1.cpp` and `foo.g1.so`.

The target does not build automatically. Your host target must depend on it: `add_dependencies(app name)`.

### Generation numbers

The generation `n` in the file name is 1. The option `--gen n` in `HOTC_ARGS` sets another number. The function reads the number for the output names, and `hotc` gets the option. A reload needs a new generation that is newer than the active one. A module with the same number gives `GenerationNotNewer`. The module exports the number as the symbol `hot_module_generation`, and `module_from_library` reads it. A module of a backend has no such symbol: the loader gives it the next number. A second `module_from_library` of a loaded library gives the same code, so a reload with it fails with `BadModule`.

The generations of one class share the slot file `OUT_DIR/slots.txt`. This file keeps the slot order between generations, also the defunct slots of removed functions. So build generation 2 after generation 1 and use the same `OUT_DIR`. Give `AFTER` the target of generation 1. `AFTER` only orders the targets. It adds a dependency of the target, not of the files.

### Variables that the function sets

| Variable | Scope | Mode | Value |
|---|---|---|---|
| `HOT_SCRIPTS_<TARGET>_LIBRARIES` | the scope of the caller (`PARENT_SCOPE`) | default | The paths of the libraries, one for each script. |
| `HOT_INCLUDE_DIR` | the cache (`INTERNAL`) | both | The include folder of Hot++. Set when the Hot++ file is loaded, not by the call. |

AOT mode sets no variable. The function also writes the file `${HOT_HOSTS_DIR}/<TARGET>.json` when CMake generates (see `hot_script_host`).

### Multi-config generators

In the AOT mode, a multi-config generator adds the part `/<config>` to `OUT_DIR` (`$<CONFIG>`), so each configuration has its own generated files and its own `PARSE_TARGET` lists. `hotc` writes an output file only when its content changes, and Ninja uses `restat`, so an unchanged output starts no compile. The next text is for the default mode: the default `OUT_DIR` has no part for the configuration. All configurations write to the same files, and `FLAGS` are the same for all of them. Build one configuration at a time in one tree. The libraries of the AOT mode are normal CMake libraries, so they follow the configuration. This behavior comes from the code of `hot_add_scripts`. A build with two configurations in one tree is untested.

### Worked example: default mode with generations

```cmake
separate_arguments(host_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
set(engine ${CMAKE_SOURCE_DIR}/engine)

hot_add_script_modules(TARGET gen1 SCRIPTS player_v1.hot
                       INCLUDES ${engine} FLAGS ${host_flags} DEPENDS ${engine}/Actor.h)
hot_add_script_modules(TARGET gen2 SCRIPTS player_v2.hot AFTER gen1 HOTC_ARGS --gen 2
                       INCLUDES ${engine} FLAGS ${host_flags} DEPENDS ${engine}/Actor.h)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE hot_runtime)
set_target_properties(app PROPERTIES ENABLE_EXPORTS ON)
add_dependencies(app gen2)

enable_testing()
add_test(NAME app COMMAND app ${HOT_SCRIPTS_gen1_LIBRARIES} ${HOT_SCRIPTS_gen2_LIBRARIES})
```

The build makes these files in `${CMAKE_BINARY_DIR}/hot_scripts`: `player_v1.g1.so`, `player_v2.g2.so` and `slots.txt`. The program loads generation 1 with `load` and generation 2 with `request_reload`. See [Hot reload](hot-reload.html). The call in `tests/scripts/CMakeLists.txt` uses the same keywords.

### Worked example: AOT mode

```cmake
hot_add_scripts(TARGET game_scripts AOT SCRIPTS player.hot boss.hot
                INCLUDES ${CMAKE_SOURCE_DIR}/engine
                PRELUDES ${CMAKE_SOURCE_DIR}/scripts/stubs.hot
                DEPENDS ${CMAKE_SOURCE_DIR}/engine/Actor.h
                HOTC_ARGS --no-strict-borrowed)
add_executable(game main.cpp)
target_link_libraries(game PRIVATE game_scripts)
```

The function runs `hotc --aot` and makes the static library `name`. The command line has no script path. The scripts are in the list file `OUT_DIR/scripts.txt` (one line for each script: `PATH` or `PATH<TAB>UNIT_NAME`), which `--scripts-file` reads. CMake writes the file at generate time. A change of the script list runs `hotc` again. `hotc` translates the scripts on many threads (`--jobs`, `HOT_JOBS`, default: the number of cores, capped at 16). `HOTC_ARGS` can pass `--jobs N`. The command has `USES_TERMINAL`, so Ninja shows the progress lines `[i/N] <unit><ext>` (`<ext>` is the extension of the input file) live. Ninja runs only one such command at a time. This is correct, because `hotc` uses all cores itself. The comment of the command is `hotc --aot: <target> (<N> scripts)`. The library has the files `OUT_DIR/<script name>.aot.cpp` and `OUT_DIR/hot_aot_registry.cpp`. The library defines `hot::aot_table` (`include/hot/aot.h`).

The library links `hot_runtime_core` (`PUBLIC`). A program that links `name` and `hot::aot` has no loader, no reload and no Clang. When the build uses fmt, the library also links `hot_fmt`. AOT mode makes only generation 1. Script names and class names must be unique across the scripts of one table.

Add `OPTIMIZED` after `AOT` to build optimized AOT code. The program that links the library can call the scripts faster. It cannot override or reload them. Use it for a shipped build.

The library is a normal target, so it uses the compile flags of your project (`CMAKE_CXX_FLAGS` and the build type). `FLAGS` go to `hotc`, not to the compiler.

### Cross builds

The AOT step runs `hotc` on the build host, also when the target is web (Emscripten), iOS, Android or UWP. So `hotc` must be a host executable. Do not build it for the target.

1. Build `hotc` in a native build of Hot++. Keep the path of the file.
2. Configure the cross build with `-DHOT_HOTC_EXECUTABLE=/path/to/hotc`.

```sh
cmake --preset linux-clang-files
cmake --build --preset linux-clang-files --target hotc
emcmake cmake -S game -B build-web -DHOT_HOTC_EXECUTABLE=/path/to/hotc
```

When `HOT_HOTC_EXECUTABLE` is set, the custom command of an AOT target runs this file. The command depends on the file, so a new `hotc` makes the generated code again. The project does not build the target `hot::hotc` and does not need it. libclang is not needed for the target.

The variable has priority over the target `hot::hotc`, but only in AOT mode. The default mode (no `AOT`) still runs `hot::hotc`. `HOT_HOST_HOTC` is a different variable: it makes an imported target `hot::hotc` for the builds that do not build the translator. A relative `HOT_HOTC_EXECUTABLE` is relative to the top source folder. The file must exist when the build runs, not when CMake configures. Thus another build can make it.

When the variable is not set, the build is a cross build and the target `hot::hotc` does not exist, `hot_add_scripts` stops with an error. The error message tells you to set `HOT_HOTC_EXECUTABLE`. A native build does not change. It uses the target `hot::hotc` as before.

The compile of the generated `.aot.cpp` is a normal compile of the target toolchain. The include directories of Hot++ and of the runtime come from the usage requirements of the library `name`, which links `hot::runtime_core` (`PUBLIC`). They do not come from the host tool. `hotc` uses `HOT_INCLUDE_DIR`, `INCLUDES` and `PARSE_TARGET` only to parse the scripts. Use `HOT_HOTC_TARGET` and `HOT_SCRIPT_SYSROOT` when the parse must see the target headers. The cache variable `CLANG_RESOURCE_DIR` sets the Clang resource directory of the parse.

The test `hotc_executable` builds the sample `samples/aot` with the translator off and with a built `hotc`. It checks that the project has no target `hotc`. It also checks the error message of a cross build with no `hotc`.

### Precompiled scripts and run-time reload

A build can use both ways. This is the hybrid design (`MODE AOT_RELOAD` of `hot_add_host`).

- The AOT code is generation 1. It is in the game binary. The game starts with it, and no compiler is needed.
- Each script is one unit. With `UNIT_ROOT`, the unit name is the path of the script below the root, without the extension. Without `UNIT_ROOT`, the unit name is the script name. For example, `UNIT_ROOT` set to `scripts` gives `ai/wolf` for `scripts/ai/wolf.hot`. The run-time override must use the same unit name.
- The AOT table keeps two hashes. `source_hash` is the hash of the script text. `env_hash` is the hash of the build environment (preludes, format library, view type, standard). A unit is stale when the text on disk has another `source_hash`, or when the `env_hash` of the build differs from the hash of the run-time compile.
- A stale or changed script compiles at run time. The new module replaces the unit. Other units do not change.
- A change of the interface of an imported unit makes all importers compile again. A change of only a body compiles only that unit.
- `Loader::revert_unit` returns a unit to its AOT code. Use it to drop an override.

See [AOT with run-time overrides](embedding-backends.html#aot-with-run-time-overrides) for the calls.

## `hot_script_host`

```
hot_script_host(NAME name [TARGET target] [SCRIPT_DIRS dir...] [SCRIPTS file...]
                [INCLUDES dir...] [FLAGS flag...] [PRELUDES file...]
                [PRELUDE_SUFFIX suffix])
```

The function describes a script host for the language server `hot-ls`. It does not build anything. When CMake generates the build system, it writes `${HOT_HOSTS_DIR}/<name>.json`. With `TARGET`, it also writes three side files in the same folder.

`NAME` and one of `SCRIPT_DIRS` or `SCRIPTS` are required. `TARGET` is the CMake target of your host program. The file gets its include folders, defines and options. The include folder of Hot++ is always first. A relative path in `SCRIPT_DIRS`, `SCRIPTS`, `INCLUDES` or `PRELUDES` is relative to the current source folder (`sourceDir` in the file). A `UTILITY` target (a custom target) has no such lists, so the function skips them.

When CMake ends the top `CMakeLists.txt`, one deferred call also writes `${HOT_HOSTS_DIR}/<name>.roots` for each host. The file has the source dirs of the whole build, one absolute path on each line. The call starts at `CMAKE_SOURCE_DIR` and follows the directory property `SUBDIRECTORIES`. It skips a dir below `CMAKE_BINARY_DIR` (for example a dependency that `FetchContent` puts in the build dir), unless the build dir equals `CMAKE_SOURCE_DIR` or is above it (an in-source build, `cmake .`). The JSON file has `CMAKE_SOURCE_DIR` in `topSourceDir`. `hot-ls` applies the build dir rule unless `binaryDir` equals the top source dir or is above it. A project that you add with `add_subdirectory(../rbfx)` and whose binary dir equals its own source dir is thus editable. The layout causes this, and it is the documented behavior. A host file with no `topSourceDir` (older CMake run) uses the first line of the `.roots` file instead, and keeps the rule on if there is none. The JSON file names the file in `sourceRootsFile`. `hot-ls` edits a header outside the workspace folders (rename) only below a source root, and never below a `SYSTEM` dir or the build dir. Vendored code in a source tree stays editable unless its dir has the `SYSTEM` property. An old host file has no roots, so `hot-ls` refuses such headers until the next CMake run.

`PRELUDES` names the prelude files that your host gives to the translator at run time (`TranslateOptions::preludes`). The file has them in `preludes`. `hot-ls` gives them to each script of the host. Thus it knows the stubs and the script attributes of the prelude, as `hotc --prelude` does. A prelude file that is open in the editor does not get its own text as a prelude.

`PRELUDE_SUFFIX` names the file suffix of user preludes, for example `.prelude.hot`. The file has it in `preludeSuffix`. At each analysis, `hot-ls` searches the script dirs (with subfolders) for files with this suffix. It sorts them by path and gives them after the `PRELUDES`. Thus a new user prelude works at once. Your host must find the same files in the same order.

```cmake
hot_script_host(NAME engine TARGET engine
                SCRIPT_DIRS ${CMAKE_SOURCE_DIR}/scripts
                INCLUDES ${CMAKE_SOURCE_DIR}/engine)
```

You do not need this call for scripts that `hot_add_scripts` builds, because that function calls it. Use it for a host that compiles its scripts at run time. See [Tools](tools.html) and the section "Automatic setup" of `README.md`.

### The files

| File | When | Content |
|---|---|---|
| `<name>.json` | always | `version` (1), `name`, `binaryDir`, `sourceDir`, `compiler`, `std`, `resourceDir`, `scriptDirs`, `scripts`, `includeDirs`, `defines` (always empty), `flags`. With `TARGET`: `definesFile`, `optionsFile` and `includesFile`. |
| `<name>.defines` | `TARGET` is a real target | The compile definitions of the target, one on each line. |
| `<name>.options` | `TARGET` is a real target | The compile options of the target, one on each line. |
| `<name>.includes` | `TARGET` is a real target | The raw `INCLUDE_DIRECTORIES` of the target, one on each line. A relative entry is relative to `sourceDir`. |

The folder is `HOT_HOSTS_DIR`. The default is `${CMAKE_SOURCE_DIR}/.cache/hot/hosts`. Add `.cache/` to the ignore list of your project. The side files exist because a quote or a backslash in a path cannot pass through a generator expression into JSON. A path with a newline, and a path with a semicolon, do not work.

`hot_add_scripts` calls `hot_script_host` without `TARGET`, so it writes only the JSON file. The `includeDirs` entry has the include folder of Hot++, the `INCLUDES` and (with fmt) the fmt folder. In default mode `flags` has `FLAGS` and the fmt flags.

Rule for the path fields:

- `hot_script_host` resolves `prefixFile` (in `embedded`) itself. It writes the path relative to `sourceDir` when the file is inside `sourceDir`. It keeps the path absolute when the file is outside.
- `sourceDir`, `binaryDir`, `topSourceDir`, `compiler` and `resourceDir` are absolute by nature. The JSON file is a per-machine build artifact in `.cache`.
- `scriptDirs`, `scripts`, `preludes` and `includeDirs` stay as the caller gave them.

Two notes on the fields:

- `std`: with `TARGET`, the `CXX_STANDARD` property of the target, else `CMAKE_CXX_STANDARD`, else 17. Without `TARGET` it is `CMAKE_CXX_STANDARD` or 17. It agrees with the default 17 of Hot++.
- `resourceDir`: the value of `CLANG_RESOURCE_DIR`. A consumer project does not see this Hot++ variable, so the field can be empty. Then `hot-ls` uses its own `--resource-dir` option or its default.
