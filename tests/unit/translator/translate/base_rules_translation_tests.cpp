// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the base rules of a type (design 10-inheritance): one counted
// base at most, interfaces are not counted, a template base can name the derived type.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader =
    "template <class D> class Crtp { public: virtual ~Crtp() {} virtual void Step(int v) {} };\n";

hotc::TranslateResult run(const std::string& script)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeader);
    return hotc::translate(temp_options(dir, "using \"w.h\";\n" + script));
}

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

} // namespace

// A class has one counted base. Two script classes in the base list are an error.
TEST(BaseRulesTranslation, TwoCountedScriptBasesAreAnError)
{
    const hotc::TranslateResult r = run("class A { }\nclass B { }\nclass C : A, B { }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "class 'C' has two counted bases, 'A' and 'B': a class has one counted base at most"))
        << r.diagnostics;
}

// A counted base and several script interfaces are not an error: an interface has no count.
TEST(BaseRulesTranslation, CountedBaseAndSeveralInterfacesWork)
{
    const hotc::TranslateResult r = run(
        "interface I { int F(); }\ninterface J { int G(); }\nclass A { }\n"
        "class C : A, I, J { public override int F() { return 1; } public override int G() { return 2; } }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// An interface cannot have a counted base.
TEST(BaseRulesTranslation, InterfaceWithAClassBaseIsAnError)
{
    const hotc::TranslateResult r = run("class A { }\ninterface I : A { }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "an interface cannot have a base list in this version")) << r.diagnostics;
}

// A struct has no counted base, and a class cannot derive from a struct.
TEST(BaseRulesTranslation, StructAndClassBaseMixAreErrors)
{
    const hotc::TranslateResult s = run("class A { }\nstruct S : A { }\n");
    EXPECT_FALSE(s.ok);
    EXPECT_TRUE(has(s.diagnostics, "a struct 'S' has no base class")) << s.diagnostics;
    const hotc::TranslateResult c = run("struct S { }\nclass C : S { }\n");
    EXPECT_FALSE(c.ok);
    EXPECT_TRUE(has(c.diagnostics, "class 'C' cannot derive from the struct 'S'")) << c.diagnostics;
}

// A native template base can name the derived script class.
TEST(BaseRulesTranslation, NativeTemplateBaseNamesTheDerivedClass)
{
    const hotc::TranslateResult r = run("class F : Crtp<F> { public override void Step(int v) { } }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A script generic base can name the derived script class.
TEST(BaseRulesTranslation, ScriptGenericBaseNamesTheDerivedClass)
{
    const hotc::TranslateResult r =
        run("class G<T> { public T x; }\nclass F : G<F> { public int y; }\nclass H { public F f; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}
