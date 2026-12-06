// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migration tool (migrate.h): the rule for the new reserved words, the edits and
// the second run.
#include "migrate.h"
#include "parser/migrate_marks.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

hotc::MigrateResult run(const std::string& text)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = text;
    o.generation = 1;
    return hotc::migrate(o);
}

const char* kCollisions = "class Counter {\n"
                          "    public int where;\n"
                          "    public void Set(int unsafe) {\n"
                          "        int object = unsafe;\n"
                          "        this.where = object;\n"
                          "    }\n"
                          "}\n";

} // namespace

TEST(Migrate, ReservedIdentifiersAreFound)
{
    const hotc::MigrateResult r = run(kCollisions);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // where (declaration, use), unsafe (declaration, use), object (declaration, use)
    EXPECT_EQ(r.findings.size(), 6u);
    EXPECT_EQ(r.findings[0].pos.line, 2);
}

TEST(Migrate, OrdinaryNamesAreClean)
{
    const hotc::MigrateResult r = run("class Counter {\n    int n;\n    void Set(int v) { this.n = v; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.findings.empty());
}

TEST(Migrate, SecondRunChangesNothing)
{
    const hotc::MigrateResult first = run(kCollisions);
    ASSERT_TRUE(first.ok);
    const hotc::MigrateResult second = run(first.text);
    EXPECT_EQ(first.text, kCollisions);
    EXPECT_EQ(second.text, first.text);
}

TEST(Migrate, EditsApplyFromTheEnd)
{
    const std::string t = hotc::apply_edits("abcdef", {{0, 1, "XX"}, {4, 2, "Y"}, {3, 3, "overlap"}});
    EXPECT_EQ(t, "XXbcdY");
}

TEST(Migrate, OldInterpolationIsRewritten)
{
    const std::string old_text = "class Counter {\n"
                                 "    int n;\n"
                                 "    string Text() { return \"n=${n:>3} {a} ${n > 1 ? \"}\" : \"x\"} }\"; }\n"
                                 "}\n";
    const hotc::MigrateResult first = run(old_text);
    ASSERT_TRUE(first.ok) << first.diagnostics;
    EXPECT_NE(first.text.find("$\"n={n:>3} {{a}} {n > 1 ? \"}\" : \"x\"} }}\""), std::string::npos) << first.text;
    const hotc::MigrateResult second = run(first.text);
    EXPECT_EQ(second.text, first.text);
}

TEST(Migrate, ScriptWithAnErrorIsNotOk)
{
    EXPECT_FALSE(run("class {").ok);
}

// MIGRATION-TEMP: remove after migration (the old exception names)
TEST(Migrate, ExceptionNamesAreRenamed)
{
    const char* const old_text = "struct E : ScriptError {}\n"
                                 "class C {\n"
                                 "    int F() {\n"
                                 "        // a ScriptError in a comment\n"
                                 "        try { throw hot.TaskCancelled(\"ScriptError\"); }\n"
                                 "        catch (IndexOutOfRange e) { return 1; }\n"
                                 "        catch (hot.ScriptError e) { return 2; }\n"
                                 "        return 0;\n"
                                 "    }\n"
                                 "}\n";
    const hotc::MigrateResult first = run(old_text);
    ASSERT_TRUE(first.ok) << first.diagnostics;
    EXPECT_NE(first.text.find("struct E : Exception {}"), std::string::npos);
    EXPECT_NE(first.text.find("hot.TaskCanceledException(\"ScriptError\")"), std::string::npos);
    EXPECT_NE(first.text.find("catch (IndexOutOfRangeException e)"), std::string::npos);
    EXPECT_NE(first.text.find("catch (hot.Exception e)"), std::string::npos);
    EXPECT_NE(first.text.find("// a ScriptError in a comment"), std::string::npos);
    EXPECT_EQ(run(first.text).text, first.text);
}

TEST(Migrate, EmptyRulesChangeNothing)
{
    const char* const text = "class C {\n    public int F() { return 1; }\n}\n";
    const hotc::MigrateResult r = run(text);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, text);
    EXPECT_TRUE(r.findings.empty());
}

// MIGRATION-TEMP: remove after migration (marks for the migrate rules)
TEST(Migrate, MarkOnlyFromMainText)
{
    std::vector<hotc::MigrateMark> marks;
    hotc::g_migrate_marks = &marks;
    hotc::add_migrate_mark(hotc::MigrateMarkKind::PostfixBang, 1, 1); // a prelude or an import
    {
        const hotc::MigrateMarksMainScope main_text;
        hotc::add_migrate_mark(hotc::MigrateMarkKind::PostfixBang, 2, 1);
    }
    hotc::add_migrate_mark(hotc::MigrateMarkKind::PostfixBang, 3, 1);
    hotc::g_migrate_marks = nullptr;
    ASSERT_EQ(marks.size(), 1u);
    EXPECT_EQ(marks[0].offset, 2u);
}
