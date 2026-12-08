// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The alive check of a raw pointer local or parameter (design 04, "Borrow"). The pointer is a raw
// "T*" in C++. An operation that can free the object makes the pointer "maybe freed": a call, "new",
// "await", a write to a field, a global, an element or an owner local, the exit of a scope with an
// owner local. A read that such an operation can reach on a path is a checked read.
//
// The pass changes the AST of one body before the lowering:
// - a checked read gets NameExpr::alive ("hot::alive(p, p__g)", "hot::alive_ref(r, r__g)"),
// - an assignment that reaches a checked read gets BinaryExpr::alive_rearm,
// - the guard "hot::AliveGuard p__g(p);" comes before the first statement of the scope of the
//   pointer that has such an operation (a RawStmt). Before it, the object is alive.
// A pointer without a checked read gives the same C++ as before.
//
// Limits: the pass sees names, not types. A user operator, a property and an index are not calls.
// In "p.A(Kill())" the read of "p" comes before "Kill()": it is not checked. A checked pointer of
// a "for" init moves the init into a block before the "for". A pointer declared directly in a
// "case" and a pointer that a lambda writes are not checked. A lambda cannot capture a pointer.
#pragma once

#include "ast.h"

#include <functional>
#include <string>

namespace hotc
{

struct AliveTypes
{
    // True when the C++ type "T*" is a pointer to a counted class with a weak source.
    std::function<bool(const std::string&)> tracked;
    // True when a local of the C++ type owns no object: a builtin or a value type.
    std::function<bool(const std::string&)> plain;
};

// Marks the checked reads of one ".hot" function body.
void mark_alive_reads(ast::Method& m, const AliveTypes& types);

} // namespace hotc
