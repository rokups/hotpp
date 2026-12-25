---
layout: default
title: Module attributes and other limits
nav_order: 19
group: Hot script
---

## Module attributes

A module attribute list is an attribute list that ends with `;` and has no item.

```
[lib(StdTypes.Map, type="eastl::unordered_map<{K}, {V}>", header="<EASTL/unordered_map.h>")];
```

The attributes apply to the module (the file) that holds the list. A bare `;` is valid and does nothing.

### Standard type entries

An entry `lib(StdTypes.Member, type="...", header="...")` sets one C++ type for one internal feature of the translator. The internal features are the types of `T[]`, `T[N]`, `T?`, `null`, a string, an interpolated string, a lambda and so on.

- The entries configure the STL types for the internal features only. A script can write `ea.vector<>` or `std.vector<>` at any time.
- The entries serve the user-visible features: the code of the script, its parameters and its values. The runtime-internal C++ (the shell construction with `std::piecewise_construct` and `std::tuple`, the plan of the super arguments, the capture block of a lambda, `size_t`, `std::shared_ptr` of the runtime, `std::enable_shared_from_this`, `std::unique_ptr`, `std::ref`, `std::index_sequence`) always writes a literal `std::`. It never reads an entry, because it must match the `std` types of the runtime.
- In a script, `std.x` is always C++ `std::x`. A script that writes `std.string` gets `std::string`, also when an entry sets another string.
- `type=` is the C++ type. The translator writes it exactly as you give it: a leading `std` is not changed. It can hold placeholders (see "Placeholders"). A missing or an unknown placeholder is an error.
- `header=` is optional. It names the header with the type, for example `"<EASTL/unordered_map.h>"`. The generated C++ includes only the headers of the entries that the script uses.
- The built-in default table gives `std`. A script with no prelude entry uses the `std` types.
- A list in a prelude is the default for each module of the host. A list in a script overrides the entry of the prelude.
- The preludes are an ordered list. A later prelude overrides the entry of an earlier prelude.
- One member is valid one time in one file. A repeat is an error.
- In a program with imports, the entries of the main script apply. They apply to the generated code of each import too. Only the layout entries must be equal.
- The layout entries change a struct layout or the ABI: Vector, Array, Span, Optional, String, Function, Tuple, Pair, Map, UnorderedMap, Deque, List, SharedPtr and WeakPtr. The entries of an import are the entries of the preludes and of its own file. A layout entry of an import must give the same type as the main script. Another spelling of the same class template is equal, for example an alias of the namespace. A difference is an error that names the import and the member.
- The other entries of an import (Nullopt, MakeShared, Format, Formatter, Exception, Get, MakeTuple, MakePair, Apply, Move, Forward, Addressof and Data) have no effect on the program.
- A `ref` destructure of a `std` element (for example of `std.map`) writes `std::get`. The Get entry applies to the elements of other libraries.
- A range from a native call, an inferred `var` local or a `var` field has no written type. When the Get entry is not `std::get`, the loop then starts with `using std::get;` and writes `get<i>` with no namespace. The C++ argument lookup then finds the `get` of the element library.
- A written type uses an entry when the probe gives both the same class template. Thus `ea.string` uses the entry `eastl::string`, because `ea` is an alias of `eastl`. The generated C++ then has the traits and the header of the entry.
- The head follows a `using ns;` of the script and a C++ `using namespace` directive. Thus `vector<int>` after `using ea;` uses the entry `eastl::vector`.
- A `var` local from a native call has no written type. The probe gives the class template of its C++ type, and the same rule applies. Thus `var v = native.GetItems();` uses the entry Vector when `GetItems()` returns an `eastl::vector`.
- A unit with an index or a `foreach` uses the entries Vector, Array, Deque and Span, because their traits give the bounds check. Thus `native.GetItems()[i]` and `m[1][0]` keep the check also when no type names the vector.

The table has 27 members. The default `type=` of each member is the `std` type:

