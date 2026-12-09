// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "migrate.h"

#include "parser/expression.h"
#include "parser/lexy_common.hpp"
#include "parser/migrate_marks.h"
#include "parser/parser.h"
#include "types.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <tuple>

namespace hotc
{

namespace
{

// MIGRATION-TEMP: remove after migration (the new reserved words)
// Rule 1: an identifier that the new reserved words take. The rule only reports. A person gives
// the new name.
void reserved_identifiers(const MigrateInput& in, MigrateOutput& out)
{
    static const std::set<std::string> kReserved(std::begin(parser::kNewReservedWords), std::end(parser::kNewReservedWords));
    for (const ResolvedRef& r : in.refs)
    {
        if (r.kind == RefKind::Class || r.kind == RefKind::Interface || r.kind == RefKind::Enum)
            continue;
        if (r.offset + r.length > in.text.size())
            continue;
        const std::string name = in.text.substr(r.offset, r.length);
        if (!kReserved.count(name))
            continue;
        if (name == "string")
        {
            // "std::string" and "Ns.string" name a type, not a variable.
            size_t p = r.offset;
            while (p > 0 && std::isspace(static_cast<unsigned char>(in.text[p - 1])))
                --p;
            if (p > 0 && (in.text[p - 1] == '.' || in.text[p - 1] == ':'))
                continue;
        }
        out.findings.push_back({r.pos, "the name \"" + name + "\" is a reserved word: give it a new name"});
    }
}

// MIGRATION-TEMP: remove after migration (the old-form error finder)
bool is_old_interpolation(const AnalyzeError& e)
{
    return e.message.find(kOldInterpolation) != std::string::npos;
}

// MIGRATION-TEMP: remove after migration (the interpolation rule)
// Rule 2: "${x:spec}" becomes $"{x:spec}". The parser gives an error at the start of each old
// string. Literal braces double, because "{" is now special.
void interpolation(const MigrateInput& in, MigrateOutput& out)
{
    const char* const base = in.text.data();
    const char* const end = base + in.text.size();
    for (const AnalyzeError& e : in.errors)
    {
        if (!is_old_interpolation(e) || e.offset >= in.text.size() || base[e.offset] != '"')
            continue;
        std::string r = "$\"";
        const char* p = base + e.offset + 1;
        while (p < end && *p != '"')
        {
            const char* close = (*p == '$' && p + 1 < end && p[1] == '{') ? interp_end(p + 2, end) : nullptr;
            if (*p == '\\' && p + 1 < end)
            {
                r.append(p, 2);
                p += 2;
            }
            else if (close)
            {
                r += '{';
                r.append(p + 2, close);
                r += '}';
                p = close + 1;
            }
            else
            {
                if (*p == '{' || *p == '}')
                    r += *p;
                r += *p++;
            }
        }
        if (p < end)
            out.edits.push_back({e.offset, static_cast<uint32_t>(p + 1 - (base + e.offset)), r + '"'});
    }
}

// MIGRATION-TEMP: remove after migration (the old exception names)
// Rule 3: an old exception name becomes the new name. The rule reads the identifiers of the text and
// skips comments and strings. A name after "." is a member, except the "hot" qualifier.
// shortcut: a script name that equals an old name, for example a local "KeyNotFound", changes too.
// The script is valid then, so a person fixes the rare case.
void exception_names(const MigrateInput& in, MigrateOutput& out)
{
    const std::string& t = in.text;
    const size_t n = t.size();
    for (size_t i = 0; i < n;)
    {
        const char c = t[i];
        if (c == '/' && i + 1 < n && (t[i + 1] == '/' || t[i + 1] == '*'))
        {
            const size_t e = t[i + 1] == '/' ? t.find('\n', i) : t.find("*/", i + 2);
            i = e == std::string::npos ? n : e + (t[i + 1] == '/' ? 0 : 2);
        }
        else if (c == '"' || c == '\'')
        {
            for (++i; i < n && t[i] != c; ++i)
                if (t[i] == '\\')
                    ++i;
            ++i;
        }
        else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
        {
            const size_t b = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(t[i])) || t[i] == '_'))
                ++i;
            size_t p = b;
            while (p > 0 && std::isspace(static_cast<unsigned char>(t[p - 1])))
                --p;
            const bool hot_dot = p >= 4 && t.compare(p - 4, 4, "hot.") == 0
                && (p == 4 || !(std::isalnum(static_cast<unsigned char>(t[p - 5])) || t[p - 5] == '_'));
            const bool member = p > 0 && ((t[p - 1] == '.' && !hot_dot) || (t[p - 1] == ':' && p >= 2 && t[p - 2] == ':'));
            if (const char* now = member ? nullptr : new_exception_name(t.substr(b, i - b)))
                out.edits.push_back({static_cast<uint32_t>(b), static_cast<uint32_t>(i - b), now});
        }
        else
            ++i;
    }
}

} // namespace

