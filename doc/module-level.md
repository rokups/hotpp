---
layout: default
title: Module level
nav_order: 11
group: Hot script
---

The top of a script file can hold imports, enums, structs, variables and native stubs.

## Imports

`using "x.h";` includes a native header. `using <x>;` includes a standard header. `using "x.hot";` loads another script. A `using` can stand anywhere at module level, also after a class.

```hot
using "parent.hot";            // script
using "Actor.h";               // native header
using <algorithm>;             // standard header

class Grunt : Unit {
    public Grunt(int r) : base(r + 1) { }
}

using <map>;                   // allowed here too
```

### Unit names

Each script is one unit. The loader knows a unit by its unit name (`Module::unit`). A JIT build, a files build and an AOT build use the same rule, so a build of one backend can replace a unit of another backend.

- The host gives the unit name of the script that it builds: `ScriptSource::unit`, `TranslateOptions::unit_name` or `hotc --unit-name`. The backend then sets `Module::unit` to it.
- Without a unit name, the unit name of the script is its file name without the extension (the stem). `Module::unit` then stays empty, and the host sets it.
- The unit name of an import comes from the unit name of the importer. Take the directory of the importer unit name. Add the path in the `using` line. Make the path lexically normal with `/` separators. Remove the extension `.hot`.
- An import that the translator finds in the folder of the main script uses the directory of the main unit name. An import from an include directory (`-I`) has the `using` path as its name, without `.hot`. An import from `TranslateOptions::modules` has the module name as its name, without `.hot`.
- Example: the unit `game/app/hero` has the line `using "../lib/base.hot";`. The unit name of the import is `game/lib/base`. Without a host name, the unit is `hero` and the import is `../lib/base`.
- Optimized AOT code names the forwarders of a unit with the unit name (`hot_fn_<unit>__<symbol>`, `hot_mv_<unit>__<name>`). A letter or a digit stays. `_` becomes `_U`. Each other character becomes `_` and two hex digits, for example `game/hero` gives `game_2Fhero`. So two unit names give two C++ names.
- The register function of AOT code has the name `hot_script_register_<id>`. In the id, each character that is not a letter or a digit becomes `_`. `hotc --aot` refuses two scripts with the same id or the same stem.
- The file names of AOT code stay the stem of the script: `<stem>.aot.cpp`, `<stem>.iface.h` and `<stem>.shell.h`.

### Interface hash and reload

Each unit has an interface hash (`Module::iface_hash`). Each importer records the hash of each import that it compiled against. A reload of a unit alone keeps the importers when the hash stays the same.