| Member | Placeholders | Default type |
|---|---|---|
| `Vector` | `{T}` | `std::vector<{T}>` |
| `Array` | `{T}`, `{N}` | `std::array<{T}, {N}>` |
| `Span` | `{T}` | `std::span<{T}>` (follows `--view=hot` or `--view=std`) |
| `Optional` | `{T}` | `std::optional<{T}>` |
| `Nullopt` | none | `std::nullopt` |
| `String` | none | `std::string` |
| `Function` | `{R}`, `{Args}` | `std::function<{R}({Args})>` |
| `Tuple` | `{Args}` | `std::tuple<{Args}>` |
| `Pair` | `{A}`, `{B}` | `std::pair<{A}, {B}>` |
| `Map` | `{K}`, `{V}` | `std::map<{K}, {V}>` |
| `UnorderedMap` | `{K}`, `{V}` | `std::unordered_map<{K}, {V}>` |
| `Deque` | `{T}` | `std::deque<{T}>` |
| `List` | `{T}` | `std::list<{T}>` |
| `SharedPtr` | `{T}` | `std::shared_ptr<{T}>` |
| `WeakPtr` | `{T}` | `std::weak_ptr<{T}>` |
| `MakeShared` | none | `std::make_shared` |
| `Format` | none | `std::format` |
| `Formatter` | `{T}` | `std::formatter<{T}>` |
| `Exception` | none | `std::exception` |
| `Get` | none | `std::get` |
| `MakeTuple` | none | `std::make_tuple` |
| `MakePair` | none | `std::make_pair` |
| `Apply` | none | `std::apply` |
| `Move` | none | `std::move` |
| `Forward` | none | `std::forward` |
| `Addressof` | none | `std::addressof` |
| `Data` | none | `std::data` |

The last eight members are helper functions. Their `type=` is the full C++ name of the function, for example `eastl::move`. The default headers are `<tuple>` (Get, MakeTuple, Apply), `<utility>` (MakePair, Move, Forward), `<memory>` (Addressof) and `<iterator>` (Data). The translator uses them for user-visible code only:

- `Get`: `get<i>` of a destructured `foreach` variable (a tuple, a pair or an array element).
- `Move`: an rvalue reference parameter that a generated call passes on.
- `Forward`: the parameters of a script function or method that a generated wrapper passes on (an overload group, a call into another unit, an interface method, a coroutine).
- `Addressof`: the raw address `&x` of a call argument.
- `Data`: the pointer of a view argument for a native pointer parameter.
- `MakeTuple`, `MakePair` and `Apply`: the generated code uses them only in runtime-internal code, which writes a literal `std::`. The entries are for the configuration of a complete library.

`Format` and `Formatter` set the format function and the formatter template. The default follows the runtime build (`include/hot/config.h`). The option `--format` gets a warning and has no effect after one release.

A host gives its preludes to the translator in `hotc::TranslateOptions::preludes`. A run-time host gives them in `hot::DefaultBackendOptions::preludes`, as a list of name and text. When a prelude file changes, the host calls `Backend::set_preludes` with the new list and loads its scripts again. It must not call it during a load.

The names of `<type_traits>`, `size_t` and the C functions always use `std::`.

The host must declare the C++ namespace of each entry. For a test, `namespace mystd = std;` is enough. Use the same namespace in the C++ text that `libclang` reads.

### Placeholders

A string in an attribute can hold a placeholder. The placeholders are `{T}`, `{N}` and `{B}`.

```
[native, default_handle("std::shared_ptr<{T}>")] class *;
```

- `{T}` is the generated C++ type that gets the text, or the element type of an entry.
- `{N}` is the name of the script class, or the size of an array entry.
- `{B}` is the direct C++ base of a shell.
- Only the exact names above substitute. Other text in braces stays as you write it.
- There is no escape form.
- A C++ brace initializer writes a space after the brace: `Foo x{ N };`.
- The attributes `array`, `handle`, `default_handle`, `weak_handle`, `weak_source`, `factory`, `intrusive` and `cpp_prelude` take the placeholders.

Plain `std::` in a stub string stays as you write it.

### Library namespaces

The standard namespace does not change. A script uses two libraries side by side, because `std.x` is always `std::x`:

```
std.vector<int> a = std.vector<int>();     // std::vector<int>
eastl.vector<int> b = eastl.vector<int>(); // eastl::vector<int>
```

- A script names a type of a library with its namespace: `eastl.vector<int>`. A namespace alias such as `ea` also names the same types.
- The host declares the namespace in a header or a stub. No other declaration is needed.
- The attribute `lib` with a string, for example `lib("eastl")`, is an error. The first argument of `lib` is a member of `StdTypes`.

