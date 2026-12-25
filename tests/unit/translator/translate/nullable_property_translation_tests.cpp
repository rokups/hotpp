// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for a property access through a nullable handle "N?" (design 07).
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
        "class N {\n    public int v = 0;\n    public N? kid;\n"
        "    public int V { get => v; set => v = value; }\n}\n"
        "struct S {\n    public int v;\n    public int V { get => v; set => v = value; }\n}\n"
        "class M {\n    public N? other;\n    public static int Make() => 1;\n"
        "    public void Run(N? n, M m, S? s) {\n"
            + body + "\n    }\n}\n"));
}

// The C++ text has "text".
void expect(const hotc::TranslateResult& r, const std::string& text)
{
    EXPECT_NE(r.cpp.find(text), std::string::npos) << text << "\n" << r.cpp;
}
} // namespace

TEST(NullablePropertyTranslation, AWriteCallsTheSetter)
{
    const hotc::TranslateResult r =
        run("        n?.V = Make();\n        n.V += 2;\n        n?.V++;\n"
            "        N? loc = n;\n        loc.V = 3;\n        other?.V = 4;\n"
            "        m.other?.V += 5;\n        other.V++;\n        ++n.kid.V;\n"
            "        s.V = 6;");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // "?." on null: the "if" holds the right side.
    expect(r, "if (n) N__set_V(hot::shell_of<N_Shell>(hot::nonnull(n, ");
    expect(r, "is null\"), \"N\"), M__s_Make()); }");
    // "." on null throws.
    expect(r, "hot::prop_update<hot::op_add>(N__get_V, N__set_V, hot::shell_of<N_Shell>(hot::nonnull(n, ");
    expect(r, "if (n) N__set_V(");
    expect(r, "N__set_V(hot::shell_of<N_Shell>(hot::nonnull(loc, ");
    expect(r, "if (other) N__set_V(");
    expect(r, "if (__safe0) hot::prop_update<hot::op_add>(");
    expect(r, "hot::prop_update<hot::op_add>(N__get_V, N__set_V, hot::shell_of<N_Shell>(hot::nonnull(__st->other, ");
    expect(r, "'n.kid' is null");
    expect(r, "S__set_V(hot::value_ptr(hot::nonnull(s, ");
    EXPECT_EQ(r.cpp.find("N__get_V(hot::shell_of<N_Shell>(hot::nonnull(n, \"t.hot:15: 'n' is null\"), \"N\")) ="),
        std::string::npos)
        << r.cpp;
}

// "Prop?.V" on a bare property of "this" calls the setter. "N??" unwraps each level.
TEST(NullablePropertyTranslation, AWriteThroughAPropertyAndTwoLevels)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "class N {\n    public int v = 0;\n    public int V { get => v; set => v = value; }\n}\n"
        "class M {\n    public N? kept;\n    public N?? twice;\n    public N? Prop { get => kept; }\n"
        "    public void Run(N?? nn) {\n        Prop?.V = 5;\n        Prop?.V += 5;\n"
        "        nn.V = 1;\n        nn?.V = 2;\n        twice.V += 1;\n    }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    expect(r, "if (__safe0) N__set_V(");
    expect(r, "if (__safe1) hot::prop_update<hot::op_add>(N__get_V, N__set_V, ");
    expect(r, "hot::nonnull(hot::nonnull(nn, ");
    expect(r, "hot::nonnull(hot::nonnull(__st->twice, ");
}

TEST(NullablePropertyTranslation, ASafeWriteInsideAnExpressionIsAnError)
{
    for (const char* body : {"        int a = (n?.V = 1);", "        int a = (n?.V += 1);", "        ++n?.V;"})
    {
        const hotc::TranslateResult r = run(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find("'?.' cannot be the target of an assignment"), std::string::npos) << r.diagnostics;
    }
}
