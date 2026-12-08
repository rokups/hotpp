// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the type "T[]" (a view): one mapper gives hot::span<T> (or std::span<T> for the view type std).
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// The default view type is hot (hot::span), which works with C++17.
hotc::TranslateResult script(
    const std::string& members, const char* std_version = "c++20", const char* view_type = "hot", const std::string& before = "")
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = before + "class Foo {\n" + members + "}\n";
    o.generation = 1;
    o.std_version = std_version;
    o.view_type = view_type;
    return hotc::translate(o);
}

} // namespace

TEST(SpanTranslation, ParameterAndReturn)
{
    const hotc::TranslateResult r =
        script("    public int Sum(Span<int> s) { return 0; }\n    public Span<int> Same(Span<int> s) { return s; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t Sum(hot::span<int32_t> s);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> Same(hot::span<int32_t> s);")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "int32_t[]")) << r.cpp;
}

TEST(SpanTranslation, SpanOfOptionalElements)
{
    const hotc::TranslateResult r = script("    public void F(Span<int?> s) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::span<std::optional<int32_t>> s")) << r.cpp;
}

TEST(SpanTranslation, LocalSpan)
{
    const hotc::TranslateResult r = script("    public void F(Span<int> s) { Span<int> t = s; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> t = s;")) << r.cpp;
}

