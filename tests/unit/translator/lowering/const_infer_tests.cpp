// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the const inference: which locals and parameters get "const", the two errors for a
// written "const", and the casts that keep "const".
#include "const_infer.h"
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

using translator_test::translate_text;

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// A script class Weapon and a class Hero with the given members.
std::string hero(const std::string& members)
{
    return "using <vector>;\nclass Weapon {\n    public int dmg = 1;\n}\nclass Hero {\n    public $Weapon wp;\n    public int n = 0;\n"
        + members + "}\n";
}

hotc::TranslateResult run(const std::string& members)
{
    return translate_text(hero(members));
}

} // namespace

TEST(ConstInfer, VarThatIsNeverAssignedIsConstAuto)
{
    const hotc::TranslateResult r = run("    int Run() { var x = 3; return x; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto x = 3;")) << r.cpp;
}

TEST(ConstInfer, TypedLocalThatIsNeverAssignedIsConstT)
{
    const hotc::TranslateResult r = run("    int Run() { int x = 3; return x; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const int32_t x = 3;")) << r.cpp;
}

TEST(ConstInfer, HandleLocalIsConstSharedPtr)
{
    const hotc::TranslateResult r = run("    void Run() { $Weapon w = new $Weapon(); w.dmg = 2; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Weapon> w = ")) << r.cpp;
}

TEST(ConstInfer, AssignmentMakesTheLocalWritable)
{
    const hotc::TranslateResult r = run("    int Run() { int a = 1; a = 2; int b = 1; b += 2; return a + b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t a = 1;")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const int32_t a")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const int32_t b")) << r.cpp;
}

TEST(ConstInfer, IncrementMakesTheLocalWritable)
{
    const hotc::TranslateResult r = run("    int Run() { int a = 1; a++; return a; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "const int32_t a")) << r.cpp;
}

TEST(ConstInfer, MethodCallOnTheLocalMakesItWritable)
{
    const hotc::TranslateResult r =
        run("    void Run() { std.vector<int> v = std.vector<int>(); v.push_back(1); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "const \x01std::vector")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const std::vector<int32_t> v")) << r.cpp;
}

TEST(ConstInfer, RefLocalIsNeverConst)
{
    const hotc::TranslateResult r = run("    int Run() { ref r = this.n; return r; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto& r = ")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const auto& r")) << r.cpp;
}