const std::vector<MigrateRule>& migrate_rules()
{
    static const std::vector<MigrateRule> rules{reserved_identifiers, interpolation, exception_names,
        migrate_bang, // MIGRATION-TEMP: remove after migration (rule "bang")
        migrate_access_default, // MIGRATION-TEMP: remove after migration (rule "access_default")
        migrate_class_value, // MIGRATION-TEMP: remove after migration (rule "class_value")
        migrate_handle_value_init, // MIGRATION-TEMP: remove after migration (rule "handle_value_init")
        migrate_weak_attr, // MIGRATION-TEMP: remove after migration (rule "weak_attr")
        migrate_box_struct, // MIGRATION-TEMP: remove after migration (rule "box_struct")
        migrate_handle_mark, // MIGRATION-TEMP: remove after migration (rule "handle_mark")
        migrate_const_ptr, // MIGRATION-TEMP: remove after migration (rule "const_ptr")
        migrate_counted_ptr_type, // MIGRATION-TEMP: remove after migration (rule "counted_ptr_type")
        migrate_override_sig, // MIGRATION-TEMP: remove after migration (rule "override_sig")
        migrate_borrow_decl, // MIGRATION-TEMP: remove after migration (rule "borrow_decl")
        migrate_iface_override, // MIGRATION-TEMP: remove after migration (rule "iface_override")
        migrate_stub_moves, // MIGRATION-TEMP: remove after migration (rules "lib_ns" and "ptr_args_stub")
        migrate_std_helpers, // MIGRATION-TEMP: remove after migration (rule "std_helpers")
        migrate_array_entry, // MIGRATION-TEMP: remove after migration (rule "array_entry")
        migrate_optional_entry, // MIGRATION-TEMP: remove after migration (rule "optional_entry")
        migrate_checked_note, // MIGRATION-TEMP: remove after migration (rule "checked_note")
        migrate_placeholder_braces}; // MIGRATION-TEMP: remove after migration (rule "placeholder_braces")
    return rules;
}

std::string apply_edits(std::string text, std::vector<MigrateEdit> edits)
{
    std::sort(edits.begin(), edits.end(), [](const MigrateEdit& x, const MigrateEdit& y)
        { return x.offset != y.offset ? x.offset > y.offset : x.length > y.length; }); // an insertion at the start of a replaced range goes last
    uint32_t limit = static_cast<uint32_t>(text.size());
    for (const MigrateEdit& e : edits)
    {
        if (e.offset + e.length > limit)
            continue; // overlaps a later edit: the next run does it
        text.replace(e.offset, e.length, e.text);
        limit = e.offset;
    }
    return text;
}

MigrateResult migrate(hotc::TranslateOptions options)
{
    options.resolve_refs = true;
    // MIGRATION-TEMP: remove after migration (the new reserved words)
    g_accept_new_reserved = true;
    g_accept_old_exceptions = true;
    const struct Reset { ~Reset() { g_accept_new_reserved = false; g_accept_old_exceptions = false; } } reset;
    // MIGRATION-TEMP: remove after migration (the marks for the rules "bang" and "access_default")
    std::vector<MigrateMark> marks;
    // A plain class name is the handle: the run reads the script in the new meaning, so a second
    // run after "handle_mark" changes nothing.
    g_migrate_marks = &marks;
    const struct ResetMarks { ~ResetMarks() { g_migrate_marks = nullptr; } } reset_marks;
    // The parse is fresh (no cache), so the grammars fill "marks".
    const AnalyzeResult a = analyze(options.script_text, options);
    // MIGRATION-TEMP: remove after migration (the marks for the rules "bang" and "access_default")
    const auto key = [](const MigrateMark& m) { return std::tie(m.offset, m.kind, m.length, m.name); };
    std::sort(marks.begin(), marks.end(), [&](const MigrateMark& x, const MigrateMark& y) { return key(x) < key(y); });
    marks.erase(std::unique(marks.begin(), marks.end(), [&](const MigrateMark& x, const MigrateMark& y) { return key(x) == key(y); }), marks.end());
    MigrateResult r;
    r.text = options.script_text;
    // MIGRATION-TEMP: remove after migration (the run goes on after the old-form error)
    // The old interpolation is an error that the rule fixes: the run goes on.
    const bool only_old = !a.errors.empty() && std::all_of(a.errors.begin(), a.errors.end(),
        [](const AnalyzeError& e) { return e.note || is_old_interpolation(e) || e.message.find("run hotc --migrate") != std::string::npos; }); // MIGRATION-TEMP: the old module attributes
    if (!a.ok && !only_old)
    {
        r.diagnostics = a.diagnostics;
        for (const AnalyzeError& e : a.errors)
            r.diagnostics += std::to_string(e.pos.line) + ":" + std::to_string(e.pos.col) + ": error: " + e.message + "\n";
        return r;
    }
    MigrateOutput out;
    const MigrateInput in{options.script_text, a.refs, a.errors, marks}; // MIGRATION-TEMP: remove after migration (the marks)
    for (const MigrateRule& rule : migrate_rules())
        rule(in, out);
    r.text = apply_edits(r.text, std::move(out.edits));
    r.findings = std::move(out.findings);
    r.ok = true;
    return r;
}

} // namespace hotc
