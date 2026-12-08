// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate: "Length" of the array forms, the constant index check of "T[N]",
// and a "T[N]" argument to a native "T*" parameter (design 05).
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

using namespace translator_test;

bool has(const std::string& text, const char* part)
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

} // namespace

TEST(ArrayLengthTranslation, FixedArrayVectorAndSpans)
{
    const hotc::TranslateResult r = script(
        "    public float[16] m;\n    public int[] v;\n"
        "    public int F(Span<int> s, ReadOnlySpan<int> t) { float[4] a; return a.Length + s.Length + t.Length + m.Length + v.Length + this.v.Length; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::length(a)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::length(s)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::length(t)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, ".Length")) << r.cpp;
}

TEST(ArrayLengthTranslation, OwnLengthFieldKeepsTheField)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = "struct Box { public int Length; }\n"
                    "class Foo { public Box b; public int F(Box x) { return x.Length + b.Length; } }\n";
    o.generation = 1;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "hot::length")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Length")) << r.cpp;
}

TEST(ArrayLengthTranslation, AssignToLengthIsAnError)
{
    const hotc::TranslateResult r = script("    public void F(int[] v) { v.Length = 3; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'Length' of an array is read-only")) << r.diagnostics;
}

TEST(ArrayLengthDiagnostics, ConstantIndexOutOfRange)
{
    const hotc::TranslateResult r = script("    public void F() { float[16] m; m[0] = 1; m[16] = 1; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the index 16 is out of range for 'float[16]'")) << r.diagnostics;
    const hotc::TranslateResult n = script("    public void F() { float[16] m; m[-1] = 1; }\n");
    EXPECT_TRUE(has(n.diagnostics, "the index -1 is out of range for 'float[16]'")) << n.diagnostics;
    const hotc::TranslateResult ok = script("    public void F() { float[16] m; m[15] = 1; }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(ArrayLengthTranslation, FixedArrayToNativePointer)
{
    TempDir dir;
    write_file(dir.path() / "w.h", "inline void Set(const float* m) {}\ninline void Fill(float* m, int n) {}\n");
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"w.h\";\nclass Foo { public void F() { float[16] m; Set(m); Fill(m, 16); } }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Set(std::data(m))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Fill(std::data(m), 16)")) << r.cpp;
}
