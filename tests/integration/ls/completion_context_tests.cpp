// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests of classify() (M5 step 16). Each case is a text with the marker "|" for the cursor.
#include "completion_context.h"

#include <gtest/gtest.h>

#include <string>

using hot::ls::classify;
using hot::ls::CompletionContext;
using K = CompletionContext::Kind;

namespace
{

struct Case
{
    const char* text;
    K kind;
};

K run(const std::string& marked)
{
    const auto bar = marked.find('|');
    std::string text = marked.substr(0, bar) + marked.substr(bar + 1);
    return classify(text, bar).kind;
}

const Case kCases[] = {
    // Base lists
    {"class X : |", K::Base},
    {"class X : A, |", K::Base},
    {"class X : Ba|", K::Base},
    {"class X<T> : |", K::Base},
    {"struct S : |", K::Base},
    {"public class X : A, B, |", K::Base},
    {"class X : A<B, |", K::Type},
    {"class X : A { public int y; }\nclass Z : |", K::Base},
    // Attributes
    {"[Refl|", K::Attribute},
    {"[|", K::Attribute},
    {"class X { void f() { var t = typeof(|", K::Type},
    {"class X { void f() { var t = typeof(Fo|", K::Type},
    {"[Attr(|", K::AttributeArg},
    {"[Attr(1, |", K::AttributeArg},
    {"[A(1), Re|", K::Attribute},
    {"class X {\n  public [Ser|", K::Attribute},
    {"class X { public int a; public [Attr(|", K::AttributeArg},
    {"[A] class X : |", K::Base},
    // using
    {"using |", K::Using},
    {"using \"|", K::Using},
    {"using \"Bench|", K::Using},
    {"using Urho3D.|", K::Using},
    {"using X = |", K::Type},
    {"using X = Li|", K::Type},
    // override
    {"class X : B { public override |", K::Override},
    {"class X : B { public override Ru|", K::Override},
    {"class X : B { public override |", K::Override},
    // enum
    {"enum E { |", K::EnumBody},
    {"enum E { A, |", K::EnumBody},
    {"enum E { A = 1, B|", K::EnumBody},
    {"enum E { A = |", K::Expr},
    {"enum E : |", K::Type},
    // type positions
    {"class X { public void F() { var a = (Nod|", K::Type},
    {"class X { public void F() { var a = b as |", K::Type},
    {"class X { public void F() { var a = new |", K::Type},
    {"class X { public void F() { try { } catch (|", K::Type},
    {"class X { public void F() { try { } catch (Ex|", K::Type},
    {"class X { public void F() { var a = $|", K::Type},
    {"class X { public void F() { var a = $Nod|", K::Type},
    {"class X { public void F() { if (a is |", K::Type},
    {"class X { public |", K::Type},
    {"class X { public pub|", K::Type},
    {"class X { public static |", K::Type},
    {"class X { public int a; public |", K::Type},
    {"class X { public void F(|", K::Type},
    {"class X { public void F(int a, |", K::Type},
    {"class X { public void F(int a, Nod|", K::Type},
    {"class X { public void F(ref |", K::Type},
    {"class X { public void F() { ref |", K::Type},
    {"class X { public void F() { out |", K::Type},
    {"class X { public void F() { out var x = |", K::Expr},
    {"class X { public void F() { foreach (out |", K::Type},
    {"class X { public void F() { foreach (ref |", K::Type},
    {"class X { public List<|", K::Type},
    {"class X { public Dictionary<string, |", K::Type},
    {"class X { public void F() { List<|", K::Type},
    {"class X { public void F() { var a = new List<|", K::Type},
    {"|", K::Type},
    {"class A { } |", K::Type},
    {"namespace N { |", K::Type},
    {"class X { public void F() { for (|", K::Type},
    // expressions
    {"class X { public static const int X = Rin|;", K::Expr},
    {"class X { public int a = |", K::Expr},
    {"class X { public void F() { |", K::Expr},
    {"class X { public void F() { a = |", K::Expr},
    {"class X { public void F() { Node n = Ge|", K::Expr},
    {"class X { public void F() { return |", K::Expr},
    {"class X { public void F() { foo(|", K::Expr},
    {"class X { public void F() { foo(a, |", K::Expr},
    {"class X { public void F() { if (|", K::Expr},
    {"class X { public void F() { if (a < |", K::Expr},
    {"class X { public void F() { for (int i = 0; i < |", K::Expr},
    {"class X { public void F() { a[|", K::Expr},
    {"class X { public void F() { a = b + |", K::Expr},
    {"class X { public void F() { while (x) |", K::Expr},
    {"class X { public void F(int a = |", K::Expr},
    {"class X { public void F() { new Foo(|", K::Expr},
    {"class X { public void F() { int i = 0; if (i < 3) { |", K::Expr},
    // members
    {"class X { public void F() { a.|", K::Member},
    {"class X { public void F() { a.Fo|", K::Member},
    {"class X { public void F() { Urho3D::|", K::Member},
    {"class X { public void F() { p->Na|", K::Member},
    {"class X { public void F() { a.\n    |", K::Member},
    {"class X { public Urho3D::|", K::Member},
    // comments, strings and chars
    {"// hello |", K::None},
    {"class X { // note |", K::None},
    {"/* a |", K::None},
    {"class X { public /* a \n b |", K::None},
    {"class X { public void F() { var s = \"ab|", K::None},
    {"class X { public void F() { var s = \"a\\\"b|", K::None},
    {"class X { public void F() { var c = 'x|", K::None},
    {"class X { public void F() { var c = '\\'|", K::None},
    // code after comments, strings and chars
    {"// a\nclass X : |", K::Base},
    {"/* a */ class X : |", K::Base},
    {"class X { public void F() { var s = \"{ ( [\"; |", K::Expr},
    {"class X { public void F() { var c = '{'; var d = '\"'; |", K::Expr},
    {"class X { public void F() { var s = \"a\\\" { \"; a.|", K::Member},
    {"// class X : \nclass Y { public |", K::Type},
    {"class X { /* } */ public |", K::Type},
    // names are None
    {"class |", K::None},
    {"class X |", K::None},
    {"class X { public int |", K::None},
    {"class X { public int fo|", K::None},
    {"class X { public void F() { Node |", K::None},
    // brackets and angles
    {"class X { public void F() { foo(a, b); } public int |", K::None},
    {"class X { public void F() { if (a) { b(); } } public |", K::Type},
    {"class X { public void F() { a < b; |", K::Expr},
    {"class X { public void F() { x = a < b && c > d; |", K::Expr},
    {"class X { public List<int> a; public |", K::Type},
    {"class X { public Dictionary<string, List<int>> a; public |", K::Type},
    {"class X { public void F(List<int> a, |", K::Type},
    // review fixes
    {"class X { public void F() { x = 1; // see a.\n    |", K::Expr},
    {"class X { public void F() { x = 1; /* see a. */ |", K::Expr},
    {"class X { public void F() { x = a * |", K::Expr},
    {"class X { public void F() { x = a & |", K::Expr},
    {"class X { public void F() { x = c ? |", K::Expr},
    {"class X { public int a = b * |", K::Expr},
    {"class X { public int a = b & |", K::Expr},
    {"class X { public void F() { y = (a * |", K::Expr},
    {"class X { public void F() { y = (c ? |", K::Expr},
    {"class X { public void F() { y = f(a) * |", K::Expr},
    {"class X { public Foo* |", K::None},
    {"class X { public Foo<int>* |", K::None},
    {"class X { public void F() { foreach (Node n in |", K::Expr},
    {"class X { public void F() { for (|", K::Type},
    {"class X { public void F() { f = [&](No|", K::Type},
    {"class X { public void F() { f = [=](int a, No|", K::Type},
    {"class X { public void F() { a = b[|", K::Expr},
    // A lowercase name before "<" in a function body is less-than. This is a known trade-off.
    {"class X { public void F() { vector<No|", K::Expr},
    {"class X { public void F() { a /|/ b", K::Expr},
};

class ClassifyTest : public ::testing::TestWithParam<Case>
{
};

TEST_P(ClassifyTest, Kind)
{
    const Case& c = GetParam();
    EXPECT_EQ(hot::ls::kindName(run(c.text)), hot::ls::kindName(c.kind)) << c.text;
}

INSTANTIATE_TEST_SUITE_P(Cases, ClassifyTest, ::testing::ValuesIn(kCases));

TEST(Classify, OffsetPastEndIsClamped)
{
    EXPECT_EQ(classify("using ", 100).kind, K::Using);
}

TEST(Classify, ExprAndTypeFlag)
{
    auto flag = [](const std::string& marked)
    {
        const auto bar = marked.find('|');
        return classify(marked.substr(0, bar) + marked.substr(bar + 1), bar).exprAndType;
    };
    EXPECT_TRUE(flag("class X { public void F() { No|"));
    EXPECT_TRUE(flag("class X { public void F() { |"));
    EXPECT_TRUE(flag("class X { public void F() { (fo|"));
    EXPECT_TRUE(flag("class X { public void F() { for (|"));
    EXPECT_FALSE(flag("class X { public void F() { a = foo(|"));
    EXPECT_FALSE(flag("class X { public Fo|"));
    EXPECT_FALSE(flag("class X { public void F() { a = No|"));
    EXPECT_FALSE(flag("class X { public void F() { a.No|"));
}

TEST(Classify, DeclStartFlag)
{
    auto flag = [](const std::string& marked)
    {
        const auto bar = marked.find('|');
        return classify(marked.substr(0, bar) + marked.substr(bar + 1), bar).declStart;
    };
    EXPECT_TRUE(flag("class X {\n    public pu|"));
    EXPECT_TRUE(flag("class X {\n    public st|"));
    EXPECT_TRUE(flag("cl|"));
    EXPECT_TRUE(flag("class X { public void F(re|"));
    EXPECT_TRUE(flag("class X { public Fo|"));
    EXPECT_FALSE(flag("class X { public void F() { No|"));
    EXPECT_FALSE(flag("class X { public void F() { a = (No|"));
    EXPECT_FALSE(flag("class X : No|"));
}

// The name before "<" in a template argument list: Weak, Value and Box take one kind of type each.
TEST(Classify, AngleOfNamesTheGenericBeforeTheList)
{
    auto of = [](const std::string& marked)
    {
        const auto bar = marked.find('|');
        const CompletionContext c = classify(marked.substr(0, bar) + marked.substr(bar + 1), bar);
        return c.kind == K::Type ? c.angleOf : std::string("<not a type>");
    };
    EXPECT_EQ(of("class X { public Weak<|"), "Weak");
    EXPECT_EQ(of("class X { public Weak<No|"), "Weak");
    EXPECT_EQ(of("class X { public Value<|"), "Value");
    EXPECT_EQ(of("class X { public Box<|"), "Box");
    EXPECT_EQ(of("class X { public void F() { Weak<|"), "Weak");
    EXPECT_EQ(of("class X { public void F(Box<|"), "Box");
    EXPECT_EQ(of("class X { public void F() { Value<Nod|"), "Value");
    EXPECT_EQ(of("class X { public Weak<Node> a; public Nod|"), "");
    EXPECT_EQ(of("class X { public Weak<Node> |"), "<not a type>");
    // The old handle mark still gives a type place.
    EXPECT_EQ(of("class X { public void F() { var a = $No|"), "");
}

TEST(Classify, PrefixStart)
{
    const std::string t = "class X { public void F() { a.Fo";
    EXPECT_EQ(classify(t, t.size()).prefixStart, t.size() - 2);
    EXPECT_EQ(classify(t, t.size() - 2).prefixStart, t.size() - 2);
}

} // namespace
