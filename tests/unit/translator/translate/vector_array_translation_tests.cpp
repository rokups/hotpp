// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for "T[]", the value std.vector<T> (user decision 2026-12-08): the C++ type in each place, and
// the errors for a view as an element and for "T[N] = new T[n]".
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
    o.script_text = "class Item {\n    public int v = 0;\n}\nclass Foo {\n" + members + "}\n";
    o.generation = 1;
    return hotc::translate(o);
}

} // namespace

TEST(VectorArrayTranslation, EachPlace)
{
    const hotc::TranslateResult r = script("    public int[] xs;\n"
                                           "    public int[]? maybe;\n"
                                           "    public int[][] grid;\n"
                                           "    public std.vector<int[]> lists;\n"
                                           "    public int[] Make(int[] a) { int[] b = new int[3]; return b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<int32_t> xs;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<std::vector<int32_t>> maybe;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::vector<int32_t>> grid;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::vector<int32_t>> lists;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<int32_t>(3)")) << r.cpp;
}

TEST(VectorArrayTranslation, ArrayOfAClassAndOfArrays)
{
    const hotc::TranslateResult r =
        script("    public void F() { Item[] items = new Item[2]; int[][] g = new int[2][]; g[0] = new int[1]; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::shared_ptr<Item>>(2)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::vector<int32_t>>(2)")) << r.cpp;
}

TEST(VectorArrayTranslation, ArgumentToASpanParameter)
{
    const hotc::TranslateResult r = script("    private int Sum(Span<int> s) { return 0; }\n"
                                           "    public int F() { int[] xs = new int[2]; return Sum(xs); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> s")) << r.cpp;
}

TEST(VectorArrayTranslation, SpanAsArrayElementIsAnError)
{
    const hotc::TranslateResult r = script("    public void F() { Span<int>[] a = null; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "Span<T> is not valid as a field, a container element or an array element"))
        << r.diagnostics;
}

TEST(VectorArrayTranslation, SpanFieldIsAnError)
{
    const hotc::TranslateResult r = script("    public Span<int> s;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "Span<T> is not valid as a field")) << r.diagnostics;
}

TEST(VectorArrayTranslation, FixedArrayFromNewArrayIsAnError)
{
    const hotc::TranslateResult r = script("    public void F() { int[3] a = new int[3]; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'new T[n]' makes a 'T[]'")) << r.diagnostics;
}
