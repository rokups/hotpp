// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the stub "class *;", "default_handle", the warnings and the preludes (design 7.10.2, 7.10.3).
#include "hot/hotc_lib.h"
#include "support/check_translate_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace check_translate_test;

TEST(DefaultHandleTranslation, AClassGetsTheDefaultHandleAndPlainDataStaysAValue)
{
    const hotc::TranslateResult r =
        check_translate("", "    public $Mesh m;\n    public Vec3 v;\n    public Plain p;\n    public void Make() { this.m = new Mesh(); }\n",
            {{"public engine.prelude", kDefaultShared}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    public std::shared_ptr<Mesh> m;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    public Vec3 v;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    public Plain p;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "__st->m = std::make_shared<Mesh>();")) << r.cpp;
}

TEST(DefaultHandleTranslation, TheStubInTheScriptWorks)
{
    const hotc::TranslateResult r =
        check_translate(kDefaultShared, "    public void Take(Mesh m) { }\n    public $Mesh Get() { return null; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Mesh>& m")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Mesh> Foo__Get(")) << r.cpp;
}

TEST(DefaultHandleTranslation, ACustomDefaultHandleWorks)
{
    const hotc::TranslateResult r =
        check_translate("[native, default_handle(\"Arrow<$T>\")] class *;\n", "    public $Mesh m;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    public Arrow<Mesh> m;\n")) << r.cpp;
}

TEST(DefaultHandleTranslation, ExactStubAndPatternStubBeatTheFallback)
{
    const hotc::TranslateResult r = check_translate(std::string(kDefaultShared)
            + "[native, value] class std.vector<*>;\n[native, handle(\"Arrow<$T>\")] class Weapon;\n",
        "    public $Mesh m;\n    public $Weapon w;\n    public std.vector<int> v;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    public std::shared_ptr<Mesh> m;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    public Arrow<Weapon> w;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    public std::vector<int32_t> v;\n")) << r.cpp;
}

TEST(DefaultHandleTranslation, ValueStubOnAStandardTypeBeatsTheFallback)
{
    const hotc::TranslateResult r = check_translate("", "    public std.string s;\n",
        {{"public engine.prelude", std::string(kDefaultShared) + "[native, value] class std.string;\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    public std::string s;\n")) << r.cpp;
}

TEST(DefaultHandleTranslation, WithoutTheStubAClassHasNoHandle)
{
    const hotc::TranslateResult r = check_translate("", "    public Mesh m;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    public Mesh m;\n")) << r.cpp;
}

TEST(DefaultHandleTranslation, ValueOnStarIsAnError)
{
    const hotc::TranslateResult r = check_translate("[native, value] class *;\n", "");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "t.hot:2:1: error: 'value' is not allowed on 'class *'")) << r.diagnostics;
}

TEST(DefaultHandleTranslation, TwoStarsInOneFileAreAnError)
{
    const hotc::TranslateResult r =
        check_translate(std::string(kDefaultShared) + "[native, default_handle(\"Arrow<$T>\")] class *;\n", "");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "t.hot:3:1: error: only one 'class *'")) << r.diagnostics;
}

TEST(DefaultHandleTranslation, TwoConflictingStubsInOneFileAreAnError)
{
    const hotc::TranslateResult r =
        check_translate("[native, value] class Plain;\n[native, handle(\"Arrow<$T>\")] class Plain;\n", "");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "t.hot:3:1: error: duplicate stub for 'Plain'")) << r.diagnostics;
}

