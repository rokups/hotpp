// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for "T[]", the value std.vector<T> (user decision 2026-12-08): the C++ type in each place, and
// the errors for a view as an element and for "T[N] = new T[n]".
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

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

// [array("ns::name<$T>", dynamic=true)] in a prelude names the template of "T[]".
static hotc::TranslateResult with_vector_attr(const std::string& attr, const std::string& members)
{
    translator_test::TempDir dir;
    translator_test::write_file(dir.path() / "vec.h",
        "#include <cstddef>\nnamespace my { template <class T> struct Vec { Vec() {} explicit Vec(int) {} };\n"
        "template <class T, std::size_t N> struct Fixed { T e[N]; }; }\n");
    hotc::TranslateOptions o = translator_test::temp_options(dir, "using \"vec.h\";\nclass Foo {\n" + members + "}\n");
    o.preludes.emplace_back("host.prelude", attr + "\n");
    return hotc::translate(o);
}

TEST(VectorArrayTranslation, PreludeNamesTheTemplate)
{
    const hotc::TranslateResult r = with_vector_attr("[array(\"my::Fixed<$T, $N>\"), array(\"my::Vec<$T>\", dynamic=true)];",
        "    public int[] xs;\n    public int[2] fs;\n    public void F() { xs = new int[3]; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "my::Vec<int32_t> xs;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "my::Fixed<int32_t, 2> fs;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "my::Vec<int32_t>(3)")) << r.cpp;
}

TEST(VectorArrayTranslation, BadTemplatesAreErrors)
{
    const std::pair<const char*, const char*> cases[] = {
        {"[array(\"my::Vec<$T, $N>\", dynamic=true)];", "takes '$T' (the element type) and no '$N'"},
        {"[array(\"my::Vec\", dynamic=true)];", "has the form 'ns::name<$T>'"},
        {"[array(\"1x<$T>\", dynamic=true)];", "is not a C++ template name"},
        {"[std(\"x\", dynamic=true)];", "only the attribute 'array' takes 'dynamic=true'"},
        {"[array(\"my::Vec<$T>\")];", "the array template needs '$N' (the size)"},
    };
    for (const auto& [attr, msg] : cases)
    {
        const hotc::TranslateResult r = with_vector_attr(attr, "    public int[] xs;\n");
        EXPECT_FALSE(r.ok) << attr;
        EXPECT_TRUE(has(r.diagnostics, msg)) << attr << "\n" << r.diagnostics;
    }
}

// The template of "T[]" comes only from a prelude: the script and its imports see one template.
TEST(VectorArrayTranslation, DynamicArrayAttributeInAScriptIsAnError)
{
    translator_test::TempDir dir;
    translator_test::write_file(dir.path() / "vec.h", "namespace my { template <class T> struct Vec {}; }\n");
    const hotc::TranslateResult r = hotc::translate(translator_test::temp_options(dir,
        "using \"vec.h\";\n[array(\"my::Vec<$T>\", dynamic=true)];\nclass Foo { public int[] xs; }\n"));
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'dynamic=true' is valid only in a prelude")) << r.diagnostics;
}

// "readonly int[]" is a const vector: "std::vector<const T>" is not valid C++.
TEST(VectorArrayTranslation, ReadonlyVectorIsConst)
{
    const hotc::TranslateResult r = script("    public int F(readonly int[] v) { return v.Length; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const std::vector<int32_t>")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::vector<const")) << r.cpp;
}

// Mixed forms: design 05 gives the order of "T[N][M]" only. The code reads "[]" over the part to its left.
TEST(VectorArrayTranslation, MixedFixedAndVectorForms)
{
    const hotc::TranslateResult r = script("    public int[4][] a;\n    public int[][4] b;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::array<int32_t, 4>> a;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::array<std::vector<int32_t>, 4> b;")) << r.cpp;
}
