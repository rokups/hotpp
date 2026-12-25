// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rule "access_default": each class member with no access word gets "public".
#include "migrate.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

// Runs the migration. It checks that a second run changes nothing.
std::string migrated(const std::string& text, const std::string& prelude = "")
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = text;
    o.generation = 1;
    if (!prelude.empty())
        o.preludes.emplace_back("host.prelude", prelude);
    const hotc::MigrateResult r = hotc::migrate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    o.script_text = r.text;
    const hotc::MigrateResult again = hotc::migrate(o);
    EXPECT_EQ(again.text, r.text);
    return r.text;
}

} // namespace

TEST(MigrateAccess, FieldMethodCtorPropertyOperator)
{
    EXPECT_EQ(migrated("class A {\n    int x;\n    A() { }\n    void F() { }\n    int P { get; set; }\n"
                       "    A operator+(A o) { return o; }\n}\n"),
        "class A {\n    public int x;\n    public A() { }\n    public void F() { }\n    public int P { get; set; }\n"
        "    public A operator+(A o) { return o; }\n}\n");
}

TEST(MigrateAccess, InsertsBeforeOtherModifiers)
{
    EXPECT_EQ(migrated("class B { virtual void V() { } }\nclass A : B {\n    static int s;\n    override void V() { }\n"
                       "    readonly int G() { return 1; }\n    internal void H() { }\n}\n"),
        "class B { public virtual void V() { } }\nclass A : B {\n    public static int s;\n    public override void V() { }\n"
        "    public readonly int G() { return 1; }\n    public internal void H() { }\n}\n");
}

TEST(MigrateAccess, InsertsAfterAttributes)
{
    EXPECT_EQ(migrated("class A {\n    [alias(\"x\")] int x;\n}\n"), "class A {\n    [alias(\"x\")] public int x;\n}\n");
}

TEST(MigrateAccess, AccessWordGivesNoEdit)
{
    const std::string s = "class A {\n    public int x;\n    private void F() { }\n    protected int y;\n"
                          "    public static int z;\n}\n";
    EXPECT_EQ(migrated(s), s);
}

TEST(MigrateAccess, EnumInterfaceAndFreeFunctionGiveNoEdit)
{
    const std::string s = "enum E { One, Two }\ninterface I {\n    void F();\n}\nvoid Free() { }\nint v;\n";
    EXPECT_EQ(migrated(s), s);
}

TEST(MigrateAccess, NestedAndStructMembers)
{
    EXPECT_EQ(migrated("struct S {\n    int a;\n}\nclass A {\n    int b;\n}\n"),
        "struct S {\n    public int a;\n}\nclass A {\n    public int b;\n}\n");
}

TEST(MigrateAccess, PreludeMembersGiveNoEdit)
{
    EXPECT_EQ(migrated("class A {\n    int x;\n}\n", "[lib(StdTypes.Array, type=\"my::Fixed<{T}, {N}>\")];\n"), "class A {\n    public int x;\n}\n");
}

// The migrated text compiles. The old text is an error outside the migration.
TEST(MigrateAccess, MigratedTextHasNoAccessError)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = "class A {\n    int x;\n    void F() { x = 1; }\n}\n";
    o.generation = 1;
    EXPECT_FALSE(hotc::translate(o).ok);
    o.script_text = migrated(o.script_text);
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A destructor has no access word in C#: the rule leaves it as it is.
TEST(MigrateAccess, DestructorGivesNoEdit)
{
    EXPECT_EQ(migrated("class A {\n    int x;\n    ~A() { }\n}\n"), "class A {\n    public int x;\n    ~A() { }\n}\n");
    EXPECT_EQ(migrated("class A {\n    public ~A() { }\n}\n"), "class A {\n    public ~A() { }\n}\n");
}

// A byte order mark: the script translates, the columns do not count it and the migration keeps it.
TEST(Bom, TranslateColumnsAndMigrate)
{
    const std::string bom = "\xEF\xBB\xBF";
    translator_test::TempDir dir;
    const hotc::TranslateResult ok =
        hotc::translate(translator_test::temp_options(dir, bom + "class A { public void F() { } }\n"));
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
    const std::string bad = "class A { public void F() { int x = y z; } }\n";
    const hotc::TranslateResult with = hotc::translate(translator_test::temp_options(dir, bom + bad));
    EXPECT_FALSE(with.ok);
    EXPECT_EQ(with.diagnostics, hotc::translate(translator_test::temp_options(dir, bad)).diagnostics);
    EXPECT_EQ(migrated(bom + "class A { int x; }\n"), bom + "class A { public int x; }\n");
}
