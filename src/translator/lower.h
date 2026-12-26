// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The lowering pass. It changes the parsed script AST into AST that the printer
// (emit.h) prints as C++. translate() in hotc_lib.cpp uses this pass. The pass has the
// rules of the old token rewriter:
//  - The set "locals" has block scope. A name stays in the set until the end of its block,
//    loop, catch clause or lambda. The pass visits the nodes in the order of the script
//    text, so a use before a declaration sees no local.
//  - A local declaration, a parameter of a fn and a parameter of a lambda add a
//    name to "locals".
//  - The script uses "." for a scope and for a member access. A name with more than one part
//    is a member chain when the first part is a local. Else it is a scope chain and the
//    parts join with "::". A member access on a value (not "this" and not "base") becomes
//    "hot::deref(object).member". The helper works for a pointer and for a reference.
//  - "this.P" and a bare "P" (not a local) name the property P of the class. A read becomes
//    "Cls__get_P(self)". The statement "P = e;" becomes "Cls__set_P(self, e);". The statements
//    "P op= e;", "++P;" and "P++;" become "Cls__set_P(self, Cls__get_P(self) op (e));".
//  - "obj.P" names the property P of another object of the class. A known type of obj decides
//    (S20b): a script class gives its accessors, a native type gives the native member. The
//    native base of the family and an unknown type keep the name rule: P must be a property
//    of the class. "base.P" is not a property.
//    The object becomes "hot::shell_of<Cls_Shell>(obj, "Cls")". The helper checks at run
//    time that the object is a script object of the class. The C++ compiler rejects an
//    object that is not of the native base type. A read becomes "Cls__get_P(shell)".
//  - A write that gives a value uses a helper of runtime.h. So "a = this.P = 1" and
//    "x = (p.P += 2)" compile. "hot::prop_set" gives the assigned value.
//    "hot::prop_update" gives the new value. "hot::prop_post" ("P++") gives the old
//    value. A compound write on another object also uses prop_update in a statement. The
//    helper evaluates the object once.
//  - Type-directed access. When the type of "obj" is a script class C (see RCtx), "obj.f" becomes
//    "state_of(hot::shell_of<C_Shell>(obj, "C"))->f" and "obj.M(a)" becomes
//    "C__M(hot::shell_of<C_Shell>(obj, "C"), a)". The helper throws std::runtime_error for a
//    null handle. A bare "this" becomes "hot::handle_from_this<H>(self)" where a handle type is
//    expected: a "return", an initializer, an assignment and an argument of a script function.
#pragma once