// A later stub with the same key merges into the rule. A new storage replaces the old one silently.
TEST(DefaultHandleTranslation, ScriptStubReplacesTheStorageOfAPreludeStub)
{
    const hotc::TranslateResult r = check_translate("[native, handle(\"std::shared_ptr<$T>\")] class Weapon;\n",
        "    public $Weapon w;\n", {{"public engine.prelude", "[native, value] class Weapon;\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.diagnostics.empty()) << r.diagnostics;
    EXPECT_TRUE(r.warnings.empty()) << r.warnings;
    EXPECT_TRUE(has(r.cpp, "    public std::shared_ptr<Weapon> w;\n")) << r.cpp;
}

TEST(DefaultHandleTranslation, ScriptStarOverridesTheDefaultHandleOfAPrelude)
{
    const hotc::TranslateResult r = check_translate(
        "[native, default_handle(\"Arrow<$T>\")] class *;\n", "    public $Mesh m;\n", {{"public engine.prelude", kDefaultShared}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.warnings.empty()) << r.warnings;
    EXPECT_TRUE(has(r.cpp, "    public Arrow<Mesh> m;\n")) << r.cpp;
}

// A later "class *" without "default_handle" keeps the default handle of the earlier one.
TEST(DefaultHandleTranslation, ALaterStarKeepsTheDefaultHandleThatItDoesNotState)
{
    const hotc::TranslateResult r = check_translate("", "    public $Mesh m;\n",
        {{"public lib.prelude", kDefaultShared}, {"user.prelude", "[cpp_overrides(\"Tick\")] class *;\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.warnings.empty()) << r.warnings;
    EXPECT_TRUE(has(r.cpp, "    public std::shared_ptr<Mesh> m;\n")) << r.cpp;
}

// The merged rule must be valid. The error is at the later stub and names the earlier rule.
TEST(DefaultHandleTranslation, AnInvalidMergedRuleIsAnErrorAtTheLaterStub)
{
    const hotc::TranslateResult r = check_translate("", "    public $Weapon w;\n",
        {{"public lib.prelude", "[native, value] class Weapon;\n"},
            {"public user.prelude", "[native, weak_handle(\"Arrow<$T>\")] class Weapon;\n"}});
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "user.prelude:1:1: error: 'weak_handle' needs a 'handle'")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "an earlier stub for 'Weapon'")) << r.diagnostics;
}

// A new handle does not keep the weak handle of the old handle silently.
TEST(DefaultHandleTranslation, ANewHandleNeedsANewWeakHandle)
{
    const hotc::TranslateResult r = check_translate("", "    public $Weapon w;\n",
        {{"public lib.prelude", "[native, handle(\"Arrow<$T>\"), weak_handle(\"Dart<$T>\")] class Weapon;\n"},
            {"public user.prelude", "[native, handle(\"std::shared_ptr<$T>\")] class Weapon;\n"}});
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "user.prelude:1:1: error: the stub for 'Weapon': the new 'handle'")) << r.diagnostics;
    // An empty string clears the inherited weak handle.
    const hotc::TranslateResult ok = check_translate("", "    public $Weapon w;\n",
        {{"public lib.prelude", "[native, handle(\"Arrow<$T>\"), weak_handle(\"Dart<$T>\")] class Weapon;\n"},
            {"public user.prelude", "[native, handle(\"std::shared_ptr<$T>\"), weak_handle(\"\")] class Weapon;\n"}});
    ASSERT_TRUE(ok.ok) << ok.diagnostics;
    EXPECT_TRUE(has(ok.cpp, "    public std::shared_ptr<Weapon> w;\n")) << ok.cpp;
}

TEST(DefaultHandleTranslation, ALaterPreludeOverridesAnEarlierOneWithoutAWarning)
{
    const hotc::TranslateResult r = check_translate("", "    public $Weapon w;\n    public $Mesh m;\n",
        {{"public a.prelude", std::string(kDefaultShared) + "[native, value] class Weapon;\n"},
            {"public b.prelude",
                "[native, default_handle(\"Arrow<$T>\")] class *;\npublic [native, handle(\"Arrow<$T>\")] class Weapon;\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.warnings.empty()) << r.warnings;
    EXPECT_TRUE(has(r.cpp, "    public Arrow<Weapon> w;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    public Arrow<Mesh> m;\n")) << r.cpp;
}

TEST(DefaultHandleTranslation, ThePreludeTextChangesTheOutputThroughOneSession)
{
    // The cache holds the facts of the headers only. The prelude is read on every call.
    hotc::TranslatorSession session;
    const auto run = [&](const std::string& prelude)
    { return check_translate("", "    public Weapon w;\n", {{"public engine.prelude", prelude}}, true, &session); };
    const hotc::TranslateResult a = run("[native, value] class Weapon;\n");
    const hotc::TranslateResult b = run("[native, handle(\"std::shared_ptr<$T>\")] class Weapon;\n");
    const hotc::TranslateResult c = run("[native, value] class Weapon;\n");
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_TRUE(has(a.cpp, "    public Weapon w;\n"));
    EXPECT_TRUE(has(b.cpp, "    public std::shared_ptr<Weapon> w;\n"));
    EXPECT_EQ(a.cpp, c.cpp);
    // The handle stub of run b asks one new question: one more parse. Run c asks nothing new.
    EXPECT_EQ(session.parse_count(), 2);
}

TEST(DefaultHandleTranslation, TheFactsOfUsedTypesComeFromTheSessionCache)
{
    hotc::TranslatorSession session;
    const auto run = [&]
    { return check_translate("", "    public $Mesh m;\n", {{"public engine.prelude", kDefaultShared}}, true, &session); };
    ASSERT_TRUE(run().ok);
    ASSERT_TRUE(run().ok);
    EXPECT_EQ(session.parse_count(), 1);
}

// HOT-116: a lambda of a class with a custom weak handle captures the owner with that weak type.
// The class with a std::shared_ptr handle keeps the plain form.
TEST(DefaultHandleTranslation, ALambdaCapturesTheOwnerWithTheWeakHandleOfTheClass)
{
    const char* body = "    int n;\n    void F() { var g = () => { n = n + 1; }; g(); }\n";
    const hotc::TranslateResult custom = check_translate(
        "[native, handle(\"Arrow<$T>\"), weak_handle(\"Dart<$T>\")] class Widget;\n", body);
    ASSERT_TRUE(custom.ok) << custom.diagnostics;
    EXPECT_TRUE(has(custom.cpp, "hot::owner_cap<Dart<Foo_Shell>>(__self)")) << custom.cpp;
    const hotc::TranslateResult shared = check_translate("[native, handle(\"std::shared_ptr<$T>\")] class Widget;\n", body);
    ASSERT_TRUE(shared.ok) << shared.diagnostics;
    EXPECT_TRUE(has(shared.cpp, "hot::owner_cap")) << shared.cpp;
}
