// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of the arrow lambda.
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

TEST(LambdaLowering, Lambda)
{
    Fixture f;
    EXPECT_EQ(f.body("var f = (float x, int* q) => { q.foo(); this.n = x; };"),
        "auto f = hot::make_closure(GEN, &hot_live, \"Player::run lambda\", [=](float x, int32_t* q) "
        "{ HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; HOT_NODEBUG_LOCAL auto* __st = state_of(__self); hot::deref(q).foo(); __st->n = x; });");
    EXPECT_EQ(f.expr("(Actor* a) => { a.x = 1; }"),
        "hot::make_closure(GEN, &hot_live, \"Player::run lambda\", [=](Actor* a) "
        "{ HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; HOT_NODEBUG_LOCAL auto* __st = state_of(__self); hot::deref(a).x = 1; })");
    EXPECT_EQ(f.diag.items.size(), 0u);
}

TEST(LambdaLowering, LambdaNoParameters)
{
    Fixture f;
    EXPECT_EQ(f.expr("() => { this.fired = this.fired + 1; }"),
        "hot::make_closure(GEN, &hot_live, \"Player::run lambda\", [=]() "
        "{ HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; HOT_NODEBUG_LOCAL auto* __st = state_of(__self); __st->fired = __st->fired + 1; })");
}

TEST(LambdaLowering, ErrorLambdaInFieldInitializer)
{
    Fixture f;
    f.cx.allow_this = false;
    f.expr("1 +\n  (int x) => { }");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "2:3: a lambda is not allowed in a field initializer");
}

TEST(LambdaLowering, ErrorBadLambdaParameter)
{
    // The parser always gives a name, so the test builds the node by hand.
    Fixture f;
    LineMap map("\n  (x) => { }");
    f.cx.map = &map;
    ast::LambdaExpr l;
    l.pos = 3;
    l.params.push_back({"", "int"});
    ast::ExprP e = ast::make_expr(std::move(l));
    lower_expr(e, f.cx, f.diag);
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_EQ(f.errors()[0], "2:3: a lambda parameter needs a name");
}

// A bare field in a lambda reads "__st" like "this.n": the lambda must not capture "this".
TEST(LambdaLowering, BareFieldInALambdaReadsTheStateBlock)
{
    Fixture f;
    EXPECT_EQ(f.expr("() => { fired = fired + n; }"),
        "hot::make_closure(GEN, &hot_live, \"Player::run lambda\", [=]() "
        "{ HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; HOT_NODEBUG_LOCAL auto* __st = state_of(__self); __st->fired = __st->fired + __st->n; })");
    EXPECT_EQ(f.expr("() => { target.hp = 1; }"),
        "hot::make_closure(GEN, &hot_live, \"Player::run lambda\", [=]() "
        "{ HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; HOT_NODEBUG_LOCAL auto* __st = state_of(__self); hot::deref(__st->target).hp = 1; })");
    // A parameter of the lambda hides the field. Outside the lambda a bare field stays bare.
    EXPECT_EQ(f.expr("(int n) => { n = 1; }"),
        "hot::make_closure(GEN, &hot_live, \"Player::run lambda\", [=](int32_t n) "
        "{ HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; HOT_NODEBUG_LOCAL auto* __st = state_of(__self); n = 1; })");
    EXPECT_EQ(f.expr("n"), "n");
    EXPECT_EQ(f.diag.items.size(), 0u);
}
