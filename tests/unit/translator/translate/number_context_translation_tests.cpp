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
        "    double fld = 0.1;\n"                                          // a field initializer
        "    double Ret() { return 0.2; }\n"                               // return
        "    void Arg(double a = 0.3) { }\n"                               // a default argument
        "    void Use(double a) { }\n"
        "    void F() {\n"
        "        double t = 0.4;\n"                                        // a declaration
        "        float g = 0.5;\n"
        "        t = 0.6;\n"                                               // an assignment
        "        t += 0.7;\n"                                              // a compound assignment
        "        this.Use(0.8);\n"                                         // an argument
        "        long y = 1 << 40;\n"                                      // the size from the context
        "        long z = 5;\n"
        "        var v = 1.5;\n"                                           // no context: float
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
    EXPECT_TRUE(has(r.cpp, "hot::shl(int64_t{1}, 40)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int64_t{5}")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "1.5f")) << r.cpp;
}

TEST(NumberContext, NeighborOperandGivesTheType)
{
    const hotc::TranslateResult r = script(
        "    double d = 1.0;\n    int n = 2;\n"
        "    double F() {\n"
        "        double a = d * 0.1;\n"          // double next to a double
        "        double b = n * 0.5;\n"          // next to an integer: the default float
        "        bool c = d < 0.3;\n"            // a compare
        "        double e = c ? d : 0.9;\n"      // a conditional
        "        double g = 1 / 3;\n"            // literals between themselves keep their kind
        "        return a + b + e + g;\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "* 0.1;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "* 0.5f")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "< 0.3")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.3f")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "0.9f")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "1 / 3")) << r.cpp;
}

TEST(NumberContext, LiteralThatDoesNotFitIsAnError)
{
    expect_error("    void F() { byte b = 300; }\n", "'300' is out of range for the type uint8_t");
    expect_error("    void F() { uint u = -1; }\n", "negative");
    expect_error("    void F() { int i = 1.5; }\n", "'1.5' has a fraction");
    expect_error("    void F() { int i = 3000000000; }\n", "out of range");
    const hotc::TranslateResult ok = script("    void F() { byte b = 255; int i = -2147483648; }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(NumberContext, SuffixU)
{
    const hotc::TranslateResult r = script("    void F() { ulong a = 5u; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "uint64_t{5}")) << r.cpp;
}
