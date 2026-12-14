// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of numbers, declarations, loops, switch labels and finally.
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

TEST(StatementLowering, Numbers)
{
    Fixture f;
    EXPECT_EQ(f.expr("1.5"), "1.5f");
    EXPECT_EQ(f.expr("1.5d"), "1.5");
    EXPECT_EQ(f.expr("1.5f"), "1.5f");
    EXPECT_EQ(f.expr("2e3"), "2e3f");
    EXPECT_EQ(f.expr("3L"), "int64_t{3}");
    EXPECT_EQ(f.expr("0x10"), "0x10");
    EXPECT_EQ(f.expr("7"), "7");
    EXPECT_EQ(rewrite_number("0.5"), "0.5f");
}

TEST(StatementLowering, NumberSuffixes)
{
    Fixture f;
    EXPECT_EQ(f.expr("1.5F"), "1.5F");
    EXPECT_EQ(f.expr("1.5D"), "1.5");
    EXPECT_EQ(f.expr("1f"), "1.0f");
    EXPECT_EQ(f.expr("1F"), "1.0f");
    EXPECT_EQ(f.expr("1d"), "1.0");
    EXPECT_EQ(f.expr("1D"), "1.0");
    EXPECT_EQ(f.expr("1e5"), "1e5f");
    EXPECT_EQ(f.expr("1e5f"), "1e5f");
    EXPECT_EQ(f.expr("1e5d"), "1e5");
    EXPECT_EQ(f.expr("1E-3"), "1E-3f");
    EXPECT_EQ(f.expr(".5"), ".5f");
    EXPECT_EQ(f.expr(".5f"), ".5f");
    EXPECT_EQ(f.expr(".5d"), ".5");
    EXPECT_EQ(f.expr("5."), "5.f");
    EXPECT_EQ(f.expr("5.f"), "5.f");
    EXPECT_EQ(f.expr("5.d"), "5.");
    EXPECT_EQ(f.expr("0x1f"), "0x1f");
    EXPECT_EQ(f.expr("0x1d"), "0x1d");
    EXPECT_EQ(f.expr("0x1e5"), "0x1e5");
    EXPECT_EQ(f.expr("0b101"), "0b101");
    EXPECT_EQ(f.expr("0B11"), "0B11");
    EXPECT_EQ(f.expr("5L"), "int64_t{5}");
    EXPECT_EQ(f.expr("5u"), "5u");
    EXPECT_EQ(f.expr("5UL"), "uint64_t{5u}");
    EXPECT_EQ(f.expr("5l"), "int64_t{5}");
    EXPECT_EQ(f.expr("5ul"), "uint64_t{5u}");
    EXPECT_EQ(f.expr("1_000"), "1000");
    EXPECT_EQ(f.errors(), std::vector<std::string>{});
}

TEST(StatementLowering, BadNumberSuffix)
{
    for (const char* n : {"1.5L", "1.5ff", "1.5fd", "1fd", "1ff"})
    {
        Fixture f;
        f.expr(n);
        const std::string text = n;
        EXPECT_EQ(f.errors(), (std::vector<std::string>{"1:1: '" + text + "' is not a valid number: a floating literal ends in 'f' or 'd' or has no suffix"}))
            << n;
    }
}

TEST(StatementLowering, NullAndDeclarations)
{
    Fixture f;
    EXPECT_EQ(f.body("var p = 1; Actor* q = null; int k;"),
        "auto p = 1; Actor* q = nullptr; int32_t k = int32_t();");
    EXPECT_EQ(f.errors(), std::vector<std::string>{});
}

TEST(StatementLowering, VarOfNullHasNoType)
{
    Fixture f;
    f.body("var p = null;");
    EXPECT_EQ(f.errors(), (std::vector<std::string>{"1:9: null has no type; write the type"}));
}

TEST(StatementLowering, ForOf)
{
    Fixture f;
    EXPECT_EQ(f.body("foreach (var x in xs) { this.n = x; }"), "for (auto __it0 = hot::iter(xs); __it0.next();) { auto x = __it0.current(); { __st->n = x; } }");
    EXPECT_EQ(f.body("foreach (var y in ys) { }"), "for (auto __it0 = hot::iter(ys); __it0.next();) { auto y = __it0.current(); {} }");
}

TEST(StatementLowering, ForAndControl)
{
    Fixture f;
    EXPECT_EQ(f.body("for (var i = 0; i < this.n; i++) { if (i > 2.5) { break; } }"),
        "for (auto i = 0; i < __st->n; i++) { if (i > 2.5f) { break; } }");
}

