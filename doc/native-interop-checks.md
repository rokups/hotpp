---
layout: default
title: operator->, stub checks and index bounds
nav_order: 18
group: Hot script
---

## Types with operator->

`.` works on a value, a pointer, a reference, a `std.shared_ptr` and a `std.unique_ptr`. It does not work on an iterator or a `std.optional`. Write `(*p).x` for these types.

`std.unique_ptr<T>`, `std.shared_ptr<T>` and a stub with `handle` or `raw_pointer` are contract types. `operator->` and `operator*` of a contract type are safe. A null pointer throws `NullReferenceException`. These operators of any other type need an `unsafe` block.

```hot
using "Actor.h";

class Holder : Actor {
    public void Run(ref std.unique_ptr<Actor> p) {
        float x = p.Position.x;
    }
    public void Walk(ref MyIter it) {
        unsafe {
            float x = (*it).Position.x;
        }
    }
}
```

## The unsafe block

`unsafe { ... }` is a block statement. It emits a C++ block. These operations are valid only in an `unsafe` block:

- Pointer arithmetic and a pointer index.
- A pointer cast, also from `void*`.
- A union field.
- `operator->` and `operator*` of a type that is not a contract type.

A `T*` class field stays safe and needs no `unsafe`.

## Checks on a stub

The translator checks a stub against the native type.

- `value` needs a copy constructor and a move constructor that does not throw. A reload moves the state block.
- `value` on a polymorphic type that is not `final` is an error. This prevents slicing.
- `intrusive` needs the two named methods, and they must not be overloaded.

## Bounds check on an index

The script writes an index as `a[i]`. The generated C++ calls `hot::index(a, i)`. A type that is *checked* gets a bounds test. An index that is negative or not less than `size()` throws `IndexOutOfRange`. Other types use their own `operator[]`.

These types are checked by default:

- A C array.
- `std::array<T, N>`.
- `hot::span<T>` and `std::span<T>`. One of them is the type of `Span<T>` in the script (see [Spans](types.html#spans) and [The view type](types.html#the-view-type)).
- `std::vector<T, A>`. This is a change: an index outside a vector was undefined behavior before. Now it throws.
- `std::deque<T, A>`, `std::basic_string<C, Tr, A>` (so `std::string`) and `std::basic_string_view<C, Tr>`. An index outside them was undefined behavior before. Now it throws.
- The array type `T[]` through the `Vector` entry and `T[N]` through the `Array` entry (see [Standard type entries](native-interop-attributes.html#standard-type-entries)). These are always checked, also with a custom type.
- A C++ type that the user writes is checked only with the stub note `checked`. The built-in default stubs list `std.vector` and `std.array` as checked.

Other types are not checked. For example `std::map` keeps its own `operator[]`.

The stub note `checked` has no argument. The old name is `checked_index`. It gives a warning for one release, and `hotc migrate` renames it. The note makes a native type checked. The bare stub form has no `class` and no `<*>`:

```hot
using "Ring.h";

[native, checked] ea.vector;
[native, checked] my.Ring;      // every my::Ring<T>
[native, checked] my.Buffer;    // my::Buffer only

class Wave {
    public my.Ring<float> samples;
    public float Last() { return this.samples[this.samples.size() - 1]; }
}
```

- The type needs `size()` and an `operator[]` that takes `std::size_t`.
- `checked` is valid on an exact name. It is not valid on `class *;`, on `class : Base;`, on `ns.*` or on a script class. The note covers the named type only. A subclass does not get it.
- The translator reads the headers and finds out if the name is a class or a class template. The probe decides. A stub cannot name an alias template, a template with a non-type parameter (for example `my::Fixed<T, N>`) or a template template parameter. For an array type, use the `Array` entry.
- The module header gets the specialization only when the headers of the script declare the name. A stub for an undeclared type does nothing. A namespace that is `inline` in the header ("`__1`" of libc++) is not part of the name. A namespace that is not inline, such as `std::__detail`, is part of it.
- `std.` in the stub is always C++ `std::`: `[native, checked] std.deque;` names `std::deque`.
- A namespace name gives no check. `eastl.vector` is checked only when the `Vector` entry names it or a stub has `checked`.
- An rvalue that is a checked container returns the element by value (moved), as `hot::deref` does. For a proxy, such as the element of an rvalue `std::vector<bool>`, it returns the `value_type` by value, so no proxy dangles.

The translator writes this for a stub in the module header:

```cpp
namespace hot { template <class... A> struct checked_index< ::my::Ring<A...>> : std::true_type {}; }
```

A host can write the specialization by hand, for example for a type that a `.cpp` script uses. A `.cpp` script has raw bodies and calls `operator[]` itself. A hand-written `std::false_type` specialization removes the default check of a type. Do not combine a stub with a hand-written `hot::checked_index` specialization for the same type: the two definitions are a redefinition in one translation unit.

Put the `checked` stubs in a shared prelude. Then every module of one program writes the same trait definition. A module that uses the type without the stub can have another trait value. In an AOT program, the modules are compiled into one program. A module without the stub can then differ from a module with it, and the one-definition rule is broken for that type.

The macro `HOT_RUNTIME_CHECKS=0` (CMake option `HOT_RUNTIME_CHECKS=OFF`) removes the test of every checked type. Then an index outside the container is undefined behavior again, and `hot::index` costs nothing. The trait `hot::checked_index` is separate from `hot::holds_no_code`. A checked type that is not trivially copyable still needs a `holds_no_code` specialization if it cannot hold code.

## Pointer arguments of a function template

The stub note `ptr_args` marks a function template that takes a pointer to a checked argument. It has no argument. The bare form has no `class`:

```hot
[native, ptr_args] std.get;
```

- The probe tells a function template from a type.
- The built-in default stubs list `std.get`, `std.get_if`, `std.holds_alternative` and `std.any_cast` as `ptr_args`.
- The module attribute `ptr_args("...")` is an error. The text says `run hotc migrate`.
