// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the arrow lambda.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

TEST(LambdaTranslation, ArrowLambdaBecomesABoxLambdaThatCapturesByValue)
{
    const hotc::TranslateOptions o = engine_options("timer_v1.hot", 1);
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The body lambda has no capture. The capture tuple holds "__self".
    EXPECT_NE(r.cpp.find("hot::make_lambda_deduced<__LamTag_0>(GEN, hot::caps(hot::owner_cap(__self)), []([[maybe_unused]] auto& __c) "
                         "{ [[maybe_unused]] auto* __self = std::get<0>(__c).raw; {"),
        std::string::npos)
        << r.cpp;
    // The tag struct is in the line of the live flag, so the line numbers do not move.
    // The hash of the script struct layouts comes first. The unit has no struct: the hash of "".
    EXPECT_NE(r.cpp.find("static uint32_t hot_live = 0; namespace { "
                         "constexpr const char* hot_lambda_layout = \"cbf29ce484222325\"; struct __LamTag_0 { "
                         "static constexpr const char* key = \"timer_v1:Beeper::arm/#0\"; "
                         "static constexpr const char* what = \"Beeper::arm lambda\"; "
                         "static constexpr const char* names[] = {\"__self\", nullptr}; "
                         "static constexpr const char* aliases[] = {nullptr}; "
                         "static const uint32_t* live() { return &hot_live; } "
                         "static const char* layout() { return hot_lambda_layout; } }; }\n"),
        std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("hot::flush_lambdas(reg);"), std::string::npos) << r.cpp;
    // The body uses self and a new state pointer, not the pointer of the outer function.
    EXPECT_NE(r.cpp.find("auto* __st = state_of(__self);\n#line 15"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("__st->fired = __st->fired + 1;"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("=>"), std::string::npos);
}

// HOT-126: a lambda in an instance method always has the owner slot. The tag tells that the body does not use it.
TEST(LambdaTranslation, ALambdaWithoutThisKeepsTheOwnerSlotAndTheTagSaysUnused)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir, lambda_script("        var f = (int x) => x + 1;")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("static constexpr bool owner_used = false; static constexpr const char* names[] = {\"__self\", nullptr};"),
        std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("hot::caps(hot::owner_cap(__self))"), std::string::npos) << r.cpp;
}

// A lambda that calls only an inherited native method needs the object: the tag has no owner_used = false.
TEST(LambdaTranslation, ALambdaThatCallsAnInheritedNativeMethodUsesTheOwner)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r =
        hotc::translate(temp_options(dir, lambda_script("        var f = (int x) => { Update(1.0f); return x; };")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("owner_used"), std::string::npos) << r.cpp;
}

