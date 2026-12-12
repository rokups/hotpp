---
layout: default
title: Type design
nav_order: 47
---

This page records an approved design for the types of HotScript. It is a design note. The translator does not implement all of it yet.

## Decisions

- Type operators are suffixes. `&` is not a type suffix.
- `const` is inferred. A script never writes it, except inside casts.
- A written `const` on a script local or a script method is an error.
- A `[native]` stub member keeps `const`.
- `struct` enforces POD. `class` has no such requirement.
- A rare exact mapping uses an attribute. It never uses a new keyword.
- Member access is always `.` in HotScript. The emitter writes `->` where C++ needs it.
- `extern` is a reserved word only. It has no syntax.
- Native declarations are `[native]` stubs and header imports.
- A suffix operator binds to the type. `int* a, b` declares two pointers.
- A class name binds to the type. `Foo a, b` declares two handles.
- An operator is a member method with the name `operator+`. The left operand is `this`. `!=` and the compound forms are generated. See [Operators](classes.html#operators).
- A `static` method and a free function have no object and no slot. They become plain C++ `static` functions. A reload replaces the module code. See [Static methods](classes.html#static-methods) and [Free functions](module-level.html#free-functions).

## Type mapping table

| HotScript | C++ | Rule |
|---|---|---|
| `T` (builtin, struct, native class) | `T` | A value. |
| `Value<T>` (script class) | `hot::InlineValue<T_Shell>` (a local), `hot::CellValue<T_Shell>` (a field) | The object by value. See the notes below. |
| `T` (native class with a `handle` stub or a `default_handle`, or a script class with a native base) | The handle form of the stub. | A handle. It can be null. A field or a local with no initializer gets `new T()`. |
| `T*` | `T*` | Borrowed. The analyzer treats it as nullable. |
| `const T*` | `const T*` | Only in casts. |
| `T` (script class) | The handle form of the type rule. The default is `std::shared_ptr<T>`. | A shared owner. It can be null. A field with no initializer is null. |
| `Box<S>` (struct) | `std::shared_ptr<S>` | A shared owner of a struct. It can be null. |
| `T*?` and a handle with `?` | none | Not valid. `T*` and a handle are already nullable. |
| `T?` | `std::optional<T>` (the type of the `Optional` entry) | Value types only. It is an error on a pointer, a handle or a script class. |
| `T[]` | `std::vector<T>` (the type of the `Vector` entry) | The same type as `std.vector<T>`. It is a value: a copy copies the values. It is never null. `T[]?` is an optional. `new T[n]` makes `n` default elements. `Length` is an `int`. The index is checked. |
| `T[N]` | `std::array<T, N>` (the type of the `Array` entry) | A fixed array. The design names a C array. The index is checked and a literal index is checked at compile time. It converts to a native `T*` or `const T*` as a pointer to the first element. `Length` is an `int`. |
| `Span<T>`, `ReadOnlySpan<T>` | `hot::span<T>`, `hot::span<const T>` (or `std::span` with `HOT_VIEW_TYPE=std`) | A borrowed view. It is an error on a field, as a container element and as an array element. A local or a parameter is valid. A return of a local owner is an error. A span local is a borrow (see "Lifetime of a ref"). A span across an `await` is an error. The index is checked. `Length` is an `int`. |
| `T[N]` | `std::array<T, N>` | A fixed array. |
| `Weak<T>` | The weak template of the rule. The default is `std::weak_ptr<T>`. | A read emits `hot::lock(w)` and gives the handle `T`. |
| `int` | `int32_t` | |
| `long` | `int64_t` | |
| `float` | `float` | |
| `double` | `double` | |
| `bool` | `bool` | |
| `byte` | `uint8_t` | |

Notes on `Value<T>` of a script class:

- It is the C++ `T foo;`. The object has no owner. It cannot be copied or moved.
- A field holds the object in its own allocation, because the state block moves at a reload. The object keeps its address.
- The rules are the same with a native base and with no native base. See [Value uses](types-handles.html#value-uses).

## Parameter defaults

| HotScript | C++ |
|---|---|
| `T x` | `hot::In<T> x` |
| `in T x` | `const T&` |
| `ref T x` | `T&` |
| `out T x` | `T&`. The body assigns it on every path. |
| `[byval] T x` | `T` |
| `T x` (handle) | `const std::shared_ptr<T>&` |
| `[byval] T x` (handle) | `std::shared_ptr<T>` by value |
| `T* p` | `T*` |
| `Span<T> xs` | `hot::span<T>` by value (`std::span<T>` with `HOT_VIEW_TYPE=std`) |

- `hot::In<T>` is a C++ trait. It is `T` if `T` is trivially copyable and `sizeof(T) <= 16`. Else it is `const T&`.
- The translator never computes `sizeof`. A script `sizeof(T)` is the C++ `sizeof` (see statements.md).
- A plain parameter of an enum type (a script enum or a native enum) is a value: `hot::In<E>` is `E`. The body never copies it.
- A plain parameter is read only. If the body writes it, or can write a field that it aliases, the body works on a by-value copy. The signature does not change.
- The translator records the writes and the calls of each function body from the AST. For a method, a static method and a module function it follows the calls through all scripts of the program, also the imported scripts. It copies the parameter when a recorded write has a type that can hold the argument.
- A type can hold the argument through its own type, its template arguments, or the fields of a script struct, value object or handle. A handle of a base class or of an interface also holds the fields of each derived class and of each implementer. A native aggregate stays closed.
- The interface of a script has one fact hash for each function body. A body edit that adds or removes a write makes the importers that use the name stale. An edit with the same facts does not.
- These cases stay unguarded. The argument can then become invalid during the call:
  - The function calls a stored function (`std.function`, a callback).
  - A native call changes the owner of the argument. This includes a native call with a non-const reference parameter.
  - The argument is a member of a native aggregate.
  - A getter writes a field.
  - A script overrides a virtual function, and the caller does not import that script.
  - A write through a stored callable (`cb()`, a `std.function` field or a native callback) is not in the facts. The copy is missing. This is a documented limit: a guard would copy almost every parameter.
  - A call of a `ref` function counts as a write of the fields that it returns, when the call result is assigned, bound to a `ref` local or used as the object of a call. The address of a field (`&f`) and a deref (`*f`) count as a write.
  - A native operator on a field with a `T&` left side (`buf << x`) is not in the facts. The facts have no types, and a native class is closed. This is a documented limit.
  - The call `f.M()` records a write of `f`, also when `M` only reads. This gives an extra copy and no error. One exception: see the rule for `f.M()` of a script method below.
  - A const native method on a field (`name.size()`) counts as a write of the field. The facts do not ask the native constness of the methods on a field. This gives an extra copy and no error.
  - A lambda parameter with the name of a field, written in the same body, counts as a write of the field. This gives an extra copy and no error.
  - A local variable with the name of a field hides a write of the field in the same body. The copy is then missing: this case is unguarded.
- A parameter that goes to a script function that writes only its own plain value parameter needs no copy. The callee copies it. A `ref`, a virtual or a handle callee does not count.
- The call `f.M()` on a field `f` of a script class type (a handle or a value object) is no write of `f` when all of these are true (HOT-178):
  - `M` is a method of the script class chain of `f`. It is not virtual, override or abstract. An override in a script that the caller does not import is not in the facts.
  - The class chain has no native base. A native base can have an overload of `M`.
  - No function in the closure of the calls gives a field to a native function, or calls a stored callable field. The facts do not see these writes.
  The facts of `M` give its writes, as for a call of an own method. The residual limits of the own method calls apply. A new write in `M`, a change of `M` to virtual and a new native base make the caller stale: the fact hash, the method line and the class header are in the interface.
- A parameter `p` needs no copy for the writes of one call `G(p)` when all of these are true (HOT-178):
  - The call is the only use of `p` in the body.
  - The body has only one call of `G`. The call is not in a loop or a lambda.
  - `G` is a function of the same script that copies its plain parameter at its start (the rule above). An edit of `G` translates the caller again. A function of an import does not count: its own unit decides its copy.
  The other writes of the body and of its other calls still count, also the writes after the call.
- A `[byval]`, `in`, `ref` or `out` parameter keeps its own form. A `.cpp` script writes C++, so it has no `hot::In`.
- A constructor parameter that the body writes is a by-value parameter.
- A C++ error message shows `T` for `hot::In<T>`.
- An `override` or an interface method copies the base signature. The default rule applies to new methods only.
- A return type is by value, unless `ref` is written. A `ref T` return type gives `T&`. See "Lifetime of a ref". A `T*` return of a value struct follows rule R4p.

## Locals and ref

- `var x = e;` gives `auto x = e;`. After const inference it gives `const auto x = e;`.
- `var x = null;` is an error.
- `ref var r = x;` gives `auto& r = x;`. See "Lifetime of a ref".
- `foreach (ref var x in c)` is the loop form of `ref`.
- `ref` gives `auto&`. `out` gives `const auto&`. `out var x = <value>` extends the temporary to the end of the scope. A view local keeps its checked path.
- The global rule: `var` is always a value and `ref` is always a reference. This holds for a local, a `foreach` variable and a parameter. No alias exists without the word `ref`.
- `null` lowers by the target type:
  - `nullptr` for `T*`.
  - The empty handle for a handle `T`.
  - `std::nullopt` for `T?`.

### Lifetime of a ref

A `ref` names a place. A place has a root. The checker finds the root in the initializer. It removes parentheses, `.name`, `[index]` and a prefix `*`. The name that remains is the root.

| Root | Lifetime of the place |
|---|---|
| a local | the block of the local |
| a parameter (plain, `in`, `[byval]`) | the body |
| a `ref` or `out` parameter | the place of the caller |
| `this`, a field | the object |
| a module variable, a name that is not a local or a field | the program |
| a `ref` local | the lifetime of its own root |
| `c[i]`, `c.front()`, `c.back()`, `c.at(k)` | an element of `c`: valid until `c` changes its shape |
| `o.F(a, b)` where `F` returns `ref` and `o` is `this` or an object of any script class | an element of any field of `o`, with the shortest of: the root of `o` and the root of each `ref` argument |
| `Class.F(a, b)` where the static `F` returns `ref` | the shortest of the roots of each `ref` argument |
| `o.G(...)` where `o` is a native object or a handle to one | an element of `o`. A `Weak<T>` handle `o` gives a temporary |
| a literal, `new`, an operator result, a cast, `?.`, a string interpolation, a collection literal, any other call | a temporary: no lifetime |

Rules:

- R1 Bind. A `ref` local or `ref` loop variable needs a root with a lifetime. A temporary is an error.
- R2 Reference. A `ref` local is a C++ reference (`auto&`). An `out` local is `const auto&`. The translator evaluates the place one time.
  - A shape change or a new owner of a root while the borrow lives makes it stale. A use of a stale borrow is an error (design 06, "Stale").
  - Pin. A place with a step through a counted pointer (a script class handle, a native shared pointer) gets a hidden copy of that pointer: `const auto r__pin = p;`. The copy keeps the object alive to the end of the scope of the borrow.
  - A step through `this`, through a local that the body never writes, through a `T*` or through a `ref T` gets no pin.
  - `foreach (ref var x in c)` has a run-time guard. See [Change of a container in a foreach](statements-errors.html). The pin of its range comes before the loop.
- R3 Escape. A `ref` cannot leave its block. It cannot go into a field, module variable, container element, `T?`, tuple, handle or lambda. It cannot cross an `await`. A type with `ref` inside is an error.
- R4 Return. A method with a `ref T` return type returns a place.
  - Each root of the place is `this`, a field, a module variable, a `ref` or `out` parameter, or a `ref` local with such roots.
  - A local, a plain/`in`/`[byval]` parameter and a temporary are errors.
  - `T` is a builtin, struct or native value type. A class type or a handle type is an error: return the handle `T` by value.
  - An `async` method cannot return `ref`.
- R4p was removed. The prefix `&` is valid only as a call argument, so a method cannot return `&place`. A method returns `ref T` (rule R4) or `T?` for a value struct. A `T*` return of a value struct can give `null` or a pointer that the method got from its caller. A caller `var p = c.Find(0);` is a borrowed pointer. It cannot go into a field, a container element or a lambda.
- R5 Call. The result of a `ref` call is a place (see the table). Rule R3 applies to each of its roots.
- R6 Stale. A `ref` or `out` borrow (also a `foreach` variable) goes stale after one of these events on its source:
  - A call of a member that is not `readonly` on the source. A call with no facts counts as not readonly.
  - An assignment to the source. An assignment to a builtin scalar is not an event.
  - The root passed as a `ref` argument.
  - A call of a module function, or of an own method that does not write the borrowed field, is not an event.
  - The error is at the use of the stale borrow, not at the event. The text is in [Diagnostics](diagnostics.html#stale-borrows-and-moved-locals).
  - A stable borrow stays valid: a field path, or an inline getter that returns one field path of `this`, with no element step in the receiver. An assignment of a new handle to the owner ends the stable borrows below it.
  - A `var` copy never goes stale. A `T*` local has no compile-time stale error: the alive check covers it.
  - Run-time guards stay: the `foreach` guard and the checked path of a view.
  - hot-ls decides the stable fact of a native getter with a lazy parse of the body. The first request can treat it as stable. The build is the truth.

Fix: copy the value (`var r = ...`), or keep the owner alive with a handle (`T`).

Views. A view local with the declared type `Span<T>`, `ReadOnlySpan<T>` or `std.string_view` and an initializer with a named owner (`Span<int> s = v;`, `std.string_view w = this.label;`) is a borrow. The stale rule of a ref applies.

- V1 Stale. A shape change of the owner ends the borrow. A later use of the view is a compile error at the use. A view of a `T[N]` is stable. A view from a call or of a view parameter has no owner in the local scope. A view across an `await` is an error.
- V2 Return. A method that returns a view cannot return a local owner, a view local over a local owner, or a temporary vector. Rule R4 covers a `ref` return only.
- V3 Storage. A field cannot have the type `std.string_view`, `Span<T>` or `ReadOnlySpan<T>`, also not inside a container type or an array. A string literal as initializer is the exception.

A view differs from a `ref`: a view can cross a lambda or an `await`, and the checker does not follow it there (see doc/limits.md).

Note: the stale check does not see an alias change. See doc/limits.md.

## new forms

| Script | C++ | Type |
|---|---|---|
| `new T(args)` on a struct or a native class with no handle | `T(args)` | `T` |
| `new T(args)` on a native class with a handle stub | The handle form of the stub | `T` (a handle) |
| `new T(args)` for a `Value<T>` target, script class | `S(T__value(args))`, `S` is the storage | `Value<T>` |
| `new T(args)` on a script class, `std::shared_ptr` handle | `H(T__new_shared(args))` | `T` |
| `new T(args)` on a script class, other handle | `T__new_as<H>(args)` | `T` |
| `new T(args)` on a native class | `std::make_shared<T>(args)` | `T` |
| `new Box<S>(args)` on a struct | `std::make_shared<S>(args)` | `Box<S>` |
| `new Box<S>(args)` on a struct | `std::make_shared<S>(args)` | `Box<S>` |

`T__new_as<H>` makes the shell and the handle `H` first. Then it runs the constructor body. So a handle owns the object in the body: an intrusive count is 1 and a weak reference to the owner works. An exception in the body releases the handle, and the handle destroys the object one time. The `std::shared_ptr` form (`T__new_shared`) does the same. A class of another unit (an import) still builds the object in the owner unit, so its handle comes after the body. The factory of the host gets the same result with `ClassEntry::construct_owned` (see "Embedding interface").

- A native class can use the factory of its stub rule. Example: the attribute `factory("std::make_shared<{T}>")`.
- The `[value]` attribute is removed.

## Handle rules

- A raw pointer cannot become a shared pointer. This applies to `this`, to any `T*` value and to any `.reset(p)` form.
- The error text is `cannot create a shared pointer from a raw pointer; use new T(...)`.
- The exception is a `T` with a weak source. A weak source is `enable_shared_from_this` or `hot::weak_ref_traits`. Script shells have `hot::weak_ref_traits`.
- A script class with no base does not get `enable_shared_from_this`.
- `Derived` converts to `Base` where C++ allows it.
- A handle `T` converts to `std::weak_ptr<T>`. `.lock()` gives the handle.
- `x.m` on a `T*` or a handle emits `x->m`.
- A native declaration writes `std::shared_ptr<T>` as `T`.

## Const inference (v1)

- A local that is never assigned after its declaration emits `const`.
- A parameter of a non-virtual method emits `const` in the body, if the body never writes it.
- Methods and fields never change.
- A name that is the source of a `Span<T>` argument or of a `Span<T>` local is not `const`: the span can write it.
- A `virtual`, `override` or interface method takes its constness from the base.
- The pass runs after the checker and before emission.
- A written `const` on a local, a field or a method is the error `const is inferred; remove it`. A cast and a `[native]` stub can still name `const`.

## Nullability

- `T*` and a handle `T` can be null.
- A nullable value cannot be accessed before a null check. Access means `.m`, a call, an index or a dereference. An argument to a `[nonnull]` parameter is not checked yet.
- These values are known as non null:
  - `this`.
  - The result of `new T(...)`. A `Value<T>` is never null.
  - A name bound by `is T name`.
  - A narrowed name.
  - A `[nonnull]` stub return.
- The narrowing forms are:
  - `if (p == null) return;`. This also works with `break`, `continue` and `throw`.
  - `if (p != null) {}`.
  - `p != null && p.m`.
  - `p == null || p.m`.
  - `p is T q`.
  - `p?.m`.
  - `p ?? d`.
- An assignment clears the narrowing.
- A field of `this` narrows after a null test, as a local does, until a write to that field in the same function. The forms are `f != null`, `this.f != null`, an early `return` and an assignment of a non null value. A call does not end the narrowing, and an `await` does not either, so the run-time null check stays at each access. A `ref` to a field ends the narrowing of that field in the function. A `Weak<T>` field, a property, a field of another object and a lambda body with a test outside it have no narrowing.
- A lambda body starts with no narrowing.
- A lambda that writes a local or a plain parameter makes it a shared cell (`hot::make_cell`, G06). The const inference finds the writes. The function reads the cell through a `T&` local, so the type of the name does not change.
- A `ref` to a nullable name disables the narrowing of both names.
- A `ref` to a nullable field is an error.
- `?.` works on any expression. It gives a nullable result: a pointer or a handle member stays that type. A value member gives `T?`. The lowering is `hot::safe_access`.
- `x ?? y` gives `y` when `x` is null. When `y` is not null, the result is not null.
- `x is T name` binds a non null name.
- `x as T` gives a nullable result.
- A cast `(C)h`, `(T*)p`, an up-cast and a cast to the same type change the type only. They never test for null and never throw. The translator writes `hot::cast_ptr<T*>(p)` for `(T*)p`. For a handle `h` of a derived class, `(Base*)h` gives the raw pointer of the object, converted to `Base*`.
- A down-cast `(Derived)h` keeps `hot::as_script`. The result can be null.
- A cast keeps the null state of its operand. `(T)x` for a `T?` is not a cast. So `(C)h.m()` with a possibly null `h` is an error: check `h` first.
- A value `T?` as an operand of an arithmetic or bitwise operator converts with an implicit check. `==` and `!=` keep the optional.
- The error text is `"p" can be null here; check it with "if (p != null)" or use "p?.m"`.
- A comparison with `null` is never a warning.
- Imports from libclang are nullable.
- A stub declares `[nonnull]` on a class. The returns of that class are not null. A stub has no members, so a member form is not possible. The members come from the C++ header. A member contract needs a header mark that libclang reads (see `doc/native-interop-attributes.md`). This is not done yet.
- `[nonnull] class *;` sets a library default.
- No script annotation exists.
- The analyzer uses the existing Diagnostics (add, warn). Each finding is an error.
- Null access never crashes. It is an analyzer error at compile time, or `hot::NullReference` at run time.

## Native declarations

- `extern` is a reserved word. It has no syntax.
- A native declaration is a `[native]` stub or a header import.
- A stub member keeps `const`.
- A stub can declare `[nonnull]` and `factory("...")`.
- The "extern block" form goes away. Use native declarations.

## Keyword set

Reserved and used: `class`, `var`, `new`, `null`, `this`, `in`, `ref`, `out`, `virtual`, `override`, `extern`, `const` (casts and stubs), `return`, `if`, `else`, `while`, `for`, `foreach`, `break`, `continue`, `true`, `false`, `as`, `is`.

The design removes no project keyword. These keywords stay: `struct`, `enum`, `interface`, `using`, `async`, `await`, `abstract`, `public`, `private`, `protected`, `get`, `set`, `try`, `catch`, `finally`, `throw`, `switch`, `case`, `default`, `do`, `void`, `base`, `static` and the rest.

## Kept project mappings

- Primitives keep the project mapping: `int32_t`, `int64_t`, `uint8_t`, `bool`, `float`, `double`.
- These extra primitives stay: `sbyte`, `short`, `ushort`, `uint`, `ulong`, `nint`, `nuint`, `char`, `wchar`.
- `T[N]` gives `std::array<T, N>`. The module attribute `array` changes the template.
- The handle configuration stays: `handle("...")`, `default_handle("...")`, `intrusive("AddRef","Release")`, `[self]` and the weak template.
- A handle `T` on an intrusive stub can map to `T*`.
- `Weak<T>` is the weak handle.
- The `std.` prefix names the std types.
- A `.cpp` script keeps `hot::CheckedPtr` for `T*` fields.
- The C++ shape of a script class stays: `C_Shell`, `hot_state_C` and the factories `C__new` and `C__new_shared`.
- `interface`, `enum`, `using`, `async`, `await` and properties stay.

## Migration table

| Old form | New form | Reason |
|---|---|---|
| `[value] T` | `Value<T>` | `Value<T>` is the owning value. `[value] T` is an error. |
| `T& x` parameter | `ref T x`. Use `out T x` when the body only assigns it. | `&` is not a type suffix. The keyword shows the intent. |
| `const T& x` parameter | `in T x` | `in` is the read only form. `const` is inferred. |
| `T x` parameter that must stay a copy | `[byval] T x` | A plain parameter is read only and the translator picks the C++ form. |
| `var& r = x;` and `foreach (var& x in c)` | `ref var r = x;` and `foreach (ref var x in c)` | Same reason: `&` is not a type suffix. |
| `Weapon w = null;` (a bare handle class as a handle) and `[weak] Weapon w;` | `Weapon w = null;` and `Weak<Weapon> w;` | A plain class name is a handle. `Value<C>` is the owning value. A value is never null. |
| `const` on a local, a field or a script method | Remove it. | The translator infers `const`. A cast and a `[native]` stub still name it. |
| `new {T}(args)` on a script class | `new T(args)` | `new T(args)` gives a handle. A `Value<T>` target takes the new object. |
| Old unsized view `T[]` | `Span<T>`, or `ReadOnlySpan<T>` for a const source | `T[]` is now the same type as `std.vector<T>`. The spans are the borrowed views (`hot::span<T>`, or `std::span<T>` with `HOT_VIEW_TYPE=std`). |
| A checked pointer in script text | `T*`. It is borrowed and the analyzer treats it as nullable. | The null analysis checks each access at compile time. A `T*` field of a native class with a weak source is still `hot::CheckedPtr<T>` in the C++ output. |
| `--null-errors` | None. A null finding is an error by default.. | The default is the strict form. |
| An `extern` block | A `[native]` stub or a header import (`using "x.h";`) | `extern` is a reserved word only. It has no syntax. |
| `[native]` stubs | They stay. | A stub gives the handle rule and the attributes. |