- The interface has the declarations that an importer sees or copies. These are the namespaces, the module aliases, the public enums and constants, and the signatures of the public functions and variables.
- The interface also has each class and each struct, also a `private` one, because an importer copies it. The interface of a class has its parent, its fields and the signatures of its members.
- A body change of a class method or a free function keeps the hash, when the writes and the calls of the body stay the same. The interface has one fact hash for each function body with these facts (see [Parameter defaults](type-design.html#parameter-defaults)). A body edit that changes the facts changes the hash. The importer calls the code of the owner unit.
- The interface of a struct also has the bodies of its methods, constructors and accessors, because an importer copies them. A body change of a struct changes the hash.
- An importer records the hash of each direct import and of each import of an import. It copies their classes and structs, so a struct change two imports away makes it stale too.
- A live unit outside the batch that imports a changed interface is the error `DependentsStale`. Compile the unit into the batch.
- The loader also compares the state layout of a script parent in the batch with the layout that each live child compiled against. A child outside the batch with another parent layout is the error `DependentsStale`, also when the hash stays the same.
- rbfx-script gives the path of the script relative to the resource root, without `.hot`, for example `Scripts/Hero`. The launcher gives the absolute path without `.hot`.

### Fine interface data

The translation also gives fine data: `hot::IfaceInfo` and `hot::UseInfo` (`hot/iface_compat.h`). `Module`, `LoadResult` and the translate cache carry them. The function `hot::importer_is_stale` uses them. The loader uses the function to find the stale importers. The host uses it too: it keeps an importer that the edit does not touch and compiles only the stale importers. The reload log line gives the number of scripts that compile and the number of dependents kept without compile.

Measured in BiteSizedWarHot (see [the benchmark](benchmarks.html), HOT-54), warm start, `Game/EffectClock.hot` with 17 importers:

- A body edit, an unused new method and a new field reload in 0.8 to 0.9 s. All 17 importers are kept without compile.
- A new overload with a name that importers use compiles 7 scripts and keeps 11. The reload takes 6.6 s.
- The first edit after a start takes 2.1 s. The libclang probe parse of the unit (1.3 s) is the main cost, not a missing PCH. A shared PCH before the first edit (steps 8 and 9 of the reload plan) does not remove it in a warm start, so it is not done. A cold cache folder is not measured.

- `IfaceInfo::shape` is the hash of the parts that each importer copies or that set a layout. These are the namespaces, the aliases, the enums, the constants, each struct in full and each class header. A virtual, override, abstract or operator member of a class is in the shape too: it sets the shell or the slot family.
- The shape also has the script interfaces, the stubs and the module attribute lists. These are not in `iface_hash`.
- `IfaceInfo::members` has one entry for each other member name: the fields, properties, constructors, methods and statics of a class, and the public free functions and variables. A constructor has the class name.
- A static field `<Class>__<Name>` has its entry also under `<Name>`, because an importer records the names `<Class>` and `<Name>`. A static property has an entry under its name.
- `IfaceInfo::members` also has one entry `Name#fields` for each class that is not a value class. It hashes the fields and the properties of the class (name, type, static or not). The alias guard of an importer walks the fields of a class by its name, so it records this entry: a field change of the class, also of a derived class, makes the importer stale.
- `IfaceInfo::copied_names` has each identifier of the code texts that an importer copies and compiles. These are the struct lines, the parameter defaults, the field initializers, the `base(...)` arguments, the constant and enum values, the aliases and the stub texts. A change of a member that such a text names makes each importer stale.
- `UseInfo::names` has each identifier of the own script text, also in comments and strings. It also has each name that the alias guard looked up in the call closure: a fact change of such a function makes the importer stale. A name that a macro makes by token paste is not found.
- `UseInfo::strong` has each unit of the parent chain of a class of the importer.
- An importer does not embed the layout of a foreign class that it uses as a value. The module of the class builds a value object in the memory of the importer through the record. So a value use is not strong.
- An importer merges the script interfaces of an import, also of an import of an import. A class of the importer can list such an interface in its base list. The importer has its own copy of the interface helpers. The interface is in the shape, so a change of it is never missed.
- `Module::imports` and `AotScript::imports` have the direct imports and the imports of imports. Rule 8 of `importer_is_stale` uses this full list.
- An old translate cache entry or an old AOT table has no fine data. Then each importer is stale.

The loader compares the live interface of an import with the new interface of the batch. It does not compare a recorded hash. When it keeps an importer, it sets the recorded import hash to the new hash.

Set the environment variable `HOT_STRICT_IFACE=1` to restore the whole-hash rule in the loader. Then each importer of a changed interface is stale. The new rule is the default.

These headers are always included, so they need no `using`:
`<cstddef>`, `<cstdint>`, `<cstdio>`, `<cstdlib>`, `<cstring>`, `<functional>`, `<memory>`, `<mutex>`, `<new>`, `<stdexcept>`, `<string>`, `<tuple>`, `<type_traits>`, `<typeinfo>`, `<unordered_map>`, `<utility>` and `<vector>`. Any other standard header (`<map>`, `<optional>`, `<algorithm>`) needs a `using`.

### Namespaces

`using name;` makes the names of a native namespace visible. It becomes `using namespace name;` in the C++ text. A `.` in the name is a `::`. The line is at file scope, after all the includes, so it is valid for all the code of the script. The type lookup of the translator sees the names too.

```hot
using "game.h";
using game.ai;                 // using namespace game::ai;
using std;                     // the standard namespace (see the module attribute std)

class Grunt : Unit {
    public Brain brain;               // game::ai::Brain
}
```

The name `std` follows the configured standard namespace, as `std.` does in a type.

A bare native type name in a type position means the same as the name with its namespace. These positions accept a bare name: class bases and interface bases (the stubs of the base chain apply as for the qualified name); field, property, parameter, return and local types; module variables and constants; `foreach` types; the type of a `using Name = Type;` alias at file scope and in a class body; `catch` types; lambda parameters; `new`, `is` and `as` types; the type of a cast `(Node)x` or `(Node)x`; the parameter and return types of a free function or a convert hook of an imported script (the `using` lines of the import count); explicit template arguments of a call such as `Make<Node>()`; template arguments inside a type; `Weak<T>`. An `override` signature with bare parameter types also matches the native virtual method. The probe of the headers tells which namespace declares the name. It finds classes, structs, enums, typedefs, aliases and class templates. The translator tests this feature with the `Urho3D` namespace. A `.cpp` script is plain C++ and has no rewrite.

- A script class, struct, interface, enum or alias with the same name wins over the native name.
- A global native name wins, as in C++.
- If two `using` namespaces declare the name, the translator gives an error. Write the namespace prefix.
- The translator does not change the names in expressions. A script method `Update` and the native `Update.P_TIMESTEP` stay apart.

### Type aliases

`using Name = type;` gives a new name to a type. It becomes `using Name = type;` in the C++ text. The name works everywhere a type name works: fields, parameters, return types, locals, template arguments, `new` and `as`. Before a `.` it is a scope, so an alias of an enum can name the values (`Color2.Red`).

```hot
using Ints = std.vector<int>;      // a native type
using Soldier = Recruit;          // a script class: a handle, like Recruit

class Platoon {
    public using Count = int;             // in a class body: for this class only
    public Ints nums;
    public Soldier lead;                  // a handle: null at the start
    public Count n;
}
```

- A call of an alias builds the target: `Ints()` is `std::vector<int32_t>()`, `Num(3)` is `int32_t(3)`.
- The translator replaces the alias name by its target when it reads the script. An alias is the type that it names: `Recruit` is a handle and `Value<Recruit>` is a value.
- A target can use an alias that the script declares before it. A later alias and a cycle (`using A = B; using B = A;`) are errors.
- An alias in a class body hides a module alias with the same name, in that class.
- The C++ text has the alias too (as the storage type of the target), for the C++ code of a stub.
- These are errors: an alias that uses itself (`using A = A;`), a name that an alias declares twice in one scope, and an alias with the name of a class, struct or enum. The name of a language type (`int`, `uint`, `byte`, `Task`...) or a C++ keyword is also an error.
- Do not give an alias the name of a variable. A name before a `.` is an alias first.
- An imported script keeps its own aliases: they are not visible in the importing script. The output has one file scope for all scripts, so an alias name must not be the name of a class, enum or stub of any script. Two scripts can declare the same alias with the same type. With two types it is an error.
- Editor support: hot-ls and the vscode grammar do not know `using namespace` and `using Name = type;` yet. They show the lines as unknown.

## Enums and structs

An enum is a scoped enum. Add a base type after `:`. The default base type is `int`. A struct is a value type. `Value<C>` is a value of a class, and a plain `C` is a handle: see [Value uses](types-handles.html#value-uses).

```hot
enum Mode { Idle, Walk, Run }
enum Small : byte { A, B = 5, C }

struct Point {
    public float x = 0.0;
    public float y = 0.0;
}
```

A script enum prints as the name of its member, in `ToString()` and in an interpolated string. The spec `d` prints the number: `$"{mode:d}"`.

`[Flags]` makes the members bit flags. The operators `|`, `&` and `~` and their assignment forms work on the enum. `HasFlag` tests the bits. `ToString()` joins the names of the set bits with `, `.

```hot
[Flags]
enum Access { Read = 1, Write = 2, Execute = 4 }

class Probe {
    public Access access = Access.Read | Access.Write;
    public bool CanWrite() { return access.HasFlag(Access.Write); }
}
```

## Module variables

A variable at file level is shared by all classes of the file. A reload keeps its value.

```hot
using "Actor.h";

enum Mode { Idle, Walk, Run }

int total = 0;
Mode mode = Mode.Idle;

class Hero : Actor {
    public override void Tick(float dt) {
        total++;
        mode = Mode.Run;
    }
}
```

An initializer can use only a variable that is above it. A later variable, or the variable itself, is an error. An initializer cannot call a function, a free function or a static method. The error is `a module variable initializer cannot call the function '<name>'`. The name `HotModule` is reserved.

`[alias("old")]` before a variable keeps the value of the old name.

A module variable is static: it has one instance for the program. The word `static` before a module variable is the error `a module variable is static already; remove 'static'`. The same is true for a module constant. A static field of a class is a module variable with the name `<Class>__<Name>`. See [Static fields](classes.html#static-fields).

```hot
[alias("total")] int sum = 0;
```

A module variable can hold handles of script classes (G11). Write `C`, also in a template: `std.vector<Score> scores;`. A function signature can use `C*`: `Signal<void(Score*)> changed;`.

- A reload keeps the handles. The objects migrate as the objects in a field do.
- The module variable keeps its objects alive until the module unloads. Clear it to delete them earlier.
- A `Value<C>` gives the error `a module variable cannot hold a value of a class`.
- A raw `C*` in a storage type gives the error `a module variable can hold a script class only as a handle: write '$C'`.
- An initializer cannot use `new` on a script class. Create the object in a function.

A module variable `T*` of a native class with a weak source is a `hot::CheckedPtr<T>`, as a pointer field is. It is weak, it reads `null` after the object dies, and it keeps its target across a reload. The same errors apply as for a field. See "Pointer fields" in [Borrowing](borrowing.html).

```hot
using "Actor.h"; using "Equip.h";

Charm* last_charm = null;       // a checked pointer

class Hero : Actor {
    public override void Tick(float dt) {
        if (last_charm != null) last_charm.Bump(1);
    }
}
```

## Module constants

A `const` variable at file level is a module constant. It is not a part of the module state block.
The translator writes a C++ `static const` value before the classes.

```
const int MaxHoles = 8;
const float CellSize = 0.25f * 2.0f;

class Wall : Actor {
    public int Room(int holes) {
        switch (holes) {
            case MaxHoles: return 0;
            default: return MaxHoles - holes;
        }
    }
}
```

- A constant needs a value. The value is an expression that C++ accepts in a `static const` initializer.
- An imported script can have constants. A script that imports the file can use them.
- Two imported scripts can import each other. Their classes can use each other by a handle or by a call. A struct that holds a struct of the cycle by value is an error.
- An integral or an enum constant is a C++ constant expression: a `case` label can use it.
- A class or a struct can have a class constant: `static const T Name = value;`. See [Class constants](classes.html#class-constants).
- The value can be a native constexpr call, for example `std.numeric_limits<float>.infinity()` or `eastl.string()`.
- A reload translates the code again. A changed value is in the next generation.

## Free functions

A function at file level has no class. Write the return type, the name and the body.

```hot
using "Actor.h";

int Add(int a, int b) {
    return a + b;
}

int Scale(int x, int k = 3) {
    return x * k;
}

class Hero : Actor {
    public int sum = 0;

    public override void Tick(float dt) {
        sum = Add(2, Scale(4));
    }
}
```

A free function can have default parameter values. It can call itself and it can call other functions. It can read and write a module variable. It has no `this`.

The translator writes a free function as a plain C++ `static` function with the name `hot_fn_<name>`. It has no slot, no thunk and no manifest entry. A reload replaces the code of the module. The next call runs the new body.

Rules:

- Two or more functions with one name and different parameter types are overloads. C++ selects the overload by the argument types. See [Method overloads](classes.html#method-overloads) for the rules of the types.
- Each overload has the C++ name `hot_fn_<name>__ov_<sig>`, for example `hot_fn_Half__ov_int32_Ut` (see [Method overloads](classes.html#method-overloads) for the signature part). A forwarder `hot_fn_<name>` for each overload selects it. A name with one function keeps the name `hot_fn_<name>`.
- An importer calls an overload through the function table of the unit. The key of the table is `<name>__ov_<sig>`. A name with one function keeps the key `<name>`.
- `main` has no overloads. The error is `function 'main' is declared twice (overloads are not supported)`.
- Two overloads with the same parameter types are the error `function '<name>' is declared twice with the same parameter types`. A call that fits more than one overload is the error `the call of '<name>' fits more than one overload. Convert the argument to the parameter type of one overload`.
- A function cannot have the name of a module variable, a class, an enum, a struct or an interface. The error is `'<name>' is declared twice (a function and a module variable)`, with the kind in the brackets.
- A free function has no access word. It cannot be `static` or `async`. A free function is the static function of a module: the error for `static` is `a free function cannot be 'static'`.
- A function is not a value. `var f = Add;` is the error `'Add' is a function; call it, or write a lambda`.
- A module variable initializer and a convert hook of a module variable cannot call a function. The error of a hook is `a convert hook cannot call the function '<name>': the new module state is not complete yet`.
- A field initializer cannot call a function. The error is `a field initializer cannot call the function '<name>': the prototype of the function comes after the class`.
- A default argument cannot call a function. The error is `a default argument cannot call the function '<name>': the prototype of the function comes after the declaration`.
- An imported script can have free functions and module variables. The importer gets the declarations of the public ones. The body and the storage stay in the owner module. The importer calls a function through `hot::call_fn` and uses a variable through `hot::mod_var`. A `private` name is hidden from the importer. The import is not transitive. A free function or a module variable of an import of an import is not visible. The C++ error `unknown name` has a hint with the `using` line to add.
- AOT code (`hotc --aot`): each script is one unit. The unit name follows the rule in [Unit names](#unit-names). The default is the file name of the script without the extension. The AOT table lists the interface hash and the imports of each script. `Loader::load_aot` and `hot::AotRegistry` check the import hashes, load an imported unit first and link the units. A stale or missing import is the error `ImportMismatch`. An importer includes the interface header of each import (`<stem>.iface.h`), so a script parent can be in another unit. In optimized AOT code (`OPTIMIZED`), an importer calls the forwarders that the owner unit exports. The sample `samples/aot` has two units (see [Limits](limits.html)).
- The module attribute `[fn_invoker("MACRO")];` adds the entry `<name>@call` to the function table for each public free function without overloads. The host calls the entry through `hot::unit_ref(unit).fns`. See [Function invokers](native-interop-attributes.html#function-invokers). Optimized AOT code has no function table, except for a unit with this attribute: that unit keeps its table.
- There is no namespace block. Use `using ns;` for a native namespace.
- The host cannot call a free function by name through `Loader::thunk`. Call a method of a class.

A static method of a class is a function of the class. See [Static methods](classes.html#static-methods).

### Entry point main

The entry script can have a free function with the name `main`. The host calls it as the entry point of the program. The allowed forms are:

```hot
void main() { }
int main() { return 0; }
void main(Span<std.string> args) { }
int main(Span<std.string> args) { return 0; }
```

The parameter `args` is a span (`Span<std.string>`, see [Spans](types.html#spans)) of the arguments of the host. The program name is the first value. A `void` function gives the result 0.

Any other `main` is an error. These forms are errors:

- a different return type
- other parameters
- a `ref`, `in` or default parameter
- a `ref` return type
- the word `async`, `static` or an access word

A `main` in an imported script is also an error. A second `main` is an error too. The error is `the function 'main' must be 'void main()', 'int main()', 'void main(Span<std.string> args)' or 'int main(Span<std.string> args)'`.

For a valid `main` the translator writes this symbol next to `script_register`:

```cpp
extern "C" HOT_MODULE_EXPORT int32_t hot_main(int32_t argc, const char* const* argv);
```

The symbol builds the array `args` from `argv`. It calls `hot_fn_main` and returns the result. The symbol does not catch an exception of the script. An exception leaves `hot_main`. The host must catch it, or the program ends.

## Native stubs

A stub tells the translator how a native type behaves. `handle` makes it a shared handle. `value` makes it a copied value.

```hot
using "Actor.h";
using "Weapon.h";

[native, handle("std::shared_ptr<{T}>")] class Weapon;
[native, value] class std.string;
```

A stub can cover only the subclasses of a type, and `cpp_prelude` adds C++ text: see "Scope of a stub" in [native-interop-scope.md](native-interop-scope.md).

A convert hook (`T convert_<var>(Old old)`) is a special function at file level. A convert hook of a module variable cannot read a module variable. A convert hook of a class field can. An imported script can have module variables and free functions: the importer gets the declarations of the public ones. A convert hook stays in its own module. The importer gets no copy of it.