TEST(ConstInfer, LocalWithoutInitializerIsNotConst)
{
    const hotc::TranslateResult r = run("    int Run() { int x; return x; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "const int32_t x")) << r.cpp;
}

TEST(ConstInfer, ParameterThatIsNeverWrittenIsConstInTheBody)
{
    const hotc::TranslateResult r = run("    int Run(int a, int b) { b = 2; return a + b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The signature does not change. The body form of "a" is const.
    EXPECT_TRUE(has(r.cpp, "static int32_t Hero__Run(Hero_Shell* __self, int32_t a, int32_t b);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int32_t hot_state_Hero::Run(int32_t const a, int32_t b)")) << r.cpp;
}

TEST(ConstInfer, VirtualMethodParameterKeepsTheBaseForm)
{
    const hotc::TranslateResult r = translate_text(
        "class Base {\n    public virtual int F(int a) { return a; }\n}\n"
        "class Derived : Base {\n    public override int F(int a) { return a + 1; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "int32_t const a")) << r.cpp;
}

TEST(ConstInfer, MethodAndFieldAreNeverConst)
{
    const hotc::TranslateResult r = run("    int Get() { return this.n; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "Get() const")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const int32_t n;")) << r.cpp;
}

TEST(ConstInfer, ForeachRefThatIsNotWrittenReadsTheGuard)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n    public int n = 0;\n"
        "    public void Run() { foreach (ref x in this.xs) { this.n = x; } }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "__st->n = __it0.ref();")) << r.cpp;
}

TEST(ConstInfer, WrittenConstOnALocalIsAnError)
{
    for (const char* body : {"const int x = 1;", "const var x = 1;", "const ref x = this.n;"})
    {
        const hotc::TranslateResult r = run(std::string("    void Run() { ") + body + " }\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "const is inferred; remove it") || has(r.diagnostics, "after 'const'"))
            << body << ": " << r.diagnostics;
    }
    const hotc::TranslateResult r = run("    void Run() { const int x = 1; }\n");
    EXPECT_TRUE(has(r.diagnostics, "const is inferred; remove it")) << r.diagnostics;
}

TEST(ConstInfer, WrittenConstOnAMethodOrAFieldIsAnError)
{
    const hotc::TranslateResult m = run("    int Get() const { return 1; }\n");
    EXPECT_FALSE(m.ok);
    EXPECT_TRUE(has(m.diagnostics, "const is inferred; remove it")) << m.diagnostics;
    const hotc::TranslateResult f = translate_text("class A {\n    public const int k = 1;\n}\n");
    EXPECT_FALSE(f.ok);
    EXPECT_TRUE(has(f.diagnostics, "a class member cannot be 'const'")) << f.diagnostics;
}

TEST(ConstInfer, CastWithConstStaysLegal)
{
    const hotc::TranslateResult r = run("    void Run(int* p) { var q = (const int*)p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto q = (const int32_t*)p;")) << r.cpp;
}

// The stream operators change the operands: "s << x" the left one, "s >> x" both.
TEST(ConstInfer, StreamOperatorsMakeTheOperandsWritable)
{
    const hotc::TranslateResult r = translate_text(
        "using <sstream>;\nclass Hero {\n"
        "    public int Run() { std.ostringstream ss; ss << 1; std.istringstream is; int v = 0; is >> v; return v; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "const std::ostringstream ss")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const std::istringstream is")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const int32_t v")) << r.cpp;
}

TEST(ConstInfer, ShiftOfANumberKeepsTheConst)
{
    const hotc::TranslateResult r = run("    int Run() { int a = 1; int b = a << 2; return b >> 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const int32_t a = 1;")) << r.cpp;
}

// A script array "int[3]" is a std::array: it does not decay to "int*", so the callee cannot write it
// through the pointer. The C++ compiler rejects the call. The array is never const here.
TEST(ConstInfer, ArrayDoesNotDecayToAPointerParameter)
{
    const hotc::TranslateResult r = run(
        "    void Fill(int* p) { if (p == null) return; p[0] = 1; }\n"
        "    int Run() { int[3] a; Fill(a); return a[0]; }\n");
    EXPECT_TRUE(has(r.cpp, "std::array<int32_t, 3> a = ")) << r.cpp << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "const std::array<int32_t, 3> a")) << r.cpp << r.diagnostics;
}

// A view that can write is a mutable view. The view has three texts: the script text, hot::span and
// std::span. The check of "hot::span<" is the branch that the view type hot needs.
TEST(ConstInfer, MutableViewTexts)
{
    EXPECT_TRUE(hotc::is_mutable_view("int[]"));
    EXPECT_FALSE(hotc::is_mutable_view("const int[]"));
    EXPECT_TRUE(hotc::is_mutable_view("hot::span<int32_t>"));
    EXPECT_FALSE(hotc::is_mutable_view("hot::span<const int32_t>"));
    EXPECT_TRUE(hotc::is_mutable_view("std::span<int32_t>"));
    EXPECT_FALSE(hotc::is_mutable_view("std::span<const int32_t>"));
    EXPECT_FALSE(hotc::is_mutable_view("std::vector<int32_t>"));
    EXPECT_FALSE(hotc::is_mutable_view("int32_t"));
}

// Shared cells (G06): a lambda that writes a captured local or parameter.

TEST(ConstInfer, LambdaThatOnlyReadsALocalGetsNoCell)
{
    const hotc::TranslateResult r = run("    void Run() { int x = 3; var f = () => { return x + 1; }; n = f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "make_cell")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const int32_t x = 3;")) << r.cpp;
}

