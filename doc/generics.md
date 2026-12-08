---
layout: default
title: Generics
nav_order: 10.5
group: Hot script
---

A struct, a class and a free function can have type parameters. The translator makes one plain copy of the declaration for each set of type arguments that the script uses.

```hot
struct Box<T> {
    public T value;
    public T Get() => value;
}

class Bag<T> {
    public std.vector<T> items = std.vector<T>();
    public void Add(T v) { items.push_back(v); }
}

T Larger<T>(T a, T b) => a > b ? a : b;

int Use() {
    public Box<int> b;
    public b.value = 3;
    public var bag = new Bag<Child>();
    public return Larger<int>(b.Get(), 2);
}
```

## Rules

- Write the type parameters after the name: `struct Box<T>`, `class Bag<T> : Base`, `T Larger<T>(T a, T b)`. A type parameter is a plain name.
- Write the type arguments at each use: `Box<int>`, `new Bag<float>()`, `Larger<int>(1, 2)`, `Bag<float>.Kind()`. A call of a generic function can omit them: `Larger(1, 2)` (see "Type argument inference").
- A type argument can be any type: `int`, `std.string`, `Child`, `Child`, `std.vector<int>`, an alias, or another instantiation (`Box<Box<int>>`).
- In the body of a generic class or struct, the bare name is the current instantiation: `Box` in `Box<T>` is `Box<T>`.
- A type alias can name an instantiation: `using IntBox = Box<int>;`.
- A class can derive from an instantiation: `class Children : Bag<Child> { }`.
- Each instantiation is a plain struct, class or function. All rules of plain declarations apply to it. The C++ name has the form `Box_G_int`.

## Checks

The translator checks the body of a generic once for each instantiation, with the type arguments in place. An error in the body has the position in the generic. The message names the instantiation as the script writes it: `Box<int>`. A generic with no use has a syntax check only.

A `where` clause after the head gives a constraint: `class Box<T> where T : Shape`, `T Pick<T>(T x) where T : Shape, IDraw => x;`. Write one clause for each constrained parameter: `class Pair<A, B> where A : Shape where B : IDraw`. A named type can be a script class, a script interface, a C++ class or an instantiation (`where T : Base<U>`). The translator checks each instantiation: the type argument is the named type, or the named type is a base or an interface of it. Else the error is at the first use of the instantiation: `'Box<int>': 'int' does not derive from 'Shape'`. The constraint is a check only. A body can use any member of `T`, and the check of each instantiation finds a wrong use.

## Type argument inference

A call of a generic function can omit the type arguments: `Larger(1, 2)` is `Larger<int>(1, 2)`. The translator compares the type of each parameter with the type of its argument:

- `T` takes the whole argument type. `T?` takes `int` from `int?` and from `int`. `T*` takes `Node` from `Node*`.
- `T[]` and `Span<T>` take the element type of an array, a vector or a span.
- `Box<T>`, `Value<T>` and other instantiations take the type arguments at the same place: `Bag<Child>` gives `Child`.
- An object of a class handle gives the class: `new Child()` gives `Child`.

The translator knows the type of a literal (`1` is `int`, `1.5` is `double`, `1.5f` is `float`, `"a"` is `std.string`, `'a'` is `char`, `true` is `bool`), of a local or a parameter with a declared type, of a `var` local with a known initializer, of a field, of a `new` expression, of a cast, and of a call of a script function or method. It does not know the type of a call of a C++ function, or of a literal with a suffix such as `1u`.

Two arguments that give two different types are an error:

```
cannot infer 'T' for 'Pick': arguments give 'int' and 'std.string'; write 'Pick<int>(...)'
```

A type parameter that no argument gives is an error: `cannot infer 'R' for 'Make' from the arguments; write 'Make<..., int>(...)'`. Write the type arguments in these cases. The constructor of a generic class and a static method of a generic class always need the type arguments: `new Bag<float>()`.

## Units and imports

A generic is local to its unit. An importer cannot write `Box<float>` for a generic of an imported unit. The error is:

```
the generic 'Box' of the unit 'lib' is local to its unit. An importer cannot use it. Declare the generic in this script, or use a function of the unit
```

