---
layout: default
title: Limits
nav_order: 21
group: Hot script
---

This list shows what version 1 does not support.

- `size()` is unsigned: `xs.size() - 1` wraps for an empty list, and a signed value compares as unsigned with it. Write `(int)xs.size() - 1`. See [Types](types.html).
- The words `thread_local`, `friend`, `mutable` and `volatile` on a member of a `.hot` class. A `static` method works (see [Static methods](classes.html#static-methods)). A `static` field works too, and a reload keeps its value (see [Static fields](classes.html#static-fields)).
- Coroutines other than `async` methods. See [Async and await](async.html).
- Generic methods, generic interfaces, generic enums, constraints, type argument inference and the use of a generic of an imported unit. See [Generics](generics.html#not-supported).
- An exception struct (a struct with the base `Exception`) as the type of a field, a module variable or an element of a container. Use it only for `throw` and `catch`. A `.cpp` script has no exception struct. The only base of an exception struct is `Exception` (or another exception struct). See [Script exception types](statements-errors.html#script-exception-types).
- Reload while a worker thread runs script code, in the default `StopTheWorld` mode. The commit waits for the frame boundary. The `EntryCounters` mode allows it (see [Internals](internals.html)).
- A stored `ref` parameter, `ref` local or `T*`. A borrowed value cannot go to a field. The option `--no-strict-borrowed` makes this a warning for `T*`. A stored `ref` is always an error. See [Borrowing](borrowing.html).
- A `ref` local is a C++ reference (rule R2 in [Type design](type-design.html#lifetime-of-a-ref)). It has these limits:
  - A `ref` to a container element has a run-time guard. The stale rule does not see each change, for example a change through an alias (another name for the same container or owner), a delegate, an override in another file or a destructor. A use after such a change throws `InvalidOperationException`, or it reads the element that is now at the index. The guard covers the element and its value fields (`xs[i].pos.x`). A script handle in the place has a pin, which keeps its object alive. A `std.shared_ptr` in the place has a pin when it is a local, a parameter, a field of a script class, a module variable, an element of a container or the variable of a `foreach`. See [Guard of a ref](borrowing-locals.html#guard-of-a-ref).
  - These forms have no guard. A use after a change that the stale rule does not see is undefined behavior: an element of a container that a call gives (`ref var r = Items()[0];`, `ref var r = a.First();`), a `ref` in `c ? xs[0] : xs[1]`, `ref var r = *p;`, an element of a `std.vector<bool>`, of a native container that has no `size()` or of a map with a view key (`std.map<std.string_view, T>`). The same applies to a place behind a `std.unique_ptr`, a `T*` or another owner that has no pin (`ref var x = up[0].x;` with `std.vector<std.unique_ptr<S>> up`): it is outside the element. A `std.shared_ptr` that is a field of a struct, a member of a pair or the value of `foreach (ref var (k, v) in m)` has no pin (`ref var x = cells[0].s.x;`, `ref var x = ps[0].second.x;`), because the translator does not know its type. Copy it to a local first (`var s = cells[0].s;`).
  - A `ref`, `in` or `out` parameter has no guard. `Set(xs[0])`, `Set(r)` and `xs[0].Set()` are undefined behavior when the callee changes `xs` and then uses the parameter or the element. The same applies to a change in the same expression, for example `r.items.push_back(Grow())`.
  - A reference argument through a handle or a `std.shared_ptr` (`Set(g.V)`) keeps the object alive during the call of a script function or method. A constructor (`new C(g.V)`) and a native function do not: when they release the last handle, they use freed memory. Copy the handle to a local first (`N n = g; Native(n.V);`). An argument through a `std.unique_ptr`, a `T*` or a `std.shared_ptr` without a pin (`Set(cells[0].s.x)`) has no such copy.
  - The guard does not keep the owner alive when the owner is `this` and the method releases its last handle.
  - The guard of a view element (`ref var r = span[0];`) sees only the size of the view.
  - A `ref` through a field of a native base class gets no pin: the translator does not know the type of that field.
- The `readonly` check of a method (see [Method modifiers](classes.html#method-modifiers)) has these limits:
  - A local hides the field of the same name in the whole body. A write of the field outside the scope of the local is not seen. Write `this.n`.
  - A call `M()` of a native base method, or of a method from another file that is not `readonly`, is not seen. The form `this.M()` is an error, unless the native method is `const`.
  - A call on a longer path (`a.b.M()`, `xs[0].M()`) counts as a write.
  - An `async` method cannot be `readonly`.
  - A write through a stored result of `find()` or of a similar call (`var it = m.find(1); it.second = 3;`), or through `end()` (`*(xs.end() - 1) = 3;`), is not seen.
- The stale rule (rule R6 in [Type design](type-design.html#lifetime-of-a-ref)) has these limits:
  - It does not see a change through an alias. The guard of a `ref` to an element gives an exception at the use. A view (`Span<T>`, `std.string_view`) has no such check, so its use is undefined behavior. One alias is known: a local of a class with the declaration `A me = this;`, for `me.M()` and for a field `me.items`, until it gets a new value, gets a `ref` or goes to a call. An alias in the body of a called method is not known.
  - It does not see a change by a delegate that a script parent in another file holds.
  - It sees an override in a class that derives from the class of the body only when that class is in the same file, the change is sure (an assignment to the whole container, or a call that changes a `std` container) and the call has one possible overload.
  - It sees a destructor only at an assignment to a handle of a script class of the same file (`t = null;`), and only its sure changes of module variables. The error also comes when the handle is null or the object has a second owner. The destructor of a native object, of an object in a container and of an object that a called method releases is not seen. A release through a local with an inferred type (`var c = t; c = null;`) is not seen.
  - A call `o.M()` on another object does not see the writes of a method from another file.
  - A call on a parameter or a field that is the same object as `this`, or a module function that gets such a field, is not seen.
  - After `A me = this;`, a `ref` to a plain field through `me` (`ref var r = me.n;`) can give a false error. Use the field without `me`.
  - A kill is the call of a member that is not `readonly` on the source. A call on a type with no facts counts as a kill. This can give a false error.
  - Interim kill rule: an assignment of a new handle to the owner ends the stable borrows below it, also with a pin, because the borrow names the old object.
  - A `var p` from a `T*` return of a value struct is a borrowed pointer. A later shape change of the owner is not seen. A `T*` local gets no compile-time stale error.
  - `ref var r = xs[await Idx()]` is allowed, because the ref starts after its own statement.
- A read of a moved local (`std.move(x)`) in a lambda is not checked. A field and an element are not tracked.
- A span local (`Span<int> s = v;`, `std.string_view w = this.label;`) is a borrow with the stale rule (R6): a use after a change of the owner size is a compile error at the use. A span of a `T[N]` is stable. It has these limits:
  - A view from a call (`var t = s.subspan(1)`), a view of a view parameter and a `var` view are plain views. A shape change of the owner can make them point to freed memory.
  - The index check of a view follows the table of [run-time checks](#run-time-checks).
  - A view that a lambda captures, a view parameter of an `async` method, and a view that a native function stores are not checked. The translator cannot tell a stored closure from an immediate call (a sort comparator). The owner can end first, and the view then points to freed memory. Copy the values (`std.vector<T>`, `std.string`) in such code.
  - A native function that takes a `ref`, a `T&` or a view can keep it. The checker cannot see this. The `as_ref` check only tests for null at the call.
  - A view in a container field of a native type or in a tuple is not checked. A `std.string_view` that a script call returns from a native getter has the lifetime that the native code gives it.
- A raw `T*` in a local or a parameter keeps its target address after a native free. A `CheckedPtr` field is checked, a local or a parameter is not. A native `T*` that the host frees while a script frame holds it is undefined behavior. In an `async` method, a read of a raw `T*` local after an `await` is a compile error (`the raw pointer 'p' is used after 'await'`), unless the local gets a new value after that `await`. The rule follows the control flow: an `await` in a loop body counts for the next step. It does not follow the order inside one expression. A `var` local with an unknown type is not checked. A `T*` parameter is not checked (an `async` method cannot have one). A reload does not free a native object. Keep a `CheckedPtr` or a handle, and check it again after a call that can free the object.
- A script class, struct or enum with the name of a C++ type from a `using` header. Rename the script type.
- Shared state in an `inline` function, an `inline` variable or a template static member of a host header. The script modules build with hidden symbol visibility. Each module gets its own copy of that state, and the host does not share it. Put such state in a `.cpp` file of the host, or mark it exported.
- A namespace block in a `.hot` script. Use `using ns;` for a native namespace.
- A call of a free function by name from the host through `Loader::thunk`. Call a method of a class.
- A function as a value, such as `var f = Add;`. Call it, or write a lambda.
- A `foreach` over a `std.map`, a `std.set` or an unordered container finds the current key again at each step and at each use of a `ref` loop variable. A `var` loop variable takes its copy without a second find. On a map of 4096 elements and an empty body, the loop is about 11 times slower than a plain C++ loop. A `foreach` over a vector, an array, a string or a span has no measured cost.
- A `foreach` over a span that a call returns, such as `foreach (var x in this.Make().View())`. The guard keeps the span, but not the object of the buffer. The span can point to freed memory after the call. A `foreach` over a member of a temporary, such as `this.Make().items`, is safe: the guard keeps the temporary alive.
- A `foreach` over a named `std.list`, `std.multimap` or another container with no index and no unique key: a compile error. Copy the elements to a `std.vector` first.
- A lambda that assigns a `foreach` variable, a structured binding, a `catch` variable, a parameter of an outer lambda or a `for` init local. Only a local or a plain parameter can be a shared cell (see doc/lambdas.md). Copy the value into a local first.
- An `async` free function or an `async` static method. An async function needs an object.
- A collection literal without a declared type: `var x = [1, 2];` is an error.
- A `.cpp` script has no null or bounds checks. The translator keeps a `.cpp` body as C++ text and does not parse expressions. The checks cover `.hot` scripts only.
- `front()`, `back()`, `top()`, `pop()`, `pop_back()` and `pop_front()` on an empty container throw `IndexOutOfRangeException`. The check is in the table of [run-time checks](#run-time-checks). The check covers a call on a name or a member access. It does not cover `a?.back()`, `begin()`, `end()` or `*it`, nor a receiver of an unknown type (`var` of an unknown type). The receiver is the first argument of the helper, so it runs before the other arguments. `m.at(k)` with a missing key throws `KeyNotFoundException`. A native exception (`std::exception`) is not an `Exception`: only a clause for `std.exception`, a native type or `...` takes it. See [Runtime errors](statements-errors.html#runtime-errors).
- A bounds check covers a C array, `std::array`, `std::vector`, `std::deque`, `std::basic_string` (`std::string`), `std::basic_string_view`, `std::span`, `hot::span` and a stub with `[native, checked]`. On a map (`std::map`, `std::unordered_map`, `ea::hash_map` and each type with `mapped_type`), only the plain assignment `m[k] = v` inserts or replaces. Each other use of `m[k]` is a read and throws `KeyNotFoundException` for a missing key: `var x = m[k]`, `m[k]++`, `m[k] += x`, `m[k].f = v` and `ref var r = m[k]`. To add a key, assign it first. `m.at(k)` also throws `KeyNotFoundException`, for each key type. Other C++ containers have no bounds check, because the translator does not know their index rules.
- An `Exception` in a constructor goes to the code that creates the object. A script `new` can catch it. A host `create` call gets the C++ exception. The script error handler does not see it, because no object exists yet.
- A class with two constructors of the same arity does not coerce `null` for a `Weak<T>` parameter. Give the constructors different arities. The translator cannot choose the constructor from a `null` argument.
- A `noexcept` native virtual that a script overrides and whose result has no default value (a reference, for example). The host must give a `hot::noexcept_result<R>` specialization for it. Without it an unhandled `Exception` ends the program.
- A `noexcept` pure virtual native method that no script class implements. The call traps: it reports `abstract method 'C.F' called` and does not end the program.
- Script interfaces (see [Interfaces](inheritance.html#interfaces)) have these limits. An interface cannot inherit from another interface. It has no generics, no fields, no default methods, no `static` members and no `async` methods. A struct cannot implement an interface. `Weak<T>` does not work with an interface, and `new` of an interface is an error. A `.cpp` script has no interfaces. The optimized AOT mode does not support them.
- Script operators (see [Operators](classes.html#operators)) have these limits. There are no `static` operators, no `<=>`, no conversion operators and no overloads. An interface and a `[native]` stub cannot have an operator. A `.cpp` script has no script operators. An operator on a handle is an error, except `==` and `!=`.
- A comparison or an operator with a value return cannot write a field of its own type. The checker reports a direct write (`x = 1`, `x++`, `this.x = 1`, a write to a stored array or container) and a call of a function of the type that writes a field. It does not see a write through a field of a struct type (`pos.x = 1`), a write to a field of a script parent, a call of a native member function on a field, or a write through a handle. The generated member keeps `const_cast`, so such a write is wrong for an object that is truly `const`.
- `??=` is not available. Write `a = a ?? b;`.
- A compound operator (`+=`) is not available on a subclass when the binary operator comes from the parent. `assign_value` throws a `hot::ScriptError` when the two objects have different classes.
- A reload that changes the signature of an interface method on one side only. The translator reports an error and the old generation stays active.
- A native virtual method that a script overrides implements an interface method only when the C++ types are equal.
- Access checks on native members. Only members of known script types are checked, because the translator has no member list for other types. The C++ compiler reports a private native member. The message names the C++ member and points at the script line.
- Two classes whose field initializers build each other with `new`. No order of the classes works, so `hotc` reports `class '<name>' must come before the class that builds it with 'new'`. Use a constructor or a method for one of the two. A field initializer can use a class that comes later in the file when there is no such cycle.
- Brace initializers. Write `T(args)`.
- `::` and `->`. Write `.`.
- A named cast (`static_cast`, `dynamic_cast`, `const_cast`, `reinterpret_cast`) is not supported in a `.hot` script. Use `(T)e`, `T(e)`, `as` or `is`.
- Member access with `.` on an iterator. Write `(*p).x`. A `.` on a `std.optional` or a `std.unique_ptr` works: an empty one throws `NullReferenceException`.
- A constructor field initializer list (`A(int v) : x(v)`). Only `: base(...)` can follow the parameters. Set the field in the body: `this.x = v;`.
- A local function. Use a lambda (`var f = (int x) => x * 2;`) or a method.
- A switch expression (`v switch { 1 => a, _ => b }`) and patterns in `case` labels. Use a `switch` statement or `?:`. A type test is `is C` or `as C`.
- A tuple type `(A, B)` and a tuple expression `(a, b)`. Use `std.tuple<A, B>` and `std.make_tuple(a, b)`. `var (a, b) = e;` reads the parts.
- A default value on a `virtual` or `override` method. An override cannot change the default, so use an overload.
- A raw string literal (`R"(...)"`), the operator `<=>`, `goto` and `nameof(x)`. Each one is an error with its own message.
- A script reflection API and a name string of an enum value. An enum value has no members, so `c.ToString()` is a C++ error. Use a `switch` that returns the name. Custom attributes are for the host (see [Attributes](native-interop-attributes.html)).
- A `struct` field of a move-only type, such as `std.unique_ptr<T>`. A copy of a struct copies each field. Use a class: a class field of a move-only type moves across a reload (see [Move-only fields](hot-reload.html#move-only-fields)).
- Recursion deeper than 10000 script calls (1000 on Windows and in an ASan or TSan build). The call throws `Exception("stack overflow")`, which a `catch` handles. The check is in the table of [run-time checks](#run-time-checks). Every script member function, static method, free function and closure body counts one frame. Change the limit with `hot::set_max_call_depth(n)` (65519 at most). The macro `HOT_MAX_CALL_DEPTH` sets the default, but only when you compile the runtime library. The Windows default is lower because the main thread has a 1 MB stack. The sanitizer default is lower because ASan and TSan make the stack frames larger. A script function frame uses about 100 to 400 bytes of stack in a Debug build, and more with many locals. A thread with a small stack (for example 512 KB on macOS) needs a lower limit.
- Integer `/`, `%`, `/=` and `%=` throw `DivideByZeroException` for a zero divisor (see [Runtime errors](statements-errors.html#runtime-errors)). The check is in the table of [run-time checks](#run-time-checks). The translator skips it when the divisor is a nonzero integer literal other than `-1`, or when an operand has a float type or a script class type. `INT_MIN / -1` wraps and does not trap.
- Integer `<<`, `>>`, `<<=` and `>>=` throw `DivideByZeroException("shift count out of range")` for a negative count or a count not less than the bit width of the promoted left operand. The check is in the table of [run-time checks](#run-time-checks). The translator skips it when the count is a literal in range for a known left type, or when an operand has a float type or a script class type. A left shift wraps. A right shift of a negative value is arithmetic.
- Signed overflow wraps because the script compile has `-fwrapv`. The flag is in the JIT backend, the Clang files backend and the AOT library (`hot_add_scripts`). MSVC has no such flag: an MSVC build does not guard signed overflow in scripts. MSVC does not exploit it in practice.
- A null handle, a null `T*` or an expired `CheckedPtr` that a script passes to a native `T&` or `const T&` parameter (the plain form `F(w)`) throws `NullReferenceException`. The check (`hot::as_ref`) is in the table of [run-time checks](#run-time-checks). A null value passed to a native `T*` parameter stays `nullptr`, because null is a valid pointer argument. The member access `p.x` and `*p` on a null `T*` or a null handle keep the check of `HOT_RUNTIME_CHECKS`: with `HOT_RUNTIME_CHECKS=0` a null native pointer from a native call is undefined behavior. A `CheckedPtr` field is always checked. A cast never tests for null.
- A cast from a float type to an integer type gives the nearest limit for a value out of range, and `0` for `NaN` (`hot::float_to_int`). It covers `(T)f` and `T(f)` when `T` is a builtin integer type or a C++ integer name. An implicit conversion of a value with a known type gives the same result and a warning (see [Types](types.html)). It does not cover: an implicit conversion of a value with an unknown type, an index of a container that is not a sequence, a compound assignment to a field or an element (only the warning), a cast to an alias of an integer type (`using Id = int;`), a cast to `bool`, and a cast that a native header writes. A `.cpp` script has no shift check and no float cast check, because the translator does not change it. It gets `-fwrapv`.
- The compound helpers `hot::div_assign`, `hot::mod_assign`, `hot::shl_assign` and `hot::shr_assign` take the target by reference. A bit-field target (`s.bf <<= 1`, `s.bf /= n`) does not compile. Write `s.bf = s.bf << 1`.
- A user `operator<<` or `operator>>` must be findable by argument-dependent lookup from the namespace `hot`, because `<<` becomes `hot::shl`. Put the operator in the namespace of its argument type.
- The frame count has gaps. A coroutine body and a free function or static method of a `.cpp` script do not count their frames, so a recursion only through them can still overflow the stack. A destructor does not count its own frame and cannot throw. A lambda in the body of a destructor has no frame guard either. While an exception unwinds the stack, a script function that a destructor calls can go 15 frames over the limit.
- More than 64 nested statements, 15 nested lambdas or 256 operators in one expression. Each level uses parser stack, so the limits are fixed. The parser reports `maximum nesting depth exceeded`.
- macOS. It is experimental: a CI job builds and tests it, and no maintainer runs it (see [macOS](macos.html)). Windows works with MSVC, and the CI tests it on Windows (see [Windows](windows.html)).
- A real Visual Studio or gdb debugger session. It is untested. An lldb session and an lldb-dap session run in the tests on Linux when lldb is installed.

A `.cpp` script (see [C++ scripts](cpp-scripts.html)) has more limits. It has no properties, no script virtual methods without `override`, no script-class handles and no `new`, and no script inheritance.

## What can still crash

- A lambda that uses `this` in a class whose weak handle has no `W(T*)` constructor, or that a lambda captures before a handle owns the object. The lambda keeps a raw pointer to the owner: a call after the owner died reads freed memory. A class with a `std::shared_ptr` handle, or a custom weak handle with `W(T*)`, gives a stale call instead.

A HotScript program does not crash the process through an invalid access, with these exceptions. Each item has its details in the list above. The table of the checks that exist is in [Checks against crashes](statements-errors.html#checks-against-crashes).

- A raw `T*` in a local or a parameter, after a native free. A raw `T*` local that an `await` suspends is a compile error until it gets a new value.
- A native function that stores a `ref`, a `T&` or a view. A view that a lambda or an `async` method keeps.
- A change of a container through an alias, another method or a free function, while a view, a `ref` parameter or a `ref` without a guard uses it. A `foreach` and a `ref` local to an element have a run-time guard (`InvalidOperationException`).
- A `.cpp` script. It has no null, bounds, shift, float cast or `ref` lifetime checks.
- A container with no bounds check, `a?.back()`, `begin()`, `end()` and `*it`.
- An implicit float to integer conversion that is out of range.
- Signed overflow in an MSVC build.
- A recursion only through a closure, a coroutine or a free function of a `.cpp` script. A thread with a small stack.
- A crash inside native code that the script calls.

## Run-time checks

The CMake option `HOT_RUNTIME_CHECKS` (macro `HOT_RUNTIME_CHECKS`) removes two checks only. All other checks stay on in each build.

| Check | Error | `HOT_RUNTIME_CHECKS=1` | `HOT_RUNTIME_CHECKS=0` |
| --- | --- | --- | --- |
| Null pointer, null handle, expired `CheckedPtr` (`hot::deref`, `hot::star`) | `NullReferenceException` | on | on |
| `hot::as_ref` | `NullReferenceException` | on | on |
| Index of an array, `std::vector` and a checked container | `IndexOutOfRangeException` | on | off |
| Empty `T?` | `NullReferenceException` | on | off |
| `front()`, `back()`, `top()`, `pop()`, `pop_back()`, `pop_front()` on an empty container | `IndexOutOfRangeException` | on | on |
| Integer divide and modulo by zero | `DivideByZeroException` | on | on |
| Shift count out of range | `DivideByZeroException` | on | on |
| `m.at(k)` or a read of `m[k]` on a map with a missing key (each key type) | `KeyNotFoundException` | on | on |
| Recursion deeper than the call depth limit | `Exception` | on | on |
| `foreach` change of the container | `InvalidOperationException` | on | on |
| Use of a `ref` or `out` local after a change of its container | `InvalidOperationException` | on | on |

The check of `InvalidCastException` (HOT-129) is not in this table yet.

## Limits

These limits come from the type system. The null findings are off: a null access throws at run time.

- A member-level `[nonnull]` is not available in a stub. A stub has no members. Use `[nonnull]` on a whole class.
- `h.reset(rawptr)` is always an error. A shared pointer cannot come from a raw pointer.
- `NativeBase b = this;` is an error, unless `enable_shared_from_this` is known for the native base.
- `Span<T>` is `hot::span<T>` and works with C++17. The option `HOT_VIEW_TYPE=std` selects `std::span<T>`, which needs C++20. The choice is one constant for the whole build. See [The view type](types.html#the-view-type).
- AOT code and modules: a weak importer includes the shell header of each import (`<owner>.shell.h`). A strong importer (a script parent in another unit) includes the interface header (`<owner>.iface.h`), so the parent links. In optimized AOT code (`OPTIMIZED`, `HOT_SCRIPT_OPTIMIZED`), an importer calls the exported forwarders of the owner unit (`hot_fn_<unit>__<symbol>`, `hot_mv_<unit>__<name>`). A unit of optimized code has no reload and no revert.
- A `.cpp` script that imports a `.hot` script: the classes of the import come after the text of the file. So a class of the `.cpp` script cannot have a script parent from the import.
- The lldb formatters (`tools/lldb/hot_formatters.py`) do not show fields or frames of optimized AOT code (`OPTIMIZED`, `HOT_SCRIPT_OPTIMIZED`).
- The lldb summary of a state block shows the generation of the module of the current frame (the variable `GEN`), not the generation of the object. The name of a state block has no generation. A frame of the host shows no generation. The natvis file shows no generation.

## Order of evaluation

The order of evaluation is the C++ order. The arguments of a call and the operands of a binary operator have no fixed order: in `F(A(), B())`, `B()` can run first, and compilers differ. An assignment calculates its right side first. Only `&&`, `||`, `??`, `?:` and `,` go from left to right. A local that changes and is used again in one expression is an error. If the order is important, put each step in a local.

`someString + 1` appends a character or does not compile, it does not make text. Use `$"{...}"`.

## `unsafe` and native calls

A `var` local of a raw pointer needs `unsafe { }` for an index and for arithmetic, as a declared `T*` does. An index or arithmetic directly on a native call result (`a.Find()[5]`) does not. A `var` of a container iterator (`begin()`, `end()`, `find()` and the other standard names) does not need `unsafe { }`, also when the iterator is a `T*`.
