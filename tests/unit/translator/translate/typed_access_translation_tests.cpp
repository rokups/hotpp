// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the type-directed member access on script handles, "return this" as a handle and
// the parameter analysis of value parameters (design 7.10.1, 7.10.5).
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader =
    "#include <string>\n"
    "struct Vec3 { float x, y, z; };\n"
    "struct Blob { std::string s; Blob() {} Blob(const Blob&) {} Blob(Blob&&) noexcept {} void Add(int) {} int Get() "
    "const { return 0; } };\n"
    "struct Rec { int N = 0; static Rec* Get() { return nullptr; } };\n"
    "void ReadBlob(const Blob&);\n"
    "void TakeBlob(Blob);\n"
    "void MoveBlob(Blob&&);\n"
    "void ChangeBlob(Blob&);\n"
    "void Both(const Blob&);\n"
    "void Both(Blob);\n"
    "namespace eng { void Peek(const Blob&); void Keep(Blob); }\n"
    "struct Sink { void Read(const Blob&) {} void Keep(Blob) {} };\n"
    "struct SubSink : Sink { };\n"
    "class Unit { public:\n"
    "    Unit() {}\n"
    "    virtual ~Unit() {}\n"
    "    virtual void Update(float dt) {}\n"
    "};\n";

hotc::TranslateResult translate_script(const std::string& body)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    return hotc::translate(temp_options(dir, "using \"u.h\";\nusing <string>;\n" + body));
}

bool has(const hotc::TranslateResult& r, const std::string& text)
{
    return r.cpp.find(text) != std::string::npos;
}

const char* kTwoClasses =
    "class Squad : Unit {\n"
    "    public int size = 3;\n"
    "    public int Power { get { return this.size * 2; } set { this.size = value; } }\n"
    "    public int Count() { return this.size; }\n"
    "    public void Grow(int n) { this.size = this.size + n; }\n"
    "}\n";

} // namespace

