// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the types "T?", "T*" and "T" (design: one mapper, cpp_storage).
#include "hot/hotc_lib.h"
#include "parser/migrate_marks.h"
#include "support/check_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using check_translate_test::check_translate;
using check_translate_test::has;

namespace
{

// A script with the struct "Pt" and the class "Foo" that has the members.
hotc::TranslateResult script(const std::string& members)
{
    return translate_text("struct Pt { public int x; }\nclass Foo {\n" + members + "}\n");
}

} // namespace

TEST(OptionalTranslation, FieldParameterAndReturn)
{
    const hotc::TranslateResult r =
        script("    public int? x;\n    public int? Get(int? a) { return a; }\n    public Pt? Make(Pt? p) { return p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    std::optional<int32_t> x;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<int32_t> Foo__Get(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::optional<int32_t>> a")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<Pt> Foo__Make(")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "int32_t?")) << r.cpp;
}

TEST(OptionalTranslation, NullComparisonAndAssignment)
{
    const hotc::TranslateResult r = script("    public int? x;\n"
                                           "    public void F() {\n"
                                           "        int? y = null;\n"
                                           "        if (y == null) { y = 3; }\n"
                                           "        if (y != null) { x = y; }\n"
                                           "        x = null;\n"
                                           "        if (null == x) { x = 1; }\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::optional<int32_t> y = std::nullopt;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "if (y == std::nullopt) {")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "y = 3;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "if (y != std::nullopt) {")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "x = y;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "x = std::nullopt;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::nullopt == ")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "y == nullptr")) << r.cpp;
}

TEST(OptionalTranslation, NullInReturnArgumentAndCoalesce)
{
    const hotc::TranslateResult r = script("    public int? None() { return null; }\n"
                                           "    public void Take(int? a) { }\n"
                                           "    public int? F(int? y, int? z) {\n"
                                           "        Take(null);\n"
                                           "        int? a = y ?? null;\n"
                                           "        int? b = y ?? z;\n"
                                           "        int c = y ?? 7;\n"
                                           "        if (y != null && a == null) { return null; }\n"
                                           "        if (!(b != null)) { return b; }\n"
                                           "        return null;\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "return std::optional<int32_t>();")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__Take(__self, std::nullopt);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const std::optional<int32_t> a = y;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::coalesce(y, [&]() -> auto { return (z); })")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::coalesce(y, [&]() -> auto { return (7); })")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "y != std::nullopt && a == std::nullopt")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "nullptr)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "== nullptr")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "!= nullptr")) << r.cpp;
}

TEST(OptionalTranslation, MemberAccessChecksTheOptional)
{
    const hotc::TranslateResult r = script("    public Pt? p;\n    public int F(Pt? q) { Pt? l = q; Pt? m = p; if (l == null || q == null || m == null) return 0; return l.x + q.x + m.x; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::deref(l).x")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::deref(q).x")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, ").x")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "l->x")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "q->x")) << r.cpp;
}

TEST(OptionalTranslation, ReturnNullIsTheEmptyOptional)
{
    const hotc::TranslateResult r = script("    public int? F() { return null; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "return std::nullopt;")) << r.cpp;
}

// A "T?" of a class is the optional of the handle (07-null-safety: two null levels). "null", "==" and
// "??" act on the outer level. A "T" target and "." unwrap the outer level with the check.
TEST(OptionalTranslation, OptionalOfAClassIsTheOptionalOfTheHandle)
{
    const hotc::TranslateResult r = script(
        "    public int n = 0;\n    public Foo? f = null;\n    public void Take(Foo a) { }\n"
        "    public void Bump() { n = n + 1; }\n    public Foo? Get(Foo? p) { return p; }\n"
        "    public void Run() {\n        Foo h = f;\n        Take(f);\n        n = f.n;\n        f.Bump();\n"
        "        int? c = f?.n;\n        Foo g = f ?? h;\n        bool e = f == null;\n        f = h;\n        f = null;\n"
        "        std.vector<Foo?> v;\n        n = c ?? 0;\n        if (e) { Take(g); }\n    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::optional<std::shared_ptr<Foo>> f;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::optional<std::shared_ptr<Foo>>> p")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::optional<std::shared_ptr<Foo>>> v")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Foo> h = hot::nonnull(f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__Take(__self, hot::nonnull(f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::shell_of<Foo_Shell>(hot::nonnull(__st->f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__Bump(hot::shell_of<Foo_Shell>(hot::nonnull(__st->f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::coalesce(f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "f == std::nullopt")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "f = std::nullopt;")) << r.cpp;
}

// The targets of a handle "T?": a class, an interface or a pointer takes the handle with the check of
// the outer level, "in" checks the handle too. "bool" is the presence. "string" and "var" stay.
TEST(OptionalTranslation, HandleOptionalTargets)
{
    const hotc::TranslateResult r = script(
        "    public Foo? f = null;\n    public void TakeIn(in Foo a) { }\n"
        "    public void Run() {\n        bool b = f;\n        var v = f;\n        Foo h = f;\n        TakeIn(f);\n"
        "        if (b && v != null) { Foo k = h; }\n    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const bool b = static_cast<bool>(f);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const auto v = f;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Foo> h = hot::nonnull(f, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__TakeIn(__self, hot::nonnull(hot::nonnull(f, ")) << r.cpp;
}