TEST(StatementLowering, CaseLabelsOnSeparateLinesKeepTheirCase)
{
    Fixture f;
    const std::string text = " switch (k) {\ncase 1:\ncase 2: default:\nx = 1;\n}";
    LineMap map(text);
    f.cx.map = &map;
    ast::BlockStmt b = parse_block({text, 0, &map}, {0, static_cast<uint32_t>(text.size())}, f.diag);
    lower_block(b, f.cx, f.diag);
    ast::Emitter e(map, "f.hot");
    ast::emit_stmts(b.stmts, e, 1);
    e.finish();
    EXPECT_EQ(f.diag.items.size(), 0u);
    EXPECT_EQ(e.text(),
        "#line 1 \"f.hot\"\n    switch (k) {\n"
        "#line 2 \"f.hot\"\n        case 1:\n"
        "#line 3 \"f.hot\"\n        case 2: default:\n"
        "#line 4 \"f.hot\"\n        x = 1;\n"
        "#line 5 \"f.hot\"\n    }\n");
}

TEST(StatementLowering, FinallyBody)
{
    Fixture f;
    EXPECT_EQ(f.body("try { throw 1; } finally { this.n = 1; }"),
        "{ hot::Finally __fin_0([&] { __st->n = 1; }); { throw 1; } }");
    // A loop or a switch fully inside the finally block can use break and continue.
    // A lambda in the finally block can use return.
    f.body(
        "while (true) { try { } finally {\n"
        "  while (true) { break; continue; }\n"
        "  switch (this.n) { case 1: break; }\n"
        "  var g = () => { return 1; };\n"
        "} }");
    EXPECT_EQ(f.errors(), std::vector<std::string>{});
    // A "return" in the try body or in a catch clause is correct.
    f.body("try { return; } catch (...) { return; } finally { }");
    EXPECT_EQ(f.errors(), std::vector<std::string>{});
}

TEST(StatementLowering, ErrorJumpOutOfFinally)
{
    Fixture f;
    f.body("try { } finally {\n  return;\n}");
    f.body("while (true) { try { } catch (...) { } finally {\n  if (true) break;\n} }");
    f.body("while (true) { try { } finally {\n  switch (this.n) { case 1: continue; }\n} }");
    f.body("while (true) { try { } finally { try { } finally {\n  return 1;\n} } }");
    EXPECT_EQ(f.errors(),
        (std::vector<std::string>{
            "2:3: 'return' is not allowed in a 'finally' block",
            "2:13: 'break' is not allowed in a 'finally' block",
            "2:29: 'continue' is not allowed in a 'finally' block",
            "2:3: 'return' is not allowed in a 'finally' block",
        }));
}

// A switch with string labels becomes an if / else-if chain on a local with the value.
TEST(StatementLowering, StringSwitchBecomesAnIfChain)
{
    Fixture f;
    EXPECT_EQ(f.body("switch (s) { case \"a\": f(); break; case \"b\": case \"c\": return; default: g(); }"),
        "{ const auto& __sw_1 = s; if (hot::case_eq(__sw_1, \"a\")) { f(); } else "
        "if (hot::case_eq(__sw_1, \"b\") || hot::case_eq(__sw_1, \"c\")) { return; } else { g(); } }");
    EXPECT_EQ(f.errors().size(), 0u);
}

TEST(StatementLowering, StringSwitchWithoutDefaultAndTheLastCaseNeedsNoJump)
{
    Fixture f;
    EXPECT_EQ(f.body("switch (s) { case \"a\": f(); break; case \"b\": g(); }"),
        "{ const auto& __sw_1 = s; if (hot::case_eq(__sw_1, \"a\")) { f(); } else if (hot::case_eq(__sw_1, \"b\")) { g(); } }");
    EXPECT_EQ(f.errors().size(), 0u);
}

// A nested break needs a C++ construct. The chain goes in a do-while that runs one time.
TEST(StatementLowering, StringSwitchWithNestedBreakUsesDoWhile)
{
    Fixture f;
    EXPECT_EQ(f.body("switch (s) { case \"a\": if (x) { break; } f(); break; }"),
        "{ const auto& __sw_1 = s; do { if (hot::case_eq(__sw_1, \"a\")) { if (x) { break; } f(); } } while (false); }");
    // A break in a loop in the case belongs to the loop: no do-while.
    EXPECT_EQ(f.body("switch (s) { case \"a\": while (x) { break; } break; }"),
        "{ const auto& __sw_1 = s; if (hot::case_eq(__sw_1, \"a\")) { while (x) { break; } } }");
    EXPECT_EQ(f.errors().size(), 0u);
}

// The name counter restarts in each body. The two switches here are in one body.
TEST(StatementLowering, StringSwitchesInOneBodyGetOwnNames)
{
    Fixture f;
    EXPECT_EQ(f.body("switch (a) { case \"x\": f(); } switch (b) { case \"y\": g(); }"),
        "{ const auto& __sw_1 = a; if (hot::case_eq(__sw_1, \"x\")) { f(); } } "
        "{ const auto& __sw_2 = b; if (hot::case_eq(__sw_2, \"y\")) { g(); } }");
}

TEST(StatementLowering, NumberSwitchStaysASwitch)
{
    Fixture f;
    EXPECT_EQ(
        f.body("switch (k) { case 1: f(); break; default: g(); }"), "switch (k) { case 1: f(); break; default: g(); }");
}

