---
layout: default
title: Hot reload
nav_order: 3
---

A reload swaps the code of a running object. The object keeps its field values.

## What a reload does

The host compiles the new script as a new generation. The commit runs at the frame boundary. If the compile or the reload fails, the old generation keeps running.

| Change | Result |
|---|---|
| Method body | LIVE |
| Add a method, a `virtual` or an `override` | LIVE. An old object can call a new method at once. |
| Change a method signature | LIVE. Native delegates bound to the old signature detach with a warning. |
| Add, remove or reorder a field | LIVE |
| Change a field initializer | LIVE. Existing objects keep their values. |
| Change a constructor | LIVE. Existing objects do not run it again. |
| Rename a field with `[alias]` | LIVE. The value moves. |
| Rename a field without `[alias]` | LIVE. The value is lost and the runtime warns. |
| Change a field type | LIVE. A `convert_` hook converts the value. Else the default value and a warning. |
| A field of a move-only type, for example `std.unique_ptr<T>` | LIVE. The value moves (see [Move-only fields](#move-only-fields)). |
| Change a script struct, enum or module variable | LIVE |
| Change the native base class or a native interface base | Full reload |
| Change the script parent class | Full reload |
| Change the shell layout, for example the first use of `this` as a handle | Full reload |
| Remove a function | LIVE. The slot becomes defunct (see below). |
| Change a native header, a native class layout or a native virtual signature | Full reload. The host triggers it. |

A `.cpp` script (see [C++ scripts](cpp-scripts.html)) follows the same table. It has no properties, no script virtual methods and no script-class handles. A `.cpp` reload is slower, because `hotc` does one more `libclang` parse. A normal build of the file has no state migration and no slots.

## Removed functions

A removed function keeps its slot as a defunct entry. The reload applies live. The slot stays defunct until a full restart. A fresh load (generation 1) resets all slots.

One rule covers code that is gone: a removed function, a method of a removed class, a detached lambda and a lambda with a dead owner. The call does no action and returns a default result (zero, an empty string, a null handle). It does not throw. The runtime logs once: "call of a method of a removed script class or function ignored (it is no longer in the source); later calls are counted only". Then it counts the calls (`hot::removed_call_count()`). A call whose result is a reference still throws `hot::ScriptError`, because no default exists.

A function that returns with the same name reuses its slot. A function that returns with a new signature gets a new keyed thunk. The slot table grows by one entry for each distinct removed name until the restart. A parent virtual function that a child still overrides cannot be removed: this is a normal compile error ("'override' has no virtual method to override").

## Tasks

A task of an `async` method keeps its generation alive. After a reload, a suspended task of the old generation ends with `TaskReloadCancelled` at its next resume. The old code does not run. A retired generation unloads only after the host destroys the task. `Loader::reset` fails while a task lives, so destroy all tasks first. Call `hot::scheduler().cancel_all()` to destroy the spawned tasks before `reset`. See [Async and await](async.html).

## Full reload

A few changes cannot keep live objects. `Loader::request_reload` then returns the status `FullReloadRequired`, with a reason and the class names. The live generation stays. The host restarts all script state and keeps its own state.

A native base, a script parent or a shell layout change changes the C++ layout of the shell. A live object cannot move to a new layout. These changes stay full reloads. A removed function is not a cause: it reloads live.

The runtime does not see a change in a native header. When a native header changes, the host starts a full reload itself. `LoadResult::dependencies` lists the headers and the imported scripts that the build read: the host watches these files.

The host sequence:

1. Save the host state, for example the position and the name of each actor.
2. Drop all script objects, handles, closures and thunk pointers.
3. Call `loader.reset(error)`.
4. Compile the script with `backend->load(source, 1, hot::LoadMode::Fresh)`.
5. Call `loader.load(std::move(*fresh.module))`. The generation is 1 again.
6. Restore the host state with the new scripts.

```cpp
hot::ReloadResult r = loader.request_reload(backend->load(source, next_generation++));
if (r.status == hot::ReloadStatus::FullReloadRequired) {
    std::printf("[host] full reload: %s\n", r.error.c_str());
    std::string saved = world.Save();                 // 1
    world.Clear();                                    // 2
    std::string error;
    if (!loader.reset(error)) {
        std::printf("[host] full reload failed: %s\n", error.c_str());
        world.Restore(saved, make_actor);             // the old scripts go on
        return;
    }
    hot::LoadResult fresh =
        backend->load(source, 1, hot::LoadMode::Fresh);  // 4
    if (fresh && loader.load(std::move(*fresh.module))) {
        next_generation = 2;
        world.Restore(saved, make_actor);             // 6
    }
}
```

The sample [aot-reload](https://github.com/rokups/hotpp/blob/master/samples/aot-reload/main.cpp) shows `request_reload`, `commit_pending` and `frame_boundary` in a small program. The sample [hot-reload](https://github.com/rokups/hotpp/blob/master/samples/hot-reload/main.cpp) shows a full reload with AOT code.

The host must drop all objects first. `reset` fails when one script object remains. The error names the classes, for example `3 live objects remain: Driver x1, G x1, S x1`. It also fails when a reload is pending or a closure pins a generation. A failed `reset` changes nothing. A module variable can hold a closure, for example in a `std.function`. The closure pins its generation, and `reset` then fails with `generation N is pinned (a closure or a task is alive)`. Before `reset`, the host calls a script function that clears such a variable (see `tests/scripts/modclosure.hot`). `loader.load` fails with `BadModule` when the loader still has a generation: call `reset` first. Build the `Fresh` module before `world.Clear()` when you can: a build error then leaves the actors intact (the test host `tests/engine/Harness.cpp` does this). After a `reset`, every pointer from `find()`, `module_state()` and `thunk()` is invalid.

## Renamed fields

`[alias("old")]` gives the old name. The reload moves the value to the new field.

```hot
using "Actor.h";

class Hero : Actor {
    public [alias("hp")] float health = 100.0;
}
```

## Changed types

`convert_<field>` gets the old value and returns the new value. The function has no `this`. It cannot read other fields.

```hot
using "Actor.h";

class Hero : Actor {
    public float level = 1.0;          // was: int level

    public float convert_level(int old) {
        return old * 10.0;
    }
}
```

## Move-only fields

A class field can have a move-only type, for example `std.unique_ptr<T>` or `std.vector<std.unique_ptr<T>>`. A `.cpp` class has the same rule. The migration copies a field that can copy. It moves a field that cannot copy. The new object then owns the same heap objects. The old object keeps an empty value, and its destruction frees nothing.

- A `convert_` hook gets the old value of a move-only type by a move: `std.shared_ptr<int> convert_level(std.unique_ptr<int> old) { return std.shared_ptr<int>(std.move(old)); }`.
- In `onReload`, `old.get<T>(name)` of a moved field gives the empty value. Read the new field.
- A failed migration (a move constructor or a `convert_` hook throws) keeps the old objects. A moved field of an old object is then empty.
- A clone of an object with a move-only field throws `std::runtime_error` ("class C is not copyable: field 'f'").
- A `struct` field cannot have a move-only type, because a copy of a struct copies each field. The error is `a struct field of move-only type '...' is not supported`. Use a class.
- A `Task` field stays an error: a reload cancels a suspended task of the old code (see [Async](async.html#reload)).

## `onReload`

`void onReload(OldState old)` runs once for each live object, after the migration of all objects. `old.has("hp")` tests the old field name. `old.get<float>("hp")` reads the old value. It throws when the field is absent or has another type.

A hook can destroy a script object, also its own object. The hook of a destroyed object does not run. A hook must not use its own object after it destroys it. A `convert_` hook can destroy a script object too, also the object that it converts. The native object goes at once. The commit keeps the field values until it completes the move, and then frees them. Thus the hook of a later field of that object runs as usual. The script destructor runs when the hook destroys the object: it sees an empty value in each field of move-only type that the commit moved. A field initializer can destroy a script object, also its own object. The commit does not migrate a destroyed object.

A field initializer runs after the switch to the new code. It can use each class, constructor, method and module variable of the reload. An object that it makes is a complete new object, so its `onReload` does not run.

A `convert_` hook runs before the switch, so another script object can have the old layout. The translator gives an error when a hook reads or writes a field of a script object, also through its argument (`old.V`): `a 'convert_' hook cannot use the field 'V' of a script object: the object can have the old layout. Use only the argument, or do this in 'onReload'`. A hook can use the argument as a value, a member of a native type, a field of a `struct` value and a module variable that is not a script object. The translator does not check a `.cpp` script, so a `.cpp` hook must obey this rule. A hook cannot pass a script object or a script interface handle, also in a container or optional, to a static method or a free function: these run the new code. The error is `a 'convert_' hook cannot pass a script object to 'N.Set': the object can have the old layout. Do this in 'onReload'`. The translator does not see a helper that reads or writes a module variable with a script object. Such a helper can read or write wrong memory if the class of that variable changes in the same reload. The translator also does not see an argument with a type-erased handle or a handle of a native base class, and a `struct` argument with such a handle or an interface handle. Do not do these. When a function has overloads and the translator does not know the type of an argument, the error can also occur for a plain value (`f(v[0])`): put the value in a local with a type (`int n = v[0]; f(n)`). A hook of a class field can read a module variable that is not a script object. A hook of a module variable cannot read a module variable or call a script function. A hook cannot make a script object: the reload stops, and a restart is needed. Make the object in `onReload`. An instance method of the reloaded unit does not run in a hook: the log has the line `stale call ignored`. A virtual method or an interface method runs its old code. A constructor stops the reload.

The initializers of the module variables and the static fields run first. An imported script runs before its importer. When two scripts import each other, their order is not fixed, so their new variables must not read each other. Then the initializers of each live object run, in declaration order. The order of the objects is not fixed. Until its initializer runs, a new field has the default value of its type: 0, `false`, an empty string or container, or a null handle. A `Value<C>` field is empty, and its use throws `NullReferenceException`. When an initializer writes to a new field of another object, the initializer of that field can replace the value.

A new field needs a type with a default value. If the type has no default constructor and its bytes cannot be copied, the reload needs a full reload. A field that has the type already moves to the new layout as usual.

A native type makes its default value with its default constructor. This constructor runs before the switch, also when the field has an initializer. Thus it can run in addition to the constructor of the initializer. If it throws, the commit stops, and a restart is needed. It cannot make a script object.

A field initializer and an `onReload` hook must not call `request_reload` or `commit_pending` of the loader: the commit holds the lock of the loader.

A throw from a field initializer is logged, and the reload completes. The field keeps the default value of its type. A handle is then null, and its use throws `NullReferenceException`.

A throw from `onReload` is logged. The object keeps the defaults for the affected fields, and the reload completes. A reload has no rollback after the commit. To undo a change, revert the source. The next reload migrates back with the same rules.

```hot
using "Actor.h";

class Hero : Actor {
    public [alias("hp")] float health = 100.0;
    public float old_hp = 0.0;

    public void onReload(OldState old) {
        if (old.has("hp")) old_hp = old.get<float>("hp");
        if (health > 100.0) health = 100.0;
    }
}
```

## Changed initializers, constructors and removed fields

A reload does not run a changed initializer or a changed constructor body for a live object. The object keeps its value. The commit writes one `[script] WARNING` line to stderr for each case:

- `Boss.speed: the initializer changed; 2 live object(s) keep the old value. Set it in onReload`. The line shows the number of live objects of the class. A class with no live object gives no line.
- `class Boss: the constructor changed; live objects do not run it again`.
- `Boss: field gone is removed and no new field takes its place; the value is lost`.
- `module variable total: the initializer changed; the variable keeps its value. Set it in onReload`.
- `static field Boss.Count: the initializer changed; the field keeps its value. Use 'static const' for a constant, or set it in onReload`.

White space and comments do not change the hash of an initializer. An AOT build has no hash, so it writes no such line. To give the new value to a live object, set it in `onReload`:

```hot
using "Actor.h";

class Boss : Actor {
    public float speed = 8.0;          // was: 5.0

    public void onReload(OldState old) {
        speed = 8.0;
    }
}
```

## Module variables

A module variable can have a `convert_<name>` hook at file level. It is the only free function that a script can have.

```hot
using "Actor.h";

float level = 1.0;              // was: int level

float convert_level(int old) {
    return old * 1.5;
}

class Probe : Actor {
    public int seen = 0;
}
```

### Body objects

A large unit compiles its function bodies in more than one object. The chunks run in parallel and `ld.lld -r` joins them. Each chunk takes a compile place (`HOT_JOBS`), so a busy machine uses fewer chunks. The size rule is one chunk for each 12 KB of bodies, at most 8. A unit with less than 24 KB of bodies stays one object. `HOT_BODY_OBJECTS=1` turns the chunks off. `HOT_BODY_OBJECTS=N` forces N chunks. A chunk that fails, or a copy of the unit state in two objects, makes the backend compile the whole unit again, so an error in a body is reported once.
