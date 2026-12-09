// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the C++ attributes on a function or a method (design 15:45-71, src/translator/cpp_attrs.h).
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

hotc::TranslateResult cpp_attr_translate(const std::string& script)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    return hotc::translate(temp_options(dir, "using \"w.h\";\n" + script));
}

const char* const kClass = "class Foo : Widget {\n"
                           "    [NoDiscard] public int Count() { return 1; }\n"
                           "    [Deprecated(\"use Count\")] public int Size() { return 2; }\n"
                           "    [Gnu.AlwaysInline] public float Half(float x) => x * 0.5f;\n"
                           "    [Gnu.NoInline] public int Slow() { return 3; }\n"
                           "    [Clang.NoDebug] public int Quiet() { return 4; }\n"
                           "    [NoReturn] public void Fail() { throw 1; }\n"
                           "    [Clang.LifetimeBound] public ref int Self() { return this.n; }\n"
                           "    private int n = 0;\n";

} // namespace

TEST(CppAttrTranslation, AttributesGoOnTheDeclaration)
{
    const hotc::TranslateResult r
        = cpp_attr_translate(std::string(kClass) + "}\n[NoDiscard] int Twice(int x) => x * 2;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "[[nodiscard]] int32_t Count(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[[deprecated(\"use Count\")]] int32_t Size(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[[gnu::always_inline]] float Half(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[[gnu::noinline]] int32_t Slow(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[[clang::nodebug]] int32_t Quiet(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[[noreturn]] void Fail(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, ") [[clang::lifetimebound]];")) << r.cpp;
    const hotc::TranslateResult f = cpp_attr_translate(
        "[Gnu.NoInline] int Slow() => 1;\n[Clang.NoDebug] int Quiet() => 2;\n");
    ASSERT_TRUE(f.ok) << f.diagnostics;
    EXPECT_TRUE(has(f.cpp, "[[gnu::noinline]]")) << f.cpp;
    EXPECT_TRUE(has(f.cpp, "[[clang::nodebug]]")) << f.cpp;
    EXPECT_TRUE(has(r.cpp, "[[nodiscard]] [[maybe_unused]] HOT_HIDDEN static int32_t hot_fn_Twice(")) << r.cpp;
}

TEST(CppAttrTranslation, CallSiteAnalyses)
{
    const hotc::TranslateResult r = cpp_attr_translate(
        std::string(kClass) + "    public void Use() { Count(); int a = Count() + Size(); Fail(); a = 3; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.warnings, "the result of the [NoDiscard] function 'Count' is not used")) << r.warnings;
    EXPECT_TRUE(has(r.warnings, "'Size' is deprecated: use Count")) << r.warnings;
    EXPECT_TRUE(has(r.warnings, "unreachable code: this statement follows a call of the [NoReturn] function 'Fail'"))
        << r.warnings;
}

TEST(CppAttrTranslation, MisuseIsAnError)
{
    const std::pair<const char*, const char*> cases[] = {
        {"[nodiscard] int F() => 1;\n", "unknown attribute 'nodiscard'"},
        {"[Cpp.NoDiscard] int F() => 1;\n", "unknown attribute 'Cpp.NoDiscard'"},
        {"[Gnu.Cold] int F() => 1;\n", "unknown attribute 'Gnu.Cold'"},
        {"[NoReturn(\"x\")] void F() { throw 1; }\n", "attribute 'NoReturn' takes 0 arguments at most"},
        {"[attribute] class NoDiscard;\n[NoDiscard] int F() => 1;\n", "the attribute 'NoDiscard' is ambiguous"},
        {"struct Deprecated : Attribute { }\n[Deprecated] class Foo : Widget { }\n",
            "the attribute 'Deprecated' is ambiguous"},
    };
    for (const auto& [script, error] : cases)
    {
        const hotc::TranslateResult r = cpp_attr_translate(script);
        EXPECT_FALSE(r.ok) << script;
        EXPECT_TRUE(has(r.diagnostics, error)) << script << r.diagnostics;
    }
}

TEST(CppAttrTranslation, CppScriptMethodKeepsTheAttributes)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir,
        "#include \"w.h\"\nclass Foo : public Widget {\npublic:\n    [[nodiscard]] int Count() { return 1; }\n"
        "    [[deprecated(\"use Count\")]] int Size() { return 2; }\n};\n");
    o.script_name = "t.cpp";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "[[nodiscard]] int Count(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "[[deprecated(\"use Count\")]] int Size(")) << r.cpp;
}