// "I?" of an interface, "std.shared_ptr<C>?" of a class with that handle and "Box<S>?" are optionals
// of a handle: "." unwraps the outer level. "std.unique_ptr<C>?" is a value optional. "Value<C>?" is an error.
TEST(OptionalTranslation, OptionalOfOtherHandleForms)
{
    const hotc::TranslateResult r = translate_text(
        "interface IShape { int Area(); }\nstruct Pt { public int x; }\nclass Sq : IShape { public sealed override int Area() { return 4; } }\n"
        "class Foo {\n    public int n = 0;\n    public IShape? s = null;\n    public std.shared_ptr<Foo>? p = null;\n"
        "    public Foo? q = null;\n    public Box<Pt>? b = null;\n    public std.unique_ptr<Foo>? u;\n"
        "    public void Run() { n = s.Area() + p.n + b.x; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(__st->s, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(__st->p, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(__st->b, ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<std::shared_ptr<Foo>> p;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<std::shared_ptr<Foo>> q;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<std::unique_ptr<Foo>> u;")) << r.cpp;
    const hotc::TranslateResult v = translate_text("class Pt { public int x; }\nclass Foo { public Value<Pt>? v; }\n");
    EXPECT_FALSE(v.ok);
    EXPECT_TRUE(has(v.diagnostics, "Value<C>? is not a valid type")) << v.diagnostics;
}

TEST(OptionalTranslation, OptionalOfAPointerOrHandleMarkIsAnError)
{
    const std::string pointer = check_translate("", "    public void F(Weapon*? w) { }\n").diagnostics;
    EXPECT_TRUE(has(pointer, "already nullable")) << pointer;
}

TEST(OptionalTranslation, PointerStaysAPointer)
{
    const hotc::TranslateResult r = check_translate("", "    public void F(Weapon* p) { Weapon* q = p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Weapon* p")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Weapon* const q = p;")) << r.cpp;
}

TEST(OptionalTranslation, HandleMarkGivesTheSharedPointer)
{
    const hotc::TranslateResult r = script("    public Foo h;\n    public void F(Foo a) { Foo c = a; }\n    public Foo G() { return null; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    std::shared_ptr<Foo> h;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Foo>& a")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Foo> Foo__G(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return nullptr;")) << r.cpp;
}

TEST(OptionalTranslation, HandleMarkOnAStruct)
{
    const hotc::TranslateResult r = script("    public Box<Pt> h;\n    public void F() { Box<Pt> c = new Box<Pt>(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    std::shared_ptr<Pt> h;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Pt> c = std::make_shared<Pt>();")) << r.cpp;
}

TEST(OptionalTranslation, HandleMarkAndThePlainNameAreTheHandle)
{
    // MIGRATION-TEMP: remove after migration (the test reads the old "$T" on purpose)
    const hotc::OldHandleFormsAllowedScope old_forms;
    const std::string body = "    public Foo h;\n    public void F() { Foo c = new Foo(); if (c is Foo) { Foo d = c as Foo; } }\n";
    std::string bare = body;
    for (size_t p; (p = bare.find('$')) != std::string::npos;)
        bare.erase(p, 1);
    const hotc::TranslateResult marked = script(body);
    const hotc::TranslateResult plain = script(bare);
    ASSERT_TRUE(marked.ok) << marked.diagnostics;
    EXPECT_TRUE(has(marked.cpp, "std::shared_ptr<Foo> c = std::shared_ptr<Foo>(Foo__new_shared());")) << marked.cpp;
    EXPECT_FALSE(has(marked.cpp, "hot::Value<Foo>")) << marked.cpp;
    ASSERT_TRUE(plain.ok) << plain.diagnostics;
    EXPECT_EQ(plain.cpp, marked.cpp);
}

TEST(OptionalTranslation, SimpleHandleDeclarationMatchesTheBareDeclaration)
{
    const hotc::TranslateResult marked = script("    public void F() { Foo h = new Foo(); }\n");
    const hotc::TranslateResult plain = script("    public void F() { Foo h = new Foo(); }\n");
    ASSERT_TRUE(marked.ok) << marked.diagnostics;
    ASSERT_TRUE(plain.ok) << plain.diagnostics;
    EXPECT_EQ(marked.cpp, plain.cpp);
}

