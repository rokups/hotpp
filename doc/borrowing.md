---
layout: default
title: Borrowing
nav_order: 6
group: Hot script
---

A borrowed value is a reference or a pointer to an object that something else owns. A script can use it during one call. A script cannot store it.

## Parts of this guide

This guide has 2 pages. This page covers what borrowing is, where it is allowed and rejected, and handles.

- [Borrowed locals, calls and fixes](borrowing-locals.html): borrowed locals, borrowed values in calls, the escape hatch and quick fixes.

## What borrowing is

A value (`Vec3`) is a copy. A handle (a script class, or a native class with a stub) is a smart pointer. A borrowed value is a `ref` or `in` parameter, a `T*` or a `ref` local. The state block of a script object moves when the script reloads. A stored pointer into the block would dangle. A handle is safe: its pointee does not move.

```hot
using "Actor.h";

class Hero : Actor {
    public Vec3 home;                      // value: a copy in the state block
    public Hero buddy = null;              // handle: safe to store
    public void Move(ref Vec3 to) { }         // borrowed: valid during the call
}
```

The stale rule, the pin and the moved-local rule are in [Borrowed locals](borrowing-locals.html#stale-borrows).

## Where borrowing is allowed

| Position | Example | Allowed |
|---|---|---|
| Parameter | `void F(ref Vec3 v)`, `void F(Vec3* v)` | yes |
| Local | `out var r = x;`, `ref var r = x;`, `Vec3* p = a.Best();`, `var p = a.Best();` | yes |
| `catch`, lambda parameter, `foreach` | `catch (std.exception e)`, `(ref Vec3 v) => ...`, `foreach (ref var x in xs)` | yes |
| A value lvalue in a call to a native `T*` parameter | `Nudge(x)`, `Nudge(&x)`, `Peek(this.pos)` | yes: the call writes `hot::as_ptr(x)`. The marker `&x` is optional and works for any callee |
| A `T*` parameter passed on in a call, `new` or `base(...)` | `f(p)`, `new Hero(p)` | yes |
| Field of a native class with a weak source | `Weapon* last;` | yes: stored as a checked pointer (see "Pointer fields") |
| Field of another type, return type, collection element, lambda capture | `ref Vec3 last;`, `() => p.x` | no |

```hot
using "Actor.h";
class Hero {
    public Hero(int* n) { }
    public void Show(ref Vec3 p) { }
    public void Run(ref Vec3 pos, int total) {                   // parameter
        try { Show(pos); }
        catch (std.exception e) { Show(pos); }   // catch
        var f = (ref Vec3 v) => { Show(v); };        // lambda parameter
        std.vector<int> xs = std.vector<int>();
        foreach (ref var x in xs) x = x + 1;              // foreach
        ref var r = total;                                // local reference
        var h = new Hero(null);                        // null for a T* parameter
    }
}
```

## Where borrowing is rejected

A field, a return value, a collection element and a lambda capture are errors. The prefix `&` is valid only as a whole call argument: `var p = &x;` is an error. A native callee that keeps a pointer to a field gets a pointer that is not valid after a reload, because the state block moves. A pointer to a local or a parameter is valid until the function returns: a native callee or a native constructor must not keep it. A method that gives access to a value struct returns `ref T` or `T?`, not `T*`: see [Type design](type-design.html#lifetime-of-a-ref). A `struct` field of the move-only type `std.unique_ptr<T>` is also an error, because a copy of a struct copies each field. A class field of that type is valid (see [Move-only fields](hot-reload.html#move-only-fields)). A pointer field of a native class with a weak source is the exception (see "Pointer fields").

```hot
// error
using "Actor.h";
class Bad {
    public Vec3 last;
    public Vec3* ptr;                          // pointer to a value type
    public std.vector<Vec3*> all;              // collection element
    public void Run(ref Vec3 v) {
        var f = () => { v.x = 1; };     // capture
    }
}
struct Kit {
    public std.unique_ptr<Vec3> own;           // move-only struct field
}
```

```
a field cannot hold a pointer to the value type 'Vec3': nothing owns it, so the pointer can dangle. Use a value, or a pointer to the object that owns it
a collection element cannot hold a borrowed pointer or reference to 'Vec3'. Declare a stub ...
the lambda captures 'v', a borrowed pointer or reference. A closure cannot keep it. Copy the value or use a handle
a struct field of move-only type 'std::unique_ptr<Vec3>' is not supported: a copy of a struct copies each field. Use a class
```

## Handles and borrowing

`.` on a handle means a member of the pointee. Pass `h` for a handle parameter, or for a native `T*` or `T&` parameter: the translator converts the handle (see "Native objects as parameters" in `native-interop.md`). The conversion needs the exact class of the parameter. For a handle of a derived class, write the cast `(T*)h` for a `T*` and `*h` for a `T&`. The cast does not test for null: a null handle gives a null pointer. A null handle throws `NullReference` at the first use. A `ref` parameter of a script class is a reference to the handle, so the callee can rebind it. `this` is not a variable: copy it to a local first. An intrusive stub is an exception: its `T*` is the handle, so a field can have it.

```hot
using "Actor.h"; using "Weapon.h"; using "Armory.h"; using "Object.h";
[native, handle("std::shared_ptr<{T}>")] class Weapon;
[native, handle("{T}*"), intrusive("AddRef", "Release")] class Object;

class Hero : Actor {
    public Hero buddy = null;
    public Object* rc = null;                           // intrusive: the pointer is the handle
    public void Pair(ref Hero dst) { dst = buddy; }   // dst is the handle itself
    public void Join(ref Hero other) { }
    public void Run(ref Armory a, Weapon h) {
        a.Use(h); a.Hit(h);              // native T* parameter, native T& parameter: the plain handle
        a.Use((Weapon*)h); a.Hit(*h);    // the same, written out
        Hero me = this; Join(me);        // this is not a variable: pass a copy
    }
}
```

An override can take a native `Weapon*` or `Weapon&` as the plain handle `Weapon`. The body then owns a handle, not a borrowed pointer. See "Parameter forms of an override" in `inheritance.md`.

A `Weapon*` field is not a finding when `Weapon` has a weak source. The field is a checked pointer (see "Pointer fields"). A `Weapon*` field of a class with no weak source is a finding. `Hero*` of a script class is always an error. The `this` error shows after the other errors are fixed.

A weak handle `Weak<T> x` does not keep its object alive, so it breaks a cycle of handles. Each read locks it for one statement. So `ref var r = x.hp` is an error: the reference dangles. See "Weak handles" in `types-handles.md`.

```hot
// error
using "Actor.h"; using "Mesh.h"; using "Armory.h";
[native] class Mesh;
[native, handle("std::shared_ptr<{T}>")] class Weapon;

class Hero : Actor {
    public Mesh* last;
    public Hero* buddy;
    public void Join(ref Hero other) { }
    public void Run(ref Armory a, Weapon h) {
        Join(this);
    }
}
```

```
a field cannot hold a borrowed pointer or reference to 'Mesh'. Declare a stub with 'handle' or 'intrusive' for 'Mesh', or use a value
a pointer to the script class 'Hero' is not allowed: use 'Hero' (a handle)
'this' cannot bind to the reference parameter 'other' of the script class 'Hero'. Copy it to a local first: 'Hero me = this;'
```

## Borrowed pointers of a counted class

A `T*` or `ref T` local or parameter of a counted class with a weak source keeps a raw C++ pointer. The translator adds an alive check at a read that follows an operation that can free the object: a call, `new`, or a write to a non-local. A freed object gives `NullReferenceException`. A class with no weak source gets no check. Urho3D objects have no weak source yet.

Limits: `p.Foo(Kill())` is not protected. A pointer that a `for` init or a `case` declares is not tracked. A lambda is not tracked.

Conversions:

- `T*` or `ref T` to plain `T` takes a count. The result is null when the object has no owner or is dead.
- Plain `T` to `T*` is implicit.
- Plain `T` to `ref T` or `in T` has a null check.
- `Value<T>` of a native counted class is the object itself, not a counted pointer: see [A native counted class by value](types-handles.html#a-native-counted-class-by-value).

A script writes `SharedPtr<T>` as plain `T` (the same type) and `WeakPtr<T>` as `Weak<T>`. A script writes `readonly T*` for a C++ `const T*`. The old `const T*` is an error (rule `const_ptr`). A return type `out T` is a C++ `const T&` result. A return type `ref T` stays.

## The unsafe block

An `unsafe { ... }` block statement allows these operations:

- pointer arithmetic, a pointer index, and a pointer cast (also from `void*`)
- a union field
- `operator->` or `operator*` of a type that is not a contract type

The contract types are `std::unique_ptr`, `std::shared_ptr` and a stub with `handle` or `raw_pointer`. A `T*` class field stays safe. A use of a null `std.unique_ptr<T>` throws `NullReferenceException`.

## Pointer fields

A field or a module variable of type `T*` is allowed when `T` is a native class with a weak source. The translator stores it as `hot::CheckedPtr<T>`. The pointer is weak: it does not keep the object alive. It reads null after the object dies. It keeps its target across a reload.

A class with a raw pointer field needs a destructor that uses the field. A field of type `std.vector<T*>` or `std.map<K, T*>` is also a raw pointer field. The destructor must name the field: it can delete the object, set the field to `null`, pass it on, or read it. This way the user decides who frees the object. A class with no destructor, or a destructor that does not name the field, is an error at the field. A handle, a `std.shared_ptr`, a `std.unique_ptr`, an intrusive handle and a `const char*` are not raw pointer fields. A script class in an import has this check only in the module that owns it. A `[weak]` tag does not turn the check off.

```
class Tool : Widget {
    public Mesh* mesh;
    public ~Tool() { mesh = null; }
}
```

A weak source is one of these:

- The class derives from `std::enable_shared_from_this`.
- A stub gives the class a non-intrusive `handle` or `weak_handle`.
- The host specializes `hot::weak_ref_traits<T>` (see "Custom handles" in `types-handles.md`).
- A stub has the attribute `weak_source("Base<{T}>")` (see "A class that no handle owns").

```hot
using "Actor.h"; using "Equip.h";

class Hero : Actor {
    public Charm* target = null;                  // a checked pointer
    public override void Tick(float dt) {
        target?.Bump(1);   // a dead target reads as null: the call does nothing
    }
    public ~Hero() { target = null; }
}
```

The use is the same as for a pointer. `p == null`, `p = null`, `p.M()`, and `Use(p)` for a native `T*` parameter work. A call on a null or dead pointer throws `NullReference`. A native call that returns a raw `T*` can assign to the field when the class has `std::enable_shared_from_this`. An object that no `std::shared_ptr` owns throws `NullReference` at the assignment. A class with a non-intrusive stub and no `enable_shared_from_this` accepts a handle only: `p = h;`.

The object can die while a native call uses it. A native `T&` from `*p` is borrowed, like a raw pointer. Do not keep it.

A field with an intrusive stub stays the handle: `Object*` is the handle (see above). These forms are errors:

| Form | Error |
|---|---|
| A reference field | `"&" is not a type suffix; write ref T x`. A field cannot be a reference. Use `T*` or a value. |
| `int* p;`, `byte* b;`, a pointer to an enum | `a field cannot hold a pointer to the value type 'int': nothing owns it, so the pointer can dangle. Use a value, or a pointer to the object that owns it` |
| `[weak] Weapon* w;` | `a pointer field is already a weak reference: remove '[weak]'` |
| `Mesh* m;` where `Mesh` has no weak source | `a field cannot hold a borrowed pointer or reference to 'Mesh'. Declare a stub with 'handle' or 'intrusive' for 'Mesh', or use a value` |
| `Weapon**`, `void*`, a return type or a collection element `Weapon*` | the borrowed message above |

A pointer to a script class is still an error. Use the handle `Hero`.

### A class that no handle owns

Some native classes have no owner that a script can see. They do not derive from `RefCounted`, no `std::shared_ptr` owns them, and a stub with a handle does not fit. Examples are `ImFont` and `ConnectionCloser`. A raw pointer to such an object can dangle. The attribute `weak_source` marks the class as a weak source. The class has no `handle`, `intrusive` or `value`. The text is the base of `hot::weak_ref_traits<T>` and has `{T}`. The module header writes the traits.

```
[native, weak_source("hot::registered_weak_ref<{T}>")] class ImFont;
```

The runtime has `hot::registered_weak_ref<T>` and `hot::weak_registry<T>` (`hot/runtime/weak_registry.h`). The host calls `hot::weak_registry<T>::add(p)` when an object starts to live. The host calls `remove(p)` before it dies. A field `T*` is then a checked pointer. It reads null after `remove(p)`. A new object at the same address does not revive an old pointer. A raw pointer that the host did not add throws `NullReference` at the assignment.

The rules:

- The host must call `add` and `remove` for each object. A missing `remove` leaves a dangling pointer: the registry cannot see the death.
- The registry is one for each class in the whole process. Its storage is in the host runtime, so a script module reads the same registry as the host. Rebuild a module that you built with an older header. `add` and `remove` can run on any thread.
- A host that reads the field with `hot::field_ptr<hot::CheckedPtr<T>>` writes the same specialization: `template <> struct hot::weak_ref_traits<T> : hot::registered_weak_ref<T> {};`
- A different base is possible for a class with its own token: the base needs `strong_type`, `weak_type`, `to_weak`, `lock` and, for an assignment from `T*`, `from_raw` (see `checked_ptr.h`).
- `weak_source` is an error on a stub with `handle`, `intrusive` or `value`, on `class *`, and without `{T}`.

A pointer field of a class with a weak source still needs the destructor rule above.