TEST(StatementLowering, CollectionLiteralWithDeclaredType)
{
    Fixture f;
    EXPECT_EQ(f.body("std.vector<int> xs = [1, 2, 3]; std.map<std.string, int> m = [\"a\": 1]; "
                     "std.vector<int> e = [];"),
        "std::vector<int32_t> xs = {1, 2, 3}; std::map<std::string, int32_t> m = {{\"a\", 1}}; "
        "std::vector<int32_t> e = {};");
    EXPECT_EQ(f.errors().size(), 0u);
}

TEST(StatementLowering, CollectionLiteralAsFieldInitializer)
{
    Fixture f;
    f.cx.typed_init = true;
    EXPECT_EQ(f.expr("[1, 2]"), "{1, 2}");
    EXPECT_EQ(f.errors().size(), 0u);
}

// HOT-135: a write to a value loop variable changes a copy, so it is an error.
TEST(StatementLowering, WriteToAValueLoopVariableIsAnError)
{
    for (const char* body : {"foreach (var x in xs) { x = 1; }", "foreach (int x in xs) { x += 1; }",
             "foreach (var x in xs) { x++; }", "foreach (var x in xs) { --x; }",
             "foreach (var s in ss) { s.push_back(1); }", "foreach (var s in ss) { s[0] = 1; }",
             "foreach (var x in xs) { ref var r = x; r = 3; }", "foreach (var x in xs) { x = 1; { int x = 0; } }",
             "foreach (var x in xs) { { int x = 0; } x = 1; }"})
    {
        Fixture f;
        f.param("xs");
        f.cx.local_type["xs"] = "int[]";
        f.param("ss");
        f.cx.local_type["ss"] = "std.vector<std.vector<int>>";
        f.body(body);
        const auto errs = f.errors();
        ASSERT_FALSE(errs.empty()) << body;
        EXPECT_NE(errs[0].find("changes a copy of the element: write 'ref "), std::string::npos) << body << errs[0];
    }
}

TEST(StatementLowering, ReadAndRefLoopVariablesHaveNoWriteError)
{
    for (const char* body : {"foreach (var x in xs) { var y = x; y++; this.n = x + y; }",
             "foreach (ref var x in xs) { x = 1; }", "foreach (var s in ss) { var t = s; t.push_back(1); }",
             "foreach (var s in ss) { this.n = s.size(); }", "foreach (var x in xs) { out var r = x; this.n = r; }",
             "foreach (var x in xs) { { int x = 0; x = 1; } }",
             "foreach (var x in xs) { for (int x = 0; x < 2; x++) { x = 1; } }"})
    {
        Fixture f;
        f.param("xs");
        f.cx.local_type["xs"] = "int[]";
        f.param("ss");
        f.cx.local_type["ss"] = "std.vector<std.vector<int>>";
        f.body(body);
        EXPECT_EQ(f.errors(), std::vector<std::string>{}) << body;
    }
}

// HOT-125: an implicit float to integer conversion gives the result of the cast and a warning.
TEST(StatementLowering, ImplicitFloatToIntegerUsesTheCastAndWarns)
{
    struct Case
    {
        const char* body;
        const char* expect; // the text in the C++ output
    };
    for (const Case& c : {Case{"int i = x;", "hot::float_to_int<int32_t>(x)"},
             Case{"int i = 0; i = y;", "i = hot::float_to_int<int32_t>(y)"},
             Case{"int i = 0; i += x;", "i = hot::float_to_int<int32_t>(i + x)"},
             Case{"int i = x * 2.0f;", "hot::float_to_int<int32_t>(x * 2.0f)"}})
    {
        Fixture f;
        f.param("x");
        f.cx.local_type["x"] = "float";
        f.param("y");
        f.cx.local_type["y"] = "double";
        const std::string out = f.body(c.body);
        EXPECT_NE(out.find(c.expect), std::string::npos) << c.body << "\n" << out;
        ASSERT_FALSE(f.diag.warnings.empty()) << c.body;
        EXPECT_NE(f.diag.warnings[0].msg.find("implicit conversion from"), std::string::npos) << c.body;
    }
}

TEST(StatementLowering, ImplicitNarrowingWarnsAndAnExplicitCastDoesNot)
{
    for (const char* body : {"float g = y;", "short s = i;", "int8_t t = i;"})
    {
        Fixture f;
        f.param("y");
        f.cx.local_type["y"] = "double";
        f.param("i");
        f.cx.local_type["i"] = "int";
        const std::string out = f.body(body);
        EXPECT_EQ(out.find("float_to_int"), std::string::npos) << body << out; // no helper: the C++ conversion is defined
        ASSERT_EQ(f.diag.warnings.size(), 1u) << body;
    }
    for (const char* body : {"int i = (int)x;", "float g = x;", "double d = x;", "long l = i;", "int i2 = 3.0;"})
    {
        Fixture f;
        f.param("x");
        f.cx.local_type["x"] = "float";
        f.param("i");
        f.cx.local_type["i"] = "int";
        f.body(body);
        EXPECT_EQ(f.diag.warnings.size(), 0u) << body;
    }
}