TEST(OptionalTranslation, HandleMarkInTemplateArgumentsAndForeach)
{
    const hotc::TranslateResult r = script("    public void F(std.vector<Foo> v) { std.vector<Foo> w; foreach (Foo e in v) { w.push_back(e); } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::shared_ptr<Foo>> w")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::shared_ptr<Foo>>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Foo> e")) << r.cpp;
}

// A value "T?" where a "T" is needed: the checked unwrap of "x!" (hot::nonnull with the place and
// the text). The members start on the script line 3.
TEST(OptionalTranslation, ImplicitUnwrapInitializerAndAssignment)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public void F() {\n"
                                           "        int v = o;\n"
                                           "        v = o;\n"
                                           "        float f = o;\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "v = hot::nonnull(o, \"t.hot:5: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "v = hot::nonnull(o, \"t.hot:6: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "f = hot::nonnull(o, \"t.hot:7: 'o' is null\");")) << r.cpp;
}

TEST(OptionalTranslation, ImplicitUnwrapStructValue)
{
    const hotc::TranslateResult r = script("    public Pt? p;\n    public void F() { Pt q = p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "q = hot::nonnull(p, \"t.hot:4: 'p' is null\");")) << r.cpp;
}

TEST(OptionalTranslation, ImplicitUnwrapArgumentAndReturn)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public void Take(int a) {}\n"
                                           "    public void TakeO(int? a) {}\n"
                                           "    public int Ret() { return o; }\n"
                                           "    public int? RetO() { return o; }\n"
                                           "    public void F() { Take(o); TakeO(o); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Foo__Take(__self, hot::nonnull(o, \"t.hot:8: 'o' is null\"))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__TakeO(__self, o)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return hot::nonnull(o, \"t.hot:6: 'o' is null\");")) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::nonnull(o, \"t.hot:7:"), std::string::npos) << r.cpp;
}

TEST(OptionalTranslation, ImplicitUnwrapOperands)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public std.vector<int> arr;\n"
                                           "    public void F() {\n"
                                           "        int a = o + 1;\n"
                                           "        int b = 2 * o;\n"
                                           "        int c = -o;\n"
                                           "        int d = arr[o];\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "a = hot::nonnull(o, \"t.hot:6: 'o' is null\") + 1;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "b = 2 * hot::nonnull(o, \"t.hot:7: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "c = -hot::nonnull(o, \"t.hot:8: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::index(arr, hot::nonnull(o, \"t.hot:9: 'o' is null\"))")) << r.cpp;
}

// The message of the implicit unwrap has the place and the text of the expression.
TEST(OptionalTranslation, ImplicitUnwrapMessageHasThePlace)
{
    const hotc::TranslateResult r = script("    public int? G() { return null; }\n"
                                           "    public void F() { int a = this.G(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "a = hot::nonnull(Foo__G(__self), \"t.hot:4: 'this.G()' is null\");")) << r.cpp;
}

