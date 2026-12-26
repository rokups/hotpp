// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the reload hooks: onReload(OldState) and convert_<field>.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <regex>
#include <string>
#include <vector>

using namespace translator_test;

namespace
{

hotc::TranslateResult translate_class(const std::string& members)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    return hotc::translate(temp_options(dir, "using \"w.h\";\nclass Foo : Widget {\n" + members + "\n}\n"));
}

void expect_error(const std::string& members, const std::string& msg)
{
    const hotc::TranslateResult r = translate_class(members);
    EXPECT_FALSE(r.ok) << members;
    EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << members << "\n" << r.diagnostics;
}

} // namespace

TEST(ReloadHookTranslation, OnReloadGetsNoSlotAndGoesToTheRecord)
{
    const hotc::TranslateResult r = translate_class(
        "    public float hp = 1.0;\n"
        "    public void onReload(OldState old) { if (old.has(\"x\")) this.hp = old.get<float>(\"x\"); }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("static void Foo__onReload(Foo_Shell* __self, const hot::OldState& old)"), std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("hot::deref(old).has(\"x\")"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::deref(old).get<float>(\"x\")"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("    Foo__onReload_hook,\n    &Foo__construct"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("SLOT_onReload"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("onReload__thunk"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.slots_out.find("onReload"), std::string::npos) << r.slots_out;
}

TEST(ReloadHookTranslation, AClassWithoutHooksHasNoHookMembers)
{
    const hotc::TranslateResult r = translate_class("    public float hp = 1.0;");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("onReload"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("Foo__convert_"), std::string::npos) << r.cpp;
}

TEST(ReloadHookTranslation, OnReloadNeedsTheOldStateParameter)
{
    expect_error("    public void onReload() { }", "'onReload' takes one parameter: 'OldState old'");
    expect_error("    public void onReload(int old) { }", "'onReload' takes one parameter: 'OldState old'");
    expect_error("    public int onReload(OldState old) { return 1; }", "'onReload' must return void");
}

TEST(ReloadHookTranslation, ConvertHookGoesToTheFieldRow)
{
    const hotc::TranslateResult r = translate_class(
        "    public float level = 1.0;\n    public int other = 0;\n"
        "    public float convert_level(int old) { return old * 2.0; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("static float Foo__convert_level(int32_t old)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("typeid(hot::typekey_t<int32_t>).name(), Foo__convert_level_hook, nullptr, hot::field_copy<float>(), hot::field_blank<float>(), nullptr, "), std::string::npos) << r.cpp;
    // The convert function has no state: it never reads "st".
    const size_t at = r.cpp.find("static float Foo__convert_level(int32_t old)\n");
    ASSERT_NE(at, std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.substr(at, r.cpp.find("\n}\n", at) - at).find("__st->"), std::string::npos) << r.cpp;
    // The field "other" has no convert hook.
    EXPECT_NE(r.cpp.find("hot::field_destroyer<int32_t>(), nullptr, nullptr, nullptr, hot::field_copy<int32_t>(), hot::field_blank<int32_t>(), nullptr, "), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("SLOT_convert_level"), std::string::npos) << r.cpp;
}

TEST(ReloadHookTranslation, ConvertHookChecks)
{
    expect_error("    public float level = 1.0;\n    public int convert_level(int old) { return 1; }",
        "'convert_level' must return the type of the field");
    expect_error("    public float level = 1.0;\n    public float convert_level() { return 1.0; }",
        "'convert_level' is a convert hook. It takes one parameter");
    expect_error("    public float level = 1.0;\n    public void convert_level(int old) { }", "It must return the new field type");
    expect_error(
        "    public float level = 1.0;\n    public float convert_level(int old) { return this.level; }", "'this' is not allowed");
}

TEST(ReloadHookTranslation, AFunctionWithAConvertNameButNoFieldIsAnOrdinaryFunction)
{
    const hotc::TranslateResult r =
        translate_class("    public float level = 1.0;\n    public float convert_other(int old) { return 1.0; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("SLOT_convert_other"), std::string::npos) << r.cpp;
}

// HOT-122: the field rows and the record carry token hashes of the initializers and the constructors.
namespace
{

// The numbers "<digits>ull" of the text, in order.
std::vector<std::string> hashes(const std::string& cpp, const std::string& after)
{
    std::vector<std::string> out;
    static const std::regex re("([0-9]+)ull");
    const size_t from = cpp.find(after);
    for (std::sregex_iterator it(cpp.begin() + (from == std::string::npos ? 0 : from), cpp.end(), re), end; it != end; ++it)
        out.push_back((*it)[1]);
    return out;
}

std::vector<std::string> field_hashes(const std::string& members)
{
    const hotc::TranslateResult r = translate_class(members);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    return hashes(r.cpp, "Foo_fields[] = {");
}

std::string ctor_hash(const std::string& members)
{
    const hotc::TranslateResult r = translate_class(members);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    const size_t at = r.cpp.find("Foo_record.ctor_hash = ");
    return at == std::string::npos ? std::string() : r.cpp.substr(at, r.cpp.find(';', at) - at);
}

} // namespace

TEST(ReloadHookTranslation, FieldInitializerHashIgnoresSpacesAndTracksTokens)
{
    const auto a = field_hashes("    public float speed = 5.0;\n    public float hp = 1.0;");
    ASSERT_GE(a.size(), 2u);
    EXPECT_EQ(field_hashes("    public float speed =   5.0 ; public /* c */\n    float hp = 1.0; // c"), a);
    const auto b = field_hashes("    public float speed = 8.0;\n    public float hp = 1.0;");
    EXPECT_NE(a[0], b[0]);
    EXPECT_EQ(a[1], b[1]);
}

TEST(ReloadHookTranslation, ConstructorHashIgnoresSpacesAndTracksBody)
{
    const std::string a = ctor_hash("    public float x = 0.0;\n    public Foo() { this.x = 1.0; }");
    ASSERT_FALSE(a.empty());
    EXPECT_EQ(ctor_hash("    public float x = 0.0;\n    public Foo()  {  this.x=1.0 ; /* c */ }"), a);
    EXPECT_NE(ctor_hash("    public float x = 0.0;\n    public Foo() { this.x = 2.0; }"), a);
    EXPECT_TRUE(ctor_hash("    public float x = 0.0;").empty()); // no constructor: no hash
}

// Plain AOT keeps the hashes, because an override compares them. Optimized AOT has none.
TEST(ReloadHookTranslation, PlainAotBuildHasHashesAndOptimizedHasNone)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(
        dir, "using \"w.h\";\nclass Foo : Widget {\n    public float x = 1.0;\n    public Foo() { this.x = 2.0; }\n}\n");
    o.aot = true;
    const hotc::TranslateResult plain = hotc::translate(o);
    ASSERT_TRUE(plain.ok) << plain.diagnostics;
    EXPECT_NE(plain.cpp.find("ctor_hash"), std::string::npos) << plain.cpp;
    EXPECT_FALSE(hashes(plain.cpp, "Foo_fields[] = {").empty()) << plain.cpp;

    o.aot_optimized = true;
    const hotc::TranslateResult optimized = hotc::translate(o);
    ASSERT_TRUE(optimized.ok) << optimized.diagnostics;
    EXPECT_EQ(optimized.cpp.find("ctor_hash"), std::string::npos) << optimized.cpp;
    EXPECT_TRUE(hashes(optimized.cpp, "Foo_fields[] = {").empty()) << optimized.cpp;
}

// The hash does not depend on the generation. A field initializer cannot hold a lambda, so a "new" stands for a generated name.
TEST(ReloadHookTranslation, NewInitializerHashIsEqualInTwoGenerations)
{
    const std::string members = "    public Foo other = new Foo();\n    public float hp = 1.0;";
    const auto hashes_of = [&](int generation)
    {
        TempDir dir;
        write_file(dir.path() / "w.h", kHeaderV1);
        hotc::TranslateOptions o = temp_options(dir, "using \"w.h\";\nclass Foo : Widget {\n" + members + "\n}\n");
        o.generation = generation;
        const hotc::TranslateResult r = hotc::translate(o);
        EXPECT_TRUE(r.ok) << r.diagnostics;
        return hashes(r.cpp, "Foo_fields[] = {");
    };
    const auto g1 = hashes_of(1);
    ASSERT_GE(g1.size(), 2u);
    EXPECT_EQ(hashes_of(2), g1);
}

// HOT-134: only the target of a plain "=" writes through hot::index_w. Each other use is a read.
TEST(ReloadHookTranslation, MapIndexTargetOfAssignmentUsesIndexW)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"w.h\";\nusing <map>;\nclass Foo : Widget {\n    public std.map<int, int> m;\n"
        "    public void F() { this.m[1] = 2; this.m[1]++; this.m[1] += 3; var x = this.m[1]; ref var r = this.m[1]; }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    size_t n = 0;
    for (size_t p = r.cpp.find("hot::index_w("); p != std::string::npos; p = r.cpp.find("hot::index_w(", p + 1))
        ++n;
    EXPECT_EQ(n, 1u) << r.cpp; // only "m[1] = 2"
    EXPECT_TRUE(r.cpp.find("hot::index(") != std::string::npos) << r.cpp;
}
