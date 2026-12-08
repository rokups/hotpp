// MIGRATION-TEMP: remove after migration (rule "borrow_decl")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rule of the local reference. The parser gives the place of the new "var" as a mark
// (migrate.h). The rule does not read the script text.
#include "migrate.h"

namespace hotc
{

// Rule "borrow_decl": "ref x = e" and "foreach (ref x in c)" become "ref var x ...".
void migrate_borrow_decl(const MigrateInput& in, MigrateOutput& out)
{
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::RefDecl && mk.offset <= in.text.size())
            out.edits.push_back({static_cast<uint32_t>(mk.offset), 0, "var "});
}

} // namespace hotc
