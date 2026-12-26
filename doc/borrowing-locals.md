---
layout: default
title: Borrowed locals, calls and fixes
nav_order: 7
group: Hot script
---

## Borrowed locals

A local is borrowed when it is `ref var r = x;`, a typed `T*` or a `ref T r` local, or a `var` that takes a native pointer from a call. The prefix `&` is valid only as a call argument: write `ref var r = x;` for a local reference. A native pointer to a handle type is not borrowed. A pointer field of a native class with a weak source is a checked pointer, not a borrowed value (see "Pointer fields" in `borrowing.md`). A lambda that uses a borrowed local gives the capture error.

The borrow forms are `ref var x = e;`, `ref T x = e;`, `out var x = e;`, `out T x = e;` and `ref var (a, b) = e;`. The `foreach` forms are `foreach (ref var x in c)`, `foreach (ref T x in c)`, `foreach (out var x in c)` and `foreach (out T x in c)`. An `out` borrow is read only: a write through it is an error. The translator emits `const auto&`. `out var x = <value>` is valid. `ref var x = <value>` is an error. The old forms `ref x = e;` and `foreach (ref x in c)` are an error: `'ref x' needs 'var' or a type: write 'ref var x' or 'out var x'`. `hotc --migrate` rewrites them (rule `borrow_decl`).

A native method with an inline body that is one `return` of a field path of `this` is a stable getter. The translator infers it.