TEST(SpanTranslation, SpanFieldIsAnError)
{
    const hotc::TranslateResult r = script("    public Span<int> s;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "Span<T> is not valid as a field")) << r.diagnostics;
}

TEST(SpanTranslation, SpanPropertyIsAnError)
{
    const hotc::TranslateResult r = script("    public Span<int> S { get; set; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "Span<T> is not valid as a field")) << r.diagnostics;
}

TEST(SpanTranslation, ForeachAndIndexAndSizeAndEmpty)
{
    const hotc::TranslateResult r = script(
        "    public int F(Span<int> s) {\n"
        "        int t = 0;\n"
        "        foreach (var x in s) { t += x; }\n"
        "        foreach (ref var y in s) { y += 1; }\n"
        "        if (s.empty()) { return 0; }\n"
        "        return t + s[0] + s.size();\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "for (auto __it0 = hot::iter(s); __it0.next();) { auto x = __it0.current();")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "__it1.ref() += 1")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::index(s, 0)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "(s).empty()")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "(s).size()")) << r.cpp;
}

TEST(SpanTranslation, LocalViewOfVectorAndArray)
{
    // The view can write the source, so the local source is not const.
    const hotc::TranslateResult r = script(
        "    public void F() {\n"
        "        std.vector<int> v = [1, 2];\n"
        "        int[2] a;\n"
        "        Span<int> s = v;\n"
        "        Span<int> t = a;\n"
        "        G(v);\n"
        "        G(a);\n"
        "    }\n"
        "    public void G(Span<int> s) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // A view local is a real view value, built from its source one time.
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> s = v;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> t = a;")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const std::vector<int32_t> v")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const std::array<int32_t, 2> a")) << r.cpp;
}

TEST(SpanTranslation, ConstSourceGoesToConstView)
{
    const hotc::TranslateResult r = script(
        "    public int Total(ReadOnlySpan<int> s) { return s.size(); }\n"
        "    public int F(in std.vector<int> v, in int[3] a) { return Total(v) + Total(a); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::span<const int32_t> s")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const std::vector<int32_t>& v")) << r.cpp;
}

TEST(SpanTranslation, ReturnOfLocalVectorIsAnError)
{
    const hotc::TranslateResult r =
        script("    public Span<int> F() { std.vector<int> v = [1, 2]; return v; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "points into the local 'v'")) << r.diagnostics;
}

TEST(SpanTranslation, ReturnOfLocalArrayIsAnError)
{
    const hotc::TranslateResult r = script("    public Span<int> F() { int[2] a; return a; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "points into the local 'a'")) << r.diagnostics;
}

TEST(SpanTranslation, ReturnOfAVarLocalThatOwnsIsAnError)
{
    const hotc::TranslateResult a = script("    public Span<int> F() { var v = std.vector<int>(); return v; }\n");
    EXPECT_FALSE(a.ok);
    EXPECT_TRUE(has(a.diagnostics, "points into the local 'v'")) << a.diagnostics;
    // The type comes from a method that returns a vector, and from the copy of an owning local.
    const hotc::TranslateResult b = script(
        "    public std.vector<int> Make() { std.vector<int> v; return v; }\n"
        "    public Span<int> F() { var v = Make(); return v; }\n"
        "    public Span<int> G() { std.vector<int> a; var w = a; return w; }\n");
    EXPECT_FALSE(b.ok);
    EXPECT_TRUE(has(b.diagnostics, "points into the local 'v'")) << b.diagnostics;
    EXPECT_TRUE(has(b.diagnostics, "points into the local 'w'")) << b.diagnostics;
}

TEST(SpanTranslation, ReturnOfAByValueParameterThatOwnsIsAnError)
{
    const hotc::TranslateResult v = script("    public Span<int> F(std.vector<int> v) { return v; }\n");
    EXPECT_FALSE(v.ok);
    EXPECT_TRUE(has(v.diagnostics, "points into the local 'v'")) << v.diagnostics;
    const hotc::TranslateResult a = script("    public Span<int> F(int[3] a) { return a; }\n");
    EXPECT_FALSE(a.ok);
    EXPECT_TRUE(has(a.diagnostics, "points into the local 'a'")) << a.diagnostics;
}

TEST(SpanTranslation, ReturnOfAReferenceParameterIsValid)
{
    const hotc::TranslateResult r = script(
        "    public Span<int> F(ref std.vector<int> v) { return v; }\n"
        "    public Span<int> G(in std.vector<int> v) { return v; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The owning name of an inner block does not reach a name of the outer scope.
TEST(SpanTranslation, OwningLocalIsScopeAware)
{
    const hotc::TranslateResult ok = script(
        "    public Span<int> F(Span<int> s) { if (s.size() > 0) { std.vector<int> v; v.push_back(1); } Span<int> v = s; return v; }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
    const hotc::TranslateResult shadow = script(
        "    public Span<int> F(Span<int> s) { std.vector<int> v; if (s.size() > 0) { Span<int> v = s; return v; } return s; }\n");
    EXPECT_TRUE(shadow.ok) << shadow.diagnostics;
    const hotc::TranslateResult bad = script(
        "    public Span<int> F(Span<int> s) { if (s.size() > 0) { std.vector<int> v; return v; } return s; }\n");
    EXPECT_FALSE(bad.ok);
}

TEST(SpanTranslation, ReturnOfParameterViewIsValid)
{
    const hotc::TranslateResult r = script(
        "    public Span<int> F(Span<int> s) { Span<int> t = s; return t; }\n"
        "    public std.vector<int> G() { std.vector<int> v = [1]; return v; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(SpanTranslation, ViewWorksWithCxx17)
{
    const hotc::TranslateResult r = script(
        "    public int Sum(Span<int> s) { return s[0]; }\n"
        "    public void F() { std.vector<int> v = [1, 2]; Span<int> t = v; Sum(t); }\n",
        "c++17");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t Sum(hot::span<int32_t> s);")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::span<")) << r.cpp;
}

TEST(SpanTranslation, ViewTypeHotGivesHotSpan)
{
    const hotc::TranslateResult r = script("    public void F(Span<int> s, ReadOnlySpan<int> c) { }\n", "c++20", "hot");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> s")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::span<const int32_t> c")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::span<")) << r.cpp;
}

TEST(SpanTranslation, ViewTypeStdGivesStdSpan)
{
    const hotc::TranslateResult r = script(
        "    public Span<int> F(Span<int> s) { Span<int> t = s; return t; }\n"
        "    public void G(ReadOnlySpan<int> c) { }\n",
        "c++20", "std");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::span<int32_t> F(std::span<int32_t> s);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::span<int32_t> t = s;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::span<const int32_t> c")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::span<")) << r.cpp;
}

// The surface names Span<T> and ReadOnlySpan<T> are the old view "T[]".
TEST(SpanTranslation, SpanTypeGivesTheView)
{
    auto make = [](const std::string& ty)
    {
        return script("    public int Sum(" + ty + " s) { return 0; }\n    public " + ty + " Same(" + ty + " s) { " + ty
            + " t = s; return t; }\n");
    };
    const hotc::TranslateResult span = make("Span<int>");
    ASSERT_TRUE(span.ok) << span.diagnostics;
    EXPECT_TRUE(has(span.cpp, "hot::span<int32_t> Same(hot::span<int32_t> s);")) << span.cpp;
}

TEST(SpanTranslation, ReadOnlySpanIsAViewOfConstElements)
{
    const hotc::TranslateResult a = script("    public void F(ReadOnlySpan<int> c, Span<std.vector<int>> v) { }\n");
    const hotc::TranslateResult b = script("    public void F(ReadOnlySpan<int> c, Span<std.vector<int>> v) { }\n");
    ASSERT_TRUE(a.ok) << a.diagnostics;
    EXPECT_EQ(a.cpp, b.cpp);
    EXPECT_TRUE(has(a.cpp, "hot::span<const int32_t> c")) << a.cpp;
}

TEST(SpanTranslation, SpanWithViewTypeStd)
{
    const hotc::TranslateResult r = script(
        "    public Span<int> F(Span<int> s) { Span<int> t = s; return t; }\n"
        "    public void G(ReadOnlySpan<int> c) { }\n",
        "c++20", "std");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::span<int32_t> F(std::span<int32_t> s);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::span<const int32_t> c")) << r.cpp;
}

TEST(SpanTranslation, SpanFieldAndElementsAreErrors)
{
    for (const char* member : {"    public Span<int> s;\n", "    public ReadOnlySpan<int> s;\n",
             "    public void F(std.vector<Span<int>> v) { }\n", "    public void F() { std.vector<Span<int>> v; }\n",
             "    public void F(Span<int>[3] a) { }\n"})
    {
        const hotc::TranslateResult r = script(member);
        EXPECT_FALSE(r.ok) << member;
        EXPECT_TRUE(has(r.diagnostics, "Span<T> is not valid as a field, a container element or an array element"))
            << member << r.diagnostics;
    }
}

TEST(SpanTranslation, ViewTypeStdNeedsCxx20)
{
    const hotc::TranslateResult r = script("    public void F(Span<int> s) { }\n", "c++17", "std");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "needs C++20")) << r.diagnostics;
}

TEST(SpanTranslation, UnknownViewTypeIsAnError)
{
    const hotc::TranslateResult r = script("    public void F(Span<int> s) { }\n", "c++20", "span");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "view type")) << r.diagnostics;
}

// A view that is last used before the shape change of its source is valid.
TEST(SpanTranslation, ViewUsedBeforeShapeChangeIsValid)
{
    const hotc::TranslateResult r = script(
        "    public std.vector<int> xs;\n"
        "    public int F() {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        int first = s[0];\n"
        "        v.push_back(first);\n"
        "        return first;\n"
        "    }\n"
        "    public int G() {\n"
        "        Span<int> s = this.xs;\n"
        "        int n = s.size();\n"
        "        this.xs.clear();\n"
        "        return n;\n"
        "    }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A view of a named owner is a path: it cannot take a new value.
TEST(SpanTranslation, ViewOfANamedOwnerCannotTakeANewValue)
{
    const hotc::TranslateResult r = script(
        "    public int F() {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        v.push_back(4);\n"
        "        s = v;\n"
        "        Span<int> t = v;\n"
        "        return s[0] + t[0];\n"
        "    }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the view 's' of a named owner cannot take a new value")) << r.diagnostics;
}

TEST(SpanTranslation, ViewOfAnotherContainerSurvivesTheShapeChange)
{
    const hotc::TranslateResult r = script(
        "    public int F() {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        std.vector<int> w = [4];\n"
        "        Span<int> s = v;\n"
        "        w.push_back(5);\n"
        "        return s[0];\n"
        "    }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// "foreach" walks a "T[N]", a "T[]" and a span with the run-time guard. Each "a[i]" has the bounds test.
TEST(SpanTranslation, ForeachAndIndexOnEachArrayForm)
{
    const hotc::TranslateResult r = script(
        "    public int[4] a;\n"
        "    public int[] v = new int[3];\n"
        "    public int F(int i) {\n"
        "        Span<int> s = this.v;\n"
        "        int sum = this.a[i] + this.v[i] + s[i];\n"
        "        foreach (var x in this.a) { sum += x; }\n"
        "        foreach (var x in this.v) { sum += x; }\n"
        "        foreach (var x in s) { sum += x; }\n"
        "        return sum;\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::index(__st->a, i) + hot::index(__st->v, i) + hot::index(s, i)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::iter(__st->a)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::iter(__st->v)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::iter(s)")) << r.cpp;
}

// A view local is a borrow (design 05): a use after a shape change of its source is stale.
TEST(SpanTranslation, ViewAfterAShapeChangeIsStale)
{
    const hotc::TranslateResult r = script(
        "    public std.vector<int> xs;\n"
        "    public int F(bool b) {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        if (b) { v.clear(); }\n"
        "        return s[0];\n"
        "    }\n"
        "    public int G() {\n"
        "        Span<int> s = this.xs;\n"
        "        this.xs.resize(10);\n"
        "        return s[0];\n"
        "    }\n"
        "    public int H(std.string t) {\n"
        "        std.string_view w = t;\n"
        "        t = \"x\";\n"
        "        return w.size();\n"
        "    }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'s' is stale: 'v.clear()' at line")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "'s' is stale: 'this.xs.resize()' at line")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "Copy the value with 'var', or move the use before the call")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "'w' is stale: assignment to 't' at line")) << r.diagnostics;
}

