# Sample: hot-reload

This sample shows a full reload with AOT code. The scripts `den` and `wolf` are AOT code in the
program. The script `wolf` changes in a way that a hot reload cannot apply. The host then does a
full reload: it saves its state, frees the script objects and resets the loader. It loads the AOT
code of the units that did not change. Then it compiles the changed unit and loads it.
The host needs a C++ compiler at run time.

For a hot reload that keeps the live object, see the sample [aot-reload](../aot-reload/).

## How it works

1. `backend->seed_slots(hot::aot_table.slots)` gives the backend the slot numbers of the AOT build.
2. `loader.load_aot(hot::aot_table)` starts the AOT code. The program makes a `Wolf` and ticks twice.
3. The program saves the field `bites` and deletes the object. `loader.reset(error)` drops all
   state of the loader. It fails when live script objects remain.
4. The program copies the table without the unit `wolf` and calls `load_aot` with the copy. The
   unit `den` gets its AOT code again. An importer of a changed unit must also leave the copy
   (`AotScript::imports`). `load_aot` rejects an empty table.
5. `backend->load` compiles `script/wolf_v2.hot`. The program sets `Module::unit` to `wolf`.
   `request_reload` and `commit_pending` load the changed unit. `frame_boundary` follows.
6. The program makes a `Wolf` again, restores `bites` and ticks twice. The object runs the changed code.

See [../../doc/hot-reload.md](../../doc/hot-reload.md) for the changes that a hot reload accepts
and for the full reload.

## A real host

A real host does the full reload when `request_reload` gives `FullReloadRequired`, or when a native
header changes.

## Files

- `Creature.h`: the host class. It is header-only.
- `script/den.hot`: the unit that does not change.
- `script/wolf.hot`: the AOT code of the unit `wolf`. It prints the tag `[v1]`.
- `script/wolf_v2.hot`: the changed source of `wolf`. It is not in the AOT table. It adds the field
  `howls` and prints the tag `[v2]`.
- `main.cpp`: the program. The folder `script` comes from `argv[1]`, else from the definition
  `HOT_SCRIPT_DIR` (set by `hot_add_host`). The folder of `Creature.h` is the parent of the script folder.
- `CMakeLists.txt`: the build. It works in the Hot++ tree and as a separate project.

## Build and run

### In the Hot++ tree

The option `HOT_BUILD_SAMPLES` is `ON` for the main project.

```
cmake --preset linux-clang-files
cmake --build --preset linux-clang-files-dbg --target sample_hot_reload
ctest --preset linux-clang-files-dbg -R '^sample_hot_reload$'
```

The test has the same name as its target. To run the program, use the folder `bin/Debug` of the build tree:

```
cmake-build/linux-clang-files/bin/Debug/sample_hot_reload
```

### As a separate project

Use the Hot++ source tree in `HOT_ROOT`. The default value is the tree that holds this folder.
The build fetches the Hot++ dependencies with CPM. It needs `clang`, `libclang` and Ninja.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++
cmake --build build
ctest --test-dir build --output-on-failure
```

To use another Hot++ tree, add `-DHOT_ROOT=/path/to/hot`. The `CMakeLists.txt` of the sample calls
`add_subdirectory` for `HOT_ROOT` only when the target `hotc` does not exist yet.

## Adapt it to your project

1. Call `hot_add_host(TARGET <program> MODE AOT_RELOAD SCRIPTS <your scripts> ...)`. It links the AOT
   library and `hot::backend`, and sets `ENABLE_EXPORTS ON`.
2. Start with `seed_slots` and `load_aot(hot::aot_table)`.
3. For a full reload: save the state, free the script objects and call `reset`. Call `load_aot`
   with a copy of the table without the changed units and their importers.
4. Compile each changed unit, set `Module::unit` and load it with `request_reload` and `commit_pending`.
5. Make the objects again and restore the state.

## Expected output

```
[v1] wolf: bites=1 hp=99
[v1] wolf: bites=2 hp=98
[v2] wolf: bites=3 hp=99 howls=1
[v2] wolf: bites=4 hp=98 howls=2
hot-reload: ok
```

The field `bites` continues from the AOT code, because the host restores it. The new object has
the start value of `hp`. The test `sample_hot_reload` passes when the output has the lines `[v1]`
then the lines `[v2]`.

## More information

- [Embedding](../../doc/embedding.md): the six hosting situations and the backend interface.
- [CMake](../../doc/cmake.md): the options and the functions `hot_add_host` and `hot_add_scripts`.