A `ref` local has more rules about its lifetime. A `ref` cannot bind to a temporary. A `ref` local is a C++ reference. A use after a stale event of its source is an error (see "Stale borrows" below). A `ref` through a handle keeps the object alive (the pin). A `ref` from a `ref` call must not live over a shape change of its root. A `ref` cannot cross an `await`. A `ref` return must return a place that outlives the call. These rules are always errors. See "Lifetime of a ref" in [Type design](type-design.html#lifetime-of-a-ref).

```hot
using "Actor.h"; using "Armory.h";
class Scan : Actor {
    public void Run(ref Armory a, ref Vec3 pos) {
        ref var r = pos.x;                  // borrowed: reference
        var best = a.Best();             // borrowed: native Weapon*
        var copy = r;                    // a value ...
        var ok = () => { var v = copy; };  // ... so a lambda can capture it
    }
}
```

Known gaps of the checker: a call can still store its borrowed argument in a collection that a field holds, for example `items.push_back(p)` where `items` is a field of a pointer collection type and `p` is a `T*` parameter. The checker does not follow a native call into the callee. a lambda that captures an iterator (`var it = xs.begin();`) or an `std.optional<T&>` is not found.

## Stale borrows

A `ref` or `out` borrow (also a `foreach` variable) goes stale in these cases:

- A call of a member that is not `readonly` on its source. A call with no facts counts as not readonly.
- An assignment to the source. A builtin scalar is the exception.
- The root passed as a `ref` argument.
- A use of an own property with an accessor body that writes the borrowed field.
- A call with the argument `this`.
- A call with the owner of the borrow as an argument, when the owner type is replaceable or unknown.

A module function call is not a kill, unless it gets `this` or the owner object. An own method that does not write the borrowed field is not a kill. A method call on an element, for example `grid[0].size()` or `grid.back().size()`, counts as a write of the container. The error is at the use of the stale borrow: `'r' is stale: 'xs.clear()' at line 25 can free its target. Copy the value with 'var', or move the use before the call`. A `var` copy never goes stale. A `T*` local gets no compile-time stale error.

The check follows a call of a method of the object into its body, and into the bodies that this body calls. It uses the body that runs: the override of the class, or the own method of the parent when the class hides it with `new`. `base.M()` starts at the parent. A property use runs its accessor. A call of an overloaded method has the writes of each overload that can take the number of arguments: the check does not compare the types.

A call of a virtual method also has the writes of each override in a class of the same file that derives from the class of the body. An assignment to a handle of a script class of the same file is a call of the destructor of that class, and of its derived classes in the file. It counts the changes of the shape of module variables. A write of an element is not a change of the shape.

A script parent in another file has no body here. A call of its method makes these borrows stale. When the method is `readonly`, only the borrow of a module variable goes stale:

- a borrow of a field of that parent or of its parents that is not `private`
- a borrow of a module variable of an imported file
- a borrow that an `override` in this file changes, when the method can call it

An auto property of such a parent changes only its own value. A borrow of a container of the child stays valid.

So `foreach (ref var x in items) { Eat(x, this); }` is an error, because `Eat` can change `items`. Pass only what the callee needs, or loop over the indexes: `for (int i = 0; i < items.size(); i++) { Eat(items[i], this); }`. In the loop form, `Eat` must take `x` by value, or `Eat` must not change `items`.

A stable borrow stays valid: a field path, or an inline getter that returns one field path of `this`. A receiver with an element step is not stable. Assigning a new handle to the owner ends the stable borrows below it.

## Pin and references

A `ref` is `auto&`. An `out` is `const auto&`. A local that names a container element also has a [guard](#guard-of-a-ref). `out var x = <value>` extends the temporary to the end of the scope.

A place with a step through a counted pointer (a script handle, a native handle, a `std.shared_ptr`) gets a hidden strong copy `<name>__pin`. It lives to the end of the scope. A `foreach` range gets the same pin before the loop, and the run-time guard stays. No pin is made for `this`, a const local that the body never writes, `T*`, `std.unique_ptr`, `ref T` and a `[weak]` handle. A `ref` through a weak handle is an error.

## Guard of a ref

A `ref` or `out` local has a run-time guard when its place has an element step: `c[i]`, `c.at(i)`, `c.front()`, `c.back()`, also with value fields after it (`xs[i].pos.x`) and in a nested container (`rows[i][j]`, `m[k].list[j]`). A `ref` of such a `ref`, or of a `foreach (ref var x in c)` variable, has it too. The index or the key runs one time.

Each use of the local finds the element again through the container. After a change that the stale rule does not see, the use gives one of these results:

| Container | Change | Result of a use |
|---|---|---|
| `std.vector`, `std.string`, an array, `ea.vector` | The size is different | `InvalidOperationException` |
| the same | The size is the same (`reserve`, `clear` and `push_back`, or `swap` with a container of the same size) | The element that is now at the index |
| `std.map`, `std.unordered_map` | The key exists | The element of the key |
| the same | The key does not exist | `InvalidOperationException` |
| `std.deque`, `std.list` | The element exists | The same element |
| the same | The element does not exist | `InvalidOperationException` |

The guard is always on, also in optimized AOT code. The forms without a guard are in [Limits](limits.html).

```hot
using <vector>;
class Bag {
    public std.vector<int> items = [1, 2];
    public void Wipe() { items.clear(); }
    public int F(Bag other) {
        ref var r = items[0];
        other.Wipe();       // "other" can be this object
        return r;           // InvalidOperationException when it is
    }
}
```

A `ref`, `in` or `out` argument of a script function or method also holds its object: in `Set(g.V)`, the object of `g` lives to the end of the call, also when `Set` runs `g = null`. The argument can also go through a `std.shared_ptr` (the forms are in [Limits](limits.html)). The copy adds 1 to `use_count()`. A handle in a by-value local gets no such copy, because the caller holds the object. Thus another argument of the same call must not change that local (`Val(l.V, Drop(l))` with a `ref` parameter of `Drop`).

## Moved locals

`std.move(x)` of a whole local or parameter makes `x` unassigned until an assignment. A read in this state is an error: `'a' is unassigned after 'std.move(a)' at line 4: assign it before this use`. A whole-name call argument counts as an assignment, because it can bind to `out`. A field and an element are not tracked. A lambda read is not checked.

## Borrowed values in calls

A borrowed value is valid for the whole call. Every call form takes it as an argument. The callee must not keep it.

| Call form | Example |
|---|---|
| Native method, static function, free function | `a.Use(x)`, `Util.Sum(r)`, `Distance(v, *p)` |
| Script method, also through a handle | `Show(v)`, `buddy.Show(x)` |
| Constructor, `new`, `base(...)` | `new Hero(x)`, `Hero(ref Vec3 r) : base(r)` |
| Lambda call | `f(v)`, `g(x)` |
| Nested call | `f(g(x))` |
| Choice, cast, dereference | `f(c ? a : b)`, `f((Vec3*)p)`, `f(*(c ? p : q))` |
| Parts | `f(a.field)`, `f(arr[i])`, `f(*p)` |
| Borrowed names | `f(p)`, `f(r)`, a `foreach` variable, a `catch` variable |

A value lvalue goes to a native `T*` or `readonly T*` parameter in the plain form: `Nudge(a)` for `void Nudge(Vec3* v)`. The translator writes `hot::as_ptr(a)`. A scalar goes only to a `T*` that is not `const`. A temporary does not bind: the C++ compiler reports an error. A local `char* end = null` goes to a native `char**` parameter as `F(s, end)`; the local is a borrowed pointer. A script function does not take a value for a `T*` parameter. A `T*` parameter of a script function takes `null` or a native pointer. For a script caller, write `ref T x`.

A call can return a pointer or a reference to its argument. The translator does not follow this alias. A `var` that takes a native pointer from a call is borrowed. A `var` that takes a reference from a call is a copy. Do not store the result of such a call. A `ref` local can take a native `T&` result: see "Lifetime of a ref" in [Type design](type-design.html#lifetime-of-a-ref).

```hot
using "Actor.h"; using "Util.h";
class Probe {
    public void Take(Vec3* p) { }
    public void See(ref Vec3 v) { }
    public float Run(ref Vec3 v, Vec3* p, bool c) {
        if (p == null) return 0;
        Vec3 a; Vec3 b;
        Take(c ? p : null);             // every call form takes it ...
        See(c ? a : b);
        Nudge(a);
        var f = (ref Vec3 w) => { See(w); };
        f(v);
        return Distance(v, *p);
    }                                   // ... but nothing keeps it
}
```

## Escape hatch

`hotc --no-strict-borrowed` makes the field, return, collection element and pointer lambda capture findings warnings. The backends have `strict_borrowed = false`. These stay errors: all rules of "Lifetime of a ref" (including a `ref` lambda capture), a `T*` of a script class, `this` to a `T&` and a move-only field.

## Quick fixes

| Error starts with | Write instead |
|---|---|
| `"&" is not a type suffix` | `ref T x` for a parameter or a local. A field cannot be a reference: use `T*` or a value |
| `a field cannot hold a pointer to the value type` | A value `T`, or a pointer to the object that owns it |
| `a pointer field is already a weak reference` | Remove `[weak]` |
| `a field`, `a return value`, `a collection element` | A value `T`, a handle, or a copy such as `std.string`. For a field of a native class: add a weak source (`enable_shared_from_this` or a stub with `handle`) and keep `T*` |
| `'&' is valid only as a call argument` | Pass the value: `F(x)` or `F(&x)`. Write `ref var r = x;` for a local reference. Write `(T*)h` for the pointer of a handle |
| `binds to a temporary value` | `var r = ...;` to copy the value |
| `is stale:` | `var r = ...;`, or end the ref before the call |
| `is live across 'await'` | Copy the value before the `await` |
| `the lambda captures` | Copy first: `var c = r;`, then use `c` |
| `a struct field of move-only type` | A class: a class field of a move-only type moves across a reload |
| `a pointer to the script class` | `Hero` |
| `'this' cannot bind` | `Hero me = this;` |
