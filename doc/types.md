---
layout: default
title: Types
nav_order: 4
group: Hot script
---

Hot++ has fixed-width builtin types. Other types come from C++.

## Parts of this guide

This guide has 2 pages. This page covers builtin types, variables, C++ types, collection literals and arrays.

- [Handles, references and pointers](types-handles.html): handles, weak handles, values and handles of script classes, references and pointers.

## Builtin types

| Type | Alias | Note |
|---|---|---|
| `bool` | | |
| `sbyte` | `int8` | |
| `byte` | `uint8` | |
| `short` | `int16` | |
| `ushort` | `uint16` | |
| `int` | `int32` | `5` |
| `uint` | `uint32` | |
| `long` | `int64` | `5L` |
| `ulong` | `uint64` | |
| `nint`, `nuint` | | pointer size |
| `float` | | `5.0`, `5.0f`, `5f` |
| `double` | | `5.0d`, `5d` |
| `char`, `wchar` | | 8 bit and 16 bit |
| `void` | | no value |

`null` is the empty handle.

The C++ spellings with many words are errors, for example `unsigned int` and `long long`. The message gives the script type: use `uint` or `long`. A native virtual method with an `unsigned` parameter matches a script override with `uint`.

## Integer arithmetic and casts

Integer operations have no undefined behavior in a script, except where this section says so.

- Signed overflow wraps. `INT_MAX + 1` is `INT_MIN`, and `-INT_MIN` is `INT_MIN`. The script compile uses `-fwrapv` for the JIT backend, the Clang files backend and the AOT library.
- A divide or modulo by zero throws `DivideByZeroException`. `INT_MIN / -1` wraps.
- `<<` and `>>` (and `<<=` and `>>=`) wrap the shift count. The count is `n & (bits - 1)`, also for a negative count. The width is the bit width of the promoted left operand. A `byte` or `short` operand promotes to `int`, so its width is 32. `1 << 32` is `1`.
- An `int` with a `uint` gives a `long`. Both operands convert to `long`, so `i + u` does not wrap at 32 bits. A shift takes the type of the left operand.
- A `checked { ... }` block makes `+`, `-`, `*` and unary `-` on integers throw `OverflowException("integer overflow")` when the result does not fit the type. `+=`, `-=` and `*=` also check. A float operand and a literal-only expression stay plain. A division keeps its own zero check.
- A value `T?` as an operand of an arithmetic or bitwise operator converts with an implicit null check. `==` and `!=` keep the optional.
- A left shift keeps the low bits. A shift of a negative value, or into the sign bit, wraps: `1 << 31` is `INT_MIN`.
- A right shift of a negative value is an arithmetic shift: `-8 >> 1` is `-4`.
- A cast from `float` or `double` to an integer type cuts the fraction. A value out of range gives the nearest limit of the type. `NaN` gives `0`. This is true for `(int)f` and `int(f)`.

The divide check is always on, also with `HOT_RUNTIME_CHECKS=0`. Each integer shift calls a helper that wraps the count. A float operand does not need a check. A class with its own `<<` or `>>` operator (a stream, for example) keeps the operator.

MSVC has no `-fwrapv`. The script compile in an MSVC build does not guard signed overflow. MSVC does not use signed overflow for optimization in practice, so a wrap is the result there too.

**Unsigned size arithmetic.** `size()` gives `size_t`, an unsigned type. `xs.size() - 1` for an empty list wraps to the largest `size_t` value, not to `-1`. Write `(int)xs.size() - 1` for a signed result. A compare of a signed value with an unsigned value converts the signed value to unsigned: `-1 < xs.size()` is false. Cast one side so that both sides have the same signedness (see [Limits](limits.html)).

An implicit conversion from a float to an integer (`int i = f;`, `i = f;`, `i += f;` for a local `i`, an argument with a known parameter type, a `return`) gives the same result as the cast: `hot::float_to_int`. Each implicit narrowing gives a lint warning that names the cast: float to integer, `double` to `float`, and a wider integer to a narrower integer. Write the cast to remove the warning. The translator needs to know the type of the value: the result of a native call with an unknown type gets no change and no warning. A floating index of a sequence (a vector, an array, a deque) also uses the cast. A map key keeps its type.

