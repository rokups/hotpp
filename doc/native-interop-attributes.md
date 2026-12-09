---
layout: default
title: Module attributes and other limits
nav_order: 19
group: Hot script
---

## Module attributes

A module attribute list is an attribute list that ends with `;` and has no item.

```
[std("eastl")];
```

The attributes apply to the module (the file) that holds the list. A bare `;` is valid and does nothing.

The attribute `std("name")` sets the name of the standard namespace. The default is `std`. A host that uses another library, such as EASTL, sets it one time in a prelude. The generated C++ then writes `eastl::string`, `eastl::vector`, `eastl::shared_ptr` and so on.

- A list in a prelude is the default for each module of the host.
- A list in a script overrides the default for that script only.
- One attribute name is valid one time in one file. A repeat is an error. The attribute `lib` is an exception (see "Library namespaces").
- The preludes are an ordered list. A later prelude overrides the `std` and `array` of an earlier prelude. The attribute `lib` adds up.
- An imported script uses the namespace of the main script. It can set only that same namespace.

In a script, `std.x` is the name `x` in the configured namespace. A script that writes `std.string` gets `eastl::string`.

With a namespace other than `std`, the script cannot name the real `std`. The name `std.x` always means `x` in the configured namespace. To use a second library next to the real `std`, use the attribute `lib` instead (see "Library namespaces").

An interpolated string does not follow the configured namespace. It uses `std::format` or `fmt::format` (the `--format` option) and gives a `std::string`.

A string in a stub can use `$std::` for the configured namespace:

```
[std("eastl")];
[native, default_handle("$std::shared_ptr<$T>")] class *;
```

A host gives its preludes to the translator in `hotc::TranslateOptions::preludes`. A run-time host gives them in `hot::DefaultBackendOptions::preludes`, as a list of name and text. When a prelude file changes, the host calls `Backend::set_preludes` with the new list and loads its scripts again. It must not call it during a load.

Plain `std::` in a stub string stays as you write it. The names of `<type_traits>`, `size_t` and the C functions always use `std::`.

The host must declare the namespace. For a test, `namespace mystd = std;` is enough. Use the same namespace in the C++ text that `libclang` reads.

### Library namespaces

The attribute `lib("name")` declares a standard-like library namespace, for example EASTL. The standard namespace does not change. So a script uses the two libraries side by side:

```
[lib("eastl")];
```

```
std.vector<int> a = std.vector<int>();     // std::vector<int>
eastl.vector<int> b = eastl.vector<int>(); // eastl::vector<int>
```

- A script names a type of the library with its namespace: `eastl.vector<int>`. A namespace alias such as `ea` also names the same types. Put the real namespace in `lib`.
- The attribute can come more than one time, also in one list: `[lib("eastl"), lib("other")];`. The preludes, the script and its imports add to one set.
- The attribute is valid in a module attribute list only. `lib("std")` is an error.

The translator gives each library namespace `L` the traits that the runtime has for std. The module header gets a trait only when the headers declare the name with the expected kind of template:

- `L::vector` and `L::array<T, N>` have the bounds check of an index (`hot::checked_index`), as `std::vector` and `std::array` have.
- `L::vector`, `L::array`, `L::basic_string`, `L::map` and `L::unordered_map` are free of code when their elements are (`hot::holds_no_code`). The allocator, the hash and the order of these containers count as free of code. So a field of such a type does not block the unload of an old generation.
- A stub handle template `L::shared_ptr<$T>` gets the weak handle `L::weak_ptr<T>` for `Weak<T>`, and `new` uses `L::make_shared`.

The other parts of a script do not depend on the namespace: `foreach`, an index, a member call, a string literal for a parameter or a field, and `using` of a header.

Do not write a `hot::checked_index` or `hot::holds_no_code` specialization by hand for these types: the two definitions are a redefinition. A stub `[native, checked_index] class eastl.vector<*>;` is permitted, because it gives the same text.

Limits:

- An interpolated string `$"{x}"` is always a `std::string`. For a string of the library, write `eastl.string s = $"{x}".c_str();`.
- A script class without a native base uses the `shared_ptr` of the standard namespace (the attribute `std`).
- `this` as a handle needs `enable_shared_from_this` in the shell. The translator adds it only for the `shared_ptr` of the standard namespace.
- A fixed-size array `T[N]` uses the array template (the attribute `array`), not `L::array`.
- The traits are for the names above only. For another container, add a stub with `checked_index`, or write a `hot::holds_no_code` specialization in the host.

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

