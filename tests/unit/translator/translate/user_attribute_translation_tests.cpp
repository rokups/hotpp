// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for user attributes (design 15): "struct A : Attribute", "[A(args)]" on a type, the type
// records and the Type API.
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

hotc::TranslateResult attr_translate(const std::string& script)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    return hotc::translate(temp_options(dir, "using \"w.h\";\n" + script));
}

const char* kInfo = "enum Kind { A, B }\n"
                    "struct Info : Attribute { public std.string Category = \"General\"; public int Order; public Kind K; }\n";

} // namespace

const char* kUses = "[Info(\"AI\", Order = 2)] class Foo : Widget { public Foo(int x) { } }\n"
                    "[Info] enum Mode { X }\n"
                    "struct Plain { public int v; }\n";

TEST(UserAttributeTranslation, EachTypeGetsARecordAndEachUseAConstant)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + kUses);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "v.Category = \"AI\";\n        v.Order = 2;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot_tattrs_Foo[] = {{\"Info\", &hot_attr_Foo_Info}, {nullptr, nullptr}};")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot_tsupers_Foo[] = {\"Foo\", typeid(Widget).name(), nullptr};")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot_trec_Foo{\"Foo\", nullptr, hot_tsupers_Foo, hot_tattrs_Foo, &Foo_record, hot_tcasts_Foo};"))
        << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot_trec_Mode{\"Mode\", nullptr, hot_tsupers_Mode, hot_tattrs_Mode, nullptr};")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot_trec_Plain{\"Plain\", nullptr, hot_tsupers_Plain, nullptr, nullptr, nullptr};")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "reg.add_type(&hot_trec_Foo);")) << r.cpp;
}

TEST(UserAttributeTranslation, TypeApiFormsLowerToRuntimeCalls)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + kUses
        + "class Bar : Widget { public void Run() {\n"
          "    Type t = typeof(Foo);\n"
          "    std.string n = t.Name;\n"
          "    Type b = t.BaseType;\n"
          "    bool h = t.Has<Info>();\n"
          "    Info i = t.Get<Info>();\n"
          "    foreach (Type x in Types.With<Info>()) { std.string m = x.Name; }\n"
          "    Widget w = t.New<Widget>(3);\n"
          "} }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "using Type = ::hot::Type;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_of(\"Foo\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_name(t)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_base(t)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_has(t, \"Info\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::nonnull(hot::type_get_value<Info>(t, \"Info\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::types_with(\"Info\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_name(x)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_new_as<std::shared_ptr<Widget>>(t, typeid(Widget).name(), 3)")) << r.cpp;
}

TEST(UserAttributeTranslation, ATagThatNamesAnAttributeStructIsAUse)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + "[Info] class Foo : Widget { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot_tattrs_Foo[] = {{\"Info\", &hot_attr_Foo_Info}")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "Foo_record.attributes")) << r.cpp;
}

TEST(UserAttributeTranslation, TheTypeArgumentMustBeAnAttribute)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + kUses
        + "class Bar : Widget { public void Run() { Type t = typeof(Foo); bool h = t.Has<Plain>(); } }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the type argument must be an attribute: a 'struct A : Attribute'")) << r.diagnostics;
}

TEST(UserAttributeTranslation, NewNeedsAClass)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + kUses
        + "class Bar : Widget { public void Run() { Type t = typeof(Foo); var p = t.New<Plain>(); } }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'New' makes an object of a class: 'Plain' is a struct")) << r.diagnostics;
}

TEST(UserAttributeTranslation, TypeofResultAndVarListAreTypeValues)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + kUses
        + "class Bar : Widget { public void Run() {\n"
          "    std.string n = typeof(Foo).Name;\n"
          "    bool h = typeof(Foo).Has<Info>();\n"
          "    Info i = typeof(Foo).Get<Info>();\n"
          "    Type b = typeof(Foo).BaseType;\n"
          "    var w = typeof(Foo).New<Widget>(3);\n"
          "    var all = Types.With<Info>();\n"
          "    foreach (var y in Types.With<Info>()) { std.string m = y.Name; }\n"
          "    foreach (var z in all) { bool k = z.Has<Info>(); }\n"
          "} }\n");
    if (std::getenv("HOT_DUMP"))
        std::fprintf(stderr, "%s\n", r.cpp.c_str());
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::type_name(hot::type_of(\"Foo\"))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_has(hot::type_of(\"Foo\"), \"Info\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_get_value<Info>(hot::type_of(\"Foo\"), \"Info\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_base(hot::type_of(\"Foo\"))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_new_as<std::shared_ptr<Widget>>(hot::type_of(\"Foo\")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_name(y)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::type_has(z, \"Info\")")) << r.cpp;
}

TEST(UserAttributeTranslation, AScriptTypeNamedTypeHidesTheBuiltIn)
{
    const hotc::TranslateResult e = attr_translate("enum Type { A, B }\nstd.string F(Type t) => t.ToString();\n");
    ASSERT_TRUE(e.ok) << e.diagnostics;
    EXPECT_FALSE(has(e.cpp, "using Type = ::hot::Type;")) << e.cpp;
    EXPECT_FALSE(has(e.cpp, "hot::type_name")) << e.cpp;
    const hotc::TranslateResult c
        = attr_translate("class Type { public std.string Name; }\nstd.string G(Type t) => t.Name;\n");
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_FALSE(has(c.cpp, "hot::type_name")) << c.cpp;
}

TEST(UserAttributeTranslation, NativeBasesAndPrivateClassesGetRecords)
{
    const hotc::TranslateResult r = attr_translate(std::string(kInfo) + kUses + "private class Hidden : Widget { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "reg.add_type(&hot_trec_Hidden);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return static_cast<Widget*>(static_cast<Foo_Shell*>(s));")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "&Foo_record, hot_tcasts_Foo};")) << r.cpp;
}

TEST(UserAttributeTranslation, AStubTagAndAnAttributeStructWithOneNameAreAmbiguous)
{
    const hotc::TranslateResult r
        = attr_translate("[attribute] class Info;\nstruct Info : Attribute { public int Order; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the attribute name 'Info' is ambiguous")) << r.diagnostics;
}

