// MIGRATION-TEMP: remove after migration (rule "bang")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "migrate.h"

namespace hotc
{

// Rule "bang": deletes the postfix "!" and the statement "x!;". A statement alone on its line
// takes the whole line. A "!" inside a deleted statement gives no edit of its own.
void migrate_bang(const MigrateInput& in, MigrateOutput& out)
{
    const std::string& t = in.text;
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    size_t covered = 0; // the end of the last deleted statement
    for (const MigrateMark& m : in.marks)
    {
        if (m.kind == MigrateMarkKind::BangStatement && m.offset >= covered)
        {
            size_t b = m.offset, e = m.offset + m.length;
            size_t lb = b, le = e;
            while (lb > 0 && blank(t[lb - 1]))
                --lb;
            while (le < t.size() && blank(t[le]))
                ++le;
            if ((lb == 0 || t[lb - 1] == '\n') && (le == t.size() || t[le] == '\n'))
            {
                b = lb;
                e = le < t.size() ? le + 1 : le;
            }
            out.edits.push_back({static_cast<uint32_t>(b), static_cast<uint32_t>(e - b), ""});
            covered = m.offset + m.length;
        }
        else if (m.kind == MigrateMarkKind::PostfixBang && m.offset >= covered)
            out.edits.push_back({static_cast<uint32_t>(m.offset), 1, ""});
    }
}

} // namespace hotc
