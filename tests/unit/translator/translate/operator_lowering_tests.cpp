// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the use of operators on bare class values (boxes). The operator
// of a class gives the type of the expression. The box "==" needs the operator of the class. An
// operator on a handle is an error.
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

hotc::TranslateResult translate_classes(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    return hotc::translate(temp_options(*dir, body));
}

// The class Money has the operators. The class Box has the field "x" and no operator.
const char* kClasses =
    "class Money {\n"
    "    public int cents = 0;\n"
    "    public Money(int c) { this.cents = c; }\n"
    "    public Value<Money> operator+(in Value<Money> o) { return new Money(this.cents + o.cents); }\n"
    "    public Value<Money> operator-() { return new Money(-this.cents); }\n"
    "    public bool operator==(in Value<Money> o) { return this.cents == o.cents; }\n"
    "    public bool operator<(in Value<Money> o) { return this.cents < o.cents; }\n"
    "    public bool operator>(in Value<Money> o) { return this.cents > o.cents; }\n"
    "}\n"
    "class Cell {\n"
    "    public int x = 0;\n"
    "}\n"
    "class Row {\n"
    "    public int n = 0;\n"
    "    public Value<Cell> operator[](int i) { return new Cell(); }\n"
    "}\n";

hotc::TranslateResult translate_use(const std::string& body)
{
    return translate_classes(std::string(kClasses) + "class User {\n" + body + "}\n");
}

} // namespace

TEST(OperatorLowering, MemberOfAnOperatorResultUsesTheResultType)
{
    const hotc::TranslateResult r = translate_use(
        "    public int F(Value<Money> a, Value<Money> b) { return (a + b).cents; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::shell_of<Money_Shell>((a + b), \"Money\")")) << r.cpp;
}

TEST(OperatorLowering, MemberOfAChainResultUsesTheResultType)
{
    const hotc::TranslateResult r = translate_use(
        "    public int F(Value<Money> a, Value<Money> b) { return (a + b + a).cents; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(OperatorLowering, VarOfAnOperatorResultHoldsABox)
{
    const hotc::TranslateResult r = translate_use(
        "    public int F(Value<Money> a, Value<Money> b) { var c = a + b; return c.cents; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto c = a + b;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::shell_of<Money_Shell>(c, \"Money\")")) << r.cpp;
}

TEST(OperatorLowering, TypedLocalOfAnOperatorResultDoesNotCopyTheBoxAgain)
{
    const hotc::TranslateResult r = translate_use(
        "    public int F(Value<Money> a, Value<Money> b) { Value<Money> c = a + b; return c.cents; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const hot::Value<Money> c = a + b;")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "as_value")) << r.cpp;
}

TEST(OperatorLowering, AssignmentOfAnOperatorResultDoesNotCopyTheBoxAgain)
{
    const hotc::TranslateResult r = translate_use(
        "    public void F(Value<Money> a, Value<Money> b) { Value<Money> c = new Money(1); c = a + b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "c = a + b;")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "as_value")) << r.cpp;
}

TEST(OperatorLowering, UnaryResultIsABox)
{
    const hotc::TranslateResult r = translate_use(
        "    public int F(Value<Money> a) { var n = -a; return n.cents; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto n = -a;")) << r.cpp;
}

