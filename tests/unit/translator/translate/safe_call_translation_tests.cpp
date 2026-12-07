// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the safe call "?.": at the start of a statement and inside an expression.
#include "hot/hotc_lib.h"
#include "support/check_translate_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace check_translate_test;

TEST(SafeCallTranslation, CallOnAHandleChecksTheHandle)
{
    const hotc::TranslateResult r = check_translate(kDefaultShared, "    public void Run(Weapon m) { m?.Draw(1); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "{ HOT_TRACE_LINE(); if (m) hot::deref(m).Draw(1); }")) << r.cpp;
}

TEST(SafeCallTranslation, AssignmentToAFieldChecksTheHandle)
{
    const hotc::TranslateResult r = check_translate(kDefaultShared, "    public void Run(Weapon m) { m?.dmg = 3; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "{ HOT_TRACE_LINE(); if (m) hot::deref(m).dmg = 3; }")) << r.cpp;
}

TEST(SafeCallTranslation, PointerReceiverChecksThePointer)
{
    const hotc::TranslateResult r = check_translate("", "    public void Run(Weapon* p) { p?.Draw(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "{ HOT_TRACE_LINE(); if (p) hot::deref(p).Draw(); }")) << r.cpp;
}

TEST(SafeCallTranslation, ReceiverThatIsNotAnameRunsOnce)
{
    const hotc::TranslateResult r =
        check_translate(kDefaultShared, "    public Weapon Get() { return null; }\n    public void Run() { this.Get()?.Draw(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto&& __safe0 = ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "if (__safe0) hot::deref(__safe0).Draw();")) << r.cpp;
}

// A script class with a handle member, a value member and two methods.
static const std::string kNode = std::string(kDefaultShared)
    + "class Node { public $Node next; public int v; public $Node Self() { return this.next; } public int Add(int a) { return a; } public void Ping() {} }\n";

TEST(SafeCallTranslation, SafeMemberInAVarInitializer)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var x = n?.v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(n, [&](auto&& __safe0) { return (")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "); })")) << r.cpp;
}

TEST(SafeCallTranslation, SafeCallAsAnArgument)
{
    const hotc::TranslateResult r =
        check_translate(kNode, "    public void Run($Node n) { Show(n?.Add(2)); }\n    public void Show(int? v) {}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(n, [&](auto&& __safe0) { return (")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "2)); })")) << r.cpp;
}

TEST(SafeCallTranslation, SafeMemberInAReturnAndInAnOperator)
{
    for (const char* body : {"    public int? Run($Node n) { return n?.v; }\n", "    public int Run($Node n) { return (n?.v) ?? 1; }\n"})
    {
        const hotc::TranslateResult r = check_translate(kNode, body);
        ASSERT_TRUE(r.ok) << body << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::safe_access(n, ")) << r.cpp;
    }
}

TEST(SafeCallTranslation, ChainOfSafeMembers)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var x = n?.next?.v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(hot::safe_access(n, [&](auto&& __safe0) { return (")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[&](auto&& __safe1) { return (")) << r.cpp;
}

TEST(SafeCallTranslation, ReceiverIsAnArgumentOfTheHelper)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { if (n == null) return; var x = n.Self()?.v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "auto&& __safe0 = ")) << r.cpp;
}

TEST(SafeCallTranslation, VoidCallInsideAnExpressionContext)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { n?.Ping(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "if (n)")) << r.cpp; // the statement form stays an "if"
}

TEST(SafeCallTranslation, SafeMemberAsAnAssignmentTargetInAnExpressionIsAnError)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var x = (n?.v = 3); }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'?.' cannot be the target of an assignment inside an expression")) << r.diagnostics;
}

TEST(SafeCallTranslation, TernaryWithADotNumberIsNotASafeCall)
{
    const hotc::TranslateResult r = check_translate("", "    public float Run(bool c) { return c ?.5 : 1.5; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(SafeCallTranslation, PropertyReceiverRunsTheGetterOnce)
{
    const hotc::TranslateResult r =
        check_translate(kDefaultShared, "    public Weapon W { get; set; }\n    public void Run() { W?.Draw(1); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto&& __safe0 = ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "if (__safe0) hot::deref(__safe0).Draw(1);")) << r.cpp;
}

// A call with explicit template arguments after "?.": the receiver in the generic lambda of
// hot::safe_access is a dependent expression, so the call needs "template".
static const char* kHost = "[native] class Host;\n[native] class Item;\n";

TEST(SafeCallTranslation, TemplateCallOnANativePointer)
{
    for (const char* body : {"    public void Run(Host* x) { var y = x?.Get<Item>(); }\n",
             "    public void Run(Host* x) { var y = x?.Get<Item>(1, 2); }\n",
             "    public void Run(Host* x) { var y = x?.Get<Item>()?.N(); }\n",
             "    public void Run(Host* x) { Use(x?.Get<Item>()); }\n    public void Use(Item* f) {}\n"})
    {
        const hotc::TranslateResult r = check_translate(kHost, body);
        ASSERT_TRUE(r.ok) << body << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, ".template Get<")) << r.cpp;
    }
}

TEST(SafeCallTranslation, TemplateCallOnAScriptHandle)
{
    const hotc::TranslateResult r = check_translate(std::string(kHost) + kDefaultShared + "class Sh : TplHost {}\n",
        "    public void Run($Sh x) { var y = x?.Size<Item>(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, ".template Size<")) << r.cpp;
}

// "x?.A().M<T>()" is one chain (HOT-128): the call is inside the lambda, so it needs "template".
TEST(SafeCallTranslation, TemplateCallAfterAChainIsInsideTheLambda)
{
    const hotc::TranslateResult r = check_translate(kHost, "    public void Run(Host* x) { var y = x?.A().Get<Item>(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, ".template Get<Item>()); })")) << r.cpp;
}

