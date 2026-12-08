// MIGRATION-TEMP: remove after migration (rule "iface_override")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rule of the script interface method. The resolver knows the interface method that a
// class method implements and gives the edit as a mark (migrate.h). The rule does not read the script text.
#include "migrate.h"

namespace hotc
{

// Rule "iface_override": "virtual" becomes "override". A method with no word gets "sealed override".
void migrate_iface_override(const MigrateInput& in, MigrateOutput& out)
{
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::IfaceOverride && mk.offset + mk.length <= in.text.size())
            out.edits.push_back({static_cast<uint32_t>(mk.offset), static_cast<uint32_t>(mk.length), mk.name});
}

} // namespace hotc
