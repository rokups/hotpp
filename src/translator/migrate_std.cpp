// MIGRATION-TEMP: remove after migration (the rules of the HOT-157 STL entries)
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rules of the STL entries (HOT-157). The parser gives the old forms as marks
// (migrate.h). A rule replaces the range of a mark with its "name". The rules "lib_ns" and
// "ptr_args_stub" also move the new stub out of the module attribute list.
#include "migrate.h"
#include "std_entries.h"

#include <algorithm>
#include <map>

namespace hotc
{

namespace
{

// MIGRATION-TEMP: remove after migration
void replace_marks(const MigrateInput& in, MigrateOutput& out, MigrateMarkKind kind)
{
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == kind && mk.offset + mk.length <= in.text.size())
            out.edits.push_back({static_cast<uint32_t>(mk.offset), static_cast<uint32_t>(mk.length), mk.name});
}

// MIGRATION-TEMP: remove after migration
// The finding at a mark.
void add_finding(const MigrateInput& in, MigrateOutput& out, const MigrateMark& mk, std::string msg)
{
    SourcePos pos{1, 1};
    for (size_t i = 0; i < mk.offset; ++i)
        in.text[i] == '\n' ? (++pos.line, pos.col = 1) : ++pos.col;
    out.findings.push_back({pos, std::move(msg)});
}

// The finding "add header=" at each mark of the kind.
void header_findings(const MigrateInput& in, MigrateOutput& out, MigrateMarkKind kind)
{
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == kind && mk.offset <= in.text.size())
            add_finding(in, out, mk, "add header= to the entry");
}

} // namespace

// MIGRATION-TEMP: remove after migration
// The rules "lib_ns" and "ptr_args_stub" (one pass for both, because one list can hold both).
// It removes each old item from its module attribute list with one comma. The stubs (from the "name"
// of the marks) go on their own lines after the list. An empty list goes away. The edits do not
// touch the other items, so the other rules work in the same list. The marks give the spans.
void migrate_stub_moves(const MigrateInput& in, MigrateOutput& out)
{
    std::map<size_t, std::vector<const MigrateMark*>> lists; // the offset of "[" gives the marks
    for (const MigrateMark& mk : in.marks)
        if ((mk.kind == MigrateMarkKind::LibNs || mk.kind == MigrateMarkKind::PtrArgsAttr)
            && mk.list.semi < in.text.size())
            lists[mk.list.open].push_back(&mk);
    for (const auto& [open, ms] : lists)
    {
        const MigrateList& list = ms[0]->list;
        const auto& items = list.items;
        const size_t n = items.size();
        std::string stubs;
        std::vector<bool> gone(n);
        for (const MigrateMark* m : ms)
        {
            // The name of a LibNs mark is the namespace. A stub cannot name the array alias: it needs an entry.
            const bool lib = m->kind == MigrateMarkKind::LibNs;
            if (lib)
                add_finding(in, out, *m, "add a StdTypes.Array entry for " + m->name + "::array");
            stubs += (stubs.empty() ? "" : "\n") + (lib ? "[native, checked] " + m->name + ".vector;" : m->name);
            for (size_t i = 0; i < n; ++i)
                gone[i] = gone[i] || items[i].first == m->offset;
        }
        if (std::count(gone.begin(), gone.end(), true) == static_cast<ptrdiff_t>(n))
        {
            out.edits.push_back({static_cast<uint32_t>(open), static_cast<uint32_t>(list.semi + 1 - open), stubs});
            continue;
        }
        for (size_t i = 0, j; i < n; i = j) // a run of old items goes with the comma after it, or at the end with the comma before it
        {
            for (j = i + 1; gone[i] && j < n && gone[j]; ++j)
                ;
            if (!gone[i])
                continue;
            const size_t from = j < n ? items[i].first : items[i - 1].second;
            const size_t to = j < n ? items[j].first : items[j - 1].second;
            out.edits.push_back({static_cast<uint32_t>(from), static_cast<uint32_t>(to - from), ""});
        }
        out.edits.push_back({static_cast<uint32_t>(list.semi + 1), 0, "\n" + stubs});
    }
}

// MIGRATION-TEMP: remove after migration
// Rule "std_ns": the removed [std("ns")] has no edit. The finding lists the entry members.
void migrate_std_ns(const MigrateInput& in, MigrateOutput& out)
{
    std::string members;
    for (std::string_view n : kStdTypesNames)
        members += (members.empty() ? "" : ", ") + std::string(n);
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::StdNs && mk.offset <= in.text.size())
            add_finding(in, out, mk, "std(\"" + mk.name + "\") is removed: write one lib(StdTypes.X, type=\"...\", header=\"...\") entry per feature; the members are " + members);
}

// MIGRATION-TEMP: remove after migration
// Rule "array_entry": [array(...)] becomes an entry of Array or Vector. The entry needs a header.
void migrate_array_entry(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::ArrayAttr);
    header_findings(in, out, MigrateMarkKind::ArrayAttr);
}

// MIGRATION-TEMP: remove after migration
// Rule "optional_entry": [optional("ns")] becomes the entries Optional and Nullopt. They need a header.
void migrate_optional_entry(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::OptionalAttr);
    header_findings(in, out, MigrateMarkKind::OptionalAttr);
}

// MIGRATION-TEMP: remove after migration
// Rule "checked_note": the note "checked_index" becomes "checked".
void migrate_checked_note(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::CheckedNote);
}

// MIGRATION-TEMP: remove after migration
// Rule "placeholder_braces": "$T", "$N" and "$B" in an attribute string become "{T}", "{N}" and "{B}".
void migrate_placeholder_braces(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::Placeholder);
}

} // namespace hotc