TEST(TypedAccess, FieldOfAScriptHandleUsesTheState)
{
    const hotc::TranslateResult r = translate_script(
        std::string(kTwoClasses) + "class Boss : Unit {\n    public Squad s;\n    public int Run() { Squad t = this.s; if (t == null) return 0; return t.size; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "state_of(hot::shell_of<Squad_Shell>(t, \"Squad\"))->size")) << r.cpp;
}

TEST(TypedAccess, MethodOfAScriptHandleIsADirectCall)
{
    const hotc::TranslateResult r = translate_script(std::string(kTwoClasses)
        + "class Boss : Unit {\n    public Squad s;\n    public int Run(Squad other) { Squad t = this.s; if (other == null || t == null) return 0; other.Grow(2); return t.Count(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "Squad__Grow(hot::shell_of<Squad_Shell>(other, \"Squad\"), 2)")) << r.cpp;
    EXPECT_TRUE(has(r, "Squad__Count(hot::shell_of<Squad_Shell>(t, \"Squad\"))")) << r.cpp;
}

TEST(TypedAccess, PropertyOfAScriptHandleUsesItsAccessors)
{
    const hotc::TranslateResult r = translate_script(std::string(kTwoClasses)
        + "class Boss : Unit {\n    public Squad s;\n    public int Run() { Squad t = this.s; if (t == null) return 0; t.Power = 4; return t.Power; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "Squad__set_Power(hot::shell_of<Squad_Shell>(t, \"Squad\"), 4)")) << r.cpp;
    EXPECT_TRUE(has(r, "Squad__get_Power(hot::shell_of<Squad_Shell>(t, \"Squad\"))")) << r.cpp;
}

TEST(TypedAccess, LocalFromNewHasTheTypeOfTheClass)
{
    const hotc::TranslateResult r = translate_script(
        std::string(kTwoClasses) + "class Boss : Unit {\n    public int Run() { var q = new Squad(); return q.size; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "state_of(hot::shell_of<Squad_Shell>(q, \"Squad\"))->size")) << r.cpp;
}

TEST(TypedAccess, ScriptFunctionUsedAsAValueIsAnError)
{
    const hotc::TranslateResult r = translate_script(std::string(kTwoClasses)
        + "class Boss : Unit {\n    public Squad s;\n    public int Run() { Squad t = this.s; if (t == null) return 0; var f = t.Count + 1; return 0; }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("'Count' is a method group. A method group is accepted only as a call argument, an initializer, the right side of '=' or a return value"), std::string::npos) << r.diagnostics;
}

TEST(TypedAccess, ReturnThisAsAHandleUsesSharedFromThis)
{
    const hotc::TranslateResult r = translate_script(
        "class Node : Unit {\n    public Node Self() { return this; }\n}\n"
        "class Plain {\n    public Plain Me() { return this; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "return hot::handle_from_this<std::shared_ptr<Node>>(__self);")) << r.cpp;
    EXPECT_TRUE(has(r, "return hot::handle_from_this<std::shared_ptr<Plain>>(__self);")) << r.cpp;
    EXPECT_TRUE(has(r, "hot::ShellBase, std::enable_shared_from_this<Node_Shell> {")) << r.cpp;
}

TEST(TypedAccess, BareThisAsAPointerNeedsNoSharedFromThis)
{
    const hotc::TranslateResult r = translate_script(
        "class Node : Unit {\n    public int Id() { return this.Hash(); }\n    public int Hash() { return 1; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r, "enable_shared_from_this")) << r.cpp;
}

// ------------------------------------------------------------------ parameter analysis
TEST(ParamAnalysis, ReadOnlyValueParamIsTheInTrait)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public int Size(Blob b) { return b.Get(); }\n    public int Peek(Blob "
        "b) { return 1; }\n"
        "    public void Grow(Blob b) { b.Add(1); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // A call of a const native member function is not a change (S20b). Libclang gives the constness.
    EXPECT_TRUE(has(r, "static int32_t Box__Size(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__Peek(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    // A non-const member function can change the object: the body gets a copy.
    EXPECT_TRUE(has(r, "static void Box__Grow(Box_Shell* __self, Blob b)")) << r.cpp;
}

// "ref var r = b;" is a writable alias of the parameter: the body gets a copy.
TEST(ParamAnalysis, VarReferenceToAParamMarksItMutated)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public void A(Blob b) { ref var r = b; r.Add(1); }\n"
        "    public int B(Blob b) { return b.Get(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static void Box__A(Box_Shell* __self, Blob b)")) << r.cpp;
}

// The parameter can alias the field "kept". "kept = b" of the same type is a self assignment, but Blob is an
// opaque native class: its assignment can free b when b is a part of kept. The copy stays (HOT-171 review).
TEST(ParamAnalysis, StoredValueParamThatAliasesAFieldIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public Blob kept;\n    public void Keep(Blob b) { this.kept = b; "
        "}\n    public void Keep2(Blob b) { this.kept = b; this.kept.Add(1); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static void Box__Keep(Box_Shell* __self, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__Keep2(Box_Shell* __self, Blob b)")) << r.cpp;
}

TEST(ParamAnalysis, SmallPlainValueIsTheInTrait)
{
    const hotc::TranslateResult r =
        translate_script("[native, value] class Vec3;\nclass Box : Unit {\n    public float Len(Vec3 v) { return 1.0; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static float Box__Len(Box_Shell* __self, hot::In<Vec3> v)")) << r.cpp;
}

TEST(ParamAnalysis, SlotHasTheFormOfTheRule)
{
    const hotc::TranslateResult r =
        translate_script("[native, value] class Blob;\nclass Box : Unit {\n    public int Peek(Blob b) { return 1; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The slot is the state member. It has the form of the rule, and the body reads it as it is.
    EXPECT_TRUE(has(r, "int32_t hot_state_Box::Peek(hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "reinterpret_cast<hot::SlotFn>(&hot_state_Box::Peek)")) << r.cpp;
}

// S20b: the analysis follows a parameter into the script functions that get it by value.
TEST(ParamAnalysis, ParamPassedToAScriptFunctionGetsItsUse)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public void Change(Blob b) { b.Add(1); }\n"
        "    public int Read(Blob b) { return b.Get(); }\n    public void PassChange(Blob b) { this.Change(b); }\n"
        "    public void PassChangeBare(Blob b) { Change(b); }\n    public int PassRead(Blob b) { return this.Read(b); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // Change copies its own parameter before it writes it: the caller needs no copy (HOT-171).
    EXPECT_TRUE(has(r, "static void Box__PassChange(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__PassChangeBare(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__PassRead(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
}

TEST(ParamAnalysis, ParamPassedToAStoringScriptFunctionIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public Blob kept;\n    public void Keep(Blob b) { this.kept = b; }\n"
        "    public void Pass(Blob b) { this.Keep(b); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static void Box__Pass(Box_Shell* __self, Blob b)")) << r.cpp;
}

// A "const T&" can alias a field of the class. When the function writes such a field, it takes a copy.
TEST(ParamAnalysis, ParamThatCanAliasAWrittenFieldIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public Blob cur;\n    public int hp = 0;\n"
        "    public int Swap(Blob b) { this.cur.Add(1); return b.Get(); }\n"
        "    public int Hit(Blob b) { this.hp = 2; return b.Get(); }\n"
        "    public void Inner() { this.cur.Add(2); }\n    public int Deep(Blob b) { this.Inner(); return b.Get(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static int32_t Box__Swap(Box_Shell* __self, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__Hit(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__Deep(Box_Shell* __self, Blob b)")) << r.cpp;
}

TEST(ParamAnalysis, HandleParamThatCanAliasAWrittenFieldIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit {\n    public int size = 3;\n}\nclass Box : Unit {\n    public Squad lead;\n"
        "    public int Set(Squad s) { if (s == null) return 0; this.lead = new Squad(); return s.size; }\n    public int Get(Squad s) { if (s == null) return 0; return s.size; "
        "}\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static int32_t Box__Set(Box_Shell* __self, std::shared_ptr<Squad> s)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__Get(Box_Shell* __self, const std::shared_ptr<Squad>& s)")) << r.cpp;
}

// S20b: "obj.P" on a known native type is the native member, not a property of the class.
// A handle parameter can alias a field of another object. The call "F(slot, slot.lead)" binds the
// parameter to the field. A write to such a field in the function must not change the parameter.
TEST(ParamAnalysis, HandleParamThatCanAliasAFieldOfAnotherObjectIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit {\n    public int size = 3;\n}\nclass Slot : Unit {\n    public Squad lead;\n    public int n = 0;\n}\n"
        "class Box : Unit {\n"
        "    public int Clear(Slot slot, Squad s) { if (slot == null || s == null) return 0; slot.lead = null; return s.size; }\n"
        "    public int Count(Slot slot, Squad s) { if (slot == null || s == null) return 0; slot.n = 2; return s.size; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "std::shared_ptr<Squad> s)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__Count(Box_Shell* __self, const std::shared_ptr<Slot>& slot, const std::shared_ptr<Squad>& s)"))
        << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__Clear(Box_Shell* __self, const std::shared_ptr<Slot>& slot, std::shared_ptr<Squad> s)"))
        << r.cpp;
}

// A mutating call through a member chain of another object can change a field that the parameter
// aliases. The function takes a copy.
TEST(ParamAnalysis, HandleParamThatCanAliasAFieldChangedByAMemberCallIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "class Unit2 : Unit {\n    public int size = 3;\n}\nclass Squad : Unit {\n    public array<Unit2> units;\n}\n"
        "class Box : Unit {\n"
        "    public int Clear(Squad squad, Unit2 u) { if (squad == null || u == null) return 0; squad.units.Clear(); return u.size; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "std::shared_ptr<Unit2> u)")) << r.cpp;
}

// A call to a script function of another object can write a field of that object. The function
// takes a copy of a parameter that can alias the field.
TEST(ParamAnalysis, HandleParamThatCanAliasAFieldWrittenByAScriptCallIsACopy)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit {\n    public int size = 3;\n}\nclass Slot : Unit {\n    public Squad lead;\n"
        "    public void ClearLead() { lead = null; }\n}\n"
        "class Box : Unit {\n"
        "    public int Clear(Slot slot, Squad s) { if (slot == null || s == null) return 0; slot.ClearLead(); return s.size; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "std::shared_ptr<Squad> s)")) << r.cpp;
}

