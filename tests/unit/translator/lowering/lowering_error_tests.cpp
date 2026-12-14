// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the errors of the lowering pass: the line, the text and the recovery.
#include "emit.h"
#include "lower.h"
#include "parser/expression.h"
#include "parser/parser.h"
#include "parser/statement.h"
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace hotc;
using namespace lowering_test;

TEST(LoweringError, ErrorThisInFieldInitializer)
{
    Fixture f;
    f.cx.allow_this = false;
    f.expr("1 + this.n");
    f.expr("this");
    ASSERT_EQ(f.errors().size(), 2u);
    EXPECT_EQ(f.errors()[0], "1:5: 'this' is not allowed in a field initializer");
    EXPECT_EQ(f.errors()[1], "1:1: 'this' is not allowed in a field initializer");
}

TEST(LoweringError, ErrorWithoutMapHasNoLine)
{
    Fixture f;
    f.cx.allow_this = false;
    ast::ExprP e = ast::make_expr(ast::ThisExpr{5});
    lower_expr(e, f.cx, f.diag);
    ASSERT_EQ(f.diag.items.size(), 1u);
    EXPECT_EQ(f.diag.items[0].line, 0);
}

TEST(LoweringError, ErrorsDoNotStopThePass)
{
    Fixture f;
    f.cx.allow_this = false;
    EXPECT_EQ(f.expr("f(this, 1.5)"), "f(this, 1.5f)");
    EXPECT_EQ(f.errors().size(), 1u);
}

TEST(LoweringError, CollectionLiteralNeedsADeclaredType)
{
    Fixture f;
    f.body("var xs = [1, 2];\nf([3]);\nx = [4];");
    ASSERT_EQ(f.errors().size(), 3u);
    EXPECT_EQ(f.errors()[0], "1:10: a collection literal needs a declared type");
    EXPECT_EQ(f.errors()[1], "2:3: a collection literal needs a declared type");
    EXPECT_EQ(f.errors()[2], "3:5: a collection literal needs a declared type");
}

TEST(LoweringError, StringSwitchCaseMustEndWithAJump)
{
    Fixture f;
    f.body("switch (s) {\ncase \"a\":\nf();\ncase \"b\":\ng();\nbreak;\n}");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "2:1: a switch case must end with break, return, throw or continue");
}

TEST(LoweringError, IntAndEnumSwitchCaseMustEndWithAJump)
{
    for (const char* label : {"1", "E.A"})
    {
        Fixture f;
        f.body("switch (k) {\ncase " + std::string(label) + ":\nf();\ncase 2:\ng();\nbreak;\n}");
        ASSERT_EQ(f.errors().size(), 1u);
        EXPECT_EQ(f.errors()[0], "2:1: a switch case must end with break, return, throw or continue");
    }
}

TEST(LoweringError, SwitchCaseLegalEnds)
{
    Fixture f;
    f.body("while (x) { switch (k) {\n"
           "case 1: case 2: break;\n"
           "case 3: return;\n"
           "case 4: continue;\n"
           "case 5: throw;\n"
           "case 6: { f(); break; }\n"
           "case 7: if (y) { break; } else if (z) return; else { continue; }\n"
           "case 8: try { return; } catch (...) { throw; }\n"
           "default:\n} }");
    EXPECT_TRUE(f.errors().empty()) << f.errors()[0];
}

TEST(LoweringError, StringSwitchCannotMixLabels)
{
    Fixture f;
    f.body("switch (s) {\ncase \"a\":\nf();\nbreak;\ncase 1:\ng();\nbreak;\n}");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "5:1: a switch cannot mix string labels and other labels");
}

TEST(LoweringError, StringSwitchDuplicateLabel)
{
    Fixture f;
    f.body("switch (s) {\ncase \"a\":\nbreak;\ncase \"a\":\nbreak;\n}");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "4:1: duplicate case label \"a\"");
}

TEST(LoweringError, StringSwitchNestedBreakAndContinue)
{
    Fixture f;
    f.body("while (x) { switch (s) {\ncase \"a\":\nif (y) { break; }\ncontinue;\n} }");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "1:13: a string switch cannot have both a nested 'break' and a 'continue'");
}

namespace
{
// A static context: no "this". The class is the fixture class or an empty class (a free function).
void make_static(Fixture& f, bool is_free)
{
    f.cx.allow_this = false;
    f.cx.in_static = true;
    f.cx.in_free_fn = is_free;
    f.cx.static_name = "F";
}
} // namespace

TEST(LoweringError, StaticBodyHasNoThis)
{
    Fixture f;
    make_static(f, false);
    f.expr("this.n");
    f.expr("this");
    ASSERT_EQ(f.errors().size(), 2u);
    EXPECT_EQ(f.errors()[0], "1:1: 'this' is not allowed in a static method");
    EXPECT_EQ(f.errors()[1], "1:1: 'this' is not allowed in a static method");
}

TEST(LoweringError, FreeFunctionBodyHasNoThis)
{
    Fixture f;
    make_static(f, true);
    f.expr("this");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "1:1: 'this' is not allowed in a free function");
}

TEST(LoweringError, StaticBodyNeedsAnObjectForAField)
{
    Fixture f;
    make_static(f, false);
    f.expr("n");
    f.expr("heal()");
    ASSERT_EQ(f.errors().size(), 2u);
    EXPECT_EQ(f.errors()[0], "1:1: 'n' needs an object: 'F' is a static method");
    EXPECT_EQ(f.errors()[1], "1:1: 'heal' needs an object: 'F' is a static method");
}

TEST(LoweringError, StaticBodyCallsAStaticMethodWithoutSelf)
{
    Fixture f;
    make_static(f, false);
    ast::Method g;
    g.name = "G";
    g.is_static = true;
    f.cd.statics.push_back(std::move(g));
    EXPECT_EQ(f.expr("G()"), "Player__s_G()");
    EXPECT_EQ(f.diag.items.size(), 0u);
}

TEST(LoweringError, StaticFunctionIsNotAValue)
{
    Fixture f;
    ast::Method g;
    g.name = "G";
    g.is_static = true;
    f.cd.statics.push_back(std::move(g));
    f.expr("G");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "1:1: 'G' is a function; call it, or write a lambda");
}
