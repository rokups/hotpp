// MIGRATION-TEMP: remove after migration (rules "const_ptr", "counted_ptr_type" and "override_sig")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rules of the C++ interop forms (design 04). The parser and the resolver give the
// positions as marks (migrate.h). The rules do not read the script text.
#include "migrate.h"

namespace hotc
{

namespace
{

// The edits of the marks of one kind: each mark replaces its range with its "name".
void replace_marks(const MigrateInput& in, MigrateOutput& out, MigrateMarkKind kind)
{
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == kind && mk.offset + mk.length <= in.text.size())
            out.edits.push_back({static_cast<uint32_t>(mk.offset), static_cast<uint32_t>(mk.length), mk.name});
}

// The findings of the marks of one kind: "name" is the message.
void note_marks(const MigrateInput& in, MigrateOutput& out, MigrateMarkKind kind)
{
    for (const MigrateMark& mk : in.marks)
    {
        if (mk.kind != kind || mk.offset > in.text.size())
            continue;
        SourcePos pos{1, 1};
        for (size_t i = 0; i < mk.offset; ++i) // the line and the column of the offset
            in.text[i] == '\n' ? (++pos.line, pos.col = 1) : ++pos.col;
        out.findings.push_back({pos, mk.name});
    }
}

} // namespace

// Rule "const_ptr": "const T*" becomes "readonly T*". The C++ is the same: "const T*".
void migrate_const_ptr(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::ConstPtr);
}

// Rule "counted_ptr_type": at a top-level type position, "SharedPtr<T>" becomes "T" for a counted native
// class T (design 04:107). The flip pass gives the marks. A "WeakPtr<T>" field is a finding: a "Weak<T>"
// field does not take a raw pointer yet ("model_ = model" is an error).
void migrate_counted_ptr_type(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::CountedPtr);
    note_marks(in, out, MigrateMarkKind::CountedPtrNote);
}

// Rule "override_sig": an override parameter that matched a native virtual through a handle carrier
// gets the form of the native parameter (cpp_form.h). Other differences are findings.
void migrate_override_sig(const MigrateInput& in, MigrateOutput& out)
{
    replace_marks(in, out, MigrateMarkKind::OverrideSig);
    note_marks(in, out, MigrateMarkKind::OverrideNote);
}

} // namespace hotc
