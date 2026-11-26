---
layout: default
title: Platforms
nav_order: 41.7
group: CMake
---

## AOT-only platforms

Some platforms cannot create code at run time. A program on these platforms runs scripts that the build compiled ahead of time (AOT). These platforms are AOT-only:

| Platform | Status |
|---|---|
| iOS (and tvOS, visionOS, watchOS) | Required. Not tested. |
| Android | Wanted. Not tested. |
| Web (Emscripten) | Wanted. A CI job builds it and runs the node tests. The first CI run is pending. |
| UWP (`WindowsStore`) | Wanted. Not tested. |

An AOT-only program has no code generation at run time: no libclang or LLVM, no JIT, no compiler process, no `dlopen` of generated libraries and no file watcher. The program links `hot::aot` and `hot::runtime_core`, or `hot::runtime` when it needs the loader for the AOT table (for example rbfx-script).

## CMake behavior

The root `CMakeLists.txt` sets `HOT_AOT_ONLY_PLATFORM` to `ON` when `EMSCRIPTEN`, `ANDROID` or `IOS` is true, or when `CMAKE_SYSTEM_NAME` is `Emscripten`, `Android`, `iOS`, `tvOS`, `visionOS`, `watchOS`, `WindowsStore` or `WindowsPhone`. In this case:

- `HOT_ENABLE_CLANG_FILES` and `HOT_ENABLE_JIT` default to `OFF`. `HOT_ENABLE_JIT=AUTO` becomes `OFF`.
- `HOT_ENABLE_CLANG_FILES=ON` or `HOT_ENABLE_JIT=ON` stops the configure step with an error.
- `HOT_BUILD_TRANSLATOR` defaults to `OFF`. Give a host `hotc` with `HOT_HOST_HOTC`.
- The target `hot_runtime` (the loader, the migration, the registry) is built with the definition `HOT_AOT_ONLY`. It loads the precompiled AOT table and no generated code. `module.cpp` has no `dlopen`, `dlsym` and `LoadLibrary`: loading a library returns an error. `paths.cpp` starts no process (`popen`). `hot_runtime` does not link the dl library.
- The targets `hot_runtime_core`, `hot_aot` and `hot::runtime` are made. None of them has `dlopen`, `fork` or a compiler call.

The desktop defaults do not change.

## Toolchain flow

1. Build `hotc` for the build host (a desktop build).
2. Compile the scripts ahead of time on the host: `hotc --aot <file.hot>... --out-dir DIR`. In CMake use `hot_add_scripts(... AOT [OPTIMIZED])` with `HOT_HOST_HOTC`. See [CMake](cmake-scripts.html).
3. Compile the generated C++ with the target toolchain into a static library. Link it with `hot::aot` into the game.
4. The game registers the units with `hot::AotRegistry` (`hot/aot.h`).

For web, use the preset `web-emscripten` (it needs `EMSDK` and a host `hotc` from the preset `linux-clang-files`, `RelWithDebInfo`). It builds the samples and runs their tests in node. Exceptions need `-fexceptions`: the preset sets it in `CMAKE_CXX_FLAGS` and `CMAKE_EXE_LINKER_FLAGS`. A web program that has no `-fexceptions` aborts at the first `throw`. The message is: `Exception thrown, but exception catching is not enabled`.

The packing step of a game engine (for example `rbfx_script_pack`) is not part of this repository.

## What is verified

Emscripten 3.1.56 builds the whole web configuration (`hot_runtime`, `hot_aot` and the samples) with `-fexceptions`. The output of the host `hotc --aot` compiles for wasm32 without change. The 4 tests `sample_aot_*` pass in node. The AOT-only build does not reach the thread pool, so it needs no pthreads. A small probe with `try { throw 1; } catch (...) {}` runs in node with `-fexceptions` and aborts without it.

The option `HOT_FORCE_AOT_ONLY` (default `OFF`) builds a desktop host as an AOT-only platform. It sets `HOT_AOT_ONLY_PLATFORM`. The backends stay off and `ON` is a configure error for them. The loader has no `dlopen` and `hot_runtime` has `HOT_AOT_ONLY`. The translator and `hotc` stay on, because the host is the target and the AOT tests need `hotc`. The option needs `HOT_SCRIPT_MODE` `AOT` or `AOT_OPTIMIZED`. The preset `linux-clang-aot-only` sets it.

On Linux with the preset `linux-clang-aot-only`, the ctest `aot_only_symbols` (`tests/check_aot_only_symbols.cmake`) checks this automatically. It runs `nm --undefined-only` on `libhot_runtime.a`, `libhot_aot.a` and the AOT script library of `aot_demo`. It runs `nm -D --undefined-only` on `aot_demo`. Weak undefined names count too. The check fails on `dlopen`, `dlsym`, `dlclose`, `fork`, `posix_spawn`, `exec*`, `popen`, `system`, `inotify*` or a Clang or LLVM name. It also fails when `ldd` of `aot_demo` lists `libclang` or LLVM. This build does not register the tests that need a loader or a backend: the integration tests `reload`, `closures`, `async`, `threading`, `backends` and `launcher`, the parity, load, override and `*_load` tests of `aot`, the benchmark and the loader samples. The AOT tests pass in this build. The ctests `aot_only_symbols_rejects_strong` and `aot_only_symbols_rejects_weak` prove that the check fails on a bad input. The ctests of the language server run in this build, but they are not part of the AOT check.