#include "ast.h"
#include "diag.h"
#include "types.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hotc
{

// What the lowering pass knows about the class that it works on.
struct RCtx
{
    const ast::ClassDef* cls = nullptr;
    std::map<std::string, std::string> field_type;
    // The array forms ("T[N]", "T[]" and the spans) of the fields and the locals, read from the type trees.
    // "size" is the length of a "T[N]", else -1. "text" is the type as the script writes it, "elem" the element.
    struct ArrayInfo
    {
        int64_t size = -1;
        std::string text, elem;
        ast::TypeRef tree; // the full tree: the element tree comes from it
    };
    std::map<std::string, ArrayInfo> array_fields, array_locals;
    std::set<std::string> fns;
    // The properties of the class. A read becomes a call of get_Name. A write becomes a
    // call of set_Name. The translator makes the accessor fns before the lowering pass.
    struct PropInfo
    {
        bool has_get = false, has_set = false;
    };
    std::map<std::string, PropInfo> props;
    std::set<std::string> locals; // parameters and declared locals
    std::set<std::string> function_locals; // the locals with the type of the Function entry
    std::map<std::string, bool> std_get_locals;  // the locals with a tree: true for a container of std tuples or pairs (std_get_tree)
    // Weak handles (task 38). "weak_fields" has the "[weak]" fields of the class. "weak_locals" has
    // the "[weak]" parameters and locals. A read of such a name becomes "hot::lock(name)". The
    // statement "name = null;" becomes "name.reset();". A field of a script parent and a field of
    // another script object are weak when the AST of the field says so.
    std::set<std::string> weak_fields;
    std::set<std::string> weak_locals;
    // The locals and parameters with the type "T*&": object_type() drops the pointer of that type.
    std::set<std::string> ptr_ref_locals;
    // box uses (design 7.10). "value_fields" has the box fields of the class and
    // "value_locals" has the box parameters and locals. Such a name holds a value object.
    // A conversion to a box target copies the object. "new C()" is the exception: the new
    // object goes into the Value without a copy. A handle that goes to a box target is copied.
    std::set<std::string> value_fields;
    std::set<std::string> value_locals;
    // The names in "value_locals" that are "ref" locals: they name another box, so a return of one copies.
    std::set<std::string> ref_value_locals;
    // The parameters of the method with "in Value<C>" (or a box): they borrow the object.
    std::set<std::string> value_params;
    // The by-value locals of this function. No parameter, "ref" local or "foreach" variable.
    std::set<std::string> plain_locals;
    // The value loop variables of "foreach" in scope: a write to one changes a copy (HOT-135).
    std::map<std::string, std::string> value_loops;
    // The shared cells (G06): the locals with "VarDeclStmt::shared". A lambda that uses such a
    // name binds "auto& x = *__cell_x;" at the start of its body.
    std::set<std::string> cell_locals;
    // The locals that the body never writes (VarDeclStmt::is_const). A borrow through one needs no pin.
    std::set<std::string> const_locals;
    // The "foreach" variables that the guard gives at each use: the name and the C++ text.
    std::map<std::string, std::string> path_names;
    // True when the function that the pass lowers returns a "C" (a bare script class).
    bool ret_value = false;
    bool allow_this = true;
    // True while the pass lowers the body of a static method or of a free function. "allow_this" is
    // false then. "static_name" is the function name. "in_free_fn" is true for a free function: its
    // class (cls) is an empty synthetic class.
    bool in_static = false;
    // The body of a destructor: it must not throw, so a lambda in it has no frame guard.
    bool in_dtor = false;
    bool in_free_fn = false;
    std::string static_name;
    // True in a "convert_" hook: the other script objects can have the old layout.
    bool convert_hook = false;
    // The free functions of the script ("T name(args) { }" at file level). A bare call "F(args)"
    // finds a static method of the class (or of a script parent) first, then a free function.
    const std::vector<ast::Method>* free_fns = nullptr;
    // True while the pass lowers the body of an "async" method. A "return" becomes "co_return".
    bool async_body = false;
    // The lowering counts the "co_await" and the "co_return" of an async body here (not in a
    // lambda). Zero: the body is not a coroutine yet (hotc_lib.cpp adds one co_await).
    int co_keywords = 0;
    // True for optimized AOT code. The fields are members of the shell, so there is no state_of.
    bool aot_optimized = false;
    // True in the default value of a parameter. The value is in a C++ declaration, so it cannot
    // use a field, a parameter, a script function or "this".
    bool in_default = false;
    // True in the initializer of a class or struct field. The initializer is in a C++ member
    // declaration, before the prototypes of the script functions. It cannot call a function.
    bool in_field_init = false;
    std::string where; // the name of the function, for the stale call log of a lambda
    // The base of the lambda keys of the function ("<unit>:<Class>::<function id>"), see
    // lambda_key.h. Empty: the lambdas get no key.
    std::string lambda_base;
    // The tag structs of the reloadable lambdas of the unit (hot/runtime/lambda.h). The lowering
    // adds one struct for each lambda. The translator writes them at namespace scope, after the
    // live flag. Null: a lambda becomes a hot::make_closure call (no tag, no box).
    std::vector<std::string>* lambda_tags = nullptr;
    // The C++ value of the unbound method group "C.M" of the class C of the pass (doc/lambdas.md,
    // "Method groups"): a hot::MethodRef on the slot of M. Empty: the class has no slot table, so
    // the group is an error.
    std::function<std::string(const ast::Method&)> method_ref;
    // The map gives the line and column of an error. Without a map an error has no line.
    const LineMap* map = nullptr;
    // The type model. With null, the pass keeps the types as the script writes them.
    const TypeModel* types = nullptr;
    // The names of all classes of the script.
    std::set<std::string> script_classes;
    // The names of the script interfaces. "new I()" and "box I" are errors.
    std::set<std::string> script_interfaces;
    // The script interfaces by name (design 41b). A call "i.M(a)" of an interface value becomes
    // "I__M(i, a)". The methods give the parameter types for the conversion of the arguments.
    std::map<std::string, const ast::InterfaceDef*> iface_defs;
    // The script enums: the name to the underlying type. $"{e}" of an enum prints the integer.
    std::map<std::string, std::string> script_enums;
    // The script classes that "new" can build now: the class itself and the classes that the
    // translator emitted before it. "new C(args)" of such a class becomes "C__new(args)".
    std::set<std::string> new_classes;
    // Type information for the member access on a script object (design 7.10.1). The pass has
    // no full type check. It knows only these types, as the script writes them:
    //  - "classes": all script classes by name (with the script types of their members),
    //  - "local_type": the declared type of a parameter or a local, and the type of a "var"
    //    local that starts with "new C(...)" of a script class or with a typed member access,
    //  - "ret_type": the script return type of the function that the pass lowers.
    // With the type of "obj" known as a script class C that is not a struct, "obj.f"
    // reads the field of C, "obj.M(args)" calls the script function M of C and "obj.P" uses
    // the property P of C. If the type is unknown, "obj.P" keeps the old rule (a property of
    // the current class, by name).
    std::map<std::string, const ast::ClassDef*> classes;
    std::map<std::string, std::string> local_type;
    std::string ret_type;
    // Script inheritance (design 4.5). "native_base" is the native base of the root of the
    // script classes (empty: no native base). "native_virtuals" has the names of its virtual
    // methods. "base.M(args)" of such a name in a class with a script parent P becomes
    // "P__base_M(self, args)": the implementation that P sees.
    std::string native_base;
    std::set<std::string> native_virtuals;
    // The names of the protected native virtual methods. "base.M(args)" in a root class calls the
    // public forwarder "__hot_base_M" of the shell: the state struct cannot call a protected member.
    std::set<std::string> protected_natives;
    // The pure native virtual methods that no script class of the parent chain implements: the
    // name to the parameter counts. "base.M(args)" of such a method is an error: it has no body.
    // "concrete_natives" has the other native virtuals (they have a body). The pass has no
    // argument types, so a call with a count that both sets have is not an error.
    std::map<std::string, std::set<size_t>> abstract_natives;
    std::map<std::string, std::set<size_t>> concrete_natives;
    // The same two sets for each native base that declares the virtual: the base name to the method
    // name to the parameter counts. "base<A>.M()" and the check for a plain "base.M()" in two bases use them.
    std::map<std::string, std::map<std::string, std::set<size_t>>> base_abstract, base_concrete;
    // The native base name to the names of its members (all kinds, also the inherited ones) and to
    // the names of its protected virtuals. A plain "base.M" with M in two bases is an error.
    std::map<std::string, std::set<std::string>> base_members, base_protected;
    // The names of the members of the native bases (methods, fields, static members). A bare
    // name of this set, which no local, field, property or script fn hides, names a member of
    // the native base: "Move(1)" means "this.Move(1)".
    std::set<std::string> native_members;
    // The virtuals of the native interface bases (design 4.4): the name to the interface base.
    // "base.F()" of such a virtual calls the implementation of the interface base.
    std::map<std::string, std::string> interface_virtuals;
    // Set to true when a bare "this" becomes a handle (hot::handle_from_this). The translator
    // then gives a native-base shell the base std::enable_shared_from_this. May be null.
    bool* handle_this = nullptr;
    // String interpolation (design 7.3): "std" (the default) or "fmt". Set to true when a
    // string becomes a call of the format function. The translator then adds the include. May be null.
    std::string format_lib = "std";
    bool* uses_format = nullptr;
    // Module variables (design 5.3, 7.3): "Type name = init;" at file level. A bare name that is
    // not a local becomes "hot_mod()->name", an access to the module state block. The map has the
    // names and the script types. "in_module_init" is true in the initializer of a module
    // variable. There, only the variables in "module_earlier" are allowed: the loader runs the
    // initializers in declaration order, so a variable declared earlier has its value.
    // "in_module_hook" is true in a convert hook of a module variable: no module variable is
    // allowed there, because the new block is not complete.
    std::map<std::string, std::string> module_vars;
    bool in_module_init = false;
    std::set<std::string> module_earlier;
    bool in_module_hook = false;
    // The module variables of an imported module: the name and the unit of the owner module. The
    // name is also in "module_vars". An access is "hot_mv_<name>()", a reference from hot::mod_var.
    std::map<std::string, std::string> foreign_vars;
    // True when the top expression of lower_expr is an initializer with a declared type. Then a
    // collection literal is allowed as the whole expression.
    bool typed_init = false;
    // Call-site conversion of a handle to a native parameter (task 33, phase 3). Both hooks may
    // be empty: then no conversion happens.
    //  - "native_key" gives the key of the native function that a call names, else an empty
    //    string.
    //  - "native_carrier" says how the overloads of the function "key" with "argc" arguments
    //    take the argument "arg": "p:T" (T* or const T*), "r:T" (T& or const T&), "h:T" (the
    //    handle itself) or an empty string (no overload, or the overloads do not agree).
    std::function<std::string(const ast::CallExpr&)> native_key;
    std::function<std::string(const std::string& key, size_t arg, size_t argc)> native_carrier;
    //  - "native_overloads" gives the parameter spellings of each overload of the function "key" that
    //    can take "argc" arguments. A last field "+" marks an overload with a pack or a C variadic.
    //    The lowering unwraps a "T?" argument for a native parameter "T" with it.
    std::function<std::vector<std::vector<std::string>>(const std::string& key, size_t argc)> native_overloads;
    //  - "native_method" gives the kind of the member function "method" of the native type (the
    //    answer of NativeMethodFacts::method): 'w' a writer, 'c' a reader, 'n' none, '?' not known.
    std::function<char(const std::string& type, const std::string& method)> native_method;
    //  - "native_value" is true for a native class that the probe knows as a value: not a pointer,
    //    no "operator->", not a handle.
    std::function<bool(const std::string& type)> native_value;
};

// The context of a class: the fields and the script fns. A body or an initializer
// starts from a copy of it.
RCtx make_class_ctx(const ast::ClassDef& cd);
// Adds the parameters of a fn to the locals.
// It also records the script types of the parameters.
void add_params(RCtx& cx, const std::vector<ast::Param>& params);

// The number text in C++: "1.5" with a float context becomes "1.5f", "3L" becomes "int64_t{3}".
// "1f" becomes "1.0f" and "1d" becomes "1.0". An invalid suffix sets "error" (when given).
// "target" is the C++ numeric type of the context (empty: none). "direct" is true when the literal
// is the whole value that goes to the type: only then a literal that does not fit is an error.
// MIGRATION-TEMP: remove after migration ("changed_type" for the warning of a new literal type)
// "changed_type" (when given) gets the type name when the literal has another type than before the rules of
// the design (a real literal without a context was float).
std::string rewrite_number(const std::string& n, std::string* error = nullptr, const std::string& target = {},
    bool negative = false, bool direct = false, std::string* changed_type = nullptr);

// Lowers the statements of a block. Each error goes to the diagnostics and the pass continues.
void lower_block(ast::BlockStmt& b, RCtx& cx, Diagnostics& diag);

// The C++ name of a static method ("Owner__s_F", "owner" is the class that declares it) and of a
// free function ("hot_fn_F", "owner" is empty). A call of the function lowers to this name.
std::string static_fn_symbol(const std::string& owner, const std::string& name);
// Lowers one expression. The pass can replace the node. With a "target_type" (the script type of
// the field or the parameter that takes the value), a class handle converts to an interface.
void lower_expr(ast::ExprP& e, RCtx& cx, Diagnostics& diag, const std::string& target_type = std::string());
// Reports an error when "e" is a "new" expression. Call it for the initializer or the default
// value of a "[weak]" field or parameter: the new object dies at once.
// An argument of base(...): '&' is an error here.
void lower_base_arg(ast::ExprP& e, RCtx& cx, Diagnostics& diag);
void check_weak_new(const ast::ExprP& e, RCtx& cx, Diagnostics& diag);
// Lowers the initializer of a box field of the script type "type". A missing initializer
// runs "new T()". The result is a hot::Value expression.
void lower_value_init(ast::ExprP& e, const std::string& type, RCtx& cx, Diagnostics& diag);

} // namespace hotc
