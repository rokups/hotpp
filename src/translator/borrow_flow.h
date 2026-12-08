// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The stale rule of the borrows (design 06, "Stale borrows"). A borrow is a "ref" or "out"
// declaration, or a "foreach (ref|out)" statement. A kill is a call or an assignment that can free
// the target of a borrow. The checker finds the borrows and the kills (the place logic). This pass
// follows the paths of a body, as the definite assignment of C#: a use of a borrow that a kill
// can reach is an error. A kill without a later use is no error. The head of a "foreach" is a
// use of its borrow: a kill in the body that reaches the next step is an error.
//
// The pass does not change the AST. A lambda body is another function: the pass checks it alone.
#pragma once

#include "ast.h"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace hotc
{

struct StaleInput
{
    // The borrows that can become stale: a VarDeclStmt or a ForOfStmt.
    std::set<const void*> borrows;
    // For each call or assignment node: the borrows that it can make stale, and the cause text, for
    // example "'skeleton.SetNumBones()' at line 12".
    std::map<const ast::Expr*, std::vector<std::pair<const void*, std::string>>> kills;
};

// The errors (position, message) of the uses of stale borrows in one body.
std::vector<std::pair<uint32_t, std::string>> find_stale_uses(const ast::BlockStmt& body, const StaleInput& in);

} // namespace hotc