// The temporary of a receiver that is not a name keeps its script type: a property and a method
// of the script class still lower on it.
static const std::string kWeapon = std::string(kDefaultShared)
    + "class W { public int Hp { get; set; } public void Fire() {} }\n";

TEST(SafeCallTranslation, PropertySetterOnATemporaryReceiver)
{
    const hotc::TranslateResult r = check_translate(kWeapon, "    public $W w;\n    public void Run() { this.w?.Hp = 5; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto&& __safe0 = ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "W__set_Hp(hot::shell_of<W_Shell>(__safe0, \"W\"), 5)")) << r.cpp;
}

TEST(SafeCallTranslation, MethodCallOnATemporaryReceiver)
{
    const hotc::TranslateResult r = check_translate(kWeapon, "    public $W w;\n    public void Run() { this.w?.Fire(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto&& __safe0 = ")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Fire(")) << r.cpp;
}

// HOT-128: a "?." stops the rest of its chain (C# rule). The lambda of hot::safe_access holds the tail.
TEST(SafeCallTranslation, ChainTailIsInsideTheSafeLambda)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var x = n?.next.v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("hot::safe_access"), r.cpp.rfind("hot::safe_access")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(n, [&](auto&& __safe0) { return (")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "->v); })")) << r.cpp;
}

TEST(SafeCallTranslation, ChainTailCallAndIndexRunOnlyForANonNullReceiver)
{
    const hotc::TranslateResult c = check_translate(kNode, "    public int Next() { return 1; }\n"
                                                           "    public void Run($Node n) { var x = n?.Self().Add(Next()); }\n");
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_TRUE(has(c.cpp, "hot::safe_access(n, [&](auto&& __safe0) { return (")) << c.cpp;
    EXPECT_TRUE(has(c.cpp, "Node__Add(")) << c.cpp;
    EXPECT_TRUE(has(c.cpp, "Foo__Next(__self))); })")) << c.cpp; // the argument is in the lambda
}

TEST(SafeCallTranslation, ParenthesisAndPostfixBangEndTheChain)
{
    const hotc::TranslateResult p = check_translate(kNode, "    public void Run($Node n) { var x = (n?.next).v; }\n");
    EXPECT_TRUE(p.ok) << p.diagnostics; // the null findings are off
    const hotc::TranslateResult b = check_translate(kNode, "    public void Run($Node n) { var x = n?.next.v; }\n");
    ASSERT_TRUE(b.ok) << b.diagnostics;
}

TEST(SafeCallTranslation, ChainTailNeedsNoNullCheckAfterTheSafeStep)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var a = n?.next.next; var b = n?.next.Self(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(SafeCallTranslation, ChainWriteAtTheStartOfAStatementIsOneIf)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { n?.next.v = 3; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "if (n)")) << r.cpp;
}

// The result of a "?." chain that a variable holds is a plain nullable value: it is no part of the chain.
TEST(SafeCallTranslation, StoredChainResultCanBeNull)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var x = n?.next; var y = x.v; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics; // the null findings are off
}

static const std::string kArr = std::string(kDefaultShared) + "class Arr { public int[3] arr; public $Arr next; public int v; }\n";

TEST(SafeCallTranslation, IndexTailIsInsideTheLambda)
{
    const hotc::TranslateResult r = check_translate(kArr, "    public int Idx() { return 1; }\n    public void Run($Arr a) { var x = a?.arr[Idx()]; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(a, [&](auto&& __safe0) { return (")) << r.cpp;
}

TEST(SafeCallTranslation, ValueTailGivesAnOptionalAndMeetsCoalesce)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { int x = n?.next.v ?? 0; var o = n?.next.v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(SafeCallTranslation, TwoSafeStepsInOneChain)
{
    const hotc::TranslateResult r = check_translate(kNode, "    public void Run($Node n) { var x = n?.next.Self()?.v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(SafeCallTranslation, IncrementAndAssignmentThroughAChainInAnExpression)
{
    const hotc::TranslateResult i = check_translate(kNode, "    public void Run($Node n) { var x = n?.v++; }\n");
    EXPECT_FALSE(i.ok) << i.cpp;
    EXPECT_TRUE(has(i.diagnostics, "cannot be the target of an assignment")) << i.diagnostics;
    const hotc::TranslateResult a = check_translate(kNode, "    public void Run($Node n) { var x = (n?.next.v = 3); }\n");
    EXPECT_FALSE(a.ok) << a.cpp;
    EXPECT_TRUE(has(a.diagnostics, "cannot be the target of an assignment")) << a.diagnostics;
}
