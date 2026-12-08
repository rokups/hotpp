---
layout: default
title: Inheritance
nav_order: 10
group: Hot script
---

A script class can derive from native classes and from other script classes.

## Native base

A method replaces a native virtual method only with `override`. Without it the translator reports an error.

```hot
using "Actor.h";

class Player : Actor {
    public override void Tick(float dt) {
        Move(Vec3(dt, 0, 0));
    }
    public override void TakeDamage(float amount) { }
}
```

## Several native bases

The first base is the main base. The other bases are interfaces. Implement each pure virtual method with `override`. `base.` calls the interface code.

```hot
using "Actor.h";
using "Damageable.h";

class Boss : Actor, IDamageable {
    public int hp = 50;

    public override int Absorb(int amount) {
        hp = hp - amount;
        return hp;
    }
    public int BaseArmor() { return base.Armor(); }
}
```

A script class can override a protected native virtual method: `protected override void OnX() { base.OnX(); }`. The shell calls the native code for `base.OnX()`.

A script method can call a protected member of the native base, virtual or not. The generated shell declares the state struct of the class as a friend.

These rules apply to the bases:

- `base(...)` gives the arguments of the first base. `base<B>(...)` gives the arguments of a later base `B` (see below).
- A later base without `base<B>(...)` needs a default constructor.
- A signature in two bases is an error.
- A method pair `F()` and `F() const` takes the non-const method. See below.
- Only the root class of a family can have interface bases. A child class gets them from the root.

### Select a base

`base<A>` names one base `A` of the class. `base<A>.M()` calls the version of `A` without virtual dispatch. A plain `base.M()` is valid when only one base has a member with the name `M`.

```hot
class Boss : Actor, IDamageable, INumbered {
    public Boss() : base<Actor>(), base<INumbered>(42) { }

    public int Armor2() { return base<IDamageable>.Armor() * 2; }
}
```

In the constructor list, each base has one entry at most. `base<A>(args)` with `A` the first base is `base(args)`. `base<B>(args)` gives the arguments to the constructor of a later native base `B`. You can omit a base that has a constructor without parameters. With a script parent `P`, `base<P>.M()` is `base.M()`.

| Use | Error |
|---|---|
| `base<X>` where `X` is not a base of the class `C` | `'X' is not a base of 'C'` |
| `base.M()` where two bases have a member `M` | `'base.M' is ambiguous: the bases 'A' and 'B' have 'M'; write 'base<A>.M()'` |
| `base<A>.M()` of a pure virtual method | `cannot call the abstract method 'M' through 'base'` |
| `base<IShape>.M()` of a script interface | `cannot call the abstract method 'M' through 'base<IShape>': an interface method has no body` |
| `: base<A>(x), base<A>(y)` | `'base<A>(...)' is listed twice` |
| `: base<IShape>(x)` with `IShape` a script interface | `the interface 'IShape' has no constructor: remove the arguments of 'base<IShape>(...)'` |
| A later base `B` without a default constructor, and a constructor without `base<B>(...)` | `interface base 'B' has no default constructor: give its arguments with 'base<B>(...)' in each constructor` |

### Const methods

Two native bases can have `F()` and `F() const` as virtual methods. A script method never has `const` after the parameters. The error is `const is inferred; remove it`.

- The override matches by name and parameters. If both methods match, the non-const method wins.
- A native base with only a const method matches the override. The generated method is const.

```hot
class Foo : Widget, IConst {
    // Widget has `Size()` and IConst has `Size() const`.
    public override int Size() => 2; // overrides the non-const method of Widget
}
```

A script class has one method for each name. The body can write the fields of `this`.

### Parameter forms of an override

An override of a native virtual method writes the exact C++ signature form. Write `Node*` for a `Node*` parameter. The body gets a borrowed pointer.

```hot
class Foo : Gun {
    // Gun has `virtual void Hit(Weapon* w)`.
    public override void Hit(Weapon* w) { w.dmg = 1; }
}
```