## Variables

A variable can have no initializer. It then gets the default value (zero, `false`, `null`). `var` takes the type from the initializer. Do not write `const` on a variable. The translator infers it: a local that the body never assigns is const. The error `const is inferred; remove it` shows when you write it.
 A field can use `var` too, for example `protected var logger = Urho3D.Log.GetLogger();`. The field type is the type of the initializer without a reference.

```hot
class Demo {
    public int hp = 100;
    public ulong id = 7;
    public float speed = 5.0;         // 5.0 and 5.0f are float, 5.0d is double
    public double ratio = 0.5d;
    public long big = 5L;
    public int count;                 // default value: 0

    public void Run() {
        var x = 3;             // int
        int limit = 10;        // never assigned: the translator makes it const
    }
}
```

A number with no suffix has a kind from its spelling: a number with a point or an exponent is floating, and a number with digits only is an integer. The context gives the size and the sign.

- A direct context gives the type: a declaration, an assignment, a compound assignment, a `return`, a field initializer, a default argument, and an argument of a script function with one known parameter type, and an element of a list literal (`std.vector<double> v = [0.1];`). `double t = 0.1;` stores a double. `long y = 1 << 40;` is a 64-bit shift.
- In a binary expression, a compare or a conditional, a literal takes the type of the other operand when the other operand is a number. With a `double` `x`, `x * 0.1` has a double literal. A real literal next to an integer operand is a `double`: `n * 0.5` is valid.
- A real literal next to an integer operand is a `double`: `i / 2.0` is a double division.
- Literals between themselves have an exact value. The translator folds them with no size: `1 << 40` is `1099511627776`, and `double t = 1 / 3;` is `0`.
- With no context a real literal is a `double`. An integer literal is an `int`. It is a `long` when it does not fit an `int`, also a hex literal such as `0xFFFFFFFF`. This holds for `var`, an overloaded function and a template argument.
- A literal that does not fit the target is a translator error: out of range (`byte b = 300;`), negative for an unsigned type (`uint u = -1;`), or a fraction for an integer type (`int i = 1.5;`).
- A hex or binary literal takes the size of the context too (`long y = 0x1 << 40;`). An integer literal above the largest `long` value gets the suffix `u` in the C++ text.
- A constant expression of literals gives no range error for each literal. `ulong a = 1 - 2;` and `byte b = 200 + 100;` are valid at translation time and wrap in C++: only a literal that is the whole value is checked.
- The suffix `u` makes an unsigned type with the size of the context. The suffixes `l` and `ul` make a `long` and a `ulong`. The suffixes `f` and `d` fix the type. No other suffix is valid.
The suffix `f` makes a float. The suffix `d` makes a double. A suffix wins over the context.
A number with digits only can have the suffix: `1f` is a float and `1d` is a double.
A wrong suffix is a translator error, for example `1.5L` or `1.5ff`.
A `.cpp` script keeps the C++ rules: there, `1.5` is a double.

## C++ types

Use `.` for a scope. The translator writes `::` and `->` for you.

```hot
class Names {
    public std.string name = "demo";
    public std.vector<int> list = std.vector<int>();
}
```

`string`, `vector` and the other headers in [Module level](module-level.html) need no `using`.

The names of the C++ types without a fixed width are also builtin: `c_long`, `c_ulong`, `c_longlong`, `c_ulonglong`, `c_longdouble`, `char32`, `wchar_t`, `char8_t`, `char16_t` and `char32_t`. They map to the C++ type of the same meaning, for example `c_long` to `long`.

## Type aliases

