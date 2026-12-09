// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of a string with "${expr}" to std::format or fmt::format.
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace hotc;
using namespace lowering_test;

TEST(StringInterpolationLowering, StdFormatByDefault)
{
    Fixture f;
    bool used = false;
    f.cx.uses_format = &used;
    EXPECT_EQ(f.expr("$\"hp = {this.n}, h {this.health}\""), "\x01std::format(\"hp = {}, h {}\", __st->n, __st->health)");
    EXPECT_TRUE(used);
    EXPECT_EQ(f.diag.items.size(), 0u);
}

TEST(StringInterpolationLowering, FmtFormat)
{
    Fixture f;
    f.cx.format_lib = "fmt";
    EXPECT_EQ(f.expr("$\"x {this.n}\""), "fmt::format(\"x {}\", __st->n)");
}

TEST(StringInterpolationLowering, SpecAndBraces)
{
    Fixture f;
    EXPECT_EQ(f.expr("$\"{{a}} {this.health:.2f} }}b\""), "\x01std::format(\"{{a}} {:.2f} }}b\", __st->health)");
}

TEST(StringInterpolationLowering, DoubleBraces)
{
    Fixture f;
    bool used = false;
    f.cx.uses_format = &used;
    // No argument: a plain literal. The braces are single.
    EXPECT_EQ(f.expr("$\"cost {{x}}\""), "\"cost {x}\"");
    EXPECT_FALSE(used);
    // With an argument: the braces double again.
    EXPECT_EQ(f.expr("$\"{{x}} {this.n}\""), "\x01std::format(\"{{x}} {}\", __st->n)");
    EXPECT_TRUE(used);
}

TEST(StringInterpolationLowering, PlainStringIsUnchanged)
{
    Fixture f;
    bool used = false;
    f.cx.uses_format = &used;
    EXPECT_EQ(f.expr("\"a {b} c\""), "\"a {b} c\"");
    EXPECT_FALSE(used);
}

TEST(StringInterpolationLowering, NameHoleStaysNamedWithFmt)
{
    Fixture f;
    f.cx.format_lib = "fmt";
    f.param("x");
    f.param("y");
    // A name-only hole stays in the text. fmt rejects named and automatic holes in one string, so
    // the expression hole gets a generated name.
    EXPECT_EQ(f.expr("$\"{x} {x:>8} {y:.2f} {this.n}\""),
        "fmt::format(\"{x} {x:>8} {y:.2f} {_h0}\", fmt::arg(\"x\", x), fmt::arg(\"y\", y), fmt::arg(\"_h0\", __st->n))");
    EXPECT_EQ(f.expr("$\"{x + 1} {y}\""), "fmt::format(\"{_h0} {y}\", fmt::arg(\"_h0\", x + 1), fmt::arg(\"y\", y))");
    EXPECT_EQ(f.expr("$\"{x}\""), "fmt::format(\"{x}\", fmt::arg(\"x\", x))");
    EXPECT_EQ(f.expr("$\"{x + 1}\""), "fmt::format(\"{}\", x + 1)");
}

TEST(StringInterpolationLowering, GeneratedHoleNameAvoidsUserName)
{
    Fixture f;
    f.cx.format_lib = "fmt";
    f.param("_h0");
    EXPECT_EQ(f.expr("$\"{_h0} {_h0 + 1}\""), "fmt::format(\"{_h0} {_h1}\", fmt::arg(\"_h0\", _h0), fmt::arg(\"_h1\", _h0 + 1))");
}

TEST(StringInterpolationLowering, NameHoleIsPositionalWithStd)
{
    Fixture f;
    f.param("x");
    // known limit: std::format has no named arguments
    EXPECT_EQ(f.expr("$\"{x:.2f}\""), "\x01std::format(\"{:.2f}\", x)");
}

TEST(StringInterpolationLowering, UnknownNameIsAnExpressionHole)
{
    Fixture f;
    f.cx.format_lib = "fmt";
    EXPECT_EQ(f.expr("$\"{z}\""), "fmt::format(\"{}\", z)");
}

TEST(StringInterpolationLowering, ArgumentIsLowered)
{
    Fixture f;
    EXPECT_EQ(
        f.expr("$\"{this.health > 1 ? \"hi\" : \"lo\"}\""), "\x01std::format(\"{}\", __st->health > 1 ? \"hi\" : \"lo\")");
}

// A hole of a "T?" unwraps: fmt cannot format an optional.
TEST(StringInterpolationLowering, OptionalHoleUnwraps)
{
    Fixture f;
    const std::string out = f.body("int? n = 1; string t = $\"a {n}\";");
    EXPECT_NE(out.find("\x01std::format(\"a {}\", hot::nonnull(n, "), std::string::npos) << out;
    Fixture g;
    g.cx.format_lib = "fmt";
    const std::string named = g.body("int? n = 1; int k = 2; string t = $\"{n} {k}\";");
    EXPECT_NE(named.find("fmt::format(\"{_h0} {k}\", fmt::arg(\"_h0\", hot::nonnull(n, "), std::string::npos) << named;
}
