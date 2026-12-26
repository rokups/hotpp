// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The checks of the script AST that need no libclang (design 5.3, 7.10.4 and 7.10.6).
// The pass runs on the parsed AST, before the lowering. It does not change the AST.
//
// It reports:
//  - a field, a property, a return type or a collection element that holds a borrowed
//    pointer or reference: "T*" or "T&" of a type that is not a handle,
//  - a lambda that captures a "T&" parameter or a local that holds a borrowed
//    pointer or reference,
//  - a "&e" that the script stores: the right side of an assignment, a "return" or a
//    field initializer,
//  - a script function used as a value (it has no address, because a reload replaces it).
//
// The pass sees the types that the script writes. A "var" local from a native call or member
// gets its type from libclang (VarDeclStmt::native_type, S20b).
#pragma once

#include "ast.h"
#include "diag.h"
#include "types.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace hotc
{

// Checks one class. Each error goes to the diagnostics. The pass continues after an error.
// The findings of the borrowed-storage rule are errors with "strict_borrowed". Otherwise they
// are warnings. The rule on the address of a script function is always an error. "is_cpp" is
// true for a class of a ".cpp" script: it can hold a raw pointer to a script class.
// "std_below_20" is true when the C++ standard of the build is older than C++20: an "async"
// method is then an error, because it needs coroutines. "classes" are the script classes of the unit
// with the imported classes: a "ref" call on an object of one of them binds to a "ref" local.
// "facts" are the libclang facts of the native member functions for the stale rule (borrow_flow.h).
// "method" gives 'c' when each member function of the name is const or static, 'w' when one is not,
// 'n' when the type has none, and '?' when the facts do not know the type.
struct NativeMethodFacts
{
    std::function<char(const std::string& type, const std::string& method)> method;
    std::function<bool(const std::string& type, const std::string& method)> stable;
    // True when a non-const member function has a const twin ("data"): "method" gives 'c' for it.
    std::function<bool(const std::string& type, const std::string& method)> twin;
};
void check_class(const ast::ClassDef& cd, const TypeModel& types, const LineMap& map, Diagnostics& diag,
    bool strict_borrowed, bool is_cpp = false, bool std_below_20 = false,
    const std::vector<ast::ClassDef>* classes = nullptr, const NativeMethodFacts* facts = nullptr,
    const struct ModuleFacts* module = nullptr);
// "module": the module variables (name, type) and the free functions of the unit, for the stale rule
// of an element borrow of a module variable.
struct ModuleFacts
{
    std::map<std::string, std::string> vars;
    std::set<std::string> foreign_vars; // the names from "vars" that an import owns
    std::vector<const std::vector<ast::Method>*> fns; // the own free functions, the imported ones
};

// The name of the synthetic struct that holds the module variables.
inline constexpr const char* kModuleClassName = "HotModule";
// The C++ name of the state struct of a script class: "Player" gives "hot_state_Player".
// A script class name cannot start with "hot_", so this name never is the name of a script class.
inline std::string state_struct_name(const std::string& cls)
{
    return "hot_state_" + cls;
}

// The writes and the calls of one function body, from the AST only. It reads no type and no context.
// A "ref" or "out" parameter of a native function is not in the facts.
struct FnFacts
{
    std::set<std::string> own;       // the written names that are not locals: "x", "this.x", "x[1].y"
    std::set<std::string> foreign;   // the written member names of other objects: "m" of "a.m"
    std::set<std::string> calls_own; // the functions of this class or module: "F()", "this.F()"
    std::set<std::string> calls_any; // the functions of other objects and the constructed classes
    std::set<size_t> refs;           // the positions of the "ref" and "out" parameters
    // The arguments of the calls that a "ref" parameter can write: callee, position, own name, member.
    std::set<std::tuple<std::string, size_t, std::string, std::string>> ref_args;
    std::set<std::string> ref_ret;   // the own names that a "ref" return gives: "return items;"
    std::set<std::string> ref_ret_members; // the member names of other objects that a "ref" return gives
    std::set<std::string> ref_calls; // the functions whose result is written, bound to a "ref" or mutated (HOT-179)
    // "f.M()" and "this.f.M()" on a name "f" that is not a local: the root and the method (HOT-178).
    std::set<std::pair<std::string, std::string>> own_calls;
};
// "ref_return" is true for a function with a "ref" return type.
FnFacts collect_fn_facts(const std::vector<ast::Param>& params, const ast::BlockStmt& body, bool ref_return = false);
// All sets in one canonical text.
std::string fn_facts_text(const FnFacts& f);

// Sets the flags of the box uses. A bare script class is a value object box: a field, a
// parameter, a return type or a local of that type gets the flag "value". "$C" is a handle and gets
// no flag. A "ref", "in" or "out" parameter gets no flag: check_value_uses() reports it. A ".cpp"
// script has no box uses: the caller does not call this function for it.
void resolve_value_uses(ast::ClassDef& cd, const TypeModel& types);
void resolve_value_uses(ast::InterfaceDef& d, const TypeModel& types);

// Checks the box uses of a script: fields, parameters, return types and locals (design 7.10). The
// class must have no native base. A declaration without an initializer needs a constructor of the
// class with no parameters. A field of a struct and a module variable cannot hold a box. A "ref",
// "in" or "out" parameter of a box type is an error. Each error goes to the diagnostics. The pass
// does not change the AST.
void check_value_uses(
    const std::vector<ast::ClassDef>& classes, const TypeModel& types, const LineMap& map, Diagnostics& diag);

// True when the standard option ("c++17", "gnu++14", "c++2b") names a standard older than C++20.
// An empty or unknown text gives false.
bool cxx_std_below_20(const std::string& std_name);

// Checks the constructors of a class: no two overloads with the same parameter types, and the
// arguments of "base(...)" use the constructor parameters only (design 7.3). Each error goes
// to the diagnostics.
// Reports each unsafe operation outside an "unsafe { }" block (design 06): pointer arithmetic, a
// pointer index, a pointer cast, a union field and the operator* of a type without a safety contract.
void check_unsafe_gates(const ast::ClassDef& cd, const TypeModel& types, const LineMap& map, Diagnostics& diag);

void check_ctors(const ast::ClassDef& cd, const LineMap& map, Diagnostics& diag);
// Checks the operators of a class or struct: the allowed symbols, the parameter count, the return
// type and the ordering pairs ("<" needs ">"). Each error goes to the diagnostics.
void check_operators(const ast::ClassDef& cd, const LineMap& map, Diagnostics& diag);
// Reports a call by the identifier of an operator ("a.op_add(b)") in the initializers of the module variables.
// User attributes (design 15). The rules: the fields of "struct A : Attribute" hold numbers, bool,
// enums or strings; a use "[A(args)]" gives constants, in field order, then "Name = value"; a type has
// each attribute one time. The base checks reject an attribute as a base (it is a struct).
void check_user_attributes(const ast::Script& sc, const LineMap& map, Diagnostics& diag);
// The attribute struct with the name, or null.
const ast::ClassDef* attribute_struct(const ast::Script& sc, const std::string& name);
// One field of an attribute use and its argument. A null "arg": the field keeps its initializer.
struct AttrValue
{
    const ast::Field* field;
    const ast::Expr* arg;
};
std::vector<AttrValue> attr_values(const ast::ClassDef& attr, const ast::AttrUse& use);
void check_operator_vars(const std::vector<ast::Field>& vars, const LineMap& map, Diagnostics& diag);
// Reports the named casts of a ".hot" script in the places that no body walk reaches: the default
// arguments, the arguments of "base(...)", the constants, the enum values and the static_assert items.
void check_named_casts_outside_bodies(const ast::Script& sc, const LineMap& map, Diagnostics& diag);
// A subclass calls a constructor of its script parent with "base(...)", or implicitly. A private
// constructor of the parent is an error. A protected one is allowed.
void check_base_ctor_access(
    const ast::ClassDef& cd, const ast::ClassDef& parent, const LineMap& map, Diagnostics& diag);

// The type names that a "new" expression names, in all classes of the script. The translator
// emits a "new" function for each script class in the set.
std::set<std::string> new_targets(const ast::Script& sc);
// The classes that a "new" in the block of the class builds: a field initializer or a base
// argument. The block needs the "new" function of each one, so the class comes after them.
std::set<std::string> block_new_targets(const ast::ClassDef& cd);

// The C++ type names that the script writes in declarations, "new" and lambda parameters.
// The translator asks libclang about them when the stub "class *;" is active.
std::set<std::string> used_type_names(const ast::Script& sc);
// The same for one class. The translator uses it to find the script classes that a class names.
std::set<std::string> used_type_names(const ast::ClassDef& cd);
// Adds "type" to "out", and also the type behind a "*" or "&" and the template arguments.
void add_type_names(std::set<std::string>& out, const std::string& type);
// Adds the last part of each name in the type tree to "out": the type and the template arguments.
void add_tree_names(std::set<std::string>& out, const ast::TypeRef& tree);
// The names of "used_type_names" for a class, free functions and fields. Each one can be null.
// The set also has the parts of each name expression and the types in the parameter defaults.
// The AOT code of an importer uses it to find the imported structs that it needs complete.
// The set is conservative.
std::set<std::string> named_types(const ast::ClassDef* cd, const std::vector<ast::Method>* fns,
    const std::vector<ast::Field>* fields);
// True when the type has a trailing "*" or "&".
bool is_borrowed_type(const std::string& type);
// Calls "fn" for the type text of each declaration, "new", "is"/"as" and lambda parameter that
// "used_type_names" reads, and also for the module variables and constants. "fn" can change the text.
// "extra_fns" are more lists of functions that the translator holds apart from the script (the
// declarations of the free functions of the imports and the convert hooks).
void edit_type_texts(ast::Script& sc, const std::function<void(std::string&)>& fn,
    const std::vector<std::vector<ast::Method>*>& extra_fns = {});

// How the body of a script function uses one parameter (design 7.10.5). The pass sees the
// names only, because the lowering has not run. It is conservative:
//  - "mutated": the body assigns to the parameter or to a member of it, applies "++" or "--",
//    passes it to a "T&" parameter or takes "&" of it, or calls a member function on it (the function can be
//    non-const).
//  - "rebound": the body assigns to the whole parameter, applies "++" or "--" to it, or passes
//    it to a "T&" parameter or takes "&" of it. For a handle this is the only change that needs a copy.
//  - "stored": the body assigns the parameter as a whole (right side of "="), returns it,
//    passes it to "new", or uses it in a lambda (a capture keeps a copy).
//
// The context makes the analysis deeper (S20b). All parts are optional:
//  - "script_fn" finds a script function of the class by name. A parameter that the body passes
//    by value to a script function gets the use of the parameter of that function.
//  - "writes" gives the types that a function writes, with the writes of its calls. A parameter of
//    the type T can alias a written type T or a type with T in its template arguments.
//    "class_fields" adds the fields of a script class. The parameter is then "aliased": the
//    generation function takes a copy (a value and a handle).
//  - "const_method" is true when each member function of the name on the native type is const.
//    A call "p.M()" of such a function does not count as a change.
struct ParamUse
{
    bool mutated = false, rebound = false, stored = false, aliased = false;
};
// More parts of the context (S25). The analysis follows a parameter that a call gets:
//  - "call_target" says what a call with a parameter as an argument calls, when it is not a
//    script function of the class (S25): a method of another script class (a call on a handle),
//    or a native function by its key. The call is the node of the AST. Null: not known.
//  - "native_arg" gives how the native function "key" takes the argument "arg" of "argc": 'c' a
//    "const T&" (no change, no store), 'm' a "T&", "T&&" or "T*" (a change, may store), 's' a
//    value or any other form (may store). 's' also means: not known (the conservative answer).
//  - "for_class" gives the context of another script class. A call on a handle uses it, so a
//    bare call in the body of the callee finds the functions of the callee class. The result
//    stays valid while the caller owns the context. The provider can cache it.
struct CallTarget
{
    const ast::ClassDef* script = nullptr; // the static class of the receiver, with "name"
    std::string name; // the method name for "script"
    std::string native; // the key of the native function, e.g. "ns::f"
};
// The finished results by method and parameter name. The context shares one memo for the script.
using ParamMemo = std::map<std::pair<const ast::Method*, std::string>, ParamUse>;
struct ParamContext
{
    ParamMemo* memo = nullptr;
    std::function<const ast::Method*(const std::string&)> script_fn;
    // The types that the function writes, with the writes of its calls (HOT-174).
    std::function<const std::set<std::string>*(const ast::Method&)> writes;
    // The same without the one call of the own function "callee" in the body (HOT-178). Null: not known.
    std::function<std::optional<std::set<std::string>>(const ast::Method&, const std::string& callee)> writes_without;
    // The field types of the script class that a type text names, with the fields of its script
    // parents. "$C" gives the fields of C. Empty for any other type.
    std::function<std::vector<std::string>(const std::string& type)> class_fields;
    std::function<bool(const std::string& type, const std::string& method)> const_method;
    // True when a plain parameter of that type that the body writes gets a body copy of the value (HOT-171).
    std::function<bool(const std::string& type)> value_copy;
    std::function<const CallTarget*(const ast::CallExpr&)> call_target;
    std::function<char(const std::string& key, size_t arg, size_t argc)> native_arg;
    std::function<const ParamContext&(const ast::ClassDef&)> for_class;
};
ParamUse analyze_param_use(const ast::Method& m, const std::string& name, const ParamContext& ctx = {});

// The questions for libclang about native types (S20b, design 7.10.4 and 7.10.5).
// A query is the text of a C++ type for the probe of libclang. The probe has the helpers
// "hotc_ret_f" (the return type of a function pointer or of a member function pointer) and
// "hotc_obj<T>" (the class of an object, of a pointer or of a handle with "element_type").
//  - "vars": each "var" local whose initializer is a native call, a native member or a chain of
//    them, with the query of the type. A chain uses the query of an earlier "var" local.
//  - "methods": for each native type of a value parameter, the names of the member functions
//    that a body calls on the parameter ("p.M()"). The translator asks if they are const.
// A type that names a script class or a script enum is not a query: libclang does not know it.
//  - "calls": for each call that has a parameter of the function as an argument, what it calls
//    (S25). "fn_keys" has the keys of the native functions. The translator asks libclang for
//    their parameters.
struct NativeQueries
{
    std::vector<std::pair<ast::VarDeclStmt*, std::string>> vars;
    std::map<std::string, std::set<std::string>> methods;
    std::map<const ast::CallExpr*, CallTarget> calls;
    std::set<std::string> fn_keys;
    // For each native type: the methods whose call initializes a "ref" or "out" local. The stale rule
    // asks if they are stable getters (check.cpp, stable_call).
    std::map<std::string, std::set<std::string>> stable_methods;
};
NativeQueries collect_native_queries(ast::Script& sc);
// "v.a.b" gives {"v", "a", "b"}: a name with member steps only, also in parentheses. Else empty.
std::vector<std::string> member_path(const ast::Expr& e);
// The type text of a data member of a native type. The probe and the lowering use it as the key.
std::string member_type_key(const std::string& type, const std::string& member);

// True when the class uses "this" on its own, not as the object of a member access. Such a
// class can need a handle for "this" (design 7.10.1). Its shell then derives from
// std::enable_shared_from_this.
bool uses_bare_this(const ast::ClassDef& cd);

} // namespace hotc