// A view of a "T[N]" is stable: its size cannot change. A view through a handle pins the handle.
TEST(SpanTranslation, ViewOfAFixedArrayIsStableAndAViewThroughAHandleIsPinned)
{
    const hotc::TranslateResult r = script(
        "    public int[4] arr;\n"
        "    public Holder h = new Holder();\n"
        "    public int F() {\n"
        "        int[3] a;\n"
        "        Span<int> s = this.arr;\n"
        "        Span<int> t = a;\n"
        "        this.arr.fill(1);\n"
        "        a.fill(2);\n"
        "        return s[0] + t[0];\n"
        "    }\n"
        "    public int G() {\n"
        "        Span<int> s = this.h.xs;\n"
        "        return s[0];\n"
        "    }\n",
        "c++20", "hot", "class Holder { public std.vector<int> xs; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "s__pin")) << r.cpp;
}

TEST(SpanTranslation, ViewReturnedFromARefParameterOrAViewParameterIsValid)
{
    const hotc::TranslateResult r = script(
        "    public Span<int> F(ref std.vector<int> v) { Span<int> s = v; return s; }\n"
        "    public Span<int> G(Span<int> p) { Span<int> s = p; return s; }\n"
        "    public std.string_view H(std.string_view p) { return p; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(SpanTranslation, StringViewFieldWithALiteralIsValid)
{
    const hotc::TranslateResult r = script("    public std.string_view Name = \"literal\";\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
    const hotc::TranslateResult bad = script("    public std.string_view name;\n");
    EXPECT_FALSE(bad.ok);
    EXPECT_TRUE(has(bad.diagnostics, "cannot be stored in a field")) << bad.diagnostics;
}

// A native function may keep a view or a ref. The checker cannot see it, so it accepts the call.
TEST(SpanTranslation, ViewOrRefLocalFromARefParameterIsValid)
{
    const hotc::TranslateResult r = script(
        "    public int F(ref int r) { ref var q = r; return q; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The statement reads its own operands before the change takes effect.
TEST(SpanTranslation, ViewReadInTheStatementThatChangesTheSourceIsValid)
{
    const hotc::TranslateResult r = script(
        "    public int F() {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        v.push_back(s[0]);\n"
        "        return v.size();\n"
        "    }\n"
        "    public std.string G() {\n"
        "        std.string t = \"abc\";\n"
        "        std.string_view w = t;\n"
        "        t = std.string(w.substr(1));\n"
        "        return t;\n"
        "    }\n"
        "    public std.string H() {\n"
        "        std.string t = \"abc\";\n"
        "        std.string_view w = t;\n"
        "        t += w;\n"
        "        return t;\n"
        "    }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The use in the changing statement is valid. A later use is stale.
TEST(SpanTranslation, ViewUsedAfterTheStatementThatChangesTheSourceIsStale)
{
    const hotc::TranslateResult r = script(
        "    public int F() {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        v.push_back(s[0]);\n"
        "        return s[1];\n"
        "    }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "t.hot:6:16: error: 's' is stale: 'v.push_back()' at line 5")) << r.diagnostics;
}

// A block that ends with a jump never reaches the code after it.
TEST(SpanTranslation, ChangeInABlockThatEndsWithAJumpKeepsTheViewValid)
{
    const hotc::TranslateResult r = script(
        "    public int F(bool c) {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        if (c) { v.push_back(1); return 0; }\n"
        "        return s[0];\n"
        "    }\n"
        "    public int G() {\n"
        "        std.vector<int> v = [1, 2, 3];\n"
        "        Span<int> s = v;\n"
        "        int n = 0;\n"
        "        for (int i = 0; i < 3; i++) {\n"
        "            if (i == 1) { v.clear(); break; }\n"
        "            n += s[i];\n"
        "        }\n"
        "        return n;\n"
        "    }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(SpanTranslation, ViewInAFunctionTypeOfAFieldIsNotStorage)
{
    const hotc::TranslateResult r = script("    public std.function<void(Span<int>)> OnData;\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
    const hotc::TranslateResult bad = script("    public std.vector<std.string_view> Names;\n");
    EXPECT_FALSE(bad.ok);
}

// G22: a view "T[]" as the argument of a native parameter of a span type. The argument is
// "hot::span_as(v)": it converts to eastl::span<T>, std::span<T> and span<const T>.
TEST(SpanTranslation, ViewToNativeSpanParameter)
{
    translator_test::TempDir dir;
    translator_test::write_file(dir.path() / "w.h",
        "#include <cstddef>\n#include <span>\n"
        "namespace eastl { template <class T> class span { public: span() {}\n"
        "    span(T* p, std::size_t n) : p_(p), n_(n) {} T* p_ = nullptr; std::size_t n_ = 0; }; }\n"
        "inline int SumE(eastl::span<int> s) { return 0; }\n"
        "inline int SumS(std::span<int> s) { return 0; }\n"
        "inline int SumC(std::span<const int> s) { return 0; }\n"
        "inline int SumR(const eastl::span<const int>& s) { return 0; }\n");
    hotc::TranslateOptions o = translator_test::temp_options(dir,
        "using \"w.h\";\n"
        "int F(Span<int> v) { return SumE(v) + SumS(v) + SumC(v) + SumR(v); }\n");
    o.std_version = "c++20";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "SumE(hot::span_as(v))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "SumS(hot::span_as(v))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "SumC(hot::span_as(v))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "SumR(hot::span_as(v))")) << r.cpp;
}

// A view local is a borrow: a lambda cannot capture it (design 06, "No escape").
TEST(SpanTranslation, LambdaCannotCaptureAView)
{
    const hotc::TranslateResult r = script(
        "    public int[] xs = new int[3];\n    public Action cb;\n    public std.string name;\n"
        "    public void F() { Span<int> s = this.xs; this.cb = () => Print(s[0]); }\n"
        "    public void G() { std.string_view v = this.name; this.cb = () => Print(v); }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the lambda captures the view 's'")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "the lambda captures the view 'v'")) << r.diagnostics;
}

// A view of a temporary value ends with the statement.
TEST(SpanTranslation, ViewOfATemporaryIsAnError)
{
    const char* cases[] = {
        "ReadOnlySpan<int> s = MakeList(); return s[0];",
        "std.string_view v = MakeString(); return (int)v.size();",
        "ReadOnlySpan<int> s = Get().xs; return s[0];",
    };
    for (const char* body : cases)
    {
        const hotc::TranslateResult r = script(
            "    public int[] xs = new int[3];\n    public std.string name;\n"
            "    public int[] MakeList() { return new int[2]; }\n    public std.string MakeString() { return name; }\n"
            "    public Foo Get() { return this; }\n"
            "    public int F() { " + std::string(body) + " }\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "binds to a temporary value")) << body << "\n" << r.diagnostics;
    }
    const hotc::TranslateResult ok = script(
        "    public int[] xs = new int[3];\n    public Span<int> View() { return this.xs; }\n"
        "    public int F() { Span<int> s = View(); return s[0]; }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

// An async method cannot take a view: the task outlives the elements of the caller.
TEST(SpanTranslation, AsyncViewParameterAndAwait)
{
    const hotc::TranslateResult p = script(
        "    public async int F(Span<int> s) { return s[0]; }\n    public async int G(std.string_view v) { return 0; }\n");
    EXPECT_FALSE(p.ok);
    EXPECT_TRUE(has(p.diagnostics, "cannot take the view parameter 's'")) << p.diagnostics;
    EXPECT_TRUE(has(p.diagnostics, "cannot take the view parameter 'v'")) << p.diagnostics;
    const hotc::TranslateResult a = script(
        "    public int[] xs = new int[3];\n    public async int H() { return 1; }\n"
        "    public async int F() { Span<int> s = this.xs; int n = await H(); return s[0] + n; }\n");
    EXPECT_FALSE(a.ok);
    EXPECT_TRUE(has(a.diagnostics, "the view 's' is live across 'await'")) << a.diagnostics;
    EXPECT_FALSE(has(a.diagnostics, "put the ref")) << a.diagnostics;
}
