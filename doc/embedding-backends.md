---
layout: default
title: JIT, clang files and AOT
nav_order: 32
group: Embedding
---

## In-process JIT

**Links:** `hot_jit_backend`. It brings `hot_runtime`, `hotc_lib`, `clang-cpp` and `LLVM`. Set `ENABLE_EXPORTS`. The target exists only when the build has the JIT backend (`HOT_ENABLE_JIT` is `ON`, or `AUTO` and CMake finds LLVM and Clang).

```cpp
hot::JitOptions options;
options.compiler = "/usr/bin/clang++";             // the driver name; an absolute path is best
options.include_dirs = {HOT_INCLUDE_DIR, "engine"};
options.resource_dir = RESOURCE_DIR;                // <compiler> -print-resource-dir
hot::JitBackend backend(std::move(options));        // declare before the loader
hot::Loader loader;
hot::LoadResult built = backend.load({"player.hot", text}, 1);
```

**Run time:** the backend translates in memory, compiles in memory with the Clang library and loads the code with LLVM ORC. No process starts. The backend writes no file, except the precompiled header of `make_pch` and the caches of `cache_dir`. Each `load` makes a new `JITDylib`. The slot order stays in memory.

**Caches:** with `cache_dir` the backend keeps the translate output in `<cache_dir>/tr` and the machine code of each load in `<cache_dir>/jit/obj` (an `ObjectCache`, Linux only). A load with an object hit does no Clang compile and no code generation: ORC links the cached object and runs its static initializers. The core instance gets the same object a second time. The object key has the translated text, the compile arguments (also the PCH path), the host file system files, the shadow paths and the engine id (`hot_jit_target_id`: the cache format number, the Clang and LLVM versions, the triple, the host CPU, its features and the code generation level). The generation and the name of the `JITDylib` are not in the key. The manifest has the stamps of the files that the compile read on disk, also the system headers and the PCH. Each cached file has a hash of the object. A file with a bad hash, or an object that does not link, is removed and the backend compiles again. The key has no host exports. So a hit is a miss when the object defines a mutable weak variable that the process now exports (`hot_jit_object_host_weak_data`): the JIT code must use the copy of the host. `HOT_CACHE=0` turns off both caches. `HOT_TRANSLATE_CACHE=0` turns off only the translate cache. `HOT_CACHE_MAX_MB` sets the size limit of the objects (`JitOptions::cache_max_bytes`, default 4 GiB). `CacheStats` has the object hits and misses in `hits` and `misses`. `compiles()` counts the Clang compiles. `HOT_TIMING` shows `object cache hit` or `object cache miss`. The cache holds machine code that the process runs: keep the directory private to the user, as the cache of the clang files backend. After a crash that can come from a cached object, delete the cache directory or set `HOT_CACHE=0`.

**Requires:** the LLVM and Clang development packages at build time, and their shared libraries at run time. No compiler process. Pass the same flags as the host (for example a sanitizer) in `extra_flags`.

**Failure:** `LoadResult::error` has the compiler diagnostics, or a text such as `cannot make the JIT: ...` or `script_register not found or not linkable: ...`.

**Extra API:** `last_timings()` gives the time of the phases in ms. `make_pch(header_path, out_pch, error)` makes a precompiled header in the process. The PCH keeps the path of the header. `debugger_support()` and `debugger_error()` tell if the debugger plugin runs.

