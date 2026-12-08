// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The inference of the type arguments of a generic function call (doc/generics.md). The trees of
// the argument types give the type arguments. A conflict or an unbound parameter is an error.
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

void expect_error(const std::string& script, const std::string& what, const std::string& where)
{
    const hotc::TranslateResult r = translate_text(script);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find(where + ": error: " + what), std::string::npos) << r.diagnostics;
}

bool has(const hotc::TranslateResult& r, const std::string& text)
{
    return r.cpp.find(text) != std::string::npos;
}

TEST(GenericsInference, LiteralsAndLocalsGiveTheTypeArgument)
{
    const hotc::TranslateResult r = translate_text(
        "T Pick<T>(T a, T b) => a;\n"
        "int Use() {\n"
        "    float f = 1.5f;\n"
        "    var s = Pick(\"a\", \"b\");\n"
        "    float g = Pick(f, 2.5f);\n"
        "    double d = Pick(0.5, 1.0);\n"
        "    return Pick(1, 2);\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "Pick_G_int(")) << r.cpp;
    EXPECT_TRUE(has(r, "Pick_G_float(")) << r.cpp;
    EXPECT_TRUE(has(r, "Pick_G_double(")) << r.cpp;
    EXPECT_TRUE(has(r, "Pick_G_std_string(")) << r.cpp;
}

TEST(GenericsInference, InferredAndExplicitCallsShareTheInstantiation)
{
    const hotc::TranslateResult r = translate_text(
        "T Pick<T>(T a, T b) => a;\n"
        "int Use() => Pick<int>(1, 2) + Pick(3, 4);\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const size_t first = r.cpp.find("add_fn(\"Pick_G_int\"");
    ASSERT_NE(first, std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("add_fn(\"Pick_G_", first + 1), std::string::npos) << r.cpp;
}

TEST(GenericsInference, ShapesOfTheParameterType)
{
    const hotc::TranslateResult r = translate_text(
        "class Child { public int hp = 1; }\n"
        "class Bag<T> { public std.vector<T> items = std.vector<T>(); }\n"
        "T First<T>(T[] xs) => xs[0];\n"
        "int Count<T>(Bag<T> b) => (int)b.items.size();\n"
        "T Or<T>(T? x, T y) => x ?? y;\n"
        "T Same<T>(T x) => x;\n"
        "int Use() {\n"
        "    int[] xs = new int[3];\n"
        "    var b = new Bag<Child>();\n"
        "    int? o = null;\n"
        "    var c = Same(new Child());\n"
        "    return First(xs) + Count(b) + Or(o, 4) + Same(c).hp + Same(Same(2));\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "First_G_int(")) << r.cpp;
    EXPECT_TRUE(has(r, "Count_G_Child(")) << r.cpp;
    EXPECT_TRUE(has(r, "Or_G_int(")) << r.cpp;
    EXPECT_TRUE(has(r, "Same_G_Child(")) << r.cpp;
    EXPECT_TRUE(has(r, "Same_G_int(")) << r.cpp;
}

TEST(GenericsInference, FieldsParametersAndCallsInAGeneric)
{
    const hotc::TranslateResult r = translate_text(
        "T Same<T>(T x) => x;\n"
        "T Twice<T>(T x) => Same(x) + Same(x);\n"
        "class Keeper {\n"
        "    public float speed = 1.0f;\n"
        "    public float Get(float k) => Twice(this.speed) + Same(k) + Twice(speed);\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "Twice_G_float(")) << r.cpp;
    EXPECT_TRUE(has(r, "Same_G_float(")) << r.cpp;
}

TEST(GenericsInference, ConflictAsksForTheExplicitForm)
{
    expect_error("T Pick<T>(T a, T b) => a;\nint F() { var s = Pick(1, \"x\"); return 0; }\n",
        "cannot infer 'T' for 'Pick': arguments give 'int' and 'std.string'; write 'Pick<int>(...)'", "t.hot:2:19");
}

TEST(GenericsInference, UnboundParameterAsksForTheExplicitForm)
{
    expect_error("R Make<R, T>(T x) => R();\nint F() => Make(1);\n",
        "cannot infer 'R' for 'Make' from the arguments; write 'Make<..., int>(...)'", "t.hot:2:12");
}

} // namespace