TEST(ConstInfer, LambdaThatAssignsALocalMakesACell)
{
    const hotc::TranslateResult r = run("    void Run() { int x = 3; var f = () => { x = 4; }; f(); n = x; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_x = hot::make_cell<int32_t>(3); [[maybe_unused]] int32_t& x = *__cell_x;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "auto& x = *__cell_x; x = 4;")) << r.cpp;
}

TEST(ConstInfer, MemberCallOnAValueInALambdaMakesACell)
{
    const hotc::TranslateResult r
        = run("    void Run() { std.vector<int> v; var f = () => { v.push_back(1); }; f(); n = v.size(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_v = hot::make_cell<std::vector<int32_t>>();")) << r.cpp;
}

TEST(ConstInfer, HandleTargetWriteInALambdaGetsNoCell)
{
    const hotc::TranslateResult r = run("    void Run() { $Weapon w = new $Weapon(); var f = () => { if (w != null) { w.dmg = 2; } }; f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "make_cell")) << r.cpp;
}

TEST(ConstInfer, LocalOfALambdaThatANestedLambdaWritesIsACell)
{
    const hotc::TranslateResult r = run(
        "    void Run() { var f = () => { int k = 0; var g = () => { k++; }; g(); return k; }; n = f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_k = hot::make_cell<int32_t>(0);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "auto& k = *__cell_k; k++;")) << r.cpp;
}

TEST(ConstInfer, ParameterThatALambdaWritesIsCopiedIntoACell)
{
    const hotc::TranslateResult r = run("    void Run(int p) { var f = () => { p += 1; }; f(); n = p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_p = hot::make_cell<int32_t>(p); [[maybe_unused]] int32_t& p = *__cell_p;")) << r.cpp;
}

// HOT-118: a write in the enclosing function also makes a captured local a cell.
TEST(ConstInfer, FunctionWriteAfterTheLambdaMakesACell)
{
    const hotc::TranslateResult r = run("    void Run() { int x = 3; var f = () => x; x = 4; n = f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_x = hot::make_cell<int32_t>(3);")) << r.cpp;
}

TEST(ConstInfer, ParameterWrittenByTheFunctionAndCapturedIsACell)
{
    const hotc::TranslateResult r = run("    void Run(int p) { var f = () => p; p = 2; n = f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_p = hot::make_cell<int32_t>(p);")) << r.cpp;
}

TEST(ConstInfer, SameNameInAnotherBlockIsNoCell)
{
    const hotc::TranslateResult r = run("    void Run() { { int x = 3; var f = () => { x = 4; }; f(); }"
                                        " { int x = 5; n = x; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_x = hot::make_cell<int32_t>(3);")) << r.cpp;
    EXPECT_EQ(r.cpp.find("make_cell"), r.cpp.rfind("make_cell")) << r.cpp;
}

TEST(ConstInfer, WrittenLocalThatNoLambdaCapturesIsNoCell)
{
    const hotc::TranslateResult r = run("    void Run() { int x = 3; x = 4; n = x; var f = () => 1; n = f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "make_cell")) << r.cpp;
}

// HOT-118: these locals stay snapshots, also when a lambda captures them and the function writes them.
TEST(ConstInfer, LoopCatchBindingAndForInitLocalsStaySnapshots)
{
    const std::string head = "using <vector>;\nusing <utility>;\nusing <stdexcept>;\nclass A {\n    public int n = 0;\n"
                             "    public std.pair<int, int> Mk() { return std.make_pair(1, 2); }\n";
    for (const char* body : {"void Run() { std.vector<int> v; foreach (int e in v) { var f = () => e; n = f(); } }",
             "void Run() { try { n = 1; } catch (std.runtime_error e) { var f = () => e.what(); n = 1; f(); } }",
             "void Run() { var (a, b) = Mk(); var f = () => a; a = 5; n = f() + b; }",
             "void Run() { for (int i = 0; i < 2; i = i + 1) { var f = () => i; n = f(); } }"})
    {
        const hotc::TranslateResult r = translate_text(head + "    " + body + "\n}\n");
        ASSERT_TRUE(r.ok) << body << r.diagnostics;
        EXPECT_FALSE(has(r.cpp, "make_cell")) << body << r.cpp;
    }
}

TEST(ConstInfer, LocalOfALambdaThatANestedLambdaCapturesAndTheLambdaWritesIsACell)
{
    const hotc::TranslateResult r = run(
        "    void Run() { var f = () => { int k = 0; var g = () => k; k = 5; return g(); }; n = f(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto __cell_k = hot::make_cell<int32_t>(0);")) << r.cpp;
}

