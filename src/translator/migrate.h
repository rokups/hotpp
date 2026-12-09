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

// MIGRATION-TEMP: remove after migration (the marks for the migrate rules)
enum class MigrateMarkKind
{
    PostfixBang,
    BangStatement,
    UnmarkedMember,
    WeakAttr, // the word "weak" of an attribute list
    BoxClass, // the name of a script class with no native base (the old box)
    BoxStruct, // the name of a script struct
    HandleValueInit, // a field or local of a handle value type with no initializer
    HandleMark, // the "$" of a handle type
    ConstPtr, // the word "const" of a "const T*"
    CountedPtr, // a part of "SharedPtr<T>" or "WeakPtr<T>" at a top-level type position
    RefDecl, // the place of the new "var" in an old "ref x = e" or "foreach (ref x in c)"
    OverrideSig, // the type of an override parameter that differs from the native form
    OverrideNote, // a finding of the rule "override_sig"
    IfaceOverride, // a range to replace with "name": the rule "iface_override"
    // HOT-157 marks. The parser (step 2) sets them, the rules of step 7 read them. "name" is the new text.
    LibNs, // the old attribute [lib("ns")]
    StdNs, // the old attribute [std("ns")]
    ArrayAttr, // the old attribute [array(...)]
    OptionalAttr, // the old attribute [optional("ns")]
    Placeholder, // an old "$T", "$N", "$B" or "$std::" in an attribute string
    CheckedNote, // the old note [checked_index]
    PtrArgsAttr // the old module attribute [ptr_args("...")]
};

// MIGRATION-TEMP: remove after migration (the marks for the migrate rules)
// A position that the parser or the resolver found. The migrate rules read it.
// PostfixBang: offset is the byte of the "!" token, length is 1.
// BangStatement: offset and length cover the whole "x!;" statement with the ";".
// UnmarkedMember: offset is the first token of the member declaration, length is 0.
// WeakAttr: offset is the byte of the word "weak", length is 4.
// BoxClass and BoxStruct: "name" is the class name, offset and length are 0.
// HandleValueInit: "name" is the declared name, offset is at or before the name, length is 0.
// HandleMark: offset is the byte of the "$", length goes to the end of the name and its arguments,
// "name" is the type name with "::" (TypeRef of the parse).
// ConstPtr: offset is the byte of the word "const", length is 5, "name" is "readonly".
// CountedPtr: a range to replace with "name": "SharedPtr<" and ">" with "", "WeakPtr<" with "Weak<".
// OverrideSig: a range to replace with "name": the type and the blanks before the parameter name.
// OverrideNote: offset is the method, length is 0, "name" is the message.
// IfaceOverride: a range to replace with "name": "virtual" gives "override", else "sealed override " goes before the type.
// MIGRATION-TEMP: remove after migration
// The module attribute list of a LibNs or PtrArgsAttr mark: the offsets of "[" and ";" and the
// range of each item (the name to the ")") in order. The rule "lib_ns" and "ptr_args_stub" read it.
struct MigrateList
{
    size_t open = 0, semi = 0;
    std::vector<std::pair<size_t, size_t>> items; // begin and end
};

struct MigrateMark
{
    MigrateMarkKind kind;
    size_t offset;
    size_t length;
    std::string name{};
    MigrateList list{}; // MIGRATION-TEMP: only the marks LibNs and PtrArgsAttr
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
// MIGRATION-TEMP: remove after migration (rule "class_value")
void migrate_class_value(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "handle_value_init")
void migrate_handle_value_init(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "weak_attr")
void migrate_weak_attr(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "box_struct")
void migrate_box_struct(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "handle_mark")
void migrate_handle_mark(const MigrateInput&, MigrateOutput&);

// MIGRATION-TEMP: remove after migration (rule "const_ptr")
void migrate_const_ptr(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "counted_ptr_type")
void migrate_counted_ptr_type(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "override_sig")
void migrate_override_sig(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "borrow_decl")
void migrate_borrow_decl(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "iface_override")
void migrate_iface_override(const MigrateInput&, MigrateOutput&);

// MIGRATION-TEMP: remove after migration (the rules "lib_ns" and "ptr_args_stub", one pass)
void migrate_stub_moves(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "std_helpers")
void migrate_std_helpers(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "array_entry")
void migrate_array_entry(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "optional_entry")
void migrate_optional_entry(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "checked_note")
void migrate_checked_note(const MigrateInput&, MigrateOutput&);
// MIGRATION-TEMP: remove after migration (rule "placeholder_braces")
void migrate_placeholder_braces(const MigrateInput&, MigrateOutput&);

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