`using Name = type;` names a type (see [Module level](module-level.html#type-aliases)). An alias is the type that it names. `using Soldier = $Recruit;` is a handle. `using Soldier = Recruit;` is a value.

```hot
class Recruit {
    public int hp = 3;
}

using Squad = std.vector<$Recruit>;   // a vector of handles
using Soldier = $Recruit;

class Platoon {
    public Squad squad;
    public Soldier lead;
}
```

## Script classes in templates

A template argument `$Child` is a handle. `std.vector<$Child>` holds one handle for each element. The rule also works inside other templates, for example `std.map<int, std.vector<$Child>>`.

```hot
using <vector>;

class Child {
    public int hp = 3;
}

class Parent {
    public std.vector<$Child> kids = std.vector<$Child>();

    public void Run() {
        this.kids.push_back(new $Child());
        foreach (var k in this.kids) { k.hp += 1; }
        this.kids[0].hp = 9;
    }
}
```

- `kids[i]`, `front()`, `back()`, `at(i)` and the `foreach` variable give the handle. A member access on them checks for `null`.
- An index that is out of range is an error at run time, as for a native vector.
- A reload keeps the handles. A new field of `Child` does not reset the vector.
- A struct in a template stays a value.
- A bare script class in a template argument is a value: `std.vector<Child>` holds `hot::Value<Child>`. Write `$Child` for a handle.
- `std.shared_ptr<Child>` already is a handle type. The translator does not change it.
- A `.cpp` script keeps its own C++ types.

A native function template can get a script class as an explicit argument (G09). Examples are `node.GetComponent<PlayerStance>()`, `node.CreateComponent<PlayerStance>()` and `MakeShared<PlayerStance>()`.

- `C` and `$C` are the same here. The native template gets the plain class `C`.
- The result becomes a handle: `$PlayerStance s = node.GetComponent<PlayerStance>();`.
- A class that is not the target or a script child of it is an error. The error is `'GetComponent<User>' gives a 'User', and 'User' is not 'PlayerStance' or a script child of it`.
- Any receiver works, for example `GetScene().GetComponent<Octree>()` or `node?.Get<T>()` (G24). After `.`, `<...>` must come before `(`.

## Collection literals

`[a, b]` builds a list. `[k: v]` builds a map. `[]` is empty. The C++ type comes from the declaration, so a literal needs a typed local, a typed field initializer or a place inside another literal. `var x = [1, 2];` is an error.

```hot
using <map>;

class Tables {
    public std.vector<int> ids = [1, 2, 3];
    public std.map<std.string, int> score = ["a": 1, "b": 2];

    public void Run() {
        std.vector<std.vector<int>> grid = [[1, 2], [3]];
        std.vector<int> none = [];
    }
}
```

## Arrays

`T[N]` is an array of `N` values of type `T`. The size `N` is an integer literal. The C++ type is `std::array<T, N>` by default. The module attribute `array` sets another type (see [The array type](native-interop-attributes.html#the-array-type)). `T[M][N]` is an array of `M` arrays of `N` values.

```hot
class Grid {
    public int[4] cells;
    public float[3] v = [1.0, 2.0, 3.0];
    public int[2][3] table;

    public int Sum() {
        int sum = 0;
        foreach (var x in cells) {
            sum += x;
        }
        return sum + cells.size();
    }
}
```

These rules apply to an array:

- The size is a literal. `int[n]` is an error.
- The size is from 1 to 16777216 (`1 << 24`). `int[0]` and a larger size are errors.
- `is`, `as` and casts do not take an array type. `x is int[3]`, `x as int[3]` and `(int[3])x` are errors.
- An index is checked. An index that is negative or not less than the size throws `IndexOutOfRangeException` (see [Runtime errors](statements-errors.html#runtime-errors)). The build option `HOT_RUNTIME_CHECKS=OFF` removes the check. Then an index outside the array is undefined behavior. A custom array type from the module attribute `array` is checked also (see [The array type](native-interop-attributes.html#the-array-type)).
- `.size()` gives the number of values.
- A copy of an array copies all values.
- A reload keeps the values of an array field when the type stays the same.
- A new size is a new type. For example, `int[3]` becomes `int[4]`. Then the field gets its default value.

### Views

`T[]` is a view of values of type `T`. The C++ type is `hot::span<T>` by default. It works with C++17. A view does not own the values. See [The view type](#the-view-type) for the option that selects `std::span<T>`.

A view is valid for a parameter, a return type and a local. The owner of the values is a `std.vector<T>`, a `T[N]` or another view. A `std.vector<T>` or a `T[N]` converts to a `T[]` at a call or at a local declaration.

```hot
using <vector>;

class Stats {
    public int Sum(int[] values) {
        int sum = 0;
        foreach (var x in values) {
            sum += x;
        }
        return sum;
    }

    public void Double(int[] values) {
        foreach (ref x in values) {
            x *= 2;
        }
    }

    public int Run() {
        std.vector<int> list = [1, 2, 3];
        int[3] fixed;
        int[] head = list;
        Double(head);
        Double(fixed);
        return Sum(list) + Sum(fixed) + head[0];
    }
}
```

These rules apply to a view:

- A view is an error on a field and on a property. The text is `T[] is a view; a field needs std.vector<T> or T[N]`. Use `std.vector<T>` for a list that the object owns. Use `T[N]` for a fixed array.
- `foreach (var x in s)`, `foreach (ref x in s)`, `s.size()` and `s.empty()` work on a view.
- An index is checked as for an array. An index that is negative or not less than `s.size()` throws `IndexOutOfRangeException`. The build option `HOT_RUNTIME_CHECKS=OFF` removes the check.
- A write through a view changes the values of the owner. A local that is the source of a `T[]` call or local is not `const`.
- A `T[]` does not accept a const source, for example an `in std.vector<T>` parameter. Take the same `in std.vector<T>` type for the parameter.
- A view is valid while the owner lives. A method that returns `T[]` or `std.string_view` cannot return a local owner (`std.vector<T>`, `T[N]` or `std.string`), a view local over such an owner, or a temporary vector. This is an error: the local ends at the return. Return a `std.vector<T>` or a `std.string`, or a view that the method got as an argument.
- A view local of a named owner (`T[] s = v;`, `std.string_view w = this.label;`) names the owner, not the address. Each use takes the view of `v` again. Thus a `push_back` on `v` is safe: a later `s[0]` reads the new buffer, or throws `IndexOutOfRangeException` after `clear()`. Such a view cannot take a new value: declare a new view. A view from a call (`var t = s.subspan(1)`) is a plain view and does not stay valid after a change of the owner size. See [Limits](limits.html).
- A `std.string_view` or a `T[]` is an error as a field type, and as an element of a container field (`std.vector<std.string_view>`). A field of type `std.string_view` with a string literal as initializer is valid.

#### The view type

`hot::span<T>` is the default C++ type of `T[]`. It is in `hot/runtime/span.h`. It has these properties:

- It has a dynamic extent only. It has no fixed size in the type.
- It needs C++17. The build does not need C++20.
- It holds a pointer and a size. It does not own the values.
- Its own `operator[]` has no check, as for `std::span`. The index in a script goes through `hot::index`, which throws `IndexOutOfRangeException` for a bad index. `HOT_RUNTIME_CHECKS=OFF` removes the check.

A view converts to a native parameter of type `eastl::span<T>`, `std::span<T>` or `span<const T>`. A `const&` parameter of these types is also valid. The translator writes `hot::span_as(v)`. It gives a span of the same pointer and size. All overloads of the native function must take a span at that position.

You can select `std::span<T>` instead. Use the CMake option `HOT_VIEW_TYPE=std`. These rules apply:

- `std::span` needs C++20. With a lower `CMAKE_CXX_STANDARD`, the configure step stops with an error.
- The choice is one constant for the whole build. Do not mix the two types in one build. The two types have different C++ names, so a mix breaks the link of a host function with a `T[]` parameter and can break the One Definition Rule.
- The choice must be the same in `hotc` and in the host. `hotc` has the flag `--view=hot|std`. `hot_add_scripts` sets it. In build mode, a `--view` value that differs from the `hotc` build is an error. `hotc` prints `hotc: error: this hotc is built for --view=..., not --view=...` and exits with code 2. `--view=std` with `--std=c++17` is a translation error.
- Host code that uses the `T[]` type of a script method sees the selected type. Host code must use the same option as the scripts.

See [CMake options](cmake-options.html#options) for the option `HOT_VIEW_TYPE`.