TEST(TypedAccess, PropertyNameOnAKnownNativeTypeIsTheNativeMember)
{
    const hotc::TranslateResult r = translate_script(
        "class Box : Unit {\n    public int N { get; set; }\n"
        "    public int Run(ref Rec r) { r.N = 2; var q = Rec.Get(); if (q == null) return 0; q.N = 3; return r.N + q.N; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "hot::deref(r).N = 2;")) << r.cpp;
    EXPECT_TRUE(has(r, "hot::deref(q).N = 3;")) << r.cpp;
    EXPECT_FALSE(has(r, "shell_of")) << r.cpp;
}

// S25: the analysis follows a parameter into a native function. The signature of libclang tells
// the form: a "const T&" does not store, any other form may store.
TEST(ParamAnalysis, ParamPassedToANativeFunctionFollowsItsSignature)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n"
        "    public void A(Blob b) { ReadBlob(b); }\n    public void B(Blob b) { TakeBlob(b); }\n"
        "    public void C(Blob b) { MoveBlob(b); }\n    public void D(Blob b) { ChangeBlob(b); }\n"
        "    public void E(Blob b) { Both(b); }\n    public void F(Blob b) { Mystery(b); }\n"
        "    public void G(Blob b) { eng.Peek(b); }\n    public void H(Blob b) { eng.Keep(b); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static void Box__A(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__B(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__C(Box_Shell* __self, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__D(Box_Shell* __self, Blob b)")) << r.cpp;
    // A function that takes the argument by value only stores a copy: the rule stays. A change needs a copy.
    // An overload set: the worst form counts.
    EXPECT_TRUE(has(r, "static void Box__E(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__F(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__G(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__H(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
}

TEST(ParamAnalysis, ParamPassedToANativeMemberFunctionFollowsItsSignature)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\n[native, value] class Sink;\n[native, value] class SubSink;\n"
        "class Box : Unit {\n    public Sink sink;\n    public SubSink sub;\n"
        "    public void A(Blob b) { this.sink.Read(b); }\n    public void B(Blob b) { this.sink.Keep(b); }\n"
        "    public void C(Blob b, Sink s) { s.Read(b); }\n    public void D(Blob b, Sink s) { s.Keep(b); }\n"
        "    public void E(Blob b) { this.sub.Read(b); }\n    public void F(Blob b) { this.sub.Keep(b); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static void Box__A(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__B(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__C(Box_Shell* __self, hot::In<Blob> b, ")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__D(Box_Shell* __self, hot::In<Blob> b, ")) << r.cpp;
    // The member function comes from a native base class.
    EXPECT_TRUE(has(r, "static void Box__E(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__F(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
}

// S25: a call on a script handle uses the declared method of the script class.
TEST(ParamAnalysis, ParamPassedToAMethodOfAScriptHandleFollowsTheMethod)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\n"
        "class Squad : Unit {\n    public Blob kept;\n    public Squad mate;\n"
        "    public void Take(Blob b) { this.kept = b; }\n    public int Look(Blob b) { return b.Get(); }\n"
        "    public void Change(Blob b) { b.Add(1); }\n    public virtual void Over(Blob b) { }\n"
        "    public void Link(Squad s) { this.mate = s; }\n    public int Count(Squad s) { return 1; }\n}\n"
        "class Box : Unit {\n    public Squad lead;\n"
        "    public int A(Squad s, Blob b) { if (s == null) return 0; return s.Look(b); }\n    public void B(Squad s, Blob b) { if (s == null) return; s.Take(b); }\n"
        "    public void C(Squad s, Blob b) { if (s == null) return; s.Change(b); }\n    public void D(Squad s, Blob b) { if (s == null) return; s.Over(b); }\n"
        "    public int E(Blob b) { Squad t = this.lead; if (t == null) return 0; return t.Look(b); }\n    public void F(Blob b) { Squad t = this.lead; if (t == null) return; t.Take(b); }\n"
        "    public int G(Squad s, Squad t) { if (s == null) return 0; return s.Count(t); }\n    public void H(Squad s, Squad t) { if (s == null) return; s.Link(t); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static int32_t Box__A(Box_Shell* __self, const std::shared_ptr<Squad>& s, hot::In<Blob> b)"))
        << r.cpp;
    // B and F: Take writes the field "kept" of the type of b. Since HOT-174 the closure sees it, and the self
    // assignment "kept = b" in the callee is not recognized through a call: the copy stays (safe, not minimal).
    EXPECT_TRUE(has(r, "static void Box__B(Box_Shell* __self, const std::shared_ptr<Squad>& s, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__C(Box_Shell* __self, const std::shared_ptr<Squad>& s, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__D(Box_Shell* __self, const std::shared_ptr<Squad>& s, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__E(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__F(Box_Shell* __self, Blob b)")) << r.cpp;
    // A handle argument: a read keeps "const Handle&", a store takes a copy.
    EXPECT_TRUE(has(r,
        "static int32_t Box__G(Box_Shell* __self, const std::shared_ptr<Squad>& s, const std::shared_ptr<Squad>& t)"))
        << r.cpp;
    // H: both handles are copies, and the copies are needed. Link writes the handle field "mate" of s. The
    // argument t can be a handle slot inside the old mate: the write frees the old mate, and t dangles when H
    // uses it later (also if Link copies its own parameter). s can be the slot "mate" of its own object.
    EXPECT_TRUE(
        has(r, "static void Box__H(Box_Shell* __self, std::shared_ptr<Squad> s, std::shared_ptr<Squad> t)"))
        << r.cpp;
}