On Linux with the preset `linux-clang-aot`:

- `hot_aot`, `hot_runtime_core` and (with `HOT_AOT_ONLY`) `hot_runtime` build. The test program `aot_demo` has no `libclang` or LLVM in `ldd`, and no `clang`, `llvm`, `dlopen`, `fork`, `posix_spawn` or `execv` in `nm -D --undefined-only`. The undefined symbols of their objects have no `clang`, `llvm`, `dlopen`, `dlsym`, `fork`, `posix_spawn`, `exec*`, `popen`, `system` or `inotify`.
- The AOT tests pass: `unit_runtime_tests`, `integration_aot_iface_tests`, `integration_aot_iface_units_tests`, `integration_aot_units_tests`, `integration_aot_registry_tests` and `integration_aot_parity_tests`.
- The configure step with `EMSCRIPTEN=ON` on a Linux host (a simulation of the guard only) builds `hot_aot` and `hot_runtime`. The undefined symbols of `libhot_runtime.a` have no `dlopen`, `dlsym`, `dlclose`, `fork`, `posix_spawn`, `exec*`, `popen`, `system`, `clang` or `llvm`. `HOT_ENABLE_JIT=ON` and `HOT_ENABLE_CLANG_FILES=ON` stop the configure step there.
- The presets `linux-clang-both` and `linux-clang-aot` configure as before.

## What is not verified

- No build for iOS, Android or UWP. No toolchain is available. The target headers are not available for a `--target=... -fsyntax-only` check either.
- The web build is not run in a browser.
- Pthreads and `SharedArrayBuffer` are not tested. A web build without pthreads has only one thread. A wait on a task from another thread cannot finish there.
- `-fwasm-exceptions` is not tested.
- No test runs a throw path of the runtime (`ScriptError`) in web.
- The preset `web-emscripten` is checked with an override of `HOT_HOST_HOTC`. It is not checked with its real host `hotc` path until CI runs.
- Script coroutines (`frame_reaper.cpp`) need C++20 coroutine support in the target library.
- UWP: the code has gates, but no Windows SDK is available, so no WindowsStore build ran. Not tested on the target. See "UWP gates".

## UWP gates

`include/hot/config.h` defines `HOT_WIN_DESKTOP` when `WINAPI_PARTITION_DESKTOP` is set, and `HOT_WIN_STORE` for any other Windows family. A WindowsStore build must set `HOT_AOT_ONLY`. `module.cpp` and `paths.cpp` stop with `#error` when it does not.

These calls are forbidden on WindowsStore. The runtime keeps them in a branch that a store build does not compile.

| Call | File | Store build |
|---|---|---|
| `LoadLibraryA`, `GetProcAddress`, `FreeLibrary`, `FormatMessageA` | `src/runtime/module.cpp` | not compiled (`HOT_AOT_ONLY` stub, `HOT_WIN_DESKTOP`) |
| `CreateFileW` | `src/runtime/module.cpp` (`copy_new_file`) | returns an error |
| `GetModuleFileNameW` | `module.cpp`, `paths.cpp` | not compiled (empty name or path) |
| `_popen` | `src/runtime/paths.cpp` | not compiled (`HOT_AOT_ONLY`) |
| `_getpid` | `include/hot/runtime/process.h` | `GetCurrentProcessId` |

`tools/uwp-guard-check/check.py` scans the runtime sources for forbidden names outside these gates. The ctest tests `PythonUwpGuard` and the two fixture tests run it on Linux. The scan is a text scan: it does not prove that no other forbidden call exists. Not tested on the target.

## iOS and Android drafts

Not tested on the target. No Xcode, NDK or Windows SDK exists on the Linux development host. These files are only checked as far as a Linux host can check them (the JSON and the YAML parse).

- `cmake/toolchains/ios.cmake` sets `CMAKE_SYSTEM_NAME iOS`, arm64, and deployment target 13.0.
- The presets `ios-arm64` and `android-arm64` (with `-rel` build presets) configure the AOT-only build. `android-arm64` reads the NDK from the environment variable `ANDROID_NDK`, which must be set (an unset variable gives a wrong toolchain path and a CMake error), and uses `android-28`. Both need a host `hotc`.
- The jobs `ios-arm64` and `android-arm64` in `.github/workflows/ci.yml` have `if: false`. Remove it when a runner works.

### std::filesystem

`hot_runtime` uses `std::filesystem` in `src/runtime/object_cache.cpp` and `src/runtime/command_line.cpp` (and in `module.cpp`, `paths.cpp`). The calls are `path`, `copy_file`, `create_directories`, `directory_iterator`, `file_size`, `file_time_type`, `is_directory`, `last_write_time`, `remove` and `rename`. All of them need the libc++ filesystem library. iOS 13 is the minimum for it. The Android NDK ships its own libc++, and the Android floor is not verified here: API 28 is only the choice of the preset. The toolchain file and the preset set these levels. No call needs an extra guard.

