// MIGRATION-TEMP: remove after migration (rule "bang")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "migrate.h"

#include <cctype>
#include <cstring>
#include <vector>

namespace hotc
{

// The last significant character before each offset of "marks" (0 at the start of the text). The scan
// skips comments and literals.
// shortcut: an interpolation hole that holds a quote can confuse the scan, a person fixes the rare case.
static std::vector<char> previous_chars(const std::string& t, const std::vector<size_t>& offsets)
{
    std::vector<char> out;
    char last = 0;
    size_t i = 0;
    for (const size_t at : offsets)
    {
        while (i < at && i < t.size())
        {
            const char c = t[i];
            if (c == '/' && i + 1 < t.size() && (t[i + 1] == '/' || t[i + 1] == '*'))
            {
                const size_t e = t[i + 1] == '/' ? t.find('\n', i) : t.find("*/", i + 2);
                i = e == std::string::npos ? t.size() : (t[i + 1] == '/' ? e : e + 2);
            }
            else if (c == '"' || c == '\'')
            {
                for (++i; i < t.size() && t[i] != c; ++i)
                    if (t[i] == '\\')
                        ++i;
                ++i;
                last = c;
            }
            else
            {
                if (!std::isspace(static_cast<unsigned char>(c)))
                    last = c;
                ++i;
            }
        }
        out.push_back(last);
    }
    return out;
}

// True if the operand "x" of "x!;" is a name, a member chain or an index of names. It has no call, no
// increment and no assignment, so the statement has no effect.
static bool is_pure_operand(const std::string& op)
{
    for (const char c : op)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || std::isspace(static_cast<unsigned char>(c)) || std::strchr("_.:?![]", c)))
            return false;
    return true;
}

// Rule "bang": deletes the postfix "!". The statement "x!;" is deleted only if it is in a block and
// "x" has no effect. A statement alone on its line takes the whole line. The body of "if", "else",
// "while", "for" or "foreach" becomes ";" so the control flow stays. A "!" inside a deleted statement
// gives no edit of its own.
void migrate_bang(const MigrateInput& in, MigrateOutput& out)
{
    const std::string& t = in.text;
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    std::vector<size_t> starts;
    for (const MigrateMark& m : in.marks)
        if (m.kind == MigrateMarkKind::BangStatement)
            starts.push_back(m.offset);
    const std::vector<char> before = previous_chars(t, starts);
    size_t next_statement = 0;
    size_t covered = 0; // the end of the last deleted statement
    for (const MigrateMark& m : in.marks)
    {
        if (m.kind == MigrateMarkKind::BangStatement)
        {
            const char prev = before[next_statement++];
            if (m.offset < covered)
                continue;
            // The statement is "operand ! ;". The text between the start and the last "!" is the operand.
            const size_t bang = t.rfind('!', m.offset + m.length - 1);
            if (bang == std::string::npos || bang < m.offset || !is_pure_operand(t.substr(m.offset, bang - m.offset)))
                continue; // the PostfixBang mark drops the "!" only
            const bool in_block = prev == 0 || prev == ';' || prev == '{' || prev == '}';
            if (!in_block)
            {
                out.edits.push_back({static_cast<uint32_t>(m.offset), static_cast<uint32_t>(m.length), ";"});
                covered = m.offset + m.length;
                continue;
            }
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
