// MIGRATION-TEMP: remove after migration (marks for the migrate rules)
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The grammars add a mark at a parser position. "hotc --migrate" sets the collector. A normal
// compile leaves it null, so the marks cost nothing.
#pragma once

#include "../migrate.h"

#include <vector>

namespace hotc
{

inline thread_local std::vector<MigrateMark>* g_migrate_marks = nullptr;
// MIGRATION-TEMP: remove after migration (the old meaning of a plain class name)
// True: a plain class keeps the meaning of the old language. Only the tests of the rules "class_value"
// and "handle_value_init" set it: "hotc --migrate" reads the new meaning.
inline thread_local bool g_old_class_meaning = false;
// MIGRATION-TEMP: remove after migration (the old forms "$T", "new $T(", "[weak]" and "$S" are errors)
// True: a normal compile reports each old form with its migrate rule. "hotc --migrate" ignores it.
inline thread_local bool g_old_handle_mark_is_error = true;
// MIGRATION-TEMP: remove after migration
// A test that reads an old form on purpose holds this. It restores the switch at the end.
struct OldHandleFormsAllowedScope
{
    bool was = g_old_handle_mark_is_error;
    OldHandleFormsAllowedScope() { g_old_handle_mark_is_error = false; }
    ~OldHandleFormsAllowedScope() { g_old_handle_mark_is_error = was; }
};
// MIGRATION-TEMP: remove after migration (the old form "ref x = e" has no "var" and no type: rule "borrow_decl")
// True: a normal compile reports it. "hotc --migrate" ignores it.
inline thread_local bool g_old_ref_decl_is_error = true;
// MIGRATION-TEMP: remove after migration
// A test that reads the old "ref x" form on purpose holds this. It restores the switch at the end.
struct OldRefDeclAllowedScope
{
    bool was = g_old_ref_decl_is_error;
    OldRefDeclAllowedScope() { g_old_ref_decl_is_error = false; }
    ~OldRefDeclAllowedScope() { g_old_ref_decl_is_error = was; }
};
// MIGRATION-TEMP: remove after migration (rule "iface_override": a method that implements an interface method has no "override")
// True: a normal compile reports it. "hotc --migrate" ignores it.
inline thread_local bool g_old_iface_form_is_error = true;
// MIGRATION-TEMP: remove after migration
// A test that reads the old interface form on purpose holds this. It restores the switch at the end.
struct OldIfaceFormAllowedScope
{
    bool was = g_old_iface_form_is_error;
    OldIfaceFormAllowedScope() { g_old_iface_form_is_error = false; }
    ~OldIfaceFormAllowedScope() { g_old_iface_form_is_error = was; }
};
// MIGRATION-TEMP: remove after migration (the old forms of rules "const_ptr" and "override_sig" are errors)
// True: a normal compile reports "const T*" and an override in a form that is not the native form.
// "hotc --migrate" ignores it.
inline thread_local bool g_old_interop_form_is_error = true;
// MIGRATION-TEMP: remove after migration
// A test that reads an old interop form on purpose holds this. It restores the switch at the end.
struct OldInteropFormsAllowedScope
{
    bool was = g_old_interop_form_is_error;
    OldInteropFormsAllowedScope() { g_old_interop_form_is_error = false; }
    ~OldInteropFormsAllowedScope() { g_old_interop_form_is_error = was; }
};
// MIGRATION-TEMP: remove after migration (rule "const_ptr")
// True while the expression grammar reads a type ("(T)x"): it does not read "readonly T*" yet.
inline thread_local bool g_no_const_ptr_marks = false;
// True only while the parser reads the main text. A prelude or an import has other offsets.
inline thread_local bool g_migrate_marks_main = false;

// analyze() holds this while it parses the main text.
struct MigrateMarksMainScope
{
    MigrateMarksMainScope() { g_migrate_marks_main = true; }
    ~MigrateMarksMainScope() { g_migrate_marks_main = false; }
};

inline void add_migrate_mark(MigrateMarkKind kind, size_t offset, size_t length, std::string name = {}, MigrateList list = {})
{
    if (g_migrate_marks && g_migrate_marks_main)
        g_migrate_marks->push_back({kind, offset, length, std::move(name), std::move(list)});
}

// A mark of the resolver: the pass runs after the parse, so the main-text flag is off. A position
// of an imported script is above the size of the main text. The rules drop it.
inline void add_migrate_mark_resolved(MigrateMarkKind kind, size_t offset, std::string name, size_t length = 0)
{
    if (g_migrate_marks)
        g_migrate_marks->push_back({kind, offset, length, std::move(name)});
}

} // namespace hotc