TEST(ConstInfer, ForInitLocalThatALambdaWritesIsAnError)
{
    const hotc::TranslateResult r
        = run("    void Run() { for (int i = 0; i < 2; i++) { var f = () => { i = 5; }; f(); } }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the lambda writes 'i', and 'i' cannot be a shared cell")) << r.diagnostics;
}

// The postfix "!" keeps the const inference: "wp!.dmg" is a read, "wp!.dmg = 2" writes through the handle.
TEST(ConstInfer, NonNullAssertionKeepsConstness)
{
    const hotc::TranslateResult r = run("    int Run() { $Weapon w = this.wp; int x = 3; int y = w!.dmg; return x + y; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const int32_t x = 3;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Weapon> w = ")) << r.cpp;
    const hotc::TranslateResult m = run("    void Run() { $Weapon w = this.wp; w!.dmg = 2; }\n");
    ASSERT_TRUE(m.ok) << m.diagnostics;
    EXPECT_TRUE(has(m.cpp, "const std::shared_ptr<Weapon> w = ")) << m.cpp;
}

// The marker "&x" in a call argument is a write of x, as the implicit "f(x)" is (HOT-70).
TEST(ConstInfer, AddressMarkerWritesTheLocalTheParameterAndTheCapture)
{
    const std::string take = "    void Take(int* p) { }\n";
    const hotc::TranslateResult a = run(take + "    void Run() { bool open = true; Take(&open); int k = 1; Take(&k); }\n");
    ASSERT_TRUE(a.ok) << a.diagnostics;
    EXPECT_FALSE(has(a.cpp, "const bool open")) << a.cpp;
    EXPECT_FALSE(has(a.cpp, "const int32_t k")) << a.cpp;
    const hotc::TranslateResult b = run(take + "    void Run(int v) { Take(&v); }\n");
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_FALSE(has(b.cpp, "const int32_t v")) << b.cpp;
    const hotc::TranslateResult c = run(take + "    void Run() { int x = 0; var f = () => { Take(&x); }; f(); }\n");
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_FALSE(has(c.cpp, "const int32_t x")) << c.cpp;
    EXPECT_TRUE(has(c.cpp, "hot::make_cell<int32_t>(0)")) << c.cpp;
}

TEST(ConstInfer, AddressMarkerOfAMemberChainAndAnIndexWritesTheRoot)
{
    const hotc::TranslateResult r = run("    void Take(int* p) { }\n"
                                        "    void Run() { std.vector<int> xs; xs.push_back(1); Take(&xs[0]); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "const std::vector<int32_t> xs")) << r.cpp;
}

// "&" in base(...) is an error with its own text. "new T(&x)" works.
TEST(ConstInfer, AddressMarkerInBaseIsAnErrorAndInNewIsValid)
{
    const hotc::TranslateResult a = translate_text(
        "class P {\n    public int n = 0;\n    public P(int* p) { }\n}\n"
        "class C : P {\n    public C(int v) : base(&v) { }\n}\n");
    EXPECT_FALSE(a.ok);
    EXPECT_TRUE(has(a.diagnostics, "'&' is not allowed in base(...)")) << a.diagnostics;
    const hotc::TranslateResult b = translate_text(
        "class P {\n    public int n = 0;\n    public P(int* p) { }\n}\n"
        "class D {\n    public void Run() { int v = 1; var q = new $P(&v); }\n}\n");
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_TRUE(has(b.cpp, "std::addressof(v)")) << b.cpp;
}
