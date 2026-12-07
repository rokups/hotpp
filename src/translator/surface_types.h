// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The surface type names Value<C>, Weak<T> and Box<S>. They are built-in generic types that the
// script writes. The translator maps each one to an internal form that the later passes know:
//   Value<C>  becomes the bare "C" (the box hot::Value<C>),
//   Box<S>    becomes "$S" (the handle form of a struct),
//   Weak<T>   becomes the weak flag and "$T".
// The generated C++ is the same as for the internal form.
// A generic declaration of the script with the same name wins: the name is not a surface type then.
#pragma once

#include "ast.h"
#include "diag.h"
#include "parser/generics.h"
#include "types.h"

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

// Rewrites the surface names of a type text to the internal forms. A Weak<T> at the start of the
// text stays as it is: surface_types() reads it. A Weak<T> at another place sets "error". Each
// Value<C> and Box<S> goes to the sink, with "pos" as its place.
std::string rewrite_surface_types(const std::string& type, uint32_t pos, std::string* error);

// The pass on the parsed script. It moves a Weak<T> of a field, a parameter or a local to the
// weak flag and "$T". A Weak<T> at any other place is an error.
void surface_types(ast::Script& sc, const LineMap& map, Diagnostics& diag);

// Checks the uses of Value<C> and Box<S> of the script against the type model.
void check_surface_uses(const ast::Script& sc, const TypeModel& types, const LineMap& map, Diagnostics& diag);

} // namespace hotc
