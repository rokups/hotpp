// MIGRATION-TEMP: remove after migration (rule "array_view")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rule of the old view "T[]". The parser gives the two ranges as marks (migrate.h).
// The rule does not read the script text.
#include "migrate.h"

namespace hotc
{

// Rule "array_view": "T[]" becomes "Span<T>" and "const T[]" becomes "ReadOnlySpan<T>".
void migrate_array_view(const MigrateInput& in, MigrateOutput& out)
{
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::ArrayView && mk.offset + mk.length <= in.text.size())
            out.edits.push_back({static_cast<uint32_t>(mk.offset), static_cast<uint32_t>(mk.length), mk.name});
}

} // namespace hotc