The bounds check and the free-of-code trait follow the entries and the stubs. They do not follow a namespace name:

- `T[]` is checked through the `Vector` entry. `T[N]` is checked through the `Array` entry. The check is always on.
- The `Deque` and `Span` entries are checked when the type has the parameters of `eastl::deque` or `eastl::span`.
- A C++ type that the user writes is checked only when a stub has the note `checked` (see "Bounds check on an index"). The bare stub `[native, checked] ea.vector;` makes `ea::vector` checked.
- `hot::holds_no_code` follows the entries `Vector`, `Array`, `String`, `Map`, `UnorderedMap`, `Optional` and `Function`. The allocator, the hash and the order of these containers count as free of code. So a field of such a type does not block the unload of an old generation.
- A stub handle template `L::shared_ptr<{T}>` gets the weak handle `L::weak_ptr<T>` for `Weak<T>`, and `new` uses `L::make_shared`.

The other parts of a script do not depend on the namespace: `foreach`, an index, a member call, a string literal for a parameter or a field, and `using` of a header.

Do not write a `hot::checked_index` or `hot::holds_no_code` specialization by hand for these types: the two definitions are a redefinition.

Limits:

- An interpolated string `$"{x}"` uses the `Format` entry and gives the `String` entry type.
- The text of an enum (`e.ToString()` and `$"{e}"`) gives the `String` entry type. The runtime builds a `std::string` and copies it with `String(data, size)`.
- A script class without a native base uses the `SharedPtr` entry.
- `this` as a handle needs `enable_shared_from_this` in the shell. The translator adds it only for the `std::shared_ptr`.
- The traits are for the entries above. For another container, add a stub with `checked`, or write a `hot::holds_no_code` specialization in the host.

### Removed forms

These forms are an error:

- `std("ns")`, `array(...)` and `optional("ns")`: "unknown attribute". Write one `lib(StdTypes.X, ...)` entry for each feature.
- `lib("ns")` with a string argument: "unknown member". Write `[native, checked] ns.vector;` and the entries.
- The module attribute `ptr_args("...")`: "attribute 'ptr_args' takes 0 arguments". Write the stub `[native, ptr_args] ns.f;`.
- The stub note `checked_index`: "unknown attribute". Write `checked`.
- The placeholders `$T`, `$N` and `$B`, and `$std::` and `{std}::` in an attribute string. Write `{T}`, `{N}`, `{B}` and `std::`.
- The `hotc` option `--format`: "unknown option".

### Function invokers

The attribute `fn_invoker("MACRO")` gives the host a typed call entry for each free function of the script.

```
[fn_invoker("HOST_INVOKER")];
int Add(int a, int b) { return a + b; }
```

- `MACRO` is the name of a C++ macro. It is an identifier. An empty text or another text is an error: `'<text>' is not a macro name`.
- The macro takes the pointer of one free function and gives one pointer value. The macro comes from a header that the script includes. An unknown macro is a C++ compile error.
- For each public free function without overloads, the function table of the unit gets the entry `<name>@call`. The pointer is `MACRO(hot_fn_<name>)`. The signature key is `typeid` of the macro result.
- The macro must accept each signature of the free functions of the script. A macro that makes a function without captures is AOT safe: the host needs no reflection.
- The table has no entry for `main`, for a `private` function, for an overloaded name and for an instance of a generic function.
- The host reads the entry with `hot::unit_ref(unit).fns`. A reload gives a new table with a new `FnTable::id` and the new body.
- The attribute is valid in a script only. In a prelude it is an error. A repeat in one file is an error. A stub cannot have it.
- `hotc --aot` writes the entries. Optimized AOT code (`--aot-optimized`) has no function table, except for a unit with this attribute. That unit keeps its function table with the plain entries and the `@call` entries. The unit stays optimized. Other units of the build keep an empty table. `hotc` prints the line `hotc: optimized AOT keeps the function table of <N> unit(s): <unit>, ...`.
- A unit without the attribute has the same output as before.

### Implicit base

The attribute `implicit_base("Class")` gives a native base to each script class that has no C++ base.

```
[native, handle("Urho3D::SharedPtr<{T}>"), weak_handle("Urho3D::WeakPtr<{T}>"), raw_pointer("Get")] class Urho3D.RefCounted;
[implicit_base("Urho3D::RefCounted")];

class Score {
    public int points;
}
```

