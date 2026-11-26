// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The rule for a raw pointer local after an "await" (doc/limits.md, doc/async.md). The host can free
// the target while the task waits. A read of a "T*" local that an "await" suspended is an error,
// unless the local got a new value after that "await". The pass follows the control flow: a loop
// body counts for the next step, a branch that ends does not count. It does not change the AST.
#pragma once

#include "ast.h"
#include "diag.h"

namespace hotc
{

// Checks the "async" methods of one ".hot" class. Each finding goes to the diagnostics.
void check_await_ptrs(const ast::ClassDef& cd, const LineMap& map, Diagnostics& diag);

} // namespace hotc
