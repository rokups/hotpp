// MIGRATION-TEMP: remove after migration (rule "access_default")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "migrate.h"

namespace hotc
{

// Each unmarked member gets "public ", so the later private default keeps its access.
void migrate_access_default(const MigrateInput& in, MigrateOutput& out)
{
    for (const MigrateMark& m : in.marks)
        if (m.kind == MigrateMarkKind::UnmarkedMember)
            out.edits.push_back({static_cast<uint32_t>(m.offset), 0, "public "});
}

} // namespace hotc