- `Score` translates as `class Score : Urho3D.RefCounted`. The handle of `Score` comes from the stub of the base. The C++ is the same as the C++ of the explicit base.
- The attribute applies to a class with no base or with only script interfaces. It does not apply to a `struct`. A class with a script parent gets the base of its root class.
- `Class` is the C++ name of the class. It needs an exact native stub. Without one, the error is at the attribute: `attribute 'implicit_base': the class '<name>' has no native stub`.
- The header of the class must be in the imports. Else the error is `base class '<name>' is not found in the imported headers (from the attribute 'implicit_base'): import its header`.
- A prelude can hold the attribute. The last prelude with the attribute gives the default. The attribute of a script overrides the default for that script. An import uses its own value.
- A `.cpp` script ignores the attribute.
- A repeat in one file is an error. A class and a stub cannot have it.
- A module without the attribute has the same output as before.

All native bases of a class with a handle rule must give the same handle. Else the error is `the bases '<A>' and '<B>' of the class '<C>' have different handle rules: a class has one handle`.

## Script attributes

A script attribute is a tag on a script class. The host reads the tags at run time. For example, a host can register each class with a tag in its own type system.

Declare an attribute class with `[attribute] class Name;`. Then put the name in the attribute list of a script class:

```hot
[attribute] class Spawnable;
[attribute] class Saved;

[Spawnable, Saved]
class Enemy : Actor {
}
```

- An attribute class has a plain name and no body. It takes no other attribute.
- A prelude, the script or an imported script can declare it. A prelude declaration makes the tag available to all scripts of the host.
- A tag has no arguments. A tag with no declaration is an error: `unknown attribute 'Name' on class 'C'`.
- A tag applies to its class only. A child class does not get the tags of its parent.
- Only a script class and a field of a script class take a tag. A stub, a method, a parameter, a module variable and a module attribute list do not.

A field takes a tag with optional string arguments:

```hot
[attribute] class Attribute;

class Enemy : Actor {
    public [Attribute("Max Health", "net")] float maxHealth = 100.0f;
    public [Attribute] int level = 1;
}
```

- A tag on a field needs a declaration, as a tag on a class does: `unknown attribute 'Name' on field 'C.f'`.
- One tag name is valid one time on one field.
- The strings keep the escapes of the script. The host gets the decoded text.
- A `.cpp` script has no field tags yet.

A property takes tags too: `[Attribute("Max Health")] int Health { get { return hp; } set { hp = value; } }`. The property needs both `get` and `set`: the host reads and writes the value. A read-only property, a write-only property, an expression property and a static property with a tag are errors. A tag on a property needs a declaration, as on a field: `unknown attribute 'Name' on property 'C.P'`.

A `.cpp` script puts the macro `HOT_ATTRIBUTE("Name")` after `class`. The macro is in `hot/script.h`:

```cpp
class HOT_ATTRIBUTE("Spawnable") Enemy : public Actor {
};
```

- The macro is the annotation `[[clang::annotate("hot.attribute=Name")]]`. Only clang keeps it.
- A `.cpp` script cannot declare an attribute class. A prelude must declare it.

At run time, `Loader::stats().classes` gives one `hot::ClassInfo` for each class. Its field `attributes` holds the tag names in source order. The record field `ClassRecord::attributes` holds the same names as a list that ends with `nullptr`. A reload replaces the tags with the tags of the new generation. A removed class has no tags.

The tags of a field are in its row of the state layout: `FieldInfo::attributes` (use `hot::find_field`). It is null for a field without a tag. Otherwise it is a list of `hot::AttributeTag` that ends with a row with `name` null. `AttributeTag::args` is null for a tag without strings. Otherwise it is a list of the strings that ends with `nullptr`. The text lives in the module of the record, so read it again after each reload.

The tags of a property are in the property table of the state layout: `StateLayout::props` and `StateLayout::prop_count`. A property with no tag has no row. A `hot::PropertyInfo` row has the name, the type key, the tags and two thunks. `get(shell, out)` assigns the value to a constructed object of the property type. `set(shell, in)` reads a value of that type. The thunks call the accessors of the current generation, so the host needs no reflection and the table works in an AOT build. The table has the properties of the class itself, not of a script parent.

