// MIGRATION-TEMP: remove after migration (tests of the HOT-157 rules for the STL entries)
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Each test checks the new text and a second run that changes nothing. The rules are "lib_ns",
// "ptr_args_stub", "std_ns", "array_entry", "optional_entry", "checked_note" and
// "placeholder_braces".
#include "migrate.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

hotc::TranslateOptions options(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "s.h", "#include <memory>\nnamespace eastl = std;\nstruct Weapon { int dmg = 0; };\n");
    return temp_options(*dir, body);
}

struct Migrated
{
    std::string text;
    std::vector<hotc::MigrateFinding> findings;
};

// Migrates the text. A second run must give no edit.
Migrated migrated(const std::string& body)
{
    const hotc::TranslateOptions o = options(body);
    const hotc::MigrateResult r = hotc::migrate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics << body;
    hotc::TranslateOptions again = o;
    again.script_text = r.text;
    const hotc::MigrateResult second = hotc::migrate(again);
    EXPECT_TRUE(second.ok) << second.diagnostics;
    EXPECT_EQ(second.text, r.text);
    return {r.text, r.findings};
}

} // namespace

TEST(MigrateStd, LibNs)
{
    const Migrated m = migrated("[lib(\"eastl\")];\n");
    EXPECT_EQ(m.text, "[native, checked] eastl.vector;\n");
    ASSERT_EQ(m.findings.size(), 1u);
    EXPECT_EQ(m.findings[0].message, "add a StdTypes.Array entry for eastl::array");
}

TEST(MigrateStd, PtrArgsStub)
{
    EXPECT_EQ(migrated("[ptr_args(\"std::get\")];\n").text, "[native, ptr_args] std.get;\n");
}

// The removed std("ns") has no edit: the finding lists the entry members.
TEST(MigrateStd, StdNsFinding)
{
    const Migrated m = migrated("[std(\"eastl\")];\n");
    EXPECT_EQ(m.text, "[std(\"eastl\")];\n");
    ASSERT_EQ(m.findings.size(), 1u);
    EXPECT_NE(m.findings[0].message.find("std(\"eastl\") is removed: write one lib(StdTypes.X"), std::string::npos)
        << m.findings[0].message;
    EXPECT_NE(m.findings[0].message.find("Vector, Array, Span"), std::string::npos) << m.findings[0].message;
    EXPECT_NE(m.findings[0].message.find("Addressof, Data"), std::string::npos) << m.findings[0].message;
}

TEST(MigrateStd, ArrayEntry)
{
    const Migrated m = migrated("[array(\"eastl::array<{T}, {N}>\")];\n");
    EXPECT_EQ(m.text, "[lib(StdTypes.Array, type=\"eastl::array<{T}, {N}>\")];\n");
    ASSERT_EQ(m.findings.size(), 1u);
    EXPECT_EQ(m.findings[0].message, "add header= to the entry");
}

TEST(MigrateStd, OptionalEntry)
{
    const Migrated m = migrated("[optional(\"eastl\")];\n");
    EXPECT_EQ(m.text.find("[lib(StdTypes.Optional, type=\"eastl::optional<{T}>\""), 0u) << m.text;
    EXPECT_NE(m.text.find("StdTypes.Nullopt"), std::string::npos) << m.text;
    ASSERT_EQ(m.findings.size(), 1u);
    EXPECT_EQ(m.findings[0].message, "add header= to the entry");
}

TEST(MigrateStd, CheckedNote)
{
    EXPECT_EQ(migrated("using \"s.h\";\n[native, checked_index] class Weapon;\n").text, "using \"s.h\";\n[native, checked] class Weapon;\n");
}

TEST(MigrateStd, PlaceholderBraces)
{
    EXPECT_EQ(migrated("using \"s.h\";\n[native, handle(\"std::shared_ptr<$T>\")] class Weapon;\n").text,
        "using \"s.h\";\n[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n");
}

// Several old items in one list: each removal takes one comma, the other items stay, the stubs follow the list.
TEST(MigrateStd, SeveralMarksInOneList)
{
    EXPECT_EQ(migrated("using \"s.h\";\n[lib(\"eastl\"), std(\"eastl\"), ptr_args(\"std::get\")];\n").text,
        "using \"s.h\";\n[std(\"eastl\")];\n[native, checked] eastl.vector;\n"
        "[native, ptr_args] std.get;\n");
    EXPECT_EQ(migrated("using \"s.h\";\n[std(\"eastl\"), lib(\"eastl\")];\n").text,
        "using \"s.h\";\n[std(\"eastl\")];\n[native, checked] eastl.vector;\n");
    EXPECT_EQ(migrated("using \"s.h\";\n[ptr_args(\"std::get\"), lib(\"eastl\")];\n").text,
        "using \"s.h\";\n[native, ptr_args] std.get;\n[native, checked] eastl.vector;\n");
}

// A bracket in an earlier string of the list does not confuse the spans. The parser rejects a trailing comma.
TEST(MigrateStd, BracketInString)
{
    const std::string stubs = "[native, checked] eastl.vector;\n";
    // One run only: the new entry with such a type text is not a valid type.
    for (const char* t : {"a[b]<{T}, {N}>", "a]<{T}, {N}>"})
        EXPECT_EQ(hotc::migrate(options(std::string("[array(\"") + t + "\"), lib(\"eastl\")];\n")).text,
            std::string("[lib(StdTypes.Array, type=\"") + t + "\")];\n" + stubs);
}