The instantiations that a unit uses are part of the unit. They are in the interface of the unit like plain declarations, so a change of their fields changes `iface_hash`. A function of the unit can return an instantiation to an importer: `var b = lib_make();`.

## Hot reload

An instantiation reloads like a plain declaration with its generated name. A change of a generic body changes all its instantiations. A new use adds a declaration. When the last use of a set of type arguments goes, the instantiation goes, like a removed class. A change of a type argument at a field (`Box<int>` to `Box<float>`) is a change of the field type.

## Not supported

Each item gives an error:

- A generic method in a class or a struct. Use a generic free function or a generic class.
- A generic interface and a generic enum.
- A type argument that the translator cannot find from the call arguments (see "Type argument inference"), and a generic function with no type arguments that is not called: `var f = Larger;`.
- A constraint in the type parameter list: `T Pick<T : Shape>(T x)`. Write a `where` clause.
- A constraint kind: `where T : class`, `where T : struct`, `where T : new()`.
- A generic with no type arguments: `Box b;`.
- A wrong count of type arguments.
- A type parameter that is not a plain name (`<int N>`), a duplicate type parameter, or a type parameter with the name of a builtin type.
- A generic `main`.
- A use of a generic of an imported unit.
- An instantiation in an instantiation deeper than 16 levels (a generic that uses itself with a larger type argument).
- A generated name that is also the name of a declaration of the module.

The instances `MyGen<Node>`, `MyGen<Node*>` and `MyGen<Node?>` are distinct types.

A `.cpp` script uses C++ templates.

## Design

Status: version 1 (2026-11-08).

- Instantiation model: the parser makes the instantiations (monomorphization at translate time). The scan in `src/translator/parser/generics.cpp` finds each generic declaration and blanks its parameter list, so each position stays. The parser then reads the declaration again for each set of type arguments. The type parameters are type aliases of the type arguments for that read (`ParseInput::aliases`). The later passes (checks, lowering, the emitter, the interface text, the backends) see only plain declarations. So JIT, files, AOT and optimized AOT code are the same.
- Uses: `apply_aliases` replaces each `Name<args>` in a type by the generated name, and `split_name` does the same in an expression. The list of instantiations grows while the parser reads the instantiations. The depth limit stops an endless chain.
- Names: `Name_G_arg1_G_arg2`. A character that is not a letter or a digit becomes `_`, and `$` becomes `H`. The name has no `__`, because the error rewrite splits generated names at `__`. Two different instantiations with the same name are an error, never a merge.
- Messages: the translator writes `Box<int>` for `Box_G_int` in its own messages. `TranslateResult::source_map` keeps the pairs (`SourceMap::generic_names()`), so `rewrite_diagnostic()` writes `Box<int>` in a C++ compiler message too. The traceback frames and the stale call text have the script name: `Box<int>.Get`. The registry keys keep the C++ name. A run-time message with the class name of a handle check (`hot::shell_of`) keeps the C++ name: the runtime uses that name to find the class.
- Decisions on the other forms (2026-11-08):
  - Type argument inference (2026-12-08): for a call of a generic function only. The parser infers the type arguments after it reads the bodies, before it reads the instantiations (`infer_generic_calls` in `generics.cpp`). It walks each body and keeps the declared type tree of each local. The type tree of each argument comes from the AST, never from a type text. The inferred instantiations go into the list of instantiations, so no second parse is necessary. A call in an instantiation is inferred when the parser reads that instantiation. The depth limit covers it. A script with no generic function pays nothing.
  - Generic methods: not supported. The class body is read in one pass. A generic method needs a worklist for each class and slot keys for each instantiation of the method. A generic free function or a generic class does the same work.
  - Constraints (2026-12-08): only the clause `where T : A, B`. The scan keeps the span of each named type and blanks the clause. The parser reads each type as a tree. For each instantiation, it applies the type arguments to the tree (`Script::generic_constraints`). The translator checks the trees with the type model (`TypeModel::derives_from`). The instances stay plain declarations, so reload, slot keys and `iface_hash` do not change.
  - Instantiation by an importer: not supported. Two importers would make two copies of one type in two modules, and `iface_hash` would not cover the generic body. A unit can export a function that uses an instantiation.
- Modules: the generic is not in the interface text. Instantiation by the importer is an error, so two units never have two copies of one type.