## User attributes and Type

An attribute struct derives from `Attribute`. It has constants only: no constructor and no method. A field is a number, `bool`, an enum or `string` type.

```hot
enum Kind { Low, High }

struct Info : Attribute {
    public std.string Category = "General";
    public int Order;
    public Kind Level;
}

[Info("AI", Order = 2, Level = Kind.High)]
class Follower : Actor { }

[Info(Category = "Extra")]
class Extra : Actor { }

[Info] enum Mode { Walk }
```

- A tag goes on a class, a struct or an enum. A type has one tag of each attribute type.
- Positional values fill the fields in order. `Name = value` sets one field. A positional value cannot follow `Name = value`.
- Each value is a constant: a number, `true`, `false`, a text literal or an enum member.
- At run time, `typeof(Follower).Get<Info>()` gives the values. See [Type objects](types.html#type-objects).

```hot
foreach (var t in Types.With<Info>()) {
    Info i = t.Get<Info>();
    var a = t.New<Actor>();
}
```

The errors are in [Diagnostics](diagnostics.html#attributes-and-types). An attribute struct with a constructor is an error: `the attribute 'Info' has a constructor: an attribute holds constants only; give the values as 'Name = value'`.

## C++ attributes

A C++ attribute on a free function, a method or a static method goes on the C++ declaration that the translator writes. Clang gives the effect.

```hot
class Counter {
    [NoDiscard] public int Count() { return 1; }
    [Deprecated("use Count")] public int Size() { return 2; }
    [Gnu.AlwaysInline] public float Half(float x) => x * 0.5f;
    [Gnu.NoInline] public int Slow() { return 3; }
    [Clang.NoDebug] public int Quiet() { return 4; }
    [NoReturn] public void Fail() { throw 1; }
    [Clang.LifetimeBound] public ref int Self() { return this.n; }
    private int n = 0;
}
```

| Script name | C++ form |
| --- | --- |
| `NoDiscard` | `[[nodiscard]]`, with an optional reason string |
| `Deprecated` | `[[deprecated]]`, with an optional text |
| `NoReturn` | `[[noreturn]]` |
| `Gnu.AlwaysInline` | `[[gnu::always_inline]]` |
| `Gnu.NoInline` | `[[gnu::noinline]]` |
| `Clang.NoDebug` | `[[clang::nodebug]]` |
| `Clang.LifetimeBound` | `[[clang::lifetimebound]]`, after the `)` of the declaration |

- The table in `src/translator/cpp_attrs.h` has the names. Other names are errors: `unknown attribute 'Name'`.
- The names are case-sensitive. There is no `Cpp` prefix.
- An argument is a string. The script escapes stay in the C++ text.
- A name that is also a script attribute (`[attribute] class Name;` or `struct Name : Attribute`) is an error: `the attribute 'Name' is ambiguous`.
- A class, a field, a property and a parameter do not take a C++ attribute yet.

The translator also does three analyses at the call of a script function:

- `NoDiscard`: a call that ignores the result gives a warning.
- `Deprecated`: each call gives a warning with the text.
- `NoReturn`: the first statement after the call gives the warning `unreachable code`. A stale call of the function throws and does not return.

A `.cpp` script method with `[[nodiscard]]` or `[[deprecated]]` gets the same analyses. libclang does not show `[[noreturn]]`, so a `.cpp` method has no `NoReturn` analysis.

## `[nonnull]`

A `[nonnull]` stub tells the translator that a native return of that class is not null. The null findings are off, so this has no effect on the errors. `[nonnull] class *;` sets the default for all stubs. The attribute works on a whole class only. A stub has no members, so `[nonnull]` on a method return, a parameter or a property is not possible in a stub. The members of a native class come from the C++ header (libclang). A contract for a member needs a mark in the header, for example `[[clang::annotate(...)]]`. The frontend already reads annotations for script attributes. This is not done yet.

## Other limits

- Write `.`, not `::` or `->`.
- `T(args)` for a native aggregate needs C++20. In a C++17 build, the native type needs a constructor.
- A native array has no `.` access.
- A native static data member, such as `Vec3.Zero.x`, needs a typed local first.
- A function that the script calls must be exported by the host. Link with `ENABLE_EXPORTS`.