- A mismatch is an error. It names the rule `override_sig` and shows the form to write. `hotc --migrate` fixes it.
- A `const Weapon*` parameter is written `readonly Weapon*`. A `Weapon&` parameter is `ref Weapon`. A `const Weapon&` parameter is `in Weapon`.
- A parameter `std::shared_ptr<Weapon>` is the handle `Weapon`.
- If no native method matches, the error `hides the virtual method` lists the candidates.
- A `T*` of a class with a weak source keeps its alive check (see "Borrowed pointers of a counted class" in `borrowing.md`).
- A `.cpp` script does not use this rule. It writes the exact native type.
- A native method that returns `std::shared_ptr<Weapon>` by value can be overridden with the return type `Weapon`. The slot keeps the native return type.
- A native return type `Weapon*`, `Weapon&` or an intrusive `Weapon*` is not relaxed: the lifetime of the result is not clear. Write the exact native type.
- A borrowed `T*` or `T&` in the body is not part of this rule.

## Script parent

A script class can derive from a script class. `virtual` opens a method for overrides. `base(...)` calls the parent constructor. `new` hides a parent method instead of replacing it.

```hot
using "Actor.h";

class Unit : Actor {
    public int hp = 100;

    public Unit(int start) : base(std.string("unit")) { hp = start; }
    public virtual int Power() { return 1; }
    public int Attack() { return Power() * 10; }
}

class Grunt : Unit {
    public int rage = 3;

    public Grunt(int start, int r) : base(start + 1) { rage = r; }
    public override int Power() { return rage * 2; }
    public new int Attack() { return base.Attack() + 1; }
}
```

## Abstract classes

`abstract class` marks a class that has abstract methods. The compiler does not allow `new` of an abstract class. The error is `cannot create an instance of the abstract class 'C'`. A host can still create the object with `_create()`. A child class that does not override all abstract methods stays abstract.

```hot
abstract class Shape {
    abstract int Area();
}

class Square : Shape {
    public int side = 3;
    public override int Area() { return side * side; }
}
```

A reload can make a live class abstract and back again. A live object keeps its state.

## Abstract methods

An abstract method has no body and the word `abstract`. It is virtual, so a child class implements it with `override`. A call of an abstract method that has no implementation throws `Exception` with the text `abstract method 'C.F' called`. The call `base.F()` of an abstract method is an error.

```hot
abstract class Shape {
    abstract int Area();
    int Twice() { return Area() * 2; }   // calls the slot of the child
}
```

A `.hot` class must override each pure virtual method of a native base, or it must be `abstract`. A pure virtual method with `noexcept` cannot throw. The call reports the error and does not end the program. If the result type has no default value (a reference), the host gives a `hot::noexcept_result<R>` specialization (see [Embedding rules](embedding-rules.html)).

## Sealed methods

`sealed override` ends the chain of overrides. A child class cannot override the method again. `sealed` needs `override`: the error is `'sealed' needs 'override'`.

```hot
class Mid : Base {
    public sealed override int Id() { return 2; }
}
```

## Parent in another file

`using "parent.hot";` makes the classes of another script visible. The script joins the generation of the child. A class name in two scripts is an error. A native stub in the main script wins over a stub with the same name in the imported script.

```hot
using "parent.hot";
using "Actor.h";

class Grunt : Unit {
    public Grunt(int r) : base(r + 1) { }
}
```

