// MIGRATION-TEMP: remove after migration (the rules of the HOT-157 STL entries)
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rules of the STL entries (HOT-157). The parser gives the old forms as marks
// (migrate.h). A rule replaces the range of a mark with its "name". The rules "lib_ns" and
// "ptr_args_stub" also move the new stub out of the module attribute list.
#include "migrate.h"

#include <algorithm>
#include <cctype>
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
// The finding "add header=" at each mark of the kind.
void header_findings(const MigrateInput& in, MigrateOutput& out, MigrateMarkKind kind)
{
    for (const MigrateMark& mk : in.marks)
    {
        if (mk.kind != kind || mk.offset > in.text.size())
            continue;
        SourcePos pos{1, 1};
        for (size_t i = 0; i < mk.offset; ++i)
            in.text[i] == '\n' ? (++pos.line, pos.col = 1) : ++pos.col;
        out.findings.push_back({pos, "add header= to the entry"});
    }
}

} // namespace

// MIGRATION-TEMP: remove after migration
// The rules "lib_ns" and "ptr_args_stub" (one pass for both, because one list can hold both).
// It removes each old item from its module attribute list with one comma. The stubs (the "name"
// of the marks) go on their own lines after the list. An empty list goes away. The edits do not
// touch the other items, so the other rules work in the same list.
// shortcut: "[" is the last "[" before the first old item, and a "]" in a string is skipped only
// after that item. A "[" in an earlier string of the list needs a person.
void migrate_stub_moves(const MigrateInput& in, MigrateOutput& out)
{
    const std::string& t = in.text;
    std::map<size_t, std::vector<const MigrateMark*>> lists; // the offset of "[" gives the marks
    for (const MigrateMark& mk : in.marks)
        if ((mk.kind == MigrateMarkKind::LibNs || mk.kind == MigrateMarkKind::PtrArgsAttr)
            && mk.offset + mk.length <= t.size())
            if (const size_t open = t.rfind('[', mk.offset); open != std::string::npos)
                lists[open].push_back(&mk);
    const auto space = [&](size_t i) { return std::isspace(static_cast<unsigned char>(t[i])) != 0; };
    for (const auto& [open, ms] : lists)
    {
        size_t close = ms.back()->offset + ms.back()->length;
        for (; close < t.size() && t[close] != ']'; ++close)
            if (t[close] == '"')
                for (++close; close < t.size() && t[close] != '"'; ++close)
                    if (t[close] == '\\')
                        ++close;
        size_t semi = close + 1;
        while (semi < t.size() && space(semi))
            ++semi;
        if (close >= t.size() || semi >= t.size() || t[semi] != ';')
            continue; // not a module attribute list: the parser error stays
        std::string stubs;
        for (const MigrateMark* m : ms)
            stubs += (stubs.empty() ? "" : "\n") + m->name;
        const size_t b = open + 1, n = close - b;
        std::vector<bool> del(n);
        for (const MigrateMark* m : ms)
            for (size_t i = m->offset - b; i < m->offset + m->length - b; ++i)
                del[i] = true;
        for (const MigrateMark* m : ms) // one comma for each item: the one before, or else the one after
        {
            const size_t from = m->offset - b, to = from + m->length;
            size_t p = from;
            while (p > 0 && (del[p - 1] || space(b + p - 1)))
                --p;
            if (p > 0 && t[b + p - 1] == ',')
                std::fill(del.begin() + (p - 1), del.begin() + from, true);
            else
            {
                size_t q = to;
                while (q < n && space(b + q))
                    ++q;
                if (q < n && t[b + q] == ',')
                    for (++q; q < n && space(b + q); ++q)
                        ; // the blanks after the comma go too
                if (q < n && q > to)
                    std::fill(del.begin() + to, del.begin() + q, true);
            }
        }
        size_t first = 0, last = n; // the range of the items that stay
        while (first < n && (del[first] || space(b + first)))
            ++first;
        while (last > first && (del[last - 1] || space(b + last - 1)))
            --last;
        if (first == n)
        {
            out.edits.push_back({static_cast<uint32_t>(open), static_cast<uint32_t>(semi + 1 - open), stubs});
            continue;
        }
        std::fill(del.begin(), del.begin() + first, true);
        std::fill(del.begin() + last, del.end(), true);
        for (size_t i = 0; i < n;)
        {
            if (!del[i])
            {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < n && del[j])
                ++j;
            out.edits.push_back({static_cast<uint32_t>(b + i), static_cast<uint32_t>(j - i), ""});
            i = j;
        }
        out.edits.push_back({static_cast<uint32_t>(semi + 1), 0, "\n" + stubs});
    }
}

// MIGRATION-TEMP: remove after migration
// Rule "std_helpers": [std("ns")] becomes [lib(StdTypes.Helpers, type="ns")].
void migrate_std_helpers(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::StdNs);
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
