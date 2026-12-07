// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migration tool of "hotc --migrate". A rule reads the script and the table of the resolved
// names. It gives text edits with byte positions and findings that need a person. The tool applies
// the edits from the end of the text to the start. A rule must not give an edit for text that
// its own result already has: a second run then changes nothing.
#pragma once

#include "hot/hotc_lib.h"

#include <functional>
#include <string>
#include <vector>

namespace hotc
{

struct MigrateEdit
{
    uint32_t offset = 0, length = 0;
    std::string text; // the new text of the range
};

struct MigrateFinding
{
    SourcePos pos;
    std::string message;
};

// MIGRATION-TEMP: remove after migration (the marks for the rules "bang" and "access_default")
enum class MigrateMarkKind { PostfixBang, BangStatement, UnmarkedMember };

// MIGRATION-TEMP: remove after migration (the marks for the rules "bang" and "access_default")
// A position that the parser found. The rules "bang" and "access_default" read it.
// PostfixBang: offset is the byte of the "!" token, length is 1.
// BangStatement: offset and length cover the whole "x!;" statement with the ";".
// UnmarkedMember: offset is the first token of the member declaration, length is 0.
struct MigrateMark
{
    MigrateMarkKind kind;
    size_t offset;
    size_t length;
};

struct MigrateInput
{
    const std::string& text;
    const std::vector<ResolvedRef>& refs;
    const std::vector<AnalyzeError>& errors;
    // MIGRATION-TEMP: remove after migration (the marks for the rules "bang" and "access_default")
    const std::vector<MigrateMark>& marks; // sorted by offset, no duplicate
};

struct MigrateOutput
{
    std::vector<MigrateEdit> edits;
    std::vector<MigrateFinding> findings;
};

using MigrateRule = std::function<void(const MigrateInput&, MigrateOutput&)>;

// MIGRATION-TEMP: remove after migration (rule "bang")
void migrate_bang(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "access_default")
void migrate_access_default(const MigrateInput&, MigrateOutput&);

// The rules in the order of the run. A later step adds a rule here.
const std::vector<MigrateRule>& migrate_rules();

// Applies the edits from the end of the text. An edit that overlaps a later edit is skipped.
std::string apply_edits(std::string text, std::vector<MigrateEdit> edits);

struct MigrateResult
{
    bool ok = false; // false: the script has an error, "diagnostics" tells it
    std::string diagnostics;
    std::string text; // the script with the edits
    std::vector<MigrateFinding> findings;
};

// Reads "options.script_text" and the imports of "options". It sets "resolve_refs" itself.
MigrateResult migrate(hotc::TranslateOptions options);

} // namespace hotc