**Sample:** [jit-backend](https://github.com/rokups/hotpp/tree/master/samples/jit-backend).

## Explicit Clang files backend

**Links:** `hot_clang_backend`. It brings `hot_runtime` and `hotc_lib`. Set `ENABLE_EXPORTS`.

```cpp
hot::ClangFilesOptions options;
options.compiler = "clang++";
options.include_dirs = {HOT_INCLUDE_DIR, "engine"};
options.extra_flags = {"-fsanitize=address"};
options.work_dir = "build/hot_work";
options.remove_work_dir_at_exit = true;
hot::ClangFilesBackend backend(std::move(options));   // declare before the loader
hot::Loader loader;
hot::LoadResult built = backend.load({"player.hot", text}, 1);
```

**Run time:** the backend translates in memory, writes a `.cpp` in `work_dir` (or in `generated_dir`, with a stable name), compiles it (without a shell) to a `.o`, links the `.o` to a `.so`, and loads it. Each call makes a new `.so`. The compile command is `<compiler> -std=<standard> -fPIC -c -g -Werror=return-type` (no `-g` when `ClangFilesOptions::debug_info` is false), then `-resource-dir`, `extra_flags`, the `-I` folders, the format flags and `-MD -MF <depfile>` (`compile_object_command` in `include/hot/clang_files_backend.h`). The link command is `<compiler> -shared -fPIC -g`, then the target link flags, `extra_flags`, the `.o` and the host import library (`link_module_command`).

**Object cache:** the object entry has a manifest with the stamp (path, time, size) of each header and of the `.o`. A changed header is a miss. The compiler id has the compiler path, version and stamp, and the variables that clang reads (`CPATH`, `CPLUS_INCLUDE_PATH`, `C_INCLUDE_PATH`, `OBJC_INCLUDE_PATH`, `SDKROOT`, `MACOSX_DEPLOYMENT_TARGET`, `CCC_OVERRIDE_OPTIONS`, `LIBRARY_PATH`, `COMPILER_PATH`, the MSVC variables `INCLUDE`, `EXTERNAL_INCLUDE`, `LIB`, `VCToolsInstallDir`, `VCINSTALLDIR`, `WindowsSdkDir`, `WindowsSDKVersion`, and `IPHONEOS_DEPLOYMENT_TARGET`, `TVOS_DEPLOYMENT_TARGET`, `WATCHOS_DEPLOYMENT_TARGET`, `XROS_DEPLOYMENT_TARGET`). A header with a time after the start of the translate minus 2 seconds can change during the compile. Then the backend writes no entry, and the next build compiles again. A `.o` that does not match the stamp in its manifest (the file of another process) is a miss. The key also has a hash of the shadow paths of the translate. A new header that shadows a header of a later `-I` folder changes the header search, so the key is different.

**Module cache:** with `cache_dir` the backend also keeps the linked `.so` in `<cache_dir>/obj/<hex>.so`, with a small manifest `<hex>.json` that has the time and the size. The key has the object key, the link command, the compiler id and the stamp (path, time, size) of `host_import_library`. The module key has no header data, so the backend reads the module entry only after an object hit, and stores it only with an object entry. A hit copies the cached file to the work path and runs no compiler process. The backend never loads the cache file. A cached `.so` that does not load is removed, and the backend links it once more. The environment variable `HOT_LINK_CACHE=0` turns only this level off. `HOT_CACHE=0` turns off all the caches. `HOT_TIMING` shows `link cached` for a hit. `CacheStats` has `module_hits` and `module_misses`.

**Translate cache:** with `cache_dir` the backend also keeps the translate output in `<cache_dir>/tr/` (`hot/translate_cache.h`). The key has the translator build id, the translate options and the compiler id. The generation is not in the key, unless the text has the generation number (`export_generation`). The manifest has the imported scripts, the header stamps (also of the system headers, which are not dependencies of the result), the shadow paths, the generation of the entry and the digest of the slot lines of the classes. The digest has each generation of a slot manifest line relative to the generation of the translate: older, this generation or later. The translator uses these numbers only in a compare with its generation. Thus an entry hits at a later generation when the relative slot lines are the same, for example a revert to an earlier text. The hit gives the new manifest lines of the unit the number of the lookup generation. A different slot history is a miss, for example a restart without the history of the entry. A shadow path is a path that a header search tried before it found the header. A new file at a shadow path is a miss. The manifest keeps the shadow paths by folder, and folders with the same names share one name list. A lookup tests a folder on the disk once. When the folder is not there, it tests its names only in the host file system. The 2-second rule uses the start of the parse. A translate can use the parse of an earlier translate in the same process. Then the earlier start applies. An imported script is valid when the search finds the same file, and the text has the same hash or the same import view (`hotc::import_view`). The view is the text without the bodies of the class methods, constructors, destructors, accessors and free functions. It also has the position of each item that keeps its place in the importer output, for example a struct, an enum or a constant. Thus a body edit of an imported class keeps the entry of the importer. An importer warning can have a place in an import, for example a field of an imported class. An entry with such a warning gets no hit of this kind, because a body edit can move that place. The hit has the current text of the import, and its source map segments move with the edited bodies. The environment variable `HOT_TRANSLATE_VERIFY=1` checks each hit of this kind and each hit at another generation: the backend translates again and compares the results. A difference is an error that names the first different line. The tests of the cache and of the reloads use this check. The environment variable `HOT_TRANSLATE_CACHE=0` turns only this level off. `CacheStats` has `translate_hits` and `translate_misses`.

**Parallel compiles:** the environment variable `HOT_JOBS` sets how many compiles run at the same time. Unset, invalid or `0` gives the number of hardware threads, capped at 16 (`hot::kDefaultMaxJobs`, minimum 1). The free memory also caps it: one job for each GiB of `MemAvailable` (`hot::memory_job_cap()`, Linux only). A cold JIT start of a large project (87 units with full engine headers) peaked at about 7.7 GiB at 16 jobs and 9.4 GiB at 32 jobs. Lower `HOT_JOBS` on a computer with little RAM. A valid value of `HOT_JOBS` (1 to 4096) always wins, also above 16. `HOT_JOBS=1` is serial. The launcher runs `min(HOT_JOBS, pending units)` compiles at the same time. No thread starts for one unit. `build_jobs()` in `include/hot/backend.h` reads the value. The batch command `hotc --aot` also reads `HOT_JOBS` (for the threads that translate scripts). `--jobs N` overrides it. `hot_add_scripts` does not use the batch: it runs one `hotc --aot-unit` for each script, and `HOT_JOBS` has no effect on it (see the job pool in [CMake](cmake-scripts.html)).

A batch has three phases:

1. Translate and import discovery run one at a time (`Backend::begin_load`).
2. Compile and link run in parallel (`PendingLoad::compile`).
3. The library opens in name order (`PendingLoad::finish`).

Thread contract for embedders: `begin_load`, `begin_load_many` and `finish` run one at a time, on one thread. `compile` runs on any thread, and many calls can run together. `begin_load_many` takes a list of sources and gives one `PendingLoad` for each, in order. `ClangFilesBackend` translates them on `build_jobs()` threads and returns when all are done. The default calls `begin_load` in a loop. The unit names of one call must differ. The backend does not check the import order, so an import and its importer can be in one call. A host `hot::FileSystem` must permit parallel read calls. Do not call `Loader::commit_pending`, `seed_slots`, `revert_slots` or `set_preludes` between the first `begin_load` and the last `finish`. A `PendingLoad` does not outlive its backend.

A batch stays serial when the host is Windows. A host file system (`opt.fs`) does not make a batch serial: each job writes its mirror files to its own directory `<work_dir>/vfs.job/<process id>.<job number>`, and the job removes it after the compile.

The JIT backend also loads in three phases. `begin_load_many` translates on `build_jobs()` threads and finds the cached objects. `compile` runs the Clang compile to IR, or reads a cached object, with no lock. `finish` adds the code to ORC and runs the static initializers on the thread of the call. So call `finish` on the thread that must run the static initializers. ORC uses one thread. Do not call `make_pch` between the first `begin_load` and the last `finish`. Do not put `-mllvm` in `JitOptions::extra_flags`: these options are global. A host that uses the Clang or LLVM library on its own threads makes the `JitBackend` before it starts these threads: the constructor registers the LLVM targets. On Windows the JIT keeps the serial default.

Effect on the PCH: a cold batch starts all jobs before the PCH build ends. So the first cold batch uses the PCH less. The PCH build can use one more core than `HOT_JOBS`.

Failure rule: after a compile error the other jobs finish and cache their objects. The launcher reports the first failed unit in name order. The old code stays live.

The compiler of the dev build comes from `HOT_CXX` (see `doc/cmake-sdk.md`).

**Precompiled header (PCH):** with `cache_dir` the backend can compile a unit with a PCH of its native headers. The PCH header has the `#include` lines of the start of the translated `.cpp` (the lines before the first line of code), in the same order. So the unit sees the same declarations and macros with and without the PCH. The include lines in the `.cpp` then find their include guards. The PCH header has no comment and no `#line` line: these name the script and the generation. So the identity of the PCH is the include set only, and all the units with the same include set share one PCH. The `.cpp` keeps its `#line` lines, so a diagnostic of the unit names the script line. A compile with the PCH that fails runs again without the PCH, so its diagnostics come from a compile without the PCH. The first miss of an include set starts the PCH build in a thread (its own compile has no PCH) (the compile command without `-c`, with `-fpch-instantiate-templates -x c++-header`). The compile, the link and the load of that miss do not wait for the PCH build. The next build call or the destructor waits for it, or `wait_for_pch()`. `wait_for_pch()` also waits for a shape PCH build. One PCH build runs at a time for each backend. The misses after that compile with `-include-pch`. The PCH is an entry of a second object cache in `<cache_dir>/pch/obj/`, with half the size limit. The trim of that cache runs when the backend starts and after each new PCH. The key has the include text, the normalized flags, the compiler id and the hash of the shadow paths. A new header earlier in the include path changes the shadow paths, so the old PCH does not hide it. The manifest has the header stamps, and the 2-second rule applies to the PCH build. A changed header makes the PCH stale: the next miss builds it again. An object of a compile with the PCH also has the headers of the PCH in its manifest. The object key does not change with the PCH: the PCH has only the inputs of the key. When the compile with the PCH fails, the backend compiles again without it. When that compile works, the PCH entry goes and the PCH is off for one day for that include set (`<hex>.bad`). The marker files are in `<cache_dir>/pch/`: `<hex>.seen` (the last PCH build start), `<hex>.h` (the PCH header) and `<hex>.bad`. The PCH header has a fixed old time (2020-01-01), so two writers make files with the same stamp. The trim removes the markers of a PCH that is not in the cache: a `.seen` or `.bad` file older than 7 days, and a `.h` file without a `.seen` file. The PCH is off for a Windows host, a MinGW or MSVC target, and a translate with mirror files of the host file system (`fs`). It needs a driver whose `--version` names clang. The environment variable `HOT_PCH=0` turns it off. The default backend sets `debug_info` to false, so a run time compile has no `-g`. The environment variable `HOT_DEBUG_INFO=1` turns `-g` on. `HOT_TIMING` prints the time of a PCH build and shows `pch` for a compile with the PCH. The compile database has no `-include-pch`.

**Probe PCH:** with `cache_dir` the translate of a unit uses a PCH of the probe head (`hotc::probe_pch`, `TranslateOptions::pch`). The probe is the libclang parse of the native headers. The PCH is `<cache_dir>/pch/probe-<hex>.pch`. The key has the libclang version, the parse flags and the preludes. The next runs use the same PCH. The list has the time and the size of the PCH and of each header, and the change time of each header. A PCH or a header with another value makes the PCH again before the translate. A PCH that does not fit gives a plain parse, and the output is the same. The PCH has the headers of the disk, not the mirror files of `fs`. A `.cpp` script has its own PCH. Each make writes temporary files with a name of its own, then renames them, so parallel makers are safe. A head that does not parse gives no PCH and the marker `<pch>.bad`. The next try comes after 60 s, or at once when the time of an include dir changes. `HOT_PROBE_PCH=0` turns it off. Privacy: the PCH files name the flags and the header paths. A PCH dir that `probe_pch` makes is for the owner only (mode 0700). A cache dir that the user gives stays as it is. hot-ls uses the same PCH for its closed copies. It never uses a dir of the workspace, because libclang reads a PCH with no check of its content. The dir is `<--index-dir>/pch`, else `$XDG_CACHE_HOME/hotpp/pch` or `~/.cache/hotpp/pch` (`%LOCALAPPDATA%/hotpp/pch` on Windows). The user must own that dir, and hot-ls sets its mode to 0700. A thread of hot-ls makes and checks the PCH, at most one time each 30 s for each flag set. A request does not wait: it parses without the PCH until the PCH is ready. The dir keeps the 32 probe PCHs of the last use. Each use sets the time of the `.txt` file, not of the PCH.

**Codegen PCH:** a base PCH (exact or shared) gets `-fpch-codegen`. The inline functions and template instantiations of the PCH headers then compile once, to `<cache_dir>/pch/<hex>.cgo`, and not into each object of a unit. The PCH build compiles this codegen object (`-c <pch> -ffunction-sections -fdata-sections`) before it stores the PCH, so a unit that finds the PCH finds the object. The PCH key has `-fpch-codegen`, so the key of the codegen object has the compiler id, the flags and the include set. An object of a compile with the codegen PCH (also through a shape PCH that is chained on it) has the `.cgo` file as a header in its manifest. A trim removes the `.cgo` file with its PCH entry, and the objects that need it are then a miss. The link of a module adds the codegen object and `-Wl,--gc-sections` (`-Wl,-dead_strip` for a Darwin target), so the module keeps only the functions that it uses. The module key has this link command. Fallback: when the codegen object does not compile, a module with it does not link, or it does not load for an undefined symbol, the backend turns codegen off for one day (`<cache_dir>/pch/codegen.off`) and removes all `.cgo` files. The build then runs one more time with the plain PCH path. It happens one time only, so there is no loop. `HOT_TIMING` prints `hot: pch codegen off ...`. Codegen is off for a Windows host and a MinGW target (the plain PCH path). `HOT_PCH_CODEGEN=0` turns it off. AOT builds and the JIT backend do not use this path.

**Shared startup PCH:** `begin_load_many` builds one PCH for the batch, only when the union grows. The PCH header has the union of the `#include` lines, without duplicates, in first-seen order. The union only grows: it has the old `shared.inc`, the lines of the batch and the lines of `shared.extra`. A batch that the union covers writes nothing and builds nothing. The unit name of the build is `shared`. The file `<cache_dir>/pch/shared.inc` (the union) describes it. A good build writes it. The old shared PCH stays in the cache until the trim removes it. The shared key has the text of the union and a reset salt. It has no shadow hash and does not depend on the script directory: the shared build has no per-directory include path, so one shared PCH serves the units of all directories. An include line that resolves in the per-directory mirror path of a unit stays out of the union, and that unit uses its exact PCH. Limit: the test looks only at the include lines of the unit. A nested `#include` inside a header can still find a file in the per-directory mirror path and pick a different header than the shared PCH has. The backend does not check this. The path `<work_dir>/vfs/<script_dir>` has files only when the user puts them there: a translate with mirror files writes them to `<work_dir>/vfs.job/...` and turns the PCH off. A file that appears later at a probe path (a path that did not exist at parse time) can hide behind the old PCH: the include guard of the old header stays in the PCH. So `<cache_dir>/pch/shared.shadow` keeps all probe paths of all batches. The list only grows, and a growth alone builds no PCH. Once for each batch, `begin_load_many` tests whether a listed path has a file now. If one has, the backend writes the new salt first. Then it removes the shared PCH entry, `shared.inc` and `shared.extra`. It rewrites `shared.shadow` last. A crash between two steps never leaves an old entry that can hit with the new state. The union and the list restart from the lines and the probe paths of the batch (a path that has a file now is not a probe path). Each reset writes a new random value to `<cache_dir>/pch/shared.salt`, and the shared key has the salt, so an older shared entry with the same union text does not hit again. The shared PCH is built again by the normal rules. The stat calls of the test run without the PCH lock. Only `begin_load_many` runs the test (the rbfx-script host uses only this call). A `load` or `build` call does not run it: a file at a probe path shows at the next `begin_load_many` batch. A shared build that runs at that time does not write `shared.inc`, and its entry is removed. Startup rule: the first batch of a backend starts its shared build at once. A later batch (an edit batch) only queues the build. The last unit of the batch starts it. So the build does not slow the compiles of the batch. The same rule applies to an exact PCH build in an edit batch. A miss of a unit that has no exact PCH uses the shared PCH when each include line of the unit is in `shared.inc`. The order does not matter. Else the unit builds an exact PCH as before. When that unit compiles, its new include lines go to `shared.extra`. The next batch adds these lines to the union. A build that runs blocks a new shared build. A failed shared build writes the `.bad` marker of the shared key, and deletes `shared.extra` and `shared.inc`. A unit that planned before that point does not add its lines to `shared.extra` afterward (an epoch counter of the union tells it). A unit that fails with the shared PCH and then compiles without it writes `<exact key>.noshared`: only this unit skips the shared PCH for one day. When the compiler output names a damaged PCH ("malformed or corrupted", "PCH file" or "AST file"), the backend removes the shared entry and writes no marker. `HOT_TIMING` prints the key and the size of the union of each shared build. It also prints one line `hot: <unit> no shared pch: <reason>` for each unit that compiles with no PCH or with no usable PCH, for example `union lacks N lines (first: ...)`, `shared pch building`, `shared entry missing`, `noshared marker` or `deferred`. `HOT_PCH=0` and mirror files turn it off.

**Limit of the shared PCH:** the shared PCH adds the declarations and macros of the headers of other units. This can change the meaning of a unit (overload choice, a macro, or a name that is now ambiguous). The exact PCH of a unit has only its own includes. A unit that fails with the shared PCH compiles again without it.

**Fast reload of a body edit:** a reload of one edited script needs a translate, a compile and a link. The backend has these steps for a short reload (the numbers are in [Benchmarks](benchmarks.html#edit-to-reload-latency)):

- **lld:** the link of a module uses `ld.lld` on an ELF Linux host (`HOT_LINKER=default` turns it off). The first link asks the driver once for its linker command (`clang -###`). The next links run the linker command directly, without the driver. If the direct link fails, the driver links. `HOT_DIRECT_LINK=0` uses the driver always.
- **Host fmt:** a module uses the `fmt` code of the host and does not compile its own copy. The backend adds `-UFMT_HEADER_ONLY` after the host flags when they have `-DFMT_SHARED`, the target is ELF64 Linux and the host exports the `fmt` symbols. It asks the host before the first compile (`dlsym` in the global scope and in the host import library). After each link it reads the `.dynsym` of the module. When the module needs a `fmt` symbol that the host does not have, the backend sets a sticky flag, compiles again with its own copy and logs a line under `HOT_TIMING`. `HOT_FMT_HEADER_ONLY=1` keeps the own copy always.
- **Shape PCH:** a `.hot` unit has a text before the line `// ---- function bodies` (the class records, the declarations, the includes) and a text after it (the bodies). The text before the line changes rarely. After the first compile, a background thread builds a PCH of it on top of the PCH of the native headers (`<cache_dir>/pch/shape/<unit id>-<key>.pch` and `.h`). The next compile reads only the bodies. The key has the base PCH, the compile arguments, the script directory, the unit name and the text of the shape. The backend keeps two files for each script and 32 in all, by last use. A compile that fails with the shape PCH compiles the whole unit and writes the marker `<key>.nosplit` (one day) when the whole unit works. A damaged or old PCH is built again and gets no marker. `HOT_SHAPE_PCH=0` turns it off.
- **Two objects:** with the shape PCH, the backend splits the unit again. One compile reads the bodies. A second compile, in parallel, reads the record and entry code and `script_register`. `ld.lld -r` joins the two objects (the shape object first), and the join is the object for the object cache, the module key and the link. The unit state (`GEN`, `hot_live`, the `*_slot` pointers, the field and layout tables) becomes `inline` data, so the module has one copy. A function that the shape declares and the bodies define gets external linkage. The object key has a tag with the version of this transform and the decision (`hot-split=2obj-v3` or `hot-split=off`), so a joined object never serves a build without the split. The second compile takes a place under the `HOT_JOBS` limit, or it runs after the first. A large bodies part is cut in more chunks (`HOT_BODY_OBJECTS`, see `hot-reload.md`) that compile in parallel and join in the same way. `HOT_SPLIT_UNIT_OBJECTS=0` turns it off. `HOT_LLD` names the join tool (default: `ld.lld` beside the compiler, else in `PATH`). The split is off for `-flto`, for a `-fuse-ld` other than lld and for targets that are not ELF64 Linux.
- **Guard of the split:** the text of the unit decides the split and the objects decide the guard. The split is refused when the text has not the expected form (two bodies banners, a second `script_register`, equal prototypes, a definition in the shape text of a function that the bodies define). After the compiles, the guard reads the symbol tables of both objects. It refuses the split when a local data symbol of a writable section (`.data`, `.bss`, `.tdata`, `.tbss`) is defined and used (by a relocation of code or data) in both objects, for example a `static` counter of a header: the two objects would have two copies. It ignores read only symbols (equal copies), the `__site` caches (each object may fill its own), the `__construct_keys` arrays (const, filled with `typeid` names), dynamic initializers and weak or global symbols. After the join, a check needs a definition for each external function of the shape text, and no internal name that the other object uses. A refusal compiles the whole unit and writes the `.nosplit` marker; an input or output error writes no marker. The guard does not compare the address of a local function that both objects define (a limit). `HOT_TIMING` prints `two objects refused: <reason>` and the time of the guard and join.
- **`.cpp` scripts:** the translator parses a `.cpp` script with libclang and keeps the unit of each script in the session. A reparse of a kept unit reads the precompiled preamble. The parse arguments have `-Xclang -fpch-instantiate-templates`, so the preamble has the template instances of the headers. `HOT_PCH_INSTANTIATE=0` turns it off.

Environment variables of the files backend (a `0` turns a switch off unless the table says other):

| Variable | Use |
|---|---|
| `HOT_JOBS` | the number of parallel compiles (default: hardware threads, 16 at most, one for each GiB of free memory) |
| `HOT_CACHE`, `HOT_CACHE_DIR`, `HOT_CACHE_MAX_MB` | the object cache switch, its folder and its size limit |
| `HOT_PREWARM` | `0` turns off the start thread of `Backend::prewarm` (it reads the compile database before the first edit) |
| `HOT_LINK_CACHE` | the module cache (`0` turns it off) |
| `HOT_PCH` | the PCH of the native headers (`0` turns it off) |
| `HOT_PCH_CODEGEN` | the codegen object of the PCH (`0` turns it off) |
| `HOT_SHAPE_PCH` | the shape PCH of a `.hot` unit (`0` turns it off) |
| `HOT_SPLIT_UNIT_OBJECTS` | the two object compile of a `.hot` unit (`0` turns it off) |
| `HOT_LLD` | the path of the join tool of the two object split |
| `HOT_LINKER` | `default` turns lld off for the module link |
| `HOT_DIRECT_LINK` | `0` links with the driver, not with the linker command |
| `HOT_FMT_HEADER_ONLY` | `1` keeps the own `fmt` code in the modules |
| `HOT_PCH_INSTANTIATE` | `0` takes the template instances out of the libclang preamble of a `.cpp` script |
| `HOT_TIMING` | one line for each phase and each decision of a unit build on `stderr` |

Files in the cache folder for these steps: `pch/shape/<unit id>-<key>.pch`, `.h` and `.nosplit` (the shape PCH, its header and the marker), `pch/<hex>.*` (the PCH of the native headers) and `obj/` (objects and modules; the key of a `.hot` unit has the split tag).

**Compile database:** set `ClangFilesOptions::compile_commands_dir` (`DefaultBackendOptions::compile_commands_dir` for `make_default_backend`). Then the backend writes `<dir>/compile_commands.json` for IDE plugins (`clangd`, `hot-ls`). The environment variable `HOT_COMPILE_COMMANDS_DIR` overrides the option. An empty value turns the database off. The backend needs a `generated_dir` (with `cache_dir` it is `<cache_dir>/src`). Each entry has `file`, the stable generated `.cpp`, and the compile command without `-MD -MF`. Its `output` is the object file in the cache, and `directory` is the cache dir. The backend updates the entry after each good build. It writes the file through a temp file and a rename, and only when the text changes. Before each write it reads the file again and merges it: the entries of other processes stay, and the entries of this backend win. An entry whose `file` does not exist goes. A damaged file is ignored.

**Requires:** the compiler at run time. A work folder that the program can write.

**Failure:** `LoadResult::error` has the diagnostics and `the compile of <script> failed (exit code N)`, or `cannot write <path>`.

**Extra API:** `build(source, generation, out_so, error)` builds a `.so` without loading it (`hotc` uses it). `slots_file()` gives the slot file path. The file keeps the defunct slots of removed functions. `compile_commands_json` and `run_command` are helpers.

**Sample:** [clang-files-backend](https://github.com/rokups/hotpp/tree/master/samples/clang-files-backend).

## AOT

**Links:** `hot::aot`, through `hot_add_host(... MODE AOT ...)`. `hot_aot` links `hot_runtime_core` only. It has no loader. No `ENABLE_EXPORTS`.

An AOT build has no loader, no reload and no Clang. `hotc --aot` (the AOT mode) translates generation 1 of each script to C++. The code becomes part of the game.

```
hotc --aot player.hot boss.hot --out-dir gen -I include -I tests/engine
```

`hotc --aot-unit PATH --unit-name NAME --out-dir DIR` builds one unit. `hotc --aot-registry --scripts-file LIST --out-dir DIR` writes the registry from the unit meta files. CMake uses these two modes. For many scripts in one call, put one script on each line of a list file and use `--scripts-file list.txt`. A line is `PATH` or `PATH<TAB>UNIT_NAME`. `hotc --aot` translates the scripts on many threads. `--jobs N` or `HOT_JOBS` sets the count. `hotc` prints the progress `[i/N] <unit><ext>` (`<ext>` is the extension of the input file) in script order.

```cpp
#include "hot/aot.h"

hot::AotRegistry registry(hot::aot_table);   // the main thread; it lives as long as the objects
Actor* boss = registry.create_as<Actor>("Boss");
world.Add(boss);
```

**Run time:** the constructor of `AotRegistry` calls the register function of each script. `has`, `class_names`, `record`, `create`, `create_as`, `thunk`, `class_count` and `script_count` read the registry.

**Requires:** no compiler and no loader at run time. Script names and class names must be unique.

**Limits:** a plain AOT program has generation 1 only. The `onReload` hook and the `convert_` hooks never run. A type error in a script shows when the C++ compiler builds the generated file.

**Failure:** the constructor throws `std::runtime_error` when two scripts have a class of the same name (`the class ... is in two AOT scripts (...)`) or when the initializer of a module variable throws. `create` throws `std::runtime_error` (`no AOT script class ...`) for an unknown class.

**Sample:** [aot](https://github.com/rokups/hotpp/tree/master/samples/aot).

### Optimized AOT

Optimized AOT is a mode of AOT for a shipped build that never overrides or reloads a script. A call from the host into a script is then as fast as a native virtual call. Add `OPTIMIZED` to the CMake call:

```cmake
hot_add_host(TARGET game MODE AOT OPTIMIZED SCRIPTS player.hot boss.hot
             INCLUDES ${CMAKE_CURRENT_SOURCE_DIR})
```

Without CMake, add `--aot-optimized` to `hotc --aot`. The flag needs `--aot`.

**What it does:** in plain AOT, a call from the host into a script goes through a table that a run-time override can change. Optimized AOT code has no table. The host call goes to the script function directly. Your host code, your script code and the `AotRegistry` calls do not change. The script errors, the error handler and the output are the same as in plain AOT.

The fields of an optimized script object are members of the object. The object has no state block and is not in the list of live objects. `hot::field_ptr` returns null for it. The operators `is` and `as` and `hot::shell_of` work as in the other modes.

A `hot::CommitWindow` does not wait for calls into optimized AOT code. Do not change script state from the host while another thread runs optimized script code.

**When to use:** use it for the shipped build, when no developer or mod author replaces a script at run time. Keep plain AOT (or `AOT_RELOAD`) for the build that needs overrides. Both builds can use the same scripts. The `OPTIMIZED` keyword is the only difference.

**What you lose:** the code cannot be overridden or reloaded. `hot_add_host(... MODE AOT_RELOAD OPTIMIZED ...)` is a configure error. `Loader::request_reload`, `Loader::revert_unit` and `Loader::load_unit` fail with `BadModule` when the loader holds optimized code. A program has one AOT library, so it cannot link a plain and an optimized library together.

Optimized objects have no field table and no object tracking. This has four effects:

- `hot::field_ptr` and the field reflection (`hot::find_field`) return null for an optimized object.
- `Loader::reset` fails, because the loader does not know the live objects. Exit the program instead.
- The live object counts in `Loader::stats()` are 0 for optimized objects.
- The `onReload` hook and the `convert_` hooks never run (as in plain AOT).

**Script classes in `.cpp` files:** in optimized AOT, the field initializers of a parent class run when the parent part of the object is built. A virtual call through `this` in a field initializer then reaches the function of the parent, not the override of the child. Do not call a virtual function from a field initializer.

**Failure:** a `Loader` that takes the optimized table with `load_aot` works for the classes, but it refuses to override, reload or revert a script. The error text is:

```
the loader holds optimized AOT code (MODE AOT OPTIMIZED): it cannot override or reload a script. Build the scripts without OPTIMIZED
```

Build the scripts without `OPTIMIZED` to fix it.

**Speed:** a host to script call costs about 1.5 ns, against 3.5 ns in plain AOT. A native to script virtual call and a script to script virtual call get cheaper too. `new` of a script object is about 25 ns cheaper for a `.hot` class and about 30 ns cheaper for a `.cpp` class. See [Benchmarks](benchmarks.html#optimized-aot-aot-opt) for the table and the build that gave the numbers.

**Sample:** [aot](https://github.com/rokups/hotpp/tree/master/samples/aot). The targets `sample_aot_hot_opt` and `sample_aot_cpp_opt` build the same scripts as optimized AOT code.

## AOT with run-time overrides

**Links:** the AOT script library and `hot::backend`, through `hot_add_host(... MODE AOT_RELOAD ...)`. `ENABLE_EXPORTS` is on. Do not link `hot::aot`.

JIT, Clang files and AOT can all be in one host. AOT is the start state. The user switches per script at run time: a script runs its compiled-in code, runs a run-time override, or goes back to the compiled-in code.

**When to use:** the shipped build is AOT, but a developer or a mod author must replace one script without a rebuild. The program carries a loader and a compiler for this. A program that never overrides a script uses plain AOT.

**Call sequence:**

```cpp
auto backend = hot::make_default_backend(options);   // the same includes and flags as the AOT build
hot::Loader loader;                                  // one Loader in the process
backend->seed_slots(hot::aot_table.slots);           // the override keeps the AOT slot numbers
loader.load_aot(hot::aot_table);                     // start: each AOT script is one unit

// Override one script from source.
hot::LoadResult built = backend->load({path, text, {}}, hot::active_generation + 1);
built.module->unit = "wolf";                         // the unit is the name of the AOT script
loader.request_reload(std::move(*built.module));     // validate
loader.commit_pending();                             // at a safe point of the host
loader.frame_boundary();

// Go back to the compiled-in code.
loader.revert_unit("wolf", *backend);                // stage the AOT code again
loader.commit_pending();
loader.frame_boundary();
```

**What migrates:** a live object of the unit keeps the fields that have the same name and type in both layouts. A new field gets its default. A field that the new layout lacks is dropped. This holds for the override and for the revert. Closures of the old code stop (the stale call is counted and logged). Other units do not change.

**Limits:**

- Optimized AOT code (`MODE AOT OPTIMIZED`) cannot be the start state. The loader refuses an override of it (see [Optimized AOT](#optimized-aot)).
- The override needs a compiler at run time. It must use the same includes and flags as the AOT build. Else the layout or the slot numbers can differ.
- Call `seed_slots` before the first `load`. Without it, a backend numbers the methods from zero, and they can differ from the AOT numbers.
- One `Loader` for each process. `load_aot` registers the AOT classes in it. A second `Loader` in the process starts with the AOT classes again after the first one is gone.
- Never link `hot::aot` and `hot::backend` (or `hot::runtime`) in one program. `MODE AOT_RELOAD` links the second one only.
- The AOT library compiles with hidden symbols. This stops the override library from binding to the AOT code.
- `revert_unit` fails (`BadModule`) when the unit has no AOT module. It returns `Busy` while another reload waits for its commit.
- The AOT thunks carry the signature key of each method. The revert sets these keys again. After a revert, a delegate on the thunk of an override signature detaches: a call logs once and does not run the AOT function. Take the thunk of the AOT signature again to call the method.
- `revert_unit` needs the backend of the override. The backend learns the signatures of an override only when the loader accepts the override. The commit of the revert calls `Backend::revert_slots` with the AOT slot lines of the unit. So a later override of the unit sees the AOT signatures. The backend must live until the commit.
- `HOT_SCRIPT_DIR` is a development define. The override files stay out of `SCRIPTS`.

**Failure:** `load_aot` returns an error when a class is in two units. A failed `load_aot` leaves the `Loader` empty.

**Sample:** [aot-reload](https://github.com/rokups/hotpp/tree/master/samples/aot-reload). The program starts with AOT, overrides `wolf`, and reverts. One object keeps its state in all three phases.
