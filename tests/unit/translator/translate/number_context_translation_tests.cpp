// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-123: a numeric literal with no suffix has its kind from its spelling. The context gives the size and the sign.
#include "hot/hotc_lib.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

hotc::TranslateResult script(const std::string& members)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = "class Foo {\n" + members + "}\n";
    o.generation = 1;
    return hotc::translate(o);
}

void expect_error(const std::string& members, const std::string& message)
{
    const hotc::TranslateResult r = script(members);
    EXPECT_FALSE(r.ok) << members;
    EXPECT_TRUE(has(r.diagnostics, message)) << members << "\n" << r.diagnostics;
}

} // namespace

TEST(NumberContext, DirectContextsGiveTheType)
{
    const hotc::TranslateResult r = script(
        "    public double fld = 0.1;\n"                                          // a field initializer
        "    public double Ret() { return 0.2; }\n"                               // return
        "    public void Arg(double a = 0.3) { }\n"                               // a default argument
        "    public void Use(double a) { }\n"
        "    public void F() {\n"
        "        double t = 0.4;\n"                                        // a declaration
        "        float g = 0.5;\n"
        "        t = 0.6;\n"                                               // an assignment
        "        t += 0.7;\n"                                              // a compound assignment
        "        this.Use(0.8);\n"                                         // an argument
        "        long y = 1 << 40;\n"                                      // the size from the context
        "        long z = 5;\n"
        "        var v = 1.5;\n"                                           // no context: double (rule 4)
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "T(0.1)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.1f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.2f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.3f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.4f")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "0.5f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.6f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.7f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.8f")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int64_t{1099511627776}")) << r.cpp; // the literals are exact
    EXPECT_TRUE(has(r.cpp, "int64_t{5}")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "v = 1.5;")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "1.5f")) << r.cpp;
}

TEST(NumberContext, NeighborOperandGivesTheType)
{
    const hotc::TranslateResult r = script(
        "    public double d = 1.0;\n    public int n = 2;\n"
        "    public double F() {\n"
        "        double a = d * 0.1;\n"          // double next to a double
        "        double b = n * 0.5;\n"          // next to an integer: double, as in C#
        "        bool c = d < 0.3;\n"            // a compare
        "        double e = c ? d : 0.9;\n"      // a conditional
        "        double g = 1 / 3;\n"            // literals between themselves have an exact value: 0
        "        return a + b + e + g;\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "* 0.1;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "* 0.5;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "< 0.3")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.3f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.9f")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "g = 0;")) << r.cpp;
}

TEST(NumberContext, LiteralThatDoesNotFitIsAnError)
{
    expect_error("    public void F() { byte b = 300; }\n", "public '300' is out of range for the type uint8_t");
    expect_error("    public void F() { uint u = -1; }\n", "public negative");
    expect_error("    public void F() { int i = 1.5; }\n", "public '1.5' has a fraction");
    expect_error("    public void F() { int i = 3000000000; }\n", "public out of range");
    const hotc::TranslateResult ok = script("    public void F() { byte b = 255; int i = -2147483648; }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(NumberContext, SuffixU)
{
    const hotc::TranslateResult r = script("    public void F() { ulong a = 5u; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "uint64_t{5u}")) << r.cpp;
}

TEST(NumberContext, SixtyFourBitLiteralsAndHex)
{
    const hotc::TranslateResult r = script(
        "    public void F() {\n"
        "        ulong a = 18446744073709551615;\n"  // above INT64_MAX: the suffix u is needed
        "        ulong b = 5u;\n"
        "        uint c = 5u;\n"                      // a 32-bit context keeps the plain literal
        "        long y = 0x1 << 40;\n"               // hex gets the size of the context
        "        long z = 9223372036854775807;\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "uint64_t{18446744073709551615u}")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "uint64_t{5u}")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "c = 5u;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int64_t{1099511627776}")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int64_t{9223372036854775807}")) << r.cpp;
}

TEST(NumberContext, NeighborsOfUnsignedAndLongOperands)
{
    const hotc::TranslateResult r = script(
        "    public uint u = 3;\n    public long l = 4;\n"
        "    public void F(bool c) {\n"
        "        bool a = u < 5;\n"
        "        double b = u * 0.5;\n"                // an integer operand: the literal is double
        "        long d = c ? l : 5;\n"                // a conditional with a long operand
        "        long e = l + 1 << 3;\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "< 5")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "* 0.5;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int64_t{5}")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int64_t{1}")) << r.cpp;
}

TEST(NumberContext, ArgumentsAndOverloads)
{
    expect_error("    public void G(int a) { }\n    public void F() { this.G(1.5); }\n", "public '1.5' has a fraction");
    expect_error("    public void G(uint a) { }\n    public void F() { this.G(-1); }\n", "public negative");
    const hotc::TranslateResult ok = script("    public void G(int a) { }\n    public void F() { this.G(-2147483648); }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
    expect_error("    public void G(int a) { }\n    public void F() { this.G(-2147483649); }\n", "public out of range");
    // An overload set has no one parameter type: the literal keeps the default type.
    const hotc::TranslateResult ov = script(
        "    public void P(int a) { }\n    public void P(double a) { }\n    public void F() { this.P(0.5); }\n");
    ASSERT_TRUE(ov.ok) << ov.diagnostics;
    EXPECT_TRUE(has(ov.cpp, "0.5f")) << ov.cpp;
}

TEST(NumberContext, ContainerElementsTakeTheElementType)
{
    const hotc::TranslateResult r = script("    public std.vector<double> v = [0.1, 0.2];\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "0.1")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.1f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.2f")) << r.cpp;
}