// S25: a call of a local lambda follows the parameter into the body of the lambda.
TEST(ParamAnalysis, ParamPassedToALocalLambdaFollowsTheLambda)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Box : Unit {\n    public Blob kept;\n"
        "    public int A(Blob b) { var f = (Blob x) => { return x.Get(); }; return f(b); }\n"
        "    public void B(Blob b) { var f = (Blob x) => { x.Add(1); }; f(b); }\n"
        "    public void C(Blob b) { var f = (Blob x) => { this.kept = x; }; f(b); }\n"
        "    public int D(Blob b) { var f = (Blob x) => { return 1; }; return f(1); }\n"
        "    public void E(Blob b) { var f = (Blob x) => { return x.Get(); }; var g = f; g(b); }\n"
        "    public int F(Blob b, int n) { var f = (Blob x) => { return x.Get(); }; return b.Get() + n; }\n"
        "    public int G(Blob b) { var f = () => { return b.Get(); }; return f(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static int32_t Box__A(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__B(Box_Shell* __self, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static void Box__C(Box_Shell* __self, Blob b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__D(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    // A callable that the analysis does not see: the rule stays.
    EXPECT_TRUE(has(r, "static void Box__E(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
    EXPECT_TRUE(has(r, "static int32_t Box__F(Box_Shell* __self, hot::In<Blob> b, int32_t n)")) << r.cpp;
    // A lambda that captures the parameter copies it: the rule stays.
    EXPECT_TRUE(has(r, "static int32_t Box__G(Box_Shell* __self, hot::In<Blob> b)")) << r.cpp;
}

// "f.Tick()" is no write of f only when the class of f has no native base: the native base can have the
// function "Tick" too (HOT-171 review).
TEST(ParamAnalysis, ReadOnlyCallOnAClassWithANativeBaseIsAWrite)
{
    const hotc::TranslateResult r = translate_script(
        "[native, value] class Blob;\nclass Player : Unit {\n    public Blob kept;\n    public void Tick() { }\n}\n"
        "class Box : Unit {\n    public Player f;\n    public void Use(Blob b) { f.Tick(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "static void Box__Use(Box_Shell* __self, Blob b)")) << r.cpp;
}
