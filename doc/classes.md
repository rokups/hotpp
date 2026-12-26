---
layout: default
title: Classes
nav_order: 8
group: Hot script
---

A class holds fields and methods. A bare name reaches a member of `this`. This works everywhere: in classes, in structs, before a `.` and for native members of the base class. Write `this.` only to pick the member when a parameter or a local has the same name.

The compiler resolves a bare name in this order:

1. A local or a parameter.
2. A script member: this class first, then the base classes. A `static` method of the class chain is a script member.
3. A native member of the base class. A module variable of the same name wins over it.
4. A free function, a module variable, a type, a native global or a namespace. A free function and a module variable cannot have the same name.
5. The helper functions `enumerate` and `range`.

## Parts of this guide

This guide has 2 pages. This page covers fields, methods, short bodies, constructors, destructors, properties and structs.

- [Mutual use, this and access words](classes-use.html): classes that use each other, `this` as a value, access words and renamed fields.

## Fields and methods

A field can have an initializer. A method that does not override a native method is a plain script method. An `abstract` method has no body (see [Abstract methods](inheritance.html#abstract-methods)). A class can also implement an interface (see [Interfaces](inheritance.html#interfaces)).

```hot
class Counter {
    public int count = 0;
    public std.string label;           // default value

    public void Add(int n) { count += n; }
    public int Get() { return count; }
    public void Set(int count) { this.count = count; }   // this. tells the field from the parameter
}
```

A method name without a call is a method group. A bound method group is valid where a lambda is valid, for example `Subscribe(this, HandleHit)`. See [Method groups](lambdas.html#method-groups).

Do not write `const` on a field or on a method. A field is never const. A method has no `const` after the parameters. The translator infers the constness of a local variable and of a parameter in the body. A `virtual` or `override` method takes its constness from the native base. The error is `const is inferred; remove it`.

## Method modifiers

`readonly` on a method says that the method does not change the object. A body that assigns a field, or that calls a method that does, is an error: `readonly method 'A' changes the object through 'n'`. The rules:

- An index, `front()`, `back()`, `at()` and a call of a native `const` method on a field are reads. A native method that is not `const`, or that has no facts, counts as a write.
- A write through a handle field, a `ref` to a field and a field at a `ref` parameter or at a native parameter count as writes.
- A call of a method of a field with a script class type is a read when that method is `readonly`. For another method the check is conservative: a body that has a native call or an index on a field (`return (int)xs.size();`) counts as a write. Write `readonly` on the called method.
- `begin()`, `rbegin()` and `data()` of an own `std` field count as writes, because the result can change the elements. A method of a native class with a `const` and a non-`const` form counts as a write too.
- An inherited field, an inherited method and a property accessor count only for a sure write: an assignment, or a call that changes a `std` container.
- When more than one overload can take the number of arguments, the call is an error only when each of them writes.

`readonly` is about the object only. The method can change a module variable.

`internal` on a method hides it from a script that imports the file. The class and its other methods stay visible. A call from the importer is an error.

```hot
class Counter : Actor {
    public int n = 4;

    public readonly int Twice() { return this.n * 2; }
    internal int Secret() { return 7; }
}
```

`override` marks a method that replaces a parent method or implements an interface method. A method that implements a script interface method needs `override` or `sealed override`. See [Interface implementation](inheritance.html#implementation).

For `sealed`, see [Inheritance](inheritance.html#sealed-methods).

## Short bodies and default values

`=>` gives a method or a read-only property an expression body. A parameter can have a default value. Put it on the first declaration. Constructors and destructors need a block body.

```hot
class Calc {
    public int bonus = 2;

    public int Double(int x) => x * 2;
    public int Bonus => bonus * 10;                 // read-only property
    public void Log(int x) => std.printf("%d\n", x);
    public int Add(int a, int b = 1, int c = 0) { return a + b + c; }
}
```

A default value is an error on a `virtual` or `override` method. A struct constructor cannot have a default for every parameter. Calls from script code and the engine factory use the default value. It is not part of the reload key, so a change of a default value does not need a new key.

## Method overloads

A class can have two or more methods with one name and different parameter types. C++ selects the overload by the argument types of the call.

```hot
class Scorer {
    public int Score(int x) => x * 2;
    public int Score(float x) => 1000;
    public virtual int Kind(int x) => 1;
    public virtual int Kind(std.string s) => 2;
}

class Child : Scorer {
    public override int Kind(int x) => 10;   // replaces Kind(int) only
}
```

- Each overload has its own slot. The key of the slot is the name and the parameter types, for example `Score__ov_int32_Ut`. A name with one method keeps the plain key, so its slot does not change.
- The signature part of the key is injective. A letter or a digit stays. `_` becomes `_U`, `::` becomes `_S`, and `<`, `>`, `,`, `*`, `$`, `[`, `]` become `_L`, `_G`, `_C`, `_P`, `_H`, `_A`, `_B`. Another character becomes `_X` and two hex digits. `_N` separates two parameters, and `_V` is no parameter. So `f(Foo_Bar)` (`f__ov_Foo_UBar`) and `f(Foo, Bar)` (`f__ov_Foo_NBar`) have two keys.
- A reload can add an overload, remove one or change a parameter type. A live object keeps its fields.
- When a name gets a second overload, the first overload gets a new key. Its old slot becomes a removed function. Code of an older generation that calls the old slot gets the default result of a removed function (see [Hot reload](hot-reload.html)).
- An `override` replaces the parent overload with the same parameter types.
- The pass mode (`ref`, `in`) does not make two overloads. `C` (a handle) and `Value<C>` (an owned object) are two types.
- A static method can have overloads. Its key is `<Class>::<name>__ov_<sig>` in the function table of the unit. An importer calls each overload.
- A free function can have overloads too (see [Free functions](module-level.html)).
- A struct method can have overloads. A struct method is a C++ member of the struct, so it has no key.
- A constructor can have overloads (see [Constructors and destructors](#constructors-and-destructors)).
- `base.Name(args)` calls the parent overload that the argument types select. The forwarder `<Parent>__<name>__ovbase` makes a direct call, also to a parent in an imported unit.
- An operator has no overloads.

| Mistake | Error |
|---|---|
| Two overloads with the same parameter types | `function '<name>' is declared twice with the same parameter types` |
| A child class adds an overload to a name of the parent | `function '<name>' adds an overload to the overloads of '<parent>'; declare all overloads of a name in one class` |
| More than one overload fits the call | `the call of '<Class>.<name>' fits more than one overload. Convert the argument to the parameter type of one overload` |

The errors are the same for a static method, a free function and a struct method. The call of a struct method has only the method name in the error.

## Constructors and destructors

The constructor has the class name. The destructor starts with `~`. `new` calls a constructor. `new Helper()` gives a handle, and `new Helper()` gives a value. `Helper()` without `new` is an error.

```hot
class Counter {
    public int count = 0;

    public Counter(int start) { count = start; }
    public ~Counter() { std.printf("gone %d\n", count); }
}

class User {
    public Counter c = null;

    public void Make() {
        c = new Counter(10);
    }
}
```

A reload does not run a constructor again. A changed constructor body applies to new objects only. If a constructor body throws, the object is deleted and the destructor still runs. A class has one destructor. Two overloads cannot differ only in the pass mode of a parameter.

The `__` prefix is reserved. Do not start the name of a field or a parameter with `__`.

## Properties

A property has accessors. `get; set;` makes an automatic property. In a custom setter, `value` is the new value.

```hot
using "Actor.h";

class Gauge : Actor {
    public float Hp { get; set; } = 50.0;          // automatic
    public float MaxHp { get; } = 100.0;           // read only
    public int Level { get; private set; } = 1;    // private setter
    public float raw = 0.0;
    public float Shield {                          // custom accessors
        get { return raw; }
        set { raw = value < 0.0 ? 0.0 : value; }
    }
    public float Armor {                           // expression bodies
        get => raw * 2.0;
        set => raw = value / 2.0;
    }
}
```

An accessor body can be an expression: `get => e;` is `get { return e; }`, and `set => e;` is `set { e; }`.

A `get` of a value type gives a copy. A change to that copy has no effect, so it is a compile error: `the property 'L' gives a copy of its value, so this change has no effect`. These forms change the copy:

- An assignment, a compound assignment, `++` or `--` on a member or an element: `P.x = 1`, `L[0] = 1`, `T[0] = 'a'`.
- A call of a method that changes the object: `L.push_back(1)`, `L.clear()`, `P.Bump()`. A const native method and a script struct method that does not change the object are reads: `L.size()` is valid.
- `ref var r = L;` and `foreach (ref var e in L)`. A `ref` to an element (`ref var r = L[0];`, `foreach`) is an error only for an element of a value type or a builtin type. A `ref` to a handle element or a smart pointer element writes through it to its object, so `foreach (ref var e in VF) { e.fld = 1; }` is valid.

An assignment to the whole property calls the setter, so `L = v;` and `T += "x";` are valid. A property of a handle type gives the handle, so `H.T = "y";` changes the object. A pointer, a smart pointer, a class with `operator->` and a handle pass a write to the object that they point to. Thus `N.ptr.x = 1;` (a pointer member) and `SP.val = 1;` (a `std.shared_ptr`) are valid. To change a part of a value, copy the value to a local, change the local, then assign the local to the property: `var c = L; c.clear(); L = c;`. A [static property](#static-properties) follows the same rules: `SS.x = 1;` and `C.SS.x = 1;` are errors.

A container that holds its elements by value keeps them in the copy. This is true for `std.vector`, `std.deque`, `std.array`, a fixed array `T[N]` and the value of a `std.map`. Thus `L[0].x = 1;`, `L[0].Bump();`, `L[0] = s;` and `M[1] = 2;` are errors. `L.front() = 1;`, `L.back().x = 1;` and `L.at(0) = 1;` are errors too, because the standard containers give a reference from these methods. A value optional `S?` or `std.optional<S>` holds its value too: `Q.x = 1;` is an error. An element that is a handle, a pointer or a smart pointer passes the write to its object: `VF[0].T = "a";` for a `std.vector<Foo>` of a class `Foo` is valid.

These forms stay valid, because the translator cannot prove the copy:

- A member of a native class: `Hd.a[1] = 2;`. The translator does not know the native member types.
- A native method of an element: `VN[0].Set(1);` for a `std.vector<V3>`. The probe does not ask about the element type.
- A method other than `front`, `back` and `at` that gives a reference, for example `O.get() = 1;`.
- A container type that the translator does not know: a `std.list`, a span, a native container class.

## Structs

A `struct` is a value type: a copy is a real copy. A bare `class` name is a value that owns its object, and `C` is a handle. See [Value uses](types-handles.html#value-uses).

A struct with the base `Exception` is an exception type. See [Script exception types](statements-errors.html#script-exception-types).

```hot
struct Point {
    public float x = 0.0;
    public float y = 0.0;
}

struct Stats {
    public float hp = 100.0;
    public float Effective() => hp * 2.0;   // bare field in a struct
}

class Holder {
    public Point p;
    public Stats s = Stats();

    public void Copy() {
        Point q = p;            // a copy
        q.x = 1.0;
    }
}
```

A script type cannot have the name of a C++ type from a `using` header. This applies to a class, a struct and an enum. The module would bind to the member functions of the host type and corrupt memory. The translator stops with this error:

```
the script type 'Item' has the same name as a C++ type from the header 'Object.h'. Rename the script type.
```

## Static methods

A `static` method belongs to the class and has no object. Write `static` before the return type. A struct can have static methods too.

```hot
class Hero : Actor {
    public int hp = 0;

    public static int Clamp(int v, int top) { return v > top ? top : v; }

    public override void Tick(float dt) {
        hp = Clamp(hp + 1, 100);       // bare name inside the class
    }
}

class Spawner : Actor {
    public override void Tick(float dt) {
        int h = Hero.Clamp(150, 100);  // class name outside the class
    }
}
```

The body has no `this` and cannot use a field of the class. It can call other static methods and free functions. It can read and write a module variable and a static field. The word `static` combines with access words (`public`, `private`) only.

Call forms:

- `C.F(x)` works everywhere.
- A bare `F(x)` works inside the class `C` and inside its script subclasses.
- `D.F(x)` works when `D` is a script subclass of `C` and `C` has the static method `F`.
- `C.F(x)` works in another module that imports `C`. The call goes through `hot::call_fn` to the owner module.
- A lambda in the class can call `F(x)` and `C.F(x)`.
- `obj.F(x)` is an error.
- A field or a property can have the name of its own class, as in `public Item? Item`. `Item.F(x)` then calls the static method `F`, if the class has `F` and has no method `F` of the object. Otherwise `Item` is the member. A local or a parameter `Item` always wins.

The translator writes a static method as a plain C++ `static` function. The name is `<Class>__s_<name>`. For `Clamp` in `Hero`, the name is `Hero__s_Clamp`. The function has no slot, no thunk and no manifest entry. The host cannot call it through `Loader::thunk`. Put the call in an instance method if the host must start it.

A class or a struct can have static fields and static properties. See [Static fields](#static-fields) and [Static properties](#static-properties).

### Class constants

`static const T Name = value;` in a class or a struct is a class constant. The types are the types of a [module constant](module-level.html#module-constants): a number, `bool`, an enum, `const char*`, a native class, or a native constexpr call.

```hot
class Weapon : Actor {
    public static const float MaxRange = 50.0f;
    private static const int Ammo = 30;
    public int Pick(int v = Ammo) { switch (v) { case Ammo: return 1; default: return 0; } }
}
float F() => Weapon.MaxRange;
```

- Write `C.Name` anywhere. In `C` and in a script child of `C`, the bare `Name` also works.
- A parameter or a local with the same name hides the constant in its function. `C.Name` still works there.
- A `case` label, a default value and another constant can use a class constant.
- `private` keeps the constant in `C`. `protected` keeps it in `C` and its script children.
- An importer sees a public or protected constant. A new value changes the interface hash.
- The translator writes `static constexpr` at file scope with the name `<Class>__<Name>`. A type that is not a literal type (a string class, a vector) gets `static const`.
- A reload gives the new value, as for a module constant.
- `const T Name` without `static` in a class is an error.

| Code | Error |
|---|---|
| `obj.F(x)` | `'F' is a static method; call it as 'C.F(...)'` |
| `var f = C.F;` or `var f = F;` | `'F' is a function; call it, or write a lambda` |
| `Take(C.F)` or `Take(F)` with a static `F` | `'F' is a function; call it, or write a lambda`. A static method is not a method group |
| `static async void F()` | `an async function needs an object; remove 'static'` |
| `static virtual` or `static override` | `'static' and 'virtual' cannot combine` (the same for `override`) |
| A `static` constructor | `a constructor cannot be 'static'` |
| A `static` member of an interface | `an interface member cannot have the modifier 'static'` |
| Two static methods with the same parameter types | `function '<name>' is declared twice with the same parameter types` |
| A static method and a method with one name | `function '<name>' is declared twice (a static method and a method)` |
| A call of a function in a field initializer | `a field initializer cannot call the function '<name>': the prototype of the function comes after the class` |
| A call of a function in a default argument | `a default argument cannot call the function '<name>': the prototype of the function comes after the declaration` |

A static method can have overloads (see [Method overloads](#method-overloads)).

### Static fields

`static T Name;` or `static T Name = value;` in a class or a struct is a static field (gap G23). It has one instance for the program.

```hot
class Spawner : Actor {
    public static int count_ = 0;
    private static float scale_ = 1.0f;
    public override void Tick(float dt) { count_++; Spawner.count_ += 2; }
    public static int Count() => count_;
}
int F() => Spawner.count_;
```

- A static field is a module variable of the owner module with the name `<Class>__<Name>`. The module block holds it.
- The types, the initializer rules and the errors are the ones of a [module variable](module-level.html#module-variables).
- Write `C.Name` anywhere. In `C` and in a script child of `C`, the bare `Name` also works. A lambda and a static method can use it.
- A parameter or a local with the same name hides the field in its function.
- `private` keeps the field in `C`. `protected` keeps it in `C` and its script children.
- An importer reads and writes a public or protected static field through `hot::mod_var`. The owner module keeps the storage.
- The interface hash changes when a public or protected static field is added, removed or retyped. A private one is not in the interface.
- A reload keeps the value of a static field. A value that never changes is a `static const`: a reload then gives the new value from the source.
- Native code has no access to a static field.

### Static properties

A static property has the syntax of a [property](#properties) with `static` before the type.

```hot
class Spawner : Actor {
    public static int count_ = 0;
    public static int Count { get { return count_; } set { count_ = value; } }
    public static int Made { get; private set; } = 0;    // automatic
    public static int Twice => count_ * 2;               // read only
}
void F() { Spawner.Count = 5; Spawner.Count += 1; int t = Spawner.Twice; }
```

- The translator makes the static methods `get_<Name>` and `set_<Name>`. `get; set;` adds a hidden static field `<Class>____p_<Name>`.
- A read is a call of `get_<Name>`. A write statement is a call of `set_<Name>`: `C.P = e`, `C.P op= e`, `C.P++` and `C.P--`.
- Another write is an error, for example `int a = (C.P = 1);`. The error is `a write of the static property 'C.P' must be a statement`.
- A write without a `set` gives `'C.P' has no 'set'`. A read without a `get` gives `'C.P' has no 'get'`.
- The access of each accessor is the access of its static method. An importer calls the accessors through `hot::call_fn`.
- The interface hash changes when a static property is added, removed or retyped.

### Static methods and reload

A static method has no slot. A reload replaces the code of the whole module. The next call of `C.F(x)` runs the new body. A change of the signature is a normal code change, because a caller in the same module changes with it. A static method of an imported class follows the class (see [Imports](module-level.html#imports)).

A reload keeps the value of a static field when its name and its type stay. A new type resets the field to its initializer. A static property follows its accessors and its field.

## Operators

A class or a struct can define operators. An operator is a member method. Its left operand is `this`. The right operand is the parameter. There is no operator outside a type.

```hot
struct Vec2 {
    public float x = 0.0;
    public float y = 0.0;
    public float[2] data;

    public Vec2(float ax, float ay) {
        x = ax;
        y = ay;
    }

    public Vec2 operator+(in Vec2 o) { return Vec2(x + o.x, y + o.y); }
    public Vec2 operator-() { return Vec2(-x, -y); }
    public Vec2 operator*(float f) { return Vec2(x * f, y * f); }
    public bool operator<(in Vec2 o) { return x < o.x; }
    public bool operator>(in Vec2 o) { return x > o.x; }
    public ref float operator[](int i) { return data[i]; }
}

class Holder {
    public void Use() {
        Vec2 a = Vec2(1.0, 2.0);
        Vec2 b = Vec2(3.0, 5.0);
        Vec2 c = a + b;
        c += b;             // generated from operator+
        c *= 2.0;           // generated from operator*
        Vec2 d = -a;
        a[0] = 4.0;         // the ref result is an lvalue
        bool less = a < b;
        bool same = a == b; // generated field-wise ==
        bool diff = a != b; // generated from ==
    }
}
```

These operators are allowed:

- Binary: `+ - * / % & | ^ << >>`.
- Compare: `== < > <= >=`. Each one returns `bool`.
- Index: `[]`. It takes one parameter and does not return `void`.
- Unary: `+ - ! ~`. A unary operator takes no parameter. `+` and `-` can have both forms. They are two different operators.

Rules:

- A type has one operator for each symbol. There are no overloads.
- `!=` comes from `==`. The compound forms (`+=`, `-=` and the others) come from the binary operators. A compound operator exists when the binary operator returns the own type.
- The ordering uses single operators. `<` needs `>`, and `<=` needs `>=`. There is no `<=>`.
- A struct has a generated field-wise `==` and `!=`. A written `operator==` replaces it.
- A `Value<C>` object has no `==` unless the class writes `operator==`. See [Value uses](types-handles.html#value-uses).
- An operator does not apply to a handle (`C`) or to an optional (`C?`). The only exception is `==` and `!=`, which compare the identity of two handles.
- The right operand of an operator on a `Value<C>` object must be a value. `a + null`, `a + h` and `a < h` (`h` is a handle) are errors. `a == null` and `a == h` keep the error of the value compare. A value of an unrelated class is also an error.
- An operator of a class cannot return `Value<C>`: a value object cannot be a result. Return a handle `C`, or write a struct. A compound operator (`+=`) exists only in a struct that declares the binary operator, and only when the operator returns that struct. `d += x` is an error when `d` is a subclass and `operator+` comes from the parent. `a += b` is an error when the type has no `operator+`, or when `operator+` returns another type. The plain `d + x` works on a subclass. Its result has the type that `operator+` returns.
- `a[i] = v`, `a[i] += v` and `a[i]++` need `ref T operator[]`. An `operator[]` that returns a value gives a temporary, so the write is an error.
- A comparison, and any operator with a value return, cannot change the object. A write to a field in its body (`x = 1`, `x += 1`, `x++`, `this.x = 1`, `arr[i] = 1` on a stored array or container) is an error. A call of a function of the type that writes a field is also an error. Only an operator that returns `ref T` can write. The generated member of the operator is `const`.
- A function cannot use the name of an operator identifier (`op_add`, `op_index` and the others). Write `operator+`.

The translator reports these errors. The text in quotes is the message.

| Source | Message |
| --- | --- |
| `bool operator!=(in V o)` | `operator '!=' is generated from 'operator=='; remove it` |
| `V operator+=(in V o)` | `operator '+=' is generated from 'operator+'; remove it` |
| `operator<` with no `operator>` | `operator '<' needs 'operator>'` |
| `int operator==(in V o)` | `operator '==' must return bool` |
| `void operator[](in int i)` | `operator '[]' cannot return void` |
| `V operator*()` | `operator '*' takes one parameter` |
| `bool operator!(in V o)` | `operator '!' takes no parameter` |
| Two `operator+` in one type | `operator '+' is declared twice (overloads are not supported)` |
| `a.op_add(b)` | `'op_add' is an operator; write 'a + b'` |
| `h + h` where `h` is a handle | `operator '+' needs a value, not a handle` |
| An operator in an `interface` | `an operator needs a class or a struct` |
| `void operator+(in V o)` | `operator '+' cannot return void` |
| `V op_add(in V o)` | `'op_add' is reserved for an operator; write 'operator+'` |
| `x = 1` in `operator+` that returns a value | `operator '+' cannot change the object; return a new value instead` |
| `d += x` with `operator+` from the parent | `operator '+=' is not available on 'D': 'operator+' comes from the parent 'B'. Declare 'operator+' in 'D'` |
| `a += b` with no `operator+`, or a `+` that returns another type | `operator '+=' needs 'operator+' in 'T'`, `operator '-=' needs 'operator-' of 'T' to return 'T'` |
| `a + null`, `a + h` | `operator '+' needs a value, not null`, `operator '+' needs a value, not a handle` |
| `v + w` where `v` is `T?` | `operator '+' needs a value, not an optional` |
| `a[0] = v` with `V operator[](...)` | `operator '[]' must return 'ref T' to be assigned` |

### Operators and reload

An operator is a method. Its slot key is, for example, `Money::op_add`. A reload changes the body of an operator as it changes the body of any method. The usual rules for methods apply: see [Hot reload](hot-reload.html).

### Operators on a class

A `Value<C>` object uses the operators of its class. `==` on two `Value<C>` objects needs `operator==`. A handle comparison with `==` compares identity.

```hot
class Money {
    public int cents = 0;

    public Money(int c) { cents = c; }

    public Money operator+(in Money o) { return new Money(cents + o.cents); }
    public bool operator==(in Money o) { return cents == o.cents; }
}

class Wallet {
    public Value<Money> a = new Money(100);
    public Value<Money> b = new Money(100);
    public Money h = new Money(100);
    public Money k = new Money(100);

    public void Use() {
        Value<Money> c = a + b;
        bool same = a == b;     // calls operator==
        bool ident = h == k;    // identity of two handles
    }
}
```

An `in Money` parameter and a `Money` result work on all methods of a `Value<C>` object.

### Operators and C++

The generated C++ struct has real member operators. The host can use them. For example, `std::sort` works on a `std::vector` of a struct that has `operator<`.

The limits of operators are in [Limits](limits.html).