### The array type

The attribute `array("template")` sets the C++ type of a fixed-size array `T[N]` of a script. The default is `$std::array<$T, $N>`.

```
[array("my::Fixed<$T, $N>")];
```

- `$T` is the element type. `$N` is the size.
- The template must hold both `$T` and `$N`. Another `$` name is an error.
- `$std::` is the configured standard namespace. With `[std("eastl")]`, the default is `eastl::array<T, N>`.
- A multi-dimension array nests the template. `int[2][3]` becomes `my::Fixed<my::Fixed<int32_t, 3>, 2>`.
- The scope rules are the same as for `std`. A list in a prelude is the default of the host. A list in a script overrides it. A repeat in one file is an error. An imported script uses the value of the main script and cannot set another value.
- Both attributes can be in one list: `[std("eastl"), array("$std::array<$T, $N>")];`.

The form with `dynamic=true` sets the C++ type of the array `T[]` of a script. The default is `std::vector<T>`.

```
[array("eastl::vector<$T>", dynamic=true)];
```

- The template has the form `ns::name<$T>`. `$T` is the element type. `$N` is an error.
- `T[]` is a value of this template, with the rules of `std.vector<T>`. Give the namespace the attribute `lib` if it is not `std`.
- The fixed form and the `dynamic=true` form can be in one list. The scope rules are the same as for the fixed form.
- `dynamic=true` is the only named argument. Another attribute does not take it.

The array template is checked. If the template has the form `Name<$T, $N>` (a plain template-id), the translator writes `template <class T, auto N> struct checked_index< ::Name<T, N>> : std::true_type {};` in the module header, when the headers declare `Name`. The type needs `size()` and `operator[]`. `Name` can be an alias template that passes `T` and `N` straight to the real template, as in `template <class T, std::size_t N> using FixedArray = std::array<T, N>;`. An alias that changes `T` or `N` cannot be deduced, and the C++ compiler rejects the specialization: use the real array type in the module attribute. For another form, such as a nested type `Name<$T, $N>::type`, or the order `Name<$N, $T>`, add a stub `[native, checked_index]` for the real array type (see "Bounds check on an index"). Without it, the type has no check.

The host should also specialize `hot::holds_no_code` for the custom array type, as the runtime does for `std::array`. Without it, a custom array type that is not trivially copyable counts as a type that can hold code. The two traits are separate.

A stub in a prelude can name an array type only in the base of a stub such as `class : Wrap<int[3]>;`. That type uses the template of the earlier preludes and of the same prelude.

### The optional type

The attribute `optional("ns")` sets the C++ namespace of the optional type. The script type `T?` becomes `ns::optional<M>`, and `null` for a `T?` becomes `ns::nullopt`.

```
[optional("ea")];
```

- Without the attribute, the optional is in the standard namespace. With `[std("eastl")]`, the host gets `eastl::optional` and `eastl::nullopt`.
- The attribute `optional` has priority over `std` for the optional only.
- The name is a C++ namespace name, as in `std`. An empty name is an error.
- The scope rules are the same as for `std` and `array`. A list in a prelude is the default of the host. A list in a script overrides it. A repeat in one file is an error. An imported script cannot set another value.
- The attribute is not valid on a stub.
- A safe access `a?.b` of a value member uses `hot::safe_access`. With a namespace set by `optional` or a changed `std`, the translator writes `hot::safe_access<ns::optional>(...)`. Without it, the text is `hot::safe_access(...)`.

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

A `[nonnull]` stub tells the analyzer that a native return of that class is not null. `[nonnull] class *;` sets the default for all stubs. The attribute works on a whole class only. A stub has no members, so `[nonnull]` on a method return, a parameter or a property is not possible in a stub. The members of a native class come from the C++ header (libclang). A contract for a member needs a mark in the header, for example `[[clang::annotate(...)]]`. The frontend already reads annotations for script attributes. This is not done yet.

## Other limits

- Write `.`, not `::` or `->`.
- `T(args)` for a native aggregate needs C++20. In a C++17 build, the native type needs a constructor.
- A native array has no `.` access.
- A native static data member, such as `Vec3.Zero.x`, needs a typed local first.
- A function that the script calls must be exported by the host. Link with `ENABLE_EXPORTS`.
