// MIGRATION-TEMP: remove after migration (marks for the migrate rules)
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The grammars add a mark at a parser position. "hotc --migrate" sets the collector. A normal
// compile leaves it null, so the marks cost nothing.
#pragma once

#include "../migrate.h"

#include <vector>

namespace hotc
{

inline thread_local std::vector<MigrateMark>* g_migrate_marks = nullptr;

inline void add_migrate_mark(MigrateMarkKind kind, size_t offset, size_t length)
{
    if (g_migrate_marks)
        g_migrate_marks->push_back({kind, offset, length});
}

} // namespace hotc
