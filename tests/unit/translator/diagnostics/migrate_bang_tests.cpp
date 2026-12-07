// MIGRATION-TEMP: remove after migration (tests of the rule "bang")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rule "bang": the postfix "!" and the statement "x!;".
#include "migrate.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

hotc::MigrateResult run(const std::string& text, const std::string& prelude = "")
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = text;
    if (!prelude.empty())
        o.preludes.push_back({"p.hot", prelude});
    o.generation = 1;
    return hotc::migrate(o);
}

// The statements go into a method of a class.
std::string body(const std::string& stmts)
{
    return "class C {\n    public std.vector<int?> arr;\n    public $C p;\n    public int? a;\n    public int? b;\n    public int? x;\n    public int F(int? v) { return 0; }\n"
           "    public void M(int i) {\n" + stmts + "    }\n}\n";
}

void expect_migrates(const std::string& before, const std::string& after)
{
    const hotc::MigrateResult r = run(body(before));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, body(after));
    const hotc::MigrateResult again = run(r.text);
    EXPECT_EQ(again.text, r.text); // the second run gives no edit
}

} // namespace

TEST(MigrateBang, ExpressionForms)
{
    expect_migrates("        int? y = x!;\n", "        int? y = x;\n");
    expect_migrates("        bool y = a! != b;\n", "        bool y = a != b;\n");
    expect_migrates("        int y = F(x!);\n", "        int y = F(x);\n");
    expect_migrates("        int y = x! ? 1 : 2;\n", "        int y = x ? 1 : 2;\n");
    expect_migrates("        int y = F(a!) + F(b!);\n", "        int y = F(a) + F(b);\n");
    expect_migrates("        int y = p!.arr[0]!;\n", "        int y = p.arr[0];\n");
}

TEST(MigrateBang, ChainedMembers)
{
    expect_migrates("        int? y = p!.p!.x;\n", "        int? y = p.p.x;\n");
}

TEST(MigrateBang, NoMarkForOtherBangs)
{
    const std::string same = "        bool t = !(a == b);\n        bool u = !!(a == b);\n        bool v = a != b;\n"
                             "        string s = \"hello! x!\"; // x! here\n        /* y! */\n";
    expect_migrates(same, same);
}

TEST(MigrateBang, StatementAloneOnLineTakesTheLine)
{
    expect_migrates("        x!;\n        F(1);\n", "        F(1);\n");
    expect_migrates("        p!.x!;\n        arr[i]!;\n        F(1);\n", "        F(1);\n");
    expect_migrates("        F(1);\n        x!;\n", "        F(1);\n");
}

TEST(MigrateBang, StatementAfterCodeOnTheLine)
{
    expect_migrates("        F(1); x!;\n", "        F(1); \n");
    expect_migrates("        x!; F(1);\n", "         F(1);\n");
}

TEST(MigrateBang, ControlBodyKeepsTheFlow)
{
    expect_migrates("        if (i > 0)\n            x!;\n        F(1);\n", "        if (i > 0)\n            ;\n        F(1);\n");
    expect_migrates("        if (i > 0)\n            F(1);\n        else\n            x!;\n        F(2);\n",
        "        if (i > 0)\n            F(1);\n        else\n            ;\n        F(2);\n");
    expect_migrates("        while (i > 0)\n            x!;\n", "        while (i > 0)\n            ;\n");
    expect_migrates("        for (int k = 0; k < 2; k++)\n            p!.x!;\n", "        for (int k = 0; k < 2; k++)\n            ;\n");
    expect_migrates("        foreach (int? v in arr)\n            x!;\n", "        foreach (int? v in arr)\n            ;\n");
    expect_migrates("        if (i > 0) /* a ) */ x!; // c;\n        F(1);\n", "        if (i > 0) /* a ) */ ; // c;\n        F(1);\n");
}

TEST(MigrateBang, ControlBodyWithBlockDeletes)
{
    expect_migrates("        if (i > 0)\n        {\n            x!;\n        }\n", "        if (i > 0)\n        {\n        }\n");
    expect_migrates("        if (i > 0)\n            F(1);\n        x!;\n        F(2);\n", "        if (i > 0)\n            F(1);\n        F(2);\n");
}

TEST(MigrateBang, EffectOperandKeepsTheStatement)
{
    expect_migrates("        F(a!)!;\n        F(1);\n", "        F(a);\n        F(1);\n");
    expect_migrates("        p!.arr.size()!;\n", "        p.arr.size();\n");
    expect_migrates("        (i++)!;\n", "        (i++);\n");
    expect_migrates("        if (i > 0)\n            F(a!)!;\n", "        if (i > 0)\n            F(a);\n");
    expect_migrates("        while (i > 0)\n            arr[i++]!;\n", "        while (i > 0)\n            arr[i++];\n");
}

TEST(MigrateBang, NestedForms)
{
    expect_migrates("        x!!;\n        F(1);\n", "        F(1);\n");
    expect_migrates("        p!.p!.x!;\n        F(1);\n", "        F(1);\n");
    expect_migrates("        arr[F(a!)]!;\n", "        arr[F(a)];\n");
    expect_migrates("        int y = F(p!.x!)!;\n", "        int y = F(p.x);\n");
}

TEST(MigrateBang, InterpolationHole)
{
    expect_migrates("        string s = $\"{p!.x}\";\n", "        string s = $\"{p.x}\";\n");
    expect_migrates("        string s = $\"a {x!:d} b {F(a!)}\";\n", "        string s = $\"a {x:d} b {F(a)}\";\n");
}

TEST(MigrateBang, NestedInLambda)
{
    expect_migrates("        var f = () => {\n            x!;\n            F(a!);\n        };\n",
        "        var f = () => {\n            F(a);\n        };\n");
}

TEST(MigrateBang, PreludeIsNotMigrated)
{
    const std::string text = body("        F(x);\n");
    const hotc::MigrateResult r = run(text, "void G(int? v) { v!; int? y = v!; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, text);
}
