// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for "string literal + value": C++ moves the pointer of the literal (design 02).
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{
hotc::TranslateResult run(const std::string& body)
{
    TempDir dir;
    return hotc::translate(temp_options(dir,
        "enum Color { Red }\nclass M {\n    public void Run(string s, int k, std.vector<int> xs, readonly char* p) {\n"
            + body + "\n    }\n}\n"));
}
} // namespace

TEST(LiteralSumTranslation, ANumberIsAnError)
{
    for (const char* e : {"\"abc\" + k", "k + \"abc\"", "(\"abc\") + 1", "\"abc\" + 'c'", "\"abc\" + true",
             "\"abc\" + Color.Red", "\"a\" + 1 + 2", "1 + 2 + \"a\"", "\"abc\" - k", "s - 0 + (\"a\" - s)"})
    {
        const hotc::TranslateResult r = run(std::string("        var x = ") + e + ";");
        EXPECT_FALSE(r.ok) << e;
        EXPECT_NE(r.diagnostics.find("does not make text: write $\"abc{k}\""), std::string::npos) << e << "\n"
                                                                                                  << r.diagnostics;
    }
    const hotc::TranslateResult r = run("        var x = \"a\" + \"b\";");
    EXPECT_NE(r.diagnostics.find("write one string literal"), std::string::npos) << r.diagnostics;
}

TEST(LiteralSumTranslation, AStringStaysAndAnUnknownTypeUsesTheHelper)
{
    const hotc::TranslateResult r =
        run("        s += 1;\n        var a = s + 1;\n        var b = \"x\" + s;\n"
            "        var d = \"x\" + $\"{k}\";\n        var g = \"n=\" + xs.size();");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::lit_add(\"n=\", "), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::lit_add(\"x\""), std::string::npos) << r.cpp;
}