TEST(OperatorLowering, BoxEqualIsAllowedWhenTheClassWritesEqual)
{
    const hotc::TranslateResult r = translate_use(
        "    public bool F(Value<Money> a, Value<Money> b) { return a == b; }\n"
        "    public bool G(Value<Money> a, Value<Money> b) { return a != b; }\n"
        "    public bool H(Value<Money> a, Value<Money> b) { return a < b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "return a == b;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return a != b;")) << r.cpp;
}

TEST(OperatorLowering, CompareResultIsABool)
{
    const hotc::TranslateResult r = translate_use(
        "    public bool F(Value<Money> a, Value<Money> b) { var e = a == b; return e; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "e = a == b;")) << r.cpp;
}

TEST(OperatorLowering, BoxEqualStaysAnErrorWithoutTheOperator)
{
    const hotc::TranslateResult r = translate_use(
        "    public bool F(Value<Cell> a, Value<Cell> b) { return a == b; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("'==' is not valid for a value of a script class"), std::string::npos)
        << r.diagnostics;
}

TEST(OperatorLowering, BoxNotEqualStaysAnErrorWithoutTheOperator)
{
    const hotc::TranslateResult r = translate_use(
        "    public bool F(Value<Cell> a, Value<Cell> b) { return a != b; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("'!=' is not valid for a value of a script class"), std::string::npos)
        << r.diagnostics;
}

TEST(OperatorLowering, IndexResultUsesTheReturnTypeOfTheOperator)
{
    const hotc::TranslateResult r = translate_use(
        "    public int F(Value<Row> v) { return v[0].x; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::shell_of<Cell_Shell>(hot::index(v, 0), \"Cell\")")) << r.cpp;
}

TEST(OperatorLowering, HandleIdentityCompareStays)
{
    const hotc::TranslateResult r = translate_use(
        "    public bool F($Money a, $Money b) { return a == b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(OperatorLowering, BinaryOperatorOnAHandleIsAnError)
{
    const hotc::TranslateResult r = translate_use(
        "    public Value<Money> F($Money h, Value<Money> x) { return h + x; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("operator '+' needs a value, not a handle"), std::string::npos) << r.diagnostics;
}

TEST(OperatorLowering, CompareOperatorOnAHandleIsAnError)
{
    const hotc::TranslateResult r = translate_use(
        "    public bool F($Money h, Value<Money> x) { return h < x; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("operator '<' needs a value, not a handle"), std::string::npos) << r.diagnostics;
}

TEST(OperatorLowering, UnaryOperatorOnAHandleIsAnError)
{
    const hotc::TranslateResult r = translate_use(
        "    public Value<Money> F($Money h) { return -h; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("operator '-' needs a value, not a handle"), std::string::npos) << r.diagnostics;
}

TEST(OperatorLowering, IndexOnAHandleIsAnError)
{
    const hotc::TranslateResult r = translate_use(
        "    public Value<Cell> F($Row h) { if (h != null) { return h[0]; } return new Cell(); }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("operator '[]' needs a value, not a handle"), std::string::npos) << r.diagnostics;
}

namespace
{

bool has_error(const hotc::TranslateResult& r, const std::string& text)
{
    return !r.ok && r.diagnostics.find(text) != std::string::npos;
}

const char* kInherit =
    "class Base {\n"
    "    public int n = 0;\n"
    "    public Value<Base> operator+(in Value<Base> o) { return new Base(); }\n"
    "}\n"
    "class Derived : Base {\n"
    "}\n"
    "class Plain {\n"
    "    public int n = 0;\n"
    "}\n";

const char* kStruct =
    "struct Pt {\n"
    "    public int x;\n"
    "    public Pt operator+(in Pt o) { return this; }\n"
    "    public Pt operator-() { return this; }\n"
    "}\n";

hotc::TranslateResult translate_with(const char* classes, const std::string& body)
{
    return translate_classes(std::string(classes) + "class User {\n" + body + "}\n");
}

} // namespace

TEST(OperatorLowering, BoxEqualToNullKeepsTheScriptError)
{
    const hotc::TranslateResult r = translate_use("    public bool F(Value<Money> a) { return a == null; }\n");
    EXPECT_TRUE(has_error(r, "'==' is not valid for a value of a script class")) << r.diagnostics;
}

TEST(OperatorLowering, BoxEqualToAHandleKeepsTheScriptError)
{
    const hotc::TranslateResult r = translate_use("    public bool F(Value<Money> a, $Money h) { return a == h; }\n");
    EXPECT_TRUE(has_error(r, "'==' is not valid for a value of a script class")) << r.diagnostics;
}

TEST(OperatorLowering, BoxNotEqualToNullKeepsTheScriptError)
{
    const hotc::TranslateResult r = translate_use("    public bool F(Value<Money> a) { return a != null; }\n");
    EXPECT_TRUE(has_error(r, "'!=' is not valid for a value of a script class")) << r.diagnostics;
}

TEST(OperatorLowering, BoxEqualToAnOtherClassKeepsTheScriptError)
{
    const hotc::TranslateResult r = translate_use("    public bool F(Value<Money> a, Value<Cell> c) { return a == c; }\n");
    EXPECT_TRUE(has_error(r, "'==' is not valid for a value of a script class")) << r.diagnostics;
}

TEST(OperatorLowering, BoxCompareToAHandleIsAnError)
{
    const hotc::TranslateResult r = translate_use("    public bool F(Value<Money> a, $Money h) { return a < h; }\n");
    EXPECT_TRUE(has_error(r, "operator '<' needs a value, not a handle")) << r.diagnostics;
}

TEST(OperatorLowering, BoxPlusNullIsAnError)
{
    const hotc::TranslateResult r = translate_use("    public Value<Money> F(Value<Money> a) { return a + null; }\n");
    EXPECT_TRUE(has_error(r, "operator '+' needs a value, not null")) << r.diagnostics;
}

TEST(OperatorLowering, CompoundOnAnInheritedOperatorIsAnError)
{
    const hotc::TranslateResult r = translate_with(kInherit, "    public void F(Value<Derived> d, Value<Base> x) { d += x; }\n");
    EXPECT_TRUE(has_error(r, "operator '+=' is not available on 'Derived': 'operator+' comes from the parent 'Base'"))
        << r.diagnostics;
}

TEST(OperatorLowering, CompoundOnTheDeclaringClassIsValid)
{
    const hotc::TranslateResult r = translate_with(kInherit, "    public void F(Value<Base> b, Value<Base> x) { b += x; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(OperatorLowering, PlusOnAnInheritedOperatorIsValid)
{
    const hotc::TranslateResult r = translate_with(kInherit, "    public Value<Base> F(Value<Derived> d, Value<Base> x) { return d + x; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(OperatorLowering, CompoundWithoutTheBinaryOperatorIsAnError)
{
    const hotc::TranslateResult r = translate_with(kInherit, "    public void F(Value<Plain> p) { p += p; }\n");
    EXPECT_TRUE(has_error(r, "operator '+=' needs 'operator+' in 'Plain'")) << r.diagnostics;
}

TEST(OperatorLowering, CompoundNeedsTheBinaryOperatorToReturnTheClass)
{
    const hotc::TranslateResult r = translate_with(
        "class Dist {\n    public int n = 0;\n    public int operator-(in Value<Dist> o) { return 1; }\n}\n",
        "    public void F(Value<Dist> a, Value<Dist> b) { a -= b; }\n");
    EXPECT_TRUE(has_error(r, "operator '-=' needs 'operator-' of 'Dist' to return 'Dist'")) << r.diagnostics;
}

TEST(OperatorLowering, CompoundOnAHandleIsAnError)
{
    const hotc::TranslateResult r = translate_use("    public void F($Money h, Value<Money> b) { h += b; }\n");
    EXPECT_TRUE(has_error(r, "operator '+=' needs a value, not a handle")) << r.diagnostics;
}

TEST(OperatorLowering, CompoundOnAnOptionalIsAnError)
{
    const hotc::TranslateResult r = translate_with(kStruct, "    public void F(Pt? a, Pt b) { a += b; }\n");
    EXPECT_TRUE(has_error(r, "operator '+=' needs a value, not an optional")) << r.diagnostics;
}

// An optional operand has the implicit checked unwrap of "x!" (07-null-safety).
TEST(OperatorLowering, OperatorOnAnOptionalUnwraps)
{
    const hotc::TranslateResult r = translate_with(kStruct, "    public Pt F(Pt? a, Pt b) { return a + b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(a, \"")) << r.cpp;
}

TEST(OperatorLowering, UnaryOperatorOnAnOptionalUnwraps)
{
    const hotc::TranslateResult r = translate_with(kStruct, "    public Pt F(Pt? a) { return -a; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(a, \"")) << r.cpp;
}

TEST(OperatorLowering, AssignToAnIndexThatReturnsAValueIsAnError)
{
    const hotc::TranslateResult r = translate_use("    public void F(Value<Row> r) { r[0] = new Cell(); }\n");
    EXPECT_TRUE(has_error(r, "operator '[]' must return 'ref T' to be assigned")) << r.diagnostics;
}

TEST(OperatorLowering, CompoundAndIncrementOfAnIndexThatReturnsAValueAreErrors)
{
    const char* seq = "class Seq {\n    public int operator[](int i) { return i; }\n}\n";
    const hotc::TranslateResult a = translate_with(seq, "    public void F(Value<Seq> s) { s[0] += 1; }\n");
    EXPECT_TRUE(has_error(a, "operator '[]' must return 'ref T' to be assigned")) << a.diagnostics;
    const hotc::TranslateResult b = translate_with(seq, "    public void F(Value<Seq> s) { s[0]++; }\n");
    EXPECT_TRUE(has_error(b, "operator '[]' must return 'ref T' to be assigned")) << b.diagnostics;
    const hotc::TranslateResult c = translate_with(seq, "    public int F(Value<Seq> s) { return s[0]; }\n");
    EXPECT_TRUE(c.ok) << c.diagnostics;
}

TEST(OperatorLowering, AssignToARefIndexIsValid)
{
    const hotc::TranslateResult r = translate_classes(
        "struct Pair {\n"
        "    public int[2] data;\n"
        "    public ref int operator[](int i) { return data[i]; }\n"
        "}\n"
        "class User {\n"
        "    public void F(Pair p) { p[0] = 1; p[1] += 2; }\n"
        "}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A borrowed "in" parameter has no owner of its own (hot::borrow_value). The script cannot make a
// handle or a weak handle from a box, so no code reaches the empty owner.
TEST(OperatorLowering, InParameterOfAnOperatorCannotBecomeAHandle)
{
    const hotc::TranslateResult r = translate_classes(
        "class Node {\n"
        "    public int n = 0;\n"
        "    public Value<Node> operator+(in Value<Node> o) { Node h = o; return new Node(); }\n"
        "}\n");
    EXPECT_TRUE(has_error(r, "a value cannot convert to a handle")) << r.diagnostics;
}

TEST(OperatorLowering, InParameterOfAnOperatorCannotBecomeAWeakHandle)
{
    const hotc::TranslateResult r = translate_classes(
        "class Node {\n"
        "    public int n = 0;\n"
        "    public Value<Node> operator+(in Value<Node> o) { Weak<Node> w = o; return new Node(); }\n"
        "}\n");
    EXPECT_FALSE(r.ok) << r.cpp;
}
