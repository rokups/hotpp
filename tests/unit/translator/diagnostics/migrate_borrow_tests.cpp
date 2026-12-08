// MIGRATION-TEMP: remove after migration (tests of the rule "borrow_decl")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rule "borrow_decl": "ref x = e" and "foreach (ref x in c)" get a "var".
#include "migrate.h"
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

std::string body(const std::string& stmts)
{
    return "class C {\n    public std.vector<int> arr;\n    public int x;\n"
           "    public void M() {\n" + stmts + "    }\n}\n";
}

void expect_migrates(const std::string& before, const std::string& after)
{
    const hotc::MigrateResult r = run(body(before));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.text, body(before)); // "hotc --migrate --check" reports a script when the text changes
    EXPECT_EQ(r.text, body(after));
    const hotc::MigrateResult again = run(r.text);
    ASSERT_TRUE(again.ok) << again.diagnostics;
    EXPECT_EQ(again.text, r.text); // the second run gives no edit
}

} // namespace

TEST(MigrateBorrowDecl, Local)
{
    expect_migrates("        ref r = x;\n", "        ref var r = x;\n");
}

TEST(MigrateBorrowDecl, Foreach)
{
    expect_migrates("        foreach (ref e in arr) { }\n", "        foreach (ref var e in arr) { }\n");
}

TEST(MigrateBorrowDecl, StructuredBinding)
{
    const std::string cls = "class C {\n    public std.pair<int, int> pr;\n    public void M() {\n";
    const hotc::MigrateResult r = run(cls + "        ref (a, b) = pr;\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, cls + "        ref var (a, b) = pr;\n    }\n}\n");
    EXPECT_EQ(run(r.text).text, r.text);
}

TEST(MigrateBorrowDecl, NewFormStays)
{
    const std::string s = body("        ref var r = x;\n        foreach (ref var e in arr) { }\n");
    EXPECT_EQ(run(s).text, s);
}