// HOT-117: a class with no native base can define Clone(). It replaces the default copy.
TEST(CloneTranslation, ACloneOfTheClassMakesTheHookAndTheRecordEntry)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(temp_options(
        dir, "class Pt {\n    public int x = 0;\n    public Value<Pt> Clone() { Value<Pt> p = new Pt(); p.x = x; return p; }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("clone_hook(const hot::ShellBase* s)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Pt_record.clone = &"), std::string::npos) << r.cpp;
}

// Optimized AOT code has no clone constructor and no hook: a written Clone() is a plain call there.
TEST(CloneTranslation, OptimizedAotCallsAWrittenCloneAsAMethod)
{
    TempDir dir;
    const std::string text = "class Pt {\n    public int x = 0;\n    public Value<Pt> Clone() { Value<Pt> p = new Pt(); p.x = x; return p; }\n"
                             "    public void run() { Value<Pt> a = new Pt(); Value<Pt> b = a.Clone(); b.x = 2; }\n}\n";
    hotc::TranslateOptions o = temp_options(dir, text);
    o.aot = true;
    o.aot_optimized = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("clone_hook"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Pt__Clone("), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("as_value<Pt>"), std::string::npos) << r.cpp;
}

// HOT-136: the frame of an async method holds a handle, so a struct (no handle) cannot have one.
TEST(AsyncTranslation, AnAsyncMethodOfAStructIsAnError)
{
    TempDir dir;
    hotc::TranslateOptions o = temp_options(dir, "struct S {\n    public int x = 0;\n    public async void Run() { await hot.yield(); }\n}\n");
    o.std_version = "c++20";
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("'async' is only valid on a class method"), std::string::npos) << r.diagnostics;
}

// HOT-137: a raw pointer local that an await suspended is not valid until it gets a new value.
namespace
{
std::string await_ptr_diag(const std::string& body, bool* ok = nullptr)
{
    TempDir dir;
    hotc::TranslateOptions o = temp_options(
        dir, "class Cell {\n    public int x = 0;\n}\nclass Runner {\n    public int q = 0;\n    public async void Run() {\n        int v = 0;\n"
            + body + "    }\n}\n");
    o.std_version = "c++20";
    const hotc::TranslateResult r = hotc::translate(o);
    if (ok)
        *ok = r.ok;
    return r.diagnostics;
}
const char* const kAwaitPtrMsg = "is used after 'await'";
} // namespace

TEST(AwaitPtrTranslation, ReadAfterAwaitIsAnError)
{
    bool ok = true;
    const std::string d = await_ptr_diag("        int* p = &v;\n        await hot.yield();\n        *p = 1;\n", &ok);
    EXPECT_FALSE(ok);
    EXPECT_NE(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

TEST(AwaitPtrTranslation, AssignAfterAwaitMakesItValid)
{
    bool ok = false;
    const std::string d = await_ptr_diag(
        "        int* p = &v;\n        await hot.yield();\n        p = &v;\n        if (p != null) { *p = 1; }\n", &ok);
    EXPECT_EQ(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

TEST(AwaitPtrTranslation, ReadBeforeAwaitAndHandleStayValid)
{
    const std::string d = await_ptr_diag(
        "        int* p = &v;\n        if (p != null) { *p = 1; }\n        $Cell h = new $Cell();\n"
        "        await hot.yield();\n        h.x = 2;\n");
    EXPECT_EQ(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

TEST(AwaitPtrTranslation, AwaitInALoopCountsForTheNextStep)
{
    const std::string d = await_ptr_diag(
        "        int* p = &v;\n        for (int i = 0; i < 3; i = i + 1) {\n            if (p != null) { *p = i; }\n"
        "            await hot.yield();\n        }\n");
    EXPECT_NE(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

TEST(AwaitPtrTranslation, AssignAfterTheAwaitInALoopIsValid)
{
    const std::string d = await_ptr_diag(
        "        int* p = &v;\n        for (int i = 0; i < 3; i = i + 1) {\n            if (p != null) { *p = i; }\n"
        "            await hot.yield();\n            p = &v;\n        }\n");
    EXPECT_EQ(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

TEST(AwaitPtrTranslation, AwaitInABranchThatReturnsDoesNotCount)
{
    const std::string d = await_ptr_diag(
        "        int* p = &v;\n        if (p == null) {\n            await hot.yield();\n            return;\n        }\n"
        "        if (p != null) { *p = 1; }\n");
    EXPECT_EQ(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

TEST(AwaitPtrTranslation, NameOfADeadLocalIsAnotherVariable)
{
    const std::string d = await_ptr_diag(
        "        if (v == 0) {\n            int* q = &v;\n            await hot.yield();\n        }\n        int y = this.q;\n"
        "        int z = q;\n");
    EXPECT_EQ(d.find(kAwaitPtrMsg), std::string::npos) << d;
}

// HOT-136: the optimized AOT code holds the object too: the coroutine takes the handle as a parameter.
TEST(AsyncTranslation, OptimizedAotTaskHoldsItsObject)
{
    TempDir dir;
    hotc::TranslateOptions o = temp_options(
        dir, "class Runner {\n    public int n = 0;\n    public async void Run() { await hot.yield(); this.n = 1; }\n}\n");
    o.std_version = "c++20";
    o.aot = true;
    o.aot_optimized = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("[[maybe_unused]] std::shared_ptr<Runner> __hold"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::hold_this<std::shared_ptr<Runner>>(__self)"), std::string::npos) << r.cpp;
}

// HOT-138: a destructor must not throw, so a lambda in it has no frame guard.
TEST(LambdaTranslation, LambdaInADestructorHasNoFrameGuard)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"w.h\";\nclass Foo : Widget {\n    public int n = 0;\n    public ~Foo() { var f = (int x) => x + 1; n = f(1); }\n"
        "    public void run() { var g = (int x) => x + 2; n = g(1); }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    size_t count = 0;
    for (size_t at = r.cpp.find("FrameGuard __hot_frame;"); at != std::string::npos; at = r.cpp.find("FrameGuard __hot_frame;", at + 1))
        ++count;
    // The guards: the member run and its lambda. The destructor and its lambda have none.
    EXPECT_EQ(count, 2u) << r.cpp;
}

// The Clone() of a child replaces the Clone() of a plain base, but not a virtual one.
TEST(CloneTranslation, AChildCloneHidesAPlainBaseCloneButNotAVirtualOne)
{
    TempDir dir;
    const hotc::TranslateResult ok = hotc::translate(temp_options(
        dir, "class Base {\n    public Value<Base> Clone() { return new Base(); }\n}\nclass Sub : Base {\n    public Value<Sub> Clone() { return new Sub(); }\n}\n"));
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
    const hotc::TranslateResult bad = hotc::translate(temp_options(
        dir, "class Base {\n    public virtual Value<Base> Clone() { return new Base(); }\n}\nclass Sub : Base {\n    public Value<Sub> Clone() { return new Sub(); }\n}\n"));
    EXPECT_FALSE(bad.ok);
    EXPECT_NE(bad.diagnostics.find("hides the virtual function of Base"), std::string::npos) << bad.diagnostics;
}

// Optimized AOT code has no hook: a Clone() in a class hierarchy is an error there, a lone class works.
TEST(CloneTranslation, OptimizedAotRejectsACloneInAHierarchy)
{
    TempDir dir;
    hotc::TranslateOptions o = temp_options(
        dir, "class Base {\n    public Value<Base> Clone() { return new Base(); }\n}\nclass Sub : Base {\n    public Value<Sub> Clone() { return new Sub(); }\n}\n");
    o.aot = true;
    o.aot_optimized = true;
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("user Clone() in a class hierarchy is not supported in optimized AOT"), std::string::npos)
        << r.diagnostics;
}

TEST(CloneTranslation, ACloneThatReturnsAnotherClassIsAnError)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(temp_options(
        dir, "class Pt {\n    public int x = 0;\n    public int Clone() { return x; }\n}\n"));
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("Clone() of class 'Pt' must return 'Value<Pt>'"), std::string::npos) << r.diagnostics;
    // The plain name is the handle: a Clone() gives a value.
    const hotc::TranslateResult h = hotc::translate(temp_options(
        dir, "class Pt {\n    public int x = 0;\n    public Pt Clone() { return new Pt(); }\n}\n"));
    EXPECT_FALSE(h.ok);
    EXPECT_NE(h.diagnostics.find("Clone() of class 'Pt' must return 'Value<Pt>'"), std::string::npos) << h.diagnostics;
}

TEST(CloneTranslation, AChildWithoutCloneOfABaseWithCloneIsAnError)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(temp_options(
        dir, "class Base {\n    public Value<Base> Clone() { return new Base(); }\n}\nclass Sub : Base {\n    public int y = 0;\n}\n"));
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("class 'Sub' must define Clone(): its base 'Base' defines Clone()"), std::string::npos)
        << r.diagnostics;
}

TEST(LambdaTranslation, ParametersGetTypesAndPointersUseArrow)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(
        temp_options(dir, lambda_script("        var f = (float x, int* q) => { if (q == null) return; q.foo(); this.n = x; };")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::caps(hot::owner_cap(__self)), []([[maybe_unused]] auto& __c, float x, int32_t* q)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::deref(q).foo();"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("__st->n = hot::float_to_int<int32_t>(x);"), std::string::npos) << r.cpp;
}

TEST(LambdaTranslation, ParameterWithoutTypeIsAuto)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r =
        hotc::translate(temp_options(dir, lambda_script("        var f = (x, int y) => { };")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The lambda has no signature of its own: the deferred form waits for the target type.
    EXPECT_NE(r.cpp.find("hot::make_lambda_deferred<__LamTag_0>(GEN, hot::caps(hot::owner_cap(__self)), []([[maybe_unused]] auto& __c, auto x, int32_t y)"),
        std::string::npos)
        << r.cpp;
}

// A static method has no "__self". Its lambda has no state pointer.
TEST(LambdaTranslation, LambdaInAStaticMethodHasNoSelf)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"w.h\";\nclass Foo : Widget {\n    public int n = 0;\n"
        "    public static int run(int k) {\n        var f = () => { return k + 1; };\n        return f();\n    }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("Foo.run lambda"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("state_of(__self)"), std::string::npos) << r.cpp;
}

// The key and the alias keys of the lambda go into the tag struct of the lambda.
TEST(LambdaTranslation, TagHoldsTheKeyAndTheAliasKeys)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        lambda_script("        var f = [name(\"tick\"), alias(\"old\"), alias(\"older\")] () => { this.n = 1; };")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("key = \"" + std::string("t:Foo::run/n:tick") + "\";"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("aliases[] = {\"t:Foo::run/n:old\", \"t:Foo::run/n:older\", nullptr};"), std::string::npos)
        << r.cpp;
}

// The capture tuple holds the outer names that the body uses, in a fixed order: "__self" first.
// An inner lambda is a capture of the outer one through its own tuple.
TEST(LambdaTranslation, NestedLambdaCapturesThroughTheOuterTuple)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        lambda_script("        int k = 3;\n"
                      "        var add = (int x) => x + k;\n"
                      "        var outer = (int y) => { var g = (int z) => add(z) + y; return g(1); };\n"
                      "        this.n = outer(2);")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::make_lambda_deduced<__LamTag_0>(GEN, hot::caps(hot::owner_cap(__self), k), []([[maybe_unused]] auto& __c, int32_t x)"),
        std::string::npos)
        << r.cpp;
    // The inner lambda is lowered first. It captures the closure "add" and the parameter "y". A
    // call of a captured closure counts as a write, so "add" is a shared cell.
    EXPECT_NE(r.cpp.find("hot::make_lambda_deduced<__LamTag_1>(GEN, hot::caps(hot::owner_cap(__self), __cell_add, y), []([[maybe_unused]] auto& __c, int32_t z)"),
        std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("hot::make_lambda_deduced<__LamTag_2>(GEN, hot::caps(hot::owner_cap(__self), __cell_add), []([[maybe_unused]] auto& __c, int32_t y)"),
        std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("names[] = {\"__self\", \"__cell_add\", \"y\", nullptr};"), std::string::npos) << r.cpp;
}

// A lambda that writes a local captures the shared cell, not the value.
TEST(LambdaTranslation, WrittenLocalIsACellCapture)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(
        temp_options(dir, lambda_script("        int c = 0;\n        var inc = () => { c += 1; };\n        inc();\n        this.n = c;")));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::caps(hot::owner_cap(__self), __cell_c), []([[maybe_unused]] auto& __c) { [[maybe_unused]] auto* __self = std::get<0>(__c).raw; "
                         "[[maybe_unused]] auto& __cell_c = std::get<1>(__c); { "
                         "HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; [[maybe_unused]] auto& c = *__cell_c;"),
        std::string::npos)
        << r.cpp;
}

// A lambda of a static method has no "__self". With no capture the tuple is empty.
TEST(LambdaTranslation, LambdaWithoutCapturesHasAnEmptyTuple)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"w.h\";\nclass Foo : Widget {\n    public int n = 0;\n"
        "    public static int run(int k) {\n        var f = (int x) => { return x + 1; };\n        return f(k);\n    }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::make_lambda_deduced<__LamTag_0>(GEN, hot::caps(), []([[maybe_unused]] auto& __c, int32_t x) { HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame; return x + 1; })"),
        std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("names[] = {nullptr};"), std::string::npos) << r.cpp;
}
