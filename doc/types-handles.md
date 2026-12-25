---
layout: default
title: Handles, references and pointers
nav_order: 5
group: Hot script
---

## Handles

A plain class name `C` is a handle of the script class `C`. A handle is a counted pointer. It can be null, and a copy shares the object. `new C(...)` makes the object and `null` clears the handle. `Value<C>` is a value: see [Value uses](#value-uses). A native class needs a stub to be a handle.

With a `std::shared_ptr` handle, `new` puts the object and the control block of the handle in one block of memory:

- The handle owns the object before the constructor body runs. So the constructor can give `this` as a handle.
- When the constructor throws, the handle releases the object. A handle that the constructor gave out keeps the object alive.
- The last strong handle runs the destructor and frees the fields. A weak handle keeps only the memory of the object, until the last weak handle goes.

```hot
using "Actor.h";
using "Weapon.h";

[native, handle("std::shared_ptr<{T}>")] class Weapon;

class Knight : Actor {
    public Weapon weapon = null;

    public override void Tick(float dt) {
        if (weapon == null) weapon = new Weapon(7, "sword");
    }
}
```

### Weak handles

A handle keeps its object alive. Two objects that hold handles to each other make a cycle. Then neither object is released. A weak handle does not keep its object alive, so it breaks the cycle. Usually the child holds a weak handle to its parent.

Write `Weak<T>` as the type of a field, a parameter or a local.

```hot
class Parent {
    public Child kid = null;
    public int hp = 10;

    public void Adopt(Child c) {
        if (c == null) return;
        kid = c;
        c.parent = this;
    }
}

class Child {
    public Weak<Parent> parent = null;

    public int ParentHp() { return parent != null ? parent.hp : 0; }
    public void See(Weak<Parent> p) { Weak<Parent> seen = p; }
}
```

The two classes use each other, and the order in the file does not matter. See [Classes that use each other](classes-use.html#classes-that-use-each-other).

These are the rules:

- The type is a handle with a `std::shared_ptr` handle template. A script class without a native base is one. A native class needs a stub such as `[native, handle("std::shared_ptr<{T}>")] class Weapon;`.
- The storage is `std::weak_ptr<T>`. Each read locks it and gives the strong handle. When the object is gone, the read gives `null`.
- A stub with another handle template can name its weak template with `weak_handle` (see "Custom handles" below).
- Assign a strong handle to set it. `x = null` clears it. A `null` argument or the default `= null` gives an empty weak handle.
- `Weapon w = x;` copies a strong handle out. A lambda that uses `x` captures the weak handle, and each read in the body locks it.
- A reference into the object is an error, for example `ref var r = x.hp` or `foreach (var i in x.items)`. The lock ends with the statement, so the reference dangles. Copy the handle to a local first: `Node h = x;`.
- A weak handle takes a strong handle, `this`, another weak handle, `null` or the result of a call. It cannot take a `new` object: see "A new object in a weak handle" below.
- A reload that changes a field from strong to weak, or from weak to strong, resets the field to `null`.

`Weak<T>` is an error in these places:

| Place | Fix |
| --- | --- |
| An intrusive stub, a value, a builtin type, or a script class with a native base that is not a `std::shared_ptr` | Remove `Weak<T>`, or give the class the handle `"std::shared_ptr<{T}>"` |
| `var x`, `ref x` or a structured binding as a weak handle | Write the type: `Weak<T> x` |
| A `for` initializer, a `foreach` variable or a lambda parameter | Use a local before the loop or the lambda |
| A method, a stub or a module variable | Put it on a field, a parameter or a local |
| `new C(null)` for a `Weak<T>` constructor parameter (a known gap: the generated C++ does not compile) | Pass a variable: `Node none = null; new C(none)` |

#### A new object in a weak handle

A new object has no strong handle yet. A weak handle does not keep it alive, so the object dies at once and the handle is `null`. The `.hot` frontend reports an error when `new` is the whole value of a weak handle. The error text is `'new' cannot be stored in a weak handle: the new object dies at once and the handle is null.` The error is for these places:

- the initializer of a `Weak<T>` field, local or parameter default: `Weak<Node> w = new Node();`
- an assignment to a weak handle: `parent = new Node();`, `this.parent = new Node();` or `k.parent = new Node();`
- an argument for a `Weak<T>` parameter of a function, a method or a constructor: `Take(new Node());`

Parentheses around `new` do not hide it. Keep the object in a strong handle first, then give that handle to the weak one:

```hot
Node n = new Node();
parent = n;
```

The check sees only a direct `new`. A `new` inside a longer expression, for example `c ? new Node() : n`, is not checked. A function returns a strong handle, so no function returns a weak handle. The `.cpp` frontend does not check this: it keeps its minimal rewriting.

`SharedPtr<T>` is the same type as plain `T`, and it stays valid. `WeakPtr<T>` is `Weak<T>`.

`Ptr<T>` is the counted pointer of `T` at each place: a field, a local, a parameter, a template argument and a function type. `Ptr<Node>` is the same type as plain `Node` in a declaration and as `SharedPtr<Node>`. A script class with no native base gets its script handle. `Ptr<T>` of a type with no counted pointer (`Ptr<int>`) is an error.

In a type, a plain counted class in a template argument is the counted pointer: `std.vector<Node>` holds pointers. In a call of a C++ function template, a top-level template argument is the class: `GetComponent<StaticModel>()`, `MakeShared<Node>()` and `std.make_shared<Hawk>()` take the class. A nested argument is a type again: `F<std.vector<Node>>()` holds pointers. Write `F<Ptr<Node>>()` for the pointer. A function template with the module attribute `ptr_args` takes types: `std.get<Node>(v)` is `std::get<SharedPtr<Node>>(v)`. The translator gives the note to `std::get`, `std::get_if`, `std::holds_alternative` and `std::any_cast`. A prelude adds a template with `[ptr_args("ns::F")];`. The attribute can come more than one time and is valid in a module attribute list only.

A `Weak<T>` parameter does not match a native virtual method with a strong handle parameter. The override then gives the usual "hides" error.

### Custom handles

A lambda in a method holds a weak reference to its owner (HOT-116). For a custom weak handle `W` the runtime makes the weak handle with `W(T*)`. The host contract: `W(T*)` does not change the strong count, and the lock gives a null handle while no handle owns the object (for example the `WeakPtr(U*)` and `TryAddRefStrong` of rbfx). A `W` with no such constructor keeps the raw pointer in the lambda, with no lock. A lambda made while no handle owns the object also keeps the raw pointer. A lambda made in the constructor of an object that a host made without `ClassEntry::construct_owned` has no owner yet, so it stays raw.

A host can use its own smart pointer, for example an intrusive pointer of an engine. The stub gives the handle template and the weak template:

```
[native, handle("Urho3D::SharedPtr<{T}>"), weak_handle("Urho3D::WeakPtr<{T}>"), raw_pointer("Get")] class Urho3D.RefCounted;
```

- The rule is for the class and for all its subclasses. A script class with such a native base uses the same handle.
- `new T(args)` gives `H(new T(args))`. The handle must take the ownership of a new raw pointer, as an intrusive pointer does.
- `weak_handle` is valid on a stub with a `handle` other than `"{T}*"`, and on `class *` with a `default_handle`. The template must hold `{T}`.
- `factory("std::make_shared<{T}>")` sets the callee of `new {T}(args)` on a native class. `{T}` is the class. The text `(args)` follows the template. An intrusive stub with no `factory` emits `H(new T(args))`. A `std::shared_ptr` handle with no `factory` emits `std::make_shared<T>(args)`.
- A handle cannot come from a raw pointer. This applies to `this`, to a `T*` value and to `h.reset(p)`. The error text is `cannot create a shared pointer from a raw pointer; use new T(...)`. The exception is a class with a weak source: a script class, or a native class with `std::enable_shared_from_this`. The form `h.reset(p)` is always an error. `this` in a nullable type, for example `Node? n = this`, shares the owner of the object, as `Node n = this` does.
- `Derived` converts to `Base`. The reverse needs a cast.
- A read of a `Weak<T>` value calls `lock()` or `Lock()` of the weak pointer.
- The handle needs `operator->`, `operator*` and a test against `nullptr`. The raw pointer comes from the member that the stub names with `raw_pointer("Name")`. The default is `get`. A handle with only `Get()` needs `raw_pointer("Get")`. The cast `(T*)h` writes `h.Name()`. A wrong name gives a C++ compile error at that name.
- For a template of the form `Name<{T}>`, the module header specializes `hot::is_handle`. For another form, the host specializes `hot::is_handle` in a header that the script includes.

A stub with a non-intrusive handle is also a weak source for pointer fields (see "Pointer fields" below). The module header writes a `hot::weak_ref_traits` specialization for each such stub. The specialization is guarded: it does not apply to a class with `weak_from_this()`. A host can write the specialization by hand for a smart pointer that the stub does not describe:

```cpp
template <> struct hot::weak_ref_traits<MyType> {
    using strong_type = MySharedPtr<MyType>;
    using weak_type = MyWeakPtr<MyType>;
    static weak_type to_weak(const strong_type& s);   // makes the weak handle
    static strong_type lock(const weak_type& w);      // null handle when the object is gone
    static strong_type from_raw(MyType* p);           // optional: a raw pointer to a handle
};
```

`hot::custom_weak_ref<T, Strong, Weak>` and `hot::shared_weak_ref<T>` are ready bases. They give `to_weak` and `lock`, and no `from_raw`. Without `from_raw`, a pointer field takes a handle only, not a raw `T*`.

A host writes the `weak_ref_traits` specialization before the first use of `hot::CheckedPtr<T>`. A pointer belongs to one thread, as a raw pointer does. `delete p` compiles on a `hot::CheckedPtr`, because it converts to `T*`, but the pointer does not own the object. Do not write it. A `hot::CheckedPtr<T>` converts to `hot::CheckedPtr<const T>`.

All modules must use the same handle stub for one class. Each module header has its own `weak_ref_traits` for the class. Two different stubs for one class break the one-definition rule.

With a `SharedPtr` entry other than `std::shared_ptr`, a script class without a native base uses the shared pointer of the entry. Then `new` makes the object and the control block in two blocks. `this` as a handle in such a class is not supported: `hot::PlainObject` has `std::enable_shared_from_this`.

A script class without a native base derives from `hot::PlainObject` and uses `std::shared_ptr`. The module attribute `[implicit_base("Class")]` changes this: such a class derives from the native class `Class` and uses its handle. See [Implicit base](native-interop-attributes.md#implicit-base).

## Value uses

`Value<C>` of a script class or of a [native counted class](#a-native-counted-class-by-value) is the object itself. This is the C++ `C foo;`: the object is stored by value as a local and as a field. A plain `C` is a handle. A copy of a handle names the same object. See the table in [Type design](type-design.html).

For a type that you copy, write a `struct` (see [Classes](classes.html#structs)).

`Value<C>` is valid on a field, an `in` parameter, a local, a `foreach (ref ...)` variable and a template argument: `std.vector<Value<C>>` holds the objects. `Value<X>` of a struct or a builtin type is the type `X`: `Value<int>` is `int`, and a generic `Gen<T> { Value<T> v; }` takes each type argument. `Value<C>` of an interface is an error. A plain native class with a handle contract is a handle. A handle can be null. `Weapon w;` with no initializer builds the object with the constructor with no arguments. A class with no such constructor is an error: write `Weapon w = new Weapon(args);`. `Weapon b = a;` shares the object. A container of plain handles can hold null.

`as` and `is` work on a handle: write `x as C` and `x is C`. A down-cast `(C)h` to a derived script class gives a null handle when the class is wrong or `h` is null. It never throws. A foreach over `std.vector<C>` needs the variable `C x`.

```hot
using "Actor.h";

class Pt {
    public int x = 1;
    public Pt Clone() { Pt c = new Pt(); c.x = x; return c; } // a plain method
}

class Holder : Actor {
    public Value<Pt> a;                            // a field: new Pt() when you give no initializer

    public int Bump(in Value<Pt> p) {              // a parameter: p is the object of the caller
        p.x = p.x + 1;
        return p.x;
    }

    public void Use() {
        Value<Pt> t = new Pt();                    // a local: the object is on the stack
        Bump(t);
        t = new Pt();                              // a new object at the same address
        Pt h = t.Clone();                          // a counted copy that Clone() makes
    }
}
```

### Storage

The rules are the same for a class with a native base and for a class with no native base. The object has no owner, and its count stays 0.

- A local is `hot::InlineValue<C_Shell>`: the object is on the stack.
- A field is `hot::CellValue<C_Shell>`: the object is in its own allocation. A reload moves the pointer of the cell, so the object keeps its address.
- `std.vector<Value<C>>` holds the objects. The C++ limits apply: the object cannot be copied or moved, so `push_back`, `resize`, `insert`, `erase` and `sort` do not compile. `std.vector<C>` holds counted pointers.
- `Value<C> x;` uses the constructor with no parameters. `Value<C> x = new C(args);` builds the object in its place. Each other initializer is an error.
- `Value<Base>` holds exactly a `Base`: `Value<Base> b = new Derived();` is an error.
- `in Value<C>` is a parameter that takes the object: a value object or a counted pointer.
- `x = new C(args);` gives a new object to a value object: a local, a field, `this.f`, `a.b.f` or an element `vs[i]`. First the arguments are copied, so `x = new C(x.n)` reads the old object. Then the old object dies: its tasks end and its weak references expire. Then the constructor builds the new object at the same address.
- After `x = new C(args);`, each `ref` local and each `foreach (ref ...)` variable that points into an object is stale: a use is an error. A `ref` to a whole local stays valid.
- A member of the native base (`f.Refs()`, `f.Name`) and a native `B*` or `B&` parameter take the value object, as for `C foo;` in C++. Any other native parameter can take an owner, so it is an error: a value, an `&&`, a pack such as `hs.emplace_back(f)`, and a method of a container or an optional.
- If that constructor throws, the storage stays empty. A later use throws `NullReference`, and the end of the storage destroys nothing. The next `x = new C(args);` fills it again.
- A constructor with a `ref`, `out` or `in Value<C>` parameter is an error in `x = new C(args);`: such an argument is not a copy. `p = new C();` on an `in Value<C>` parameter is an error too.
- Do not write `x = new C(args);` in a method of the object `x` itself. The method continues on the new object, and a local reference to the old object is not valid. In an `async` method of that object, the process stops: the task cannot end while it runs.
- These are errors: `Value<C> b = a;` (a copy), `a = b;` between two value objects, `??=` and the compound assignments, a `Value<C>` result, a by-value `Value<C>` parameter, a fixed array `Value<C>[N]` field, and a conversion to a plain `C`, `C?` or `Weak<C>`. An operator of a class cannot return `Value<C>`: return a handle `C`, or use a struct.
- A field holds `Value<C>` in a template only through a heap container: `std.vector`, `std.deque`, `std.list`, `std.forward_list`, `std.map`, `std.unordered_map` or the `eastl` form. `std.array`, `std.optional`, `std.pair` and `std.tuple` of `Value<C>` in a field are errors: the state block moves at a reload. A local can use each form.
- `foreach (var x in vs)` over value objects copies them: write `foreach (ref var x in vs)`. `??` of a value object is an error: a value object is never null.
- A plain `in C` or `ref C` is a reference to a counted pointer. A value object cannot go there: write `in Value<C>`.
- A lambda that uses a value local is an error: the capture would copy it. Capture a handle (`Pt`) or a pointer (`Pt*`).
- At run time, `this` where the code needs an owner throws `a value object cannot get an owner`.
- `Value<C>` of a class of another script module works in the same forms. The module of the class builds the object in the memory of the importer, also after a reload of that module.

### A native counted class by value

A native class is counted when it has a handle contract and it is not a script class or an interface. The contract comes from a `handle` stub on the class or on a native base. It can also come from the `class *;` stub, for a class that is not plain data. `Value<X>` of a class with no contract is `X`.

```hot
using "Actor.h";
using "Object.h";

[native, handle("{T}*"), intrusive("AddRef", "Release")] class Object;

class Smith : Actor {
    public Value<Item> item = new Item(5);          // Item derives from Object

    public override void Tick(float dt) {
        Value<Item> a = new Item(2);
        a = new Item(a.value + item.value);         // a new object at the same address
    }
}
```

- Only a constructor call makes the object: `Value<X> x;` or `new X(args)`. The translator does not call a factory function. It does not add a hidden argument, for example a `Context*`. The translator rejects `Value<X> x;` when the headers show that `X` has no constructor without parameters. The C++ compiler rejects an abstract class.
- A local and a container element are `hot::InlineValue<X>`. A field is `hot::CellValue<X>`.
- Members use `.`. A native `B*` or `B&` parameter takes the object, where `B` is `X` or a base. A script method takes it as `in Value<X>`.
- The errors of a script value object apply: a copy, a result, a by-value parameter, a conversion to `X`, `X?` or `Weak<X>`, and the field forms above. A native parameter that is a `SharedPtr`, a `WeakPtr`, a value, an `&&` or a pack is an error.
- The count of the object has the C++ meaning, and it is 0. A native function that takes a count, for example it makes a `SharedPtr` from the `T*`, deletes the object at its release. The program then crashes.
- An engine weak pointer to the object is safe. It expires when the object dies. A lock of it gives null, because the count is 0.
- `x = new X(args);` builds the new object at the same address. The constructor of a native class gets the arguments as C++ references. Only a plain local variable and another field of `this` are passed as references. Each other argument is a temporary copy. A constructor that keeps a reference to such a copy then holds a dangling reference. The old object dies before the constructor runs. Do not pass a pointer or a view into `x`, for example `x.name.c_str()`.
- The run-time owner checks exist only for script classes. A native method that uses `this` as an owner gets no check.
- Version 1 limit: for a class with a `std::shared_ptr` stub handle, `ref Weapon` is `std::shared_ptr<Weapon>&`. A `Value<Weapon>` cannot go there.
- The member `first` or `second` of a `std.pair<A, B>` has the type `A` or `B`. This holds for a pair local and for the `kv` of `foreach (ref var kv in m)` over a map. A `Value<X>` member then works as any value object: `&p.second`, `p.second.member` and `p.second = new X(...)`. The call `std.get<N>(t)` and `std.get<N>(std.move(t))` of a `std.tuple` or `std.pair` has the same rule with the N-th argument. A loop over a map needs `ref`, because a pair or tuple with a value object cannot be copied.

### Clone

No built-in copy exists. `Clone()` is a plain method that the class can write, with any result type. `x.Clone()` on a class with no `Clone` method is an error: `the class 'Pt' has no built-in 'Clone'`.

### The new forms

| Text | Result |
| --- | --- |
| `new C(args)` on a script class | A handle |
| `Value<C> v = new C(args)` | The object, built in the storage of `v` |
| `new C(args)` on a struct or a native class | The value or the object of the native rule |
| `new Box<S>(args)` on a struct | A `std::shared_ptr<S>` |

### Errors

These uses are errors. The text in quotes is the message of the translator.

| Use | Message or rule |
| --- | --- |
| `Value<Boss> b = a;` for a value object | `a value object cannot be copied: write 'new Boss(...)' to make a new object` |
| `Value<Boss> Make()` for a value object | `'Value<Boss>' cannot be a result: a value object cannot move` |
| `Value<Pt> p = null;`, an assignment of `null` or `return null;` for a value | `a value cannot be null; write $C w` |
| `var x = null;` | `null has no type; write the type` |
| `Value<Cfg> c;` when `Cfg` has only a constructor with parameters | `a value of the class 'Cfg' in field 'c' has no initializer, so the class needs a constructor with no parameters. Add one, or write an initializer` |
| `Value<I>` where `I` is an interface | `Value<C> needs a class: 'I' is an interface` |
| `ref Value<Pt> p` or `out Value<Pt> p` | `a reference to a value of a class is not supported; write $Pt` |
| A value on a module variable | `a module variable cannot hold a value of a class; write $Pt g` |
| A value field of a struct | `the field 'p' of the struct 'Wrap' cannot hold a value of a class; write $Pt p` |
| `a == b` or `a != b` where one side is a value and the class has no `operator==`, also `a == null` | `'==' is not valid for a value of a class: it is never null and it has no identity` |
| `Pt h = a;` where `a` is a `Value<Pt>` | `a value object has no owner: it cannot convert to a counted pointer. Write 'in Value<Pt>' to borrow it` |

To compare two values, write `operator==` in the class (see [Operators](classes.html#operators)), or compare their fields. A struct has a generated field-wise `==` and `!=`. A written `operator==` replaces it. An operator other than `==` and `!=` is an error on a handle.

An `override` must have the same parameter types as the virtual method. `Pt` and `Value<Pt>` are two types. An override of a native virtual method must write the exact C++ signature form. A mismatch is an error that names the rule `override_sig` and shows the form to write. Else the translator reports: `'F' has other parameter types than the virtual method of Base; write 'new' to hide it`.

### Reload

A reload keeps the object of a `Value<C>` field at its address: the loader moves the pointer of the cell. The usual rules for fields apply to the object: see [Hot reload](hot-reload.html). A `Value<C>` field that you add gets its initializer, as any new field does.

## References and pointers

A parameter `ref T x` or `out T x` is a reference. A parameter `in T x` is a const reference. The call has no marker: write `f(x)`. A reference is borrowed: use it in the method, but do not store it in a field.

A C++ `const T*` is `readonly T*` in a script. The old spelling is an error (rule `const_ptr`). A return type `out T` means a C++ `const T&` result. A return type `ref T` stays a `T&` result.

A `T*` or `ref T` local or parameter of a counted class with a weak source keeps a raw C++ pointer. The translator adds an alive check at a read that follows an operation that can free the object. A freed object gives `NullReferenceException`. A class without a weak source gets no check: Urho3D objects have none yet.

A `T*` or `ref T` converts to plain `T` with a count: the result is null when no owner exists or the object is dead. Plain `T` converts to `T*` without a cast. Plain `T` converts to `ref T` or `in T` with a null check. `Value<T>` of a native counted class is the object itself, not a counted pointer: see [A native counted class by value](types-handles.html#a-native-counted-class-by-value).

An `out T x` parameter must have a value on every path. The body assigns it before each `return` and before the end of the body. A loop can run zero times, so an assignment in a loop does not count after the loop. The error is `out parameter "x" is not assigned on every path`. A read before the first assignment gives `out parameter "x" is read before it is assigned`. A parameter `[byval] T x` is a copy. `T& x` is an error: write `ref T x`.

The prefix `&` (address-of) is an optional marker. It is valid only as a whole call argument, also in `new`. It is not allowed in `base(...)`: a constructor parameter ends with the constructor. Pass a value lvalue `x` to a native `T*` parameter as `f(x)` or `f(&x)`: the call writes `hot::as_ptr(x)`. This also holds for a field, `this.x` and a native type in a namespace. The pointer is the address of the real field, not of a copy. Write `&x` when the callee is not a known native `T*`: a `void*`, a template, a script function or an unknown callee. The call then gets the raw address `std::addressof(x)`. `&x` of a `T` gives `T*`. `&p` of a `T*` gives `T**`. `var p = &x;` is an error: a pointer that the callee keeps to a field is not valid after a reload, because the state block moves. A pointer to a local or a parameter is valid until the function returns: a native callee or a native constructor must not keep it. `*e` reads through an iterator, an `std.optional`, a smart pointer or a handle. [Native interop](native-interop.html) shows the forms for a handle.

`ref var r = x;` makes a reference local. `var r = x;` copies a value of a native type or a struct. For a `Value<C>` of a script class it is an error: a value object cannot be copied.

```hot
using "Actor.h";

class Bullet {
    public int dmg = 1;
}

class Mover : Actor {
    public Bullet shot = null;
    public int n = 0;

    public void Split(float total, ref float half, ref int calls) {
        half = total / 2.0;
        calls++;
    }

    public void Make(ref Bullet b) { b = new Bullet(); }            // b is the handle itself

    public override void Tick(float dt) {
        float h = 0.0;
        int calls = 0;
        Split(dt, h, calls);                              // no marker
        Make(shot);

        ref var r = n;                                       // a reference, not a copy
        r = 2;
        var copy = n;
        std.vector<int> xs = std.vector<int>();
        foreach (ref var x in xs) x = x + copy;
        foreach (ref var x in xs) calls += x;
    }
}
```

A `ref C` parameter is a reference to the handle, so the callee can rebind it. A single `C*` of a script class is an error: write `C`. A native handle type keeps the raw `T&` and `T*`.

### Pointer fields

A field or a module variable `T*` of a native class is stored as `hot::CheckedPtr<T>`. It is a weak pointer. It does not keep the object alive and it reads `null` after the object dies. It keeps its target across a reload. `p.M()` and `*p` throw `NullReferenceException` on a null or dead pointer.

`T` needs a weak source:

| Weak source | Raw `T*` assignment | Handle assignment |
|---|---|---|
| A class with `std::enable_shared_from_this` | yes (`NullReferenceException` if no `shared_ptr` owns the object) | yes |
| A stub with `handle("std::shared_ptr<{T}>")` and no `enable_shared_from_this` | no | yes |
| A stub with `handle` and `weak_handle` (see "Custom handles") | no | yes |
| A `hot::weak_ref_traits<T>` specialization of the host | only with `from_raw` | yes |

A `T*` of an intrusive stub stays the handle. A pointer to a class with no weak source is a borrowed finding. A reference field, a pointer to a builtin or enum, and `Weak<T>` on a pointer field are errors. See "Pointer fields" in [Borrowing](borrowing.html) for the error texts.

[Borrowing](borrowing.html) lists every place where a reference or a pointer is allowed.

Not supported: generics in script code, `::`, `->` and brace initializers. Write `T(args)` instead of `T{args}`.