For `is` and `as`, see [Statements](statements-text.html#is-and-as).

## Interfaces

An `interface` is a type with methods and no state. A class can implement many interfaces. A `.hot` script declares an interface at file level. A script that imports this script with `using` can use the interface name.

```hot
interface IShape {
    float Area();
    std.string Name();
}
```

A class lists the interfaces in its base list. The parent class comes first. The interfaces come after it. A class with no parent can start with an interface.

```hot
class Square : Actor, IShape {
    public float side = 2.0;
    public sealed override float Area() { return side * side; }
    public sealed override std.string Name() { return "square"; }
}

class Disc : IShape {
    public sealed override float Area() { return 3.0; }
    public sealed override std.string Name() { return "disc"; }
}
```

### Implementation

A public method with `override` or `sealed override` implements an interface method. `sealed override` ends the chain. A method with `override` only stays replaceable: a child class can override it again. It must have the same name, the same parameters and the same return type. There is no covariance. A method with another signature is an error:

```text
class 'Sq' does not implement 'IShape.Scale(int)': the method 'Scale' has another signature
```

A method that implements an interface method without `override` is an error. The message has a hint to the migration rule:

```text
'Area' implements an interface method: write 'override' (hotc --migrate, rule 'iface_override')
```

A missing method is also an error: `class 'Sq' does not implement 'IShape.Scale'`. These rules also apply:

- A method of the script parent can implement the method. A child class does not repeat the interface.
- A private method, a static method and an `async` method do not implement an interface method.
- An `abstract` method implements an interface method. An `abstract class` does not need all methods. Its child classes must implement them.
- A native virtual method that a script overrides implements an interface method only when the C++ types are equal. Otherwise add a script method that calls it.
- A class has at most one counted base. A second counted base is an error: `class 'C' has two counted bases, 'A' and 'B': a class has one counted base at most. Make 'B' an interface`.
- A struct cannot implement an interface.
- An interface cannot have a parent interface or a base list. It cannot have generics.
- An interface has methods only. It cannot have fields, properties, constructors or default methods.
- An interface cannot have `static` members, `async` methods or attributes.

### Use

A class handle converts to the interface without a cast. An interface value works in a field, a parameter, a return type and a collection such as `std.vector<IShape>`.

```hot
class Scene {
    public std.vector<IShape> shapes;
    public float Total() {
        float sum = 0.0;
        foreach (var s in shapes) sum += s.Area();
        return sum;
    }
    public void Add() {
        IShape s = new Disc();     // implicit conversion
        shapes.push_back(s);
        if (s is Disc) { Disc d = s as Disc; }
        if (s is IShape) { }       // true when the class implements it
    }
}
```

`is I` and `as I` test a value for an interface. `i is C` and `i as C` test an interface value for a class. The operators `==` and `!=` compare the identity of the objects. An interface value and a class handle can be compared. `null` is a valid interface value.

A call of a method on a `null` interface value throws `Exception` with the text `null interface handle 'IShape'`.

The compiler gives an error for these uses:

| Use | Error |
|---|---|
| `new IShape()` | `cannot create an instance of the interface 'IShape'` |
| `Weak<IShape> s;` | `[weak] cannot be used with the interface 'IShape': an interface handle is not a class handle. Remove '[weak]'` |
| `class C : IShape, X`: an interface before the parent class | `the interface 'IShape' cannot be the base class of 'C': list the base class 'X' first and the interfaces after it` |
| `class C : Actor, IShape, IShape`: the same interface twice | `'IShape' is listed twice` |
| `struct S : IShape` | `a struct cannot implement the interface 'IShape'` |
| An interface in the optimized AOT mode | `script interfaces are not supported in the optimized AOT mode` |

### Reload

An interface value is a handle to the object. It survives a reload. The call finds the method by name in the class of the object. So the call always uses the code of the current generation. The loader rebuilds the interface tables at each reload.

- A class can drop an interface. Stored values keep the object. Then `s is IShape` is false. A call on such a value throws `Exception` with the text `class 'C' does not implement 'IShape.Area'`.
- A class can be removed. A call on its objects is ignored, and the loader counts the call.
- A reload can change the signature of an interface method. It works when the interface and the implementing classes change together.
- A reload that changes the signature on one side only is a translate error. The old generation stays active.

The fixtures `tests/scripts/iface_v1.hot` and `tests/scripts/iface_params_v1.hot` show these cases.

### Run time data

The translator writes the table `iface_rows` in each class record. It lists the interface methods of the class with the slot of the implementation. The field `ifaces` lists the interface names. The loader builds `iface_slots` and `iface_slot_count` at each commit. The index of `iface_slots` is a session id of the method. A call uses `hot::call_iface`, and the call site caches the id. A removed class has no table.

### Limits

- Interfaces are only for `.hot` scripts. A `.cpp` script cannot declare or implement them (see [C++ script limits](cpp-limits.html)).
- The optimized AOT mode does not support interfaces. The translator reports an error.
- There is no interface inheritance, no generics and no default method.
