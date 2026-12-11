// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The surface type names Value<C>, Weak<T> and Box<S>. They are built-in generic types that the
// script writes. The translator maps each one to an internal form that the later passes know:
//   Value<C>  becomes the bare "C" (the value object box) in flip_counted_types(),
//   a plain counted class T becomes "$T" (the handle) in flip_counted_types(),
//   Box<S>    becomes "$S" (the handle form of a struct),
//   Weak<T>   becomes the weak flag and "$T".
// The generated C++ is the same as for the internal form.
// A generic declaration of the script with the same name wins: the name is not a surface type then.
#pragma once

#include "ast.h"
#include "diag.h"
#include "parser/generics.h"
#include "types.h"

#include <functional>
#include <set>
#include <string>
#include <vector>

namespace hotc
{

// The place that collects the uses of Value<C> and Box<S> while the parser reads a script. Null
// when no parse is active.
std::vector<ast::SurfaceUse>*& surface_use_sink();

// The generic declarations of the script that the parser reads, or null. A generic with the name
// of a surface type is not a surface type.
const GenericContext*& surface_generics();

// Maps the surface names of a type tree to the internal forms. A Weak<T> that is the whole type
// stays as it is: surface_types() reads it. A Weak<T> at another place sets "error". Each
// Value<C> and Box<S> goes to the sink, with "pos" as its place.
void map_surface_types(ast::TypeRef& t, uint32_t pos, std::string* error);

// The STL entries of the current call, or null. map_array_marks() reads the entry Vector and sets
// the used bits of Vector and Array, and of each entry whose head a written type names.
StdEntries*& surface_entries();

// Each written "T[]" of the node becomes the head path of the entry Vector of surface_entries(), or
// "std.vector" when it is null. The default is "std.vector<T>" (a value). The marks after the "[]" stay
// on the vector. The view of a "Span<T>" is not such a mark. map_surface_types() calls it.
void map_array_marks(ast::TypeRef& t);

// MIGRATION-TEMP: remove after migration (rule "handle_mark")
// The node of a "$" token goes to the migrate marks and to the surface uses. "in_new": "new $T(".
void record_handle_mark(const ast::TypeRef& t, bool in_new);
// Each node of the tree with a "$" token.
void record_handle_marks(const ast::TypeRef& t);

// The pass on the parsed script. It moves a Weak<T> of a field, a parameter or a local to the
// weak flag and "$T". A Weak<T> at any other place is an error.
void surface_types(ast::Script& sc, const LineMap& map, Diagnostics& diag);

// The flip: a plain counted class "T" of a declaration is the handle, the same as "$T". The pass
// writes "$T" for it and the internal box "C" for "Value<C>". The other passes read these forms.
// The pass works on the type trees and renders the type texts again.
// "old_meaning": only "Value<C>" changes, a plain name keeps the meaning of the old language.
// "extra_fns" are the function lists that the translator holds apart from the script.
// "native" is the second pass: the first pass does not know the native bases yet, so a native class
// with a handle from its base ("class : RefCounted") stays. The predicate names such a class.
// "for_value": the name is X of a declared "Value<X>". The predicate then also reads the class facts.
// "type_callee" (second pass) tells what the callee "parts" of "X<A>(...)" names: 't' a type or a function
// template with the note [ptr_args], 'f' another name (a C++ function template, or a name that the probe
// does not declare), '?' no probe answer. A 't' callee ("std.vector<C>()") flips a top-level counted class
// as a declaration does. An 'f' callee keeps the class. A '?' callee flips only a script class.
// "callees" (first pass) gets the callee names that have template arguments, for the probe.
using NativeHandleFn = std::function<bool(const std::string&, bool for_value)>;
using TypeCalleeFn = std::function<char(const std::vector<std::string>&)>;
// "roles" (second pass): TypeModel::handle_role with the native bases. At a top-level type position,
// "SharedPtr<T>" of a native class T becomes the handle "T", and "WeakPtr<T>" the weak handle (design 04,
// decision 4: the same type). "hotc --migrate" marks the spellings (rule "counted_ptr_type").
using HandleRoleFn = std::function<char(const std::string& head_word, const std::string& type)>;
void flip_counted_types(ast::Script& sc, const TypeModel& types, bool old_meaning,
    const std::vector<std::vector<ast::Method>*>& extra_fns = {}, const NativeHandleFn* native = nullptr,
    const TypeCalleeFn* type_callee = nullptr, std::set<std::vector<std::string>>* callees = nullptr,
    const HandleRoleFn* roles = nullptr);

// The flip of one module variable of another unit.
void flip_counted_field(ast::Field& f, const TypeModel& types, bool old_meaning, const NativeHandleFn* native = nullptr);

// Checks the uses of Value<C>, Box<S> and Ptr<T> of the script against the type model. "qualify" gives
// the qualified name of a bare native name ("using Urho3D;"), or null.
void check_surface_uses(const ast::Script& sc, const TypeModel& types, const LineMap& map, Diagnostics& diag,
    const std::function<std::string(const std::string&)>* qualify = nullptr);

} // namespace hotc
