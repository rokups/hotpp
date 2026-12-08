// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with "base<A>" (design 10): the selection of one base in a call
// "base<A>.M()" and in the constructor list ": base<A>(x), base<B>()", and the errors.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader =
    "class Widget { public: Widget() {} Widget(int) {} virtual ~Widget() {} virtual int Size() { return 1; } };\n"
    "class IPing { public: virtual ~IPing() {} virtual int Ping(int n) = 0; };\n"
    "class IName { public: virtual ~IName() {} virtual int Id() const { return 3; } };\n"
    "class IConst { public: virtual ~IConst() {} virtual int Size() const { return 2; } };\n";

hotc::TranslateResult run(const std::string& classes)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeader);
    return hotc::translate(temp_options(dir, "using \"w.h\";\n" + classes));
}

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

} // namespace

// "base<A>.M()" calls the version of the native base A without virtual dispatch.
TEST(BaseSelectTranslation, CallSelectsANativeBase)
{
    const hotc::TranslateResult r = run(
        "class Foo : Widget, IName, IConst {\n"
        "    public int F() { return base<IName>.Id() + base<IConst>.Size() + base<Widget>.Size(); }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "__self->IName::Id()")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "__self->IConst::Size()")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "__self->Widget::Size()")) << r.cpp;
}

// A plain "base.M()" is an error when two bases have M with this number of arguments.
TEST(BaseSelectTranslation, PlainBaseOfAMethodInTwoBasesIsAmbiguous)
{
    const hotc::TranslateResult r = run("class Foo : Widget, IConst {\n    public int F() { return base.Size(); }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics,
        "'base.Size' is ambiguous: the bases 'IConst' and 'Widget' have 'Size'; write 'base<IConst>.Size()'"))
        << r.diagnostics;
}

// A pure virtual has no body to call.
TEST(BaseSelectTranslation, SelectedPureVirtualIsAnError)
{
    const hotc::TranslateResult r =
        run("class Foo : Widget, IPing {\n    public override int Ping(int n) { return base<IPing>.Ping(n); }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "cannot call the abstract method 'Ping' through 'base'")) << r.diagnostics;
}

// "A" must be a base of the class.
TEST(BaseSelectTranslation, NameThatIsNotABaseIsAnError)
{
    const hotc::TranslateResult r = run("class Foo : Widget {\n    public int F() { return base<IName>.Id(); }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'IName' is not a base of 'Foo'")) << r.diagnostics;
}

// A script interface method has no body.
TEST(BaseSelectTranslation, ScriptInterfaceMethodIsAnError)
{
    const hotc::TranslateResult r = run("interface IShape {\n    int Area();\n}\n"
                                        "class Foo : Widget, IShape {\n"
                                        "    public sealed override int Area() { return base<IShape>.Area(); }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "cannot call the abstract method 'Area' through 'base<IShape>'")) << r.diagnostics;
}

// "base<P>.M()" of the script parent P is "base.M()".
TEST(BaseSelectTranslation, CallSelectsTheScriptParent)
{
    const std::string parent = "class P : Widget {\n    public virtual int M() { return 1; }\n}\n";
    const hotc::TranslateResult a = run(parent + "class C : P {\n    public override int M() { return base<P>.M(); }\n}\n");
    const hotc::TranslateResult b = run(parent + "class C : P {\n    public override int M() { return base.M(); }\n}\n");
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_TRUE(has(a.cpp, "P__M(__self")) << a.cpp;
}

// The constructor list names each base. The first base gets the arguments. A later base with a
// constructor without parameters can have "()" or no entry.
TEST(BaseSelectTranslation, ConstructorListSelectsTheFirstBase)
{
    const hotc::TranslateResult a =
        run("class Foo : Widget, IName {\n    public Foo(int x) : base<Widget>(x), base<IName>() { }\n}\n");
    const hotc::TranslateResult b = run("class Foo : Widget, IName {\n    public Foo(int x) : base(x) { }\n}\n");
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_TRUE(has(a.cpp, "std::make_tuple(x)")) << a.cpp;
    EXPECT_TRUE(has(b.cpp, "std::make_tuple(x)")) << b.cpp;
}

TEST(BaseSelectTranslation, ConstructorListErrors)
{
    const hotc::TranslateResult twice =
        run("class Foo : Widget, IName {\n    public Foo(int x) : base<Widget>(x), base<Widget>(x) { }\n}\n");
    EXPECT_TRUE(has(twice.diagnostics, "'base<Widget>(...)' is listed twice")) << twice.diagnostics;
    const hotc::TranslateResult other = run("class Foo : Widget {\n    public Foo(int x) : base<IName>() { }\n}\n");
    EXPECT_TRUE(has(other.diagnostics, "'IName' is not a base of 'Foo'")) << other.diagnostics;
    const hotc::TranslateResult args =
        run("class Foo : Widget, IName {\n    public Foo(int x) : base<IName>(x) { }\n}\n");
    EXPECT_TRUE(has(args.diagnostics,
        "'base<IName>(...)' cannot have arguments: only the first base 'Widget' gets constructor arguments"))
        << args.diagnostics;
}