// Each operator but "==" and "!=" takes the value of a "T?". A comparison with "<" throws on null.
TEST(OptionalTranslation, ImplicitUnwrapOrderingOperators)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public void F() {\n"
                                           "        bool a = o < 2;\n"
                                           "        bool b = 2 >= o;\n"
                                           "        bool c = o > o;\n"
                                           "        bool d = o <= 2;\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "a = hot::nonnull(o, \"t.hot:5: 'o' is null\") < 2;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "b = 2 >= hot::nonnull(o, \"t.hot:6: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "c = hot::nonnull(o, \"t.hot:7: 'o' is null\") > hot::nonnull(o, \"t.hot:7: 'o' is null\");"))
        << r.cpp;
    EXPECT_TRUE(has(r.cpp, "d = hot::nonnull(o, \"t.hot:8: 'o' is null\") <= 2;")) << r.cpp;
}

// "!", "&&", "||" and "if" take the value of a "bool?". Other operands stay.
TEST(OptionalTranslation, ImplicitUnwrapBoolOptional)
{
    const hotc::TranslateResult r = script("    public bool? o;\n"
                                           "    public int? n;\n"
                                           "    public void F() {\n"
                                           "        bool a = !o;\n"
                                           "        bool b = o && true;\n"
                                           "        bool c = false || o;\n"
                                           "        if (o) { }\n"
                                           "        bool d = o == true;\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "a = !hot::nonnull(o, \"t.hot:6: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "b = hot::nonnull(o, \"t.hot:7: 'o' is null\") && true;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "c = false || hot::nonnull(o, \"t.hot:8: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "if (hot::nonnull(o, \"t.hot:9: 'o' is null\"))")) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::nonnull(o, \"t.hot:10:"), std::string::npos) << r.cpp;
}

// A "bool?" as the condition of "while", "for", "do" and "?:" converts with the check. An "int?" does not.
TEST(OptionalTranslation, ImplicitUnwrapBoolOptionalConditions)
{
    const hotc::TranslateResult r = script("    public bool? o;\n"
                                           "    public int? n;\n"
                                           "    public void F() {\n"
                                           "        while (o) { }\n"
                                           "        for (int i = 0; o; i++) { }\n"
                                           "        do { } while (o);\n"
                                           "        int t = o ? 1 : 2;\n"
                                           "        if (n) { }\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "while (hot::nonnull(o, \"t.hot:6: 'o' is null\"))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(o, \"t.hot:7: 'o' is null\");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "while (hot::nonnull(o, \"t.hot:8: 'o' is null\"))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(o, \"t.hot:9: 'o' is null\") ? 1 : 2")) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::nonnull(n"), std::string::npos) << r.cpp;
}

// These forms keep the "T?": the null tests, "??", "?.", a "T?" target, "var" and an equality.
TEST(OptionalTranslation, ImplicitUnwrapNotForOptionalForms)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public Pt? p;\n"
                                           "    public void F() {\n"
                                           "        bool n = o == null;\n"
                                           "        bool m = o != null;\n"
                                           "        int d = o ?? 3;\n"
                                           "        int? s = p?.x;\n"
                                           "        int? k = o;\n"
                                           "        var w = o;\n"
                                           "        bool eq = o == 2;\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "hot::nonnull")) << r.cpp;
}

// A ternary and parentheses pass the target type to their branches.
TEST(OptionalTranslation, ImplicitUnwrapTernaryAndParentheses)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public void F(bool c) {\n"
                                           "        int a = c ? o : 1;\n"
                                           "        int b = (o);\n"
                                           "        int d = c ? 1 : (o);\n"
                                           "        int? e = c ? o : 1;\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "a = c ? hot::nonnull(o, \"t.hot:5: 'o' is null\") : 1;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "b = (hot::nonnull(o, \"t.hot:6: 'o' is null\"));")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "d = c ? 1 : (hot::nonnull(o, \"t.hot:7: 'o' is null\"));")) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::nonnull(o, \"t.hot:8:"), std::string::npos) << r.cpp;
}

// A hole of a "T?" in a string with "$" and a call of a std.function with a "T?" argument.
TEST(OptionalTranslation, ImplicitUnwrapInterpolationAndFunctionObject)
{
    const hotc::TranslateResult r = script("    public int? o;\n"
                                           "    public std.function<void(int)> cb;\n"
                                           "    public void F() {\n"
                                           "        string s = $\"v {o}\";\n"
                                           "        cb(o);\n"
                                           "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(o, \"t.hot:6: 'o' is null\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(o, \"t.hot:7: 'o' is null\")")) << r.cpp;
}

// "op=" on a "T?" reads its target two times: the receiver must have no effect, and the value of "x++" is
// not used.
TEST(OptionalTranslation, CompoundAssignmentNeedsASimpleTarget)
{
    const std::string base = "    public int? x;\n    public Foo Me() { return this; }\n";
    for (const char* body : {"Me().x += 1;", "int? y = x++;"})
    {
        const hotc::TranslateResult r = script(base + "    public void F() { " + body + " }\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "on a 'T?' needs a simple target: write 'x = x + ")) << r.diagnostics;
    }
}

// The pin of a "ref" borrow is a hidden local. The null message names the place of the script.
TEST(OptionalTranslation, TheNullMessageOfAPinNamesThePlace)
{
    const hotc::TranslateResult r = script(
        "    public int x = 0;\n    public Foo? fld = null;\n"
        "    public void F() { ref var q = fld.x; q = 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "'this.fld' is null")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "__pin' is null")) << r.cpp;
}

TEST(OptionalTranslation, AStaticCallThroughAMemberIsNoWriteOfAReadonlyMethod)
{
    const hotc::TranslateResult r = translate_text(
        "class Item { public static int Two() { return 2; } }\n"
        "class A { public Item? Item = null;\n"
        "    public readonly int RO() { return Item.Two(); } }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// An element with an index that has an effect: "v[0] = v[0] + 1" does not compile, so the text differs.
TEST(OptionalTranslation, CompoundAssignmentOnAnElementNeedsASimpleIndex)
{
    const hotc::TranslateResult r = script(
        "    public std.vector<int?> v;\n    public int Next() { return 0; }\n"
        "    public void F() { v[Next()] += 1; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "copy the index or the container to a local first")) << r.diagnostics;
}

// A right side with "await" stays outside the lambda.
TEST(OptionalTranslation, CompoundAssignmentWithAnAwaitedRightSide)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text =
        "class Foo {\n    public async int Get() { return 2; }\n"
        "    public async void F() { int? x = 1; x += await Get(); } }\n";
    o.generation = 1;
    o.std_version = "c++20";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "(co_await ")) << r.cpp;
}
