---
layout: default
title: Strings, casts and patterns
nav_order: 14
group: Hot script
---

## String interpolation

`$"..."` is an interpolated string. `{expr}` puts a value in it. Add `:` and a format spec after the expression.

```hot
using "Actor.h";

class Hud : Actor {
    public float hp = 12.3456;

    public override void Tick(float dt) {
        Name = $"hp = {hp}";
        Name = $"hp = {hp:.2f}";
        Name = $"{hp:>8.1f} at {dt * 2}";
    }
}
```

Write `{{` and `}}` to get a literal brace. A string with no `$` stays a plain literal. A plain string `"${x}"` is an error: run `hotc --migrate` to rewrite it. A native `enum class` has no formatter. It is an error at the `$"` string: cast the value to its integer type, for example `{(int)value}`.

A script enum prints as the name of its member. `{mode:d}` prints the integer. A `[Flags]` enum prints the names of the set bits, joined with `, `. See [Enums and structs](module-level.html#enums-and-structs).

## Casts

There are two forms of cast: `(T)e` and `T(e)`. A C style cast `(T)e` works for a builtin type (`(int)f`) and for a name with `*` or `&` (`(Foo*)p`). A plain type name uses `T(e)`. A named cast (`static_cast`, `dynamic_cast`, `const_cast`, `reinterpret_cast`) is an error in a `.hot` script.

```hot
class Caster {
    public void Run(float f) {
        int i = (int)(f * 100.0);
        float g = (float)i;              // C style cast
        var k = int(f);                  // function style
    }
}
```

For a checked cast to a script class, use `as` (see "is and as").

## Null coalescing and safe calls

`a ?? b` gives `a` when `a` is not null (or not false). Otherwise it gives `b`. The right side runs only when it is needed. `??` binds between `||` and `?:`. It is right associative. The left side is read one time. The test is for "true or false", by design: for a number or a `bool`, `a ?? b` gives `b` when `a` is `0` or `false`. `int n = 0; var m = n ?? 5;` gives `5`. To test for "no value", use `int? n`.

`a ?? b` works for a pointer, a handle and a `T?`. When `b` is known as not null, the result is known as not null too.

`?.` works on any expression: `a?.b`, `a?.F(x)`, `a?.b?.c`, `var n = a?.b;`, `return a?.b;` and an argument. The receiver `a` runs one time. The result type is the member type made nullable:

- A pointer or a handle member stays that pointer or handle. It is null when `a` is null.
- A value member (`int`, a struct, a string) gives `T?` (`std::optional<T>`, or the optional of the module attribute `optional`). It is empty when `a` is null.
- A call of a function that returns `void` is a statement only: `h?.F();` does nothing when `h` is null.
- A `?.` stops the rest of its chain, as in C#. `a?.b.c` and `a?.b.F(x)` give null (or an empty `T?`) when `a` is null. The tail does not run, and its arguments are not evaluated. A parenthesis and a postfix `!` end the chain: `(a?.b).c` and `a?.b!.c` take the value of `a?.b` first.

At the start of an expression statement, `h?.F();` and `h?.x = 1;` become an `if`. Inside an expression, the translator writes `hot::safe_access(a, [&](auto&& __safe0) { return ...; })`. The whole tail of the chain is in the lambda, so it cannot hold an `await`: `a?.b.F(await x)` is an error. A `?.` cannot be the target of an assignment inside an expression. A call with template arguments works after `?.`: `a?.F<T>(x)` and `node?.GetComponent<T>()`.

```hot
class Pick {
    public $Pick next = null;
    public int x = 0;
    public void F() { }

    public $Pick Choose($Pick a, $Pick b, $Pick c) {
        var p = a ?? b ?? c;                  // a ?? (b ?? c)
        p?.F();
        p?.x = 1;
        var n = p?.x;                         // int?
        var q = p?.next?.next;                // a handle that can be null
        return p;
    }
}
```

## Casts and the postfix `!`

A cast changes the type. It never tests for null. A cast to a handle type of a script class throws `InvalidCast` for a wrong class (see below). The casts `(T*)p`, an up-cast and a cast to the same type never throw. A cast to the same type has no effect, and the lint warns about it.

- `(T*)p` writes `hot::cast_ptr<T*>(p)`.
- `($C)h` for an up-cast keeps the handle conversion.
- A down-cast `($Derived)h` to a script class writes `hot::cast_script`. A wrong class throws `hot::InvalidCast` (a `ScriptError`). The message is `cannot cast 'From' to 'To'` and names the two classes. A null `h` gives null. The throw is always on. Write `h as $Derived` to test the class: it gives null for a wrong class.
- `(const T*)p` keeps the null state of `p`.
- `(T)x` for `x` of type `T?` is not a cast.

The postfix `x!` asserts that `x` is not null. It throws `hot::NullReference` when `x` is null. The message is `<file>:<line>: '<operand text>' is null`. The file is the base name. The text has at most 60 bytes. `x!` complements `?.`.

- `x!` works in chains: `foo!.bar()`, `a!.m`, `f()!.m` and `a![i]`.
- `x!` always checks. `HOT_RUNTIME_CHECKS` does not turn it off.
- `x!` does not parse before `=`: `a != b` stays `!=`.
- The prefix `!x` is not changed.
- The result of `x!` is not null. After the statement `x!;`, a local name or a parameter `x` is not null. `x!;` does not narrow a field (see [Type design](type-design.html)).

```hot
class Node {
    public $Node next = null;
    public int x = 0;

    public int First($Node n) {
        return n.x;
    }

    public int Second($Node n) {
        return n.next.x;
    }

    public void Third() {
        $Node v = next;
        v.x = 1;
    }
}
```

## `is` and `as`

`x is T` tests the type of a handle. `x as T` gives a `T` handle, or `null` when the type does not match. `x is T name` also binds a `T` handle. It works only as the first part of an `if` or `while` condition. `&&` can follow it.

```hot
class Unit {
    public int hp = 100;
    public virtual int Power() { return 1; }
}

class Grunt : Unit {
    public int rage = 3;
    public override int Power() { return rage; }
}

class Spotter {
    public $Unit seen = null;

    public void Look() {
        if (seen == null) seen = new $Grunt();
        $Unit s = seen;
        if (s == null) return;
        bool isGrunt = s is $Grunt;
        var g = s as $Grunt;
        if (g != null) s.hp = g.rage;
        if (s is $Grunt h && h.rage > 1) s.hp = h.rage;
    }
}
```

`is` and `as` work after a reload. An object that a generation made keeps its class after the reload, and `is` still finds it. The test uses the name of the script class. It does not use C++ RTTI, so a cast of an object of an old generation also works.

A `.cpp` script has the same rules with the C++ forms (see [C++ scripts](cpp-types.html#script-classes-as-types)):

| `.hot` | `.cpp` | Difference |
|---|---|---|
| `x is T` | `dynamic_cast<T*>(x) != nullptr` | None. |
| `x as T` | `dynamic_cast<T*>(x)` | `as` gives a handle. `dynamic_cast` gives a raw pointer. |
| None | `dynamic_cast<T&>(x)` | It throws `std::runtime_error` when the type does not match. |
| `new $T()` | `new T()` | `.hot` gives a handle. `new T()` on a script class gives a value. `.cpp` gives a raw pointer, and the script code must `delete` the object. |
| `T` (a handle) | `T*` or `T&` | A `.cpp` script cannot hold a script object by value. |
| None | `typeid(T)` | An error in a `.cpp` script. Use `dynamic_cast`. |
