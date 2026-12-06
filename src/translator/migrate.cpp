// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "migrate.h"

#include "parser/parser.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace hotc
{

namespace
{

// MIGRATION-TEMP: remove after migration (the new reserved words)
// Rule 1: an identifier that the new reserved words take. The rule only reports. A person gives
// the new name.
void reserved_identifiers(const MigrateInput& in, MigrateOutput& out)
{
    static const std::set<std::string> kReserved{
        "unsafe", "checked", "readonly", "internal", "sealed", "string", "object", "typeof", "where"};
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

} // namespace

const std::vector<MigrateRule>& migrate_rules()
{
    static const std::vector<MigrateRule> rules{reserved_identifiers};
    return rules;
}

std::string apply_edits(std::string text, std::vector<MigrateEdit> edits)
{
    std::sort(edits.begin(), edits.end(), [](const MigrateEdit& x, const MigrateEdit& y) { return x.offset > y.offset; });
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
    const struct Reset { ~Reset() { g_accept_new_reserved = false; } } reset;
    const AnalyzeResult a = analyze(options.script_text, options);
    MigrateResult r;
    r.text = options.script_text;
    if (!a.ok)
    {
        r.diagnostics = a.diagnostics;
        for (const AnalyzeError& e : a.errors)
            r.diagnostics += std::to_string(e.pos.line) + ":" + std::to_string(e.pos.col) + ": error: " + e.message + "\n";
        return r;
    }
    MigrateOutput out;
    const MigrateInput in{options.script_text, a.refs};
    for (const MigrateRule& rule : migrate_rules())
        rule(in, out);
    r.text = apply_edits(r.text, std::move(out.edits));
    r.findings = std::move(out.findings);
    r.ok = true;
    return r;
}

} // namespace hotc
