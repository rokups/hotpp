// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with "Value<C>" of a script class, the value object (checker rules).
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

// A script after the Weapon header and stub. "Pt" is a script class with no base and no
// constructor. "Cfg" has only a constructor with a parameter. "Boss" has the native base Widget.
const char* kClasses =
    "class Pt { public int x = 1; }\n"
    "class Cfg { public int n; public Cfg(int n) { this.n = n; } }\n"
    "class Opt { public int n; public Opt(int n = 2) { this.n = n; } }\n"
    "class Boss : Widget { public int hp; }\n"
    "class Elite : Boss { public int rank; }\n"
    "struct Stats { public int a; }\n";

hotc::TranslateResult translate_value(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "w.h", kWeaponHeader);
    return hotc::translate(temp_options(*dir, "using \"w.h\";\n" + std::string(kWeaponStub) + kClasses + body));
}

// The script must fail and the diagnostics must have the exact message.
void expect_error(const std::string& body, const std::string& message)
{
    const hotc::TranslateResult r = translate_value(body);
    EXPECT_FALSE(r.ok) << body;
    EXPECT_TRUE(has(r.diagnostics, message)) << body << "\n" << r.diagnostics;
}

} // namespace

TEST(ValueUseTranslation, ValidUsesAreAccepted)
{
    const hotc::TranslateResult r = translate_value(
        "class Holder {\n"
        "    public Value<Pt> a;\n"
        "    public Value<Pt> b = new Pt();\n"
        "    public Value<Opt> c;\n"
        "    public void F(in Value<Pt> p) { }\n"
        "    public void H() { Value<Pt> l; Value<Pt> m = new Pt(); Value<Opt> o; }\n"
        "}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseTranslation, NativeBaseIsANullableHandle)
{
    // A plain script class with a native base is the handle, the same as "Boss": it can be null and a
    // copy shares the object.
    const hotc::TranslateResult r = translate_value(
        "class H {\n    public Boss b = new Boss();\n    public Elite e = new Elite();\n    public void F(Boss b) { }\n"
        "    public void G() { Boss b = new Boss(); Boss c = b; }\n    public Boss n = null;\n    public Boss z;\n"
        "    public Weak<Boss> w;\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
    const hotc::TranslateResult h = translate_value(
        "class H {\n    public Boss b = new Boss();\n    public Elite e = new Elite();\n    public void F(Boss b) { }\n"
        "    public void G() { Boss b = new Boss(); Boss c = b; }\n    public Boss n = null;\n    public Boss z;\n"
        "    public Weak<Boss> w;\n}\n");
    ASSERT_TRUE(h.ok) << h.diagnostics;
    EXPECT_EQ(r.cpp, h.cpp);
    EXPECT_FALSE(has(r.cpp, "kNeverNull")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::nonnull")) << r.cpp;
}


TEST(ValueUseTranslation, NativeAndStructTypesAreAccepted)
{
    const hotc::TranslateResult r = translate_value(
        "class H {\n    public Weapon w;\n    public Stats s;\n    public int n;\n    public Vec3 v;\n"
        "    public void F(int n) { Weapon l = null; }\n    public Stats G() { return Stats(); }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseTranslation, ValueCannotBeNull)
{
    const std::string msg = "a value cannot be null; write C w for a handle that can be null";
    expect_error("class H {\n    public void F() { Value<Pt> p = null; }\n}\n", msg);
    expect_error("class H {\n    public Value<Pt> p;\n    public void F() { p = null; }\n}\n", msg);
    expect_error("class H {\n    public void F() { Stats s = null; }\n}\n", msg);
    // The plain class name is the handle: it can be null.
    const hotc::TranslateResult r = translate_value(
        "class H {\n    public Pt f = null;\n    public Pt F() { Pt p = null; Pt q = null; f = null; return null; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseTranslation, VarOfNullHasNoType)
{
    expect_error("class H {\n    public void F() { var x = null; }\n}\n", "null has no type; write the type");
}

TEST(ValueUseTranslation, NeedsAConstructorWithNoParameters)
{
    const std::string tail = " has no initializer, so the class needs a constructor with no parameters. Add one, "
                             "or write an initializer";
    expect_error("class H {\n    public Value<Cfg> c;\n}\n", "a value of the class 'Cfg' in field 'c'" + tail);
    expect_error("class H {\n    public void F() { Value<Cfg> c; }\n}\n", "a value of the class 'Cfg' in local 'c'" + tail);
    // A plain class name is the handle: without an initializer it is null.
    EXPECT_TRUE(translate_value("class H {\n    public Cfg c;\n    public void F() { Cfg d; }\n}\n").ok);
    // An initializer or a parameter needs no default constructor.
    const hotc::TranslateResult r = translate_value(
        "class H {\n    public Value<Cfg> c = new Cfg(1);\n    public void F(in Value<Cfg> p) { Value<Cfg> d = new Cfg(2); }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A script class with an empty constructor body has the constructor with no parameters.
TEST(ValueUseTranslation, ScriptClassWithEmptyConstructorIsAccepted)
{
    const hotc::TranslateResult r = translate_value(
        "class Emp { public Emp() { } }\nclass H {\n    public Value<Emp> e;\n    public void F() { Value<Emp> l; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// HOT-173: a native counted class has the facts of the headers. Only a class that is complete, not
// abstract and not default constructible is an error.
TEST(ValueUseTranslation, NativeClassNeedsAConstructorWithNoParameters)
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "n.h",
            "struct Counted { void AddRef(); void Release(); virtual ~Counted(); };\n"
            "struct NoDef : Counted { NoDef(int); };\n"
            "struct Def : Counted { Def(); Def(int); };\n"
            "struct Opt : Counted { Opt(int x = 0); };\n"
            "struct Imp : Counted { };\n"
            "struct Del : Counted { Del() = delete; Del(int); };\n"
            "struct Abs : Counted { virtual void F() = 0; Abs(int); };\n"
            "class Widget { public: virtual ~Widget() {} };\n");
    }
    const std::string head = "using \"n.h\";\n"
                             "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Counted;\n";
    const std::string tail = " has no initializer, so the class needs a constructor with no parameters. Add one, "
                             "or write an initializer";
    auto run = [&](const std::string& body) { return hotc::translate(temp_options(*dir, head + body)); };
    const hotc::TranslateResult bad = run("class H : Widget {\n    public Value<NoDef> f;\n"
                                          "    public void F() { Value<Del> d; Value<NoDef> n = new NoDef(1); n.AddRef(); d.AddRef(); }\n}\n");
    EXPECT_FALSE(bad.ok);
    EXPECT_TRUE(has(bad.diagnostics, "a value of the class 'NoDef' in field 'f'" + tail)) << bad.diagnostics;
    EXPECT_TRUE(has(bad.diagnostics, "a value of the class 'Del' in local 'd'" + tail)) << bad.diagnostics;
    EXPECT_FALSE(has(bad.diagnostics, "local 'n'")) << bad.diagnostics;
    const hotc::TranslateResult ok = run("class H : Widget {\n    public Value<Def> a;\n    public Value<Opt> b;\n"
                                         "    public Value<Imp> c;\n    public Value<NoDef> d = new NoDef(1);\n"
                                         "    public void F() { Value<Def> l; l.AddRef(); }\n}\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(ValueUseTranslation, ModuleVariableIsNotSupported)
{
    expect_error("Value<Pt> g = new Pt();\n", "a module variable cannot hold a value of a class; write Pt g");
    const hotc::TranslateResult r = translate_value("Pt g;\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseTranslation, FieldOfAStructIsNotSupported)
{
    expect_error("struct Wrap {\n    public Value<Pt> p = new Pt();\n}\n",
        "the field 'p' of the struct 'Wrap' cannot hold a value of a class; write Pt p");
}

TEST(ValueUseTranslation, ReferenceIsAnError)
{
    const std::string msg = "a reference to a value of a class is not supported; write Pt";
    expect_error("class H {\n    public void F(ref Value<Pt> p) { }\n}\n", msg);
    expect_error("class H {\n    public void F(out Value<Pt> p) { }\n}\n", msg);
    // "ref Pt" is the reference to a handle variable, the same as "ref Pt".
    const hotc::TranslateResult r = translate_value("class H {\n    public void F(ref Pt p, out Pt q) { q = p; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// An "in" parameter of a script class takes the object.
TEST(ValueUseTranslation, InParameterTakesTheObject)
{
    const hotc::TranslateResult r = translate_value("class H {\n    public void F(in Value<Pt> p) { }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseTranslation, ConstByValueIsJudgedAsTheClass)
{
    // The class rules apply to the const form: a value object is no parameter by value.
    expect_error("class H {\n    public void F(const Value<Pt> p) { }\n}\n", "cannot be a parameter by value");
}

TEST(ValueUseTranslation, OverrideMustMatchTheSpelling)
{
    const std::string base = "class Base {\n    public virtual void F(Pt p) { }\n    public virtual Pt G() { return new Pt(); }\n}\n";
    expect_error(base + "class Kid : Base {\n    public override void F(in Value<Pt> p) { }\n}\n",
        "'F' has other parameter types than the virtual method of Base; write 'new' to hide it");
    // The plain name is the handle: it matches "Pt".
    const hotc::TranslateResult p = translate_value(base + "class Kid : Base {\n    public override Pt G() { return new Pt(); }\n}\n");
    EXPECT_TRUE(p.ok) << p.diagnostics;
    const hotc::TranslateResult r = translate_value(
        "class Base {\n    public virtual void F(in Value<Pt> p) { }\n}\n"
        "class Kid : Base {\n    public override void F(in Value<Pt> p) { }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

namespace
{

// True when the C++ text has "needle".
bool emits(const hotc::TranslateResult& r, const std::string& needle)
{
    return r.cpp.find(needle) != std::string::npos;
}

} // namespace

TEST(ValueUseLowering, FieldsAndParametersHoldTheObject)
{
    const hotc::TranslateResult r = translate_value(
        "class H {\n"
        "    public Value<Pt> a;\n"
        "    public Value<Pt> b = new Pt();\n"
        "    public int Sum(in Value<Pt> p) { return p.x; }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(emits(r, "hot::CellValue<Pt_Shell> a;")) << r.cpp;
    EXPECT_TRUE(emits(r, "hot::CellValue<Pt_Shell> b;"));
    EXPECT_TRUE(emits(r, "int32_t Sum(Pt_Shell& p)"));
}

TEST(ValueUseLowering, LocalsHoldTheObject)
{
    const hotc::TranslateResult r = translate_value(
        "class H {\n"
        "    public Value<Pt> a;\n"
        "    public int F() {\n"
        "        Value<Pt> z;\n"
        "        Value<Pt> l = new Pt();\n"
        "        Pt hl = new Pt();\n"
        "        var f = () => hl.x;\n"
        "        return z.x + f();\n"
        "    }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(emits(r, "hot::InlineValue<Pt_Shell> z = hot::InlineValue<Pt_Shell>();")) << r.cpp;
    EXPECT_TRUE(emits(r, "hot::InlineValue<Pt_Shell> l = hot::InlineValue<Pt_Shell>(Pt__value())"));
    EXPECT_TRUE(emits(r, "hot::caps("));
}

TEST(ValueUseLowering, ValueToHandleIsAnError)
{
    expect_error("class H {\n    public Value<Pt> a;\n    public void F() { Pt h = a; }\n}\n",
        "a value object has no owner: it cannot convert to a counted pointer");
}

TEST(ValueUseLowering, ForeachWithABareElementIsACopyError)
{
    expect_error("class H {\n    public int F(std.vector<Value<Pt>> v) { int s = 0; foreach (Value<Pt> p in v) { s += p.x; } return s; }\n}\n",
        "a value object cannot be copied: write 'foreach (ref var p in ...)'");
}

TEST(ValueUseTranslation, ForeachOverHandlesNeedsAHandleElement)
{
    expect_error("class H {\n    public void F(std.vector<Pt> v) { foreach (Value<Pt> p in v) { } }\n}\n",
        "foreach element type Value<Pt> does not match Pt; write Pt p");
    const hotc::TranslateResult r =
        translate_value("class H {\n    public void F(std.vector<Pt> v) { foreach (Pt p in v) { } foreach (Pt q in v) { } }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseLowering, StructHandleParameterThatIsAssignedIsByValue)
{
    const hotc::TranslateResult r =
        translate_value("class H {\n    public void F(Box<Stats> p) { p = new Box<Stats>(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The body takes a copy of the handle, so the assignment does not write a const reference.
    EXPECT_TRUE(emits(r, "std::shared_ptr<Stats> p = std::forward<const std::shared_ptr<Stats>&>(__p)")) << r.cpp;
}

TEST(ValueUseLowering, ByValHandleParameterIsCopied)
{
    const hotc::TranslateResult r = translate_value(
        "class H {\n    public void F([byval] Pt p) { }\n    public void G(Pt p) { }\n    public void K([byval] Vec3 v) { }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(emits(r, "void F(std::shared_ptr<Pt> p)")) << r.cpp;
    EXPECT_TRUE(emits(r, "void G(const std::shared_ptr<Pt>& p)")) << r.cpp;
    EXPECT_TRUE(emits(r, "void K(Vec3 v)")) << r.cpp;
}

TEST(ValueUseTranslation, PlainScriptClassInATemplateArgumentIsAHandle)
{
    const hotc::TranslateResult r = translate_value("class H {\n    public std.vector<Value<Pt>> v;\n    public std.vector<Pt> h;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(emits(r, "std::vector<hot::InlineValue<Pt_Shell>> v")) << r.cpp;
    EXPECT_TRUE(emits(r, "std::vector<std::shared_ptr<Pt>> h")) << r.cpp;
    // A class with a native base is a handle in a template argument too.
    const std::string plain = "class H {\n    public std.vector<Boss> v;\n    public void F(std.map<int, Boss> m) { std.vector<Boss> l; }\n}\n";
    const std::string marked = "class H {\n    public std.vector<Boss> v;\n    public void F(std.map<int, Boss> m) { std.vector<Boss> l; }\n}\n";
    const hotc::TranslateResult a = translate_value(plain), b = translate_value(marked);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_EQ(a.cpp, b.cpp);
}

TEST(ValueUseTranslation, AsAndIsOfAValueAreErrors)
{
    // A type test names the class: "Value<Pt>" is not a type of a test.
    EXPECT_FALSE(translate_value("class H {\n    public Pt h;\n    public bool F() { return h is Value<Pt>; }\n}\n").ok);
    EXPECT_FALSE(translate_value("class H {\n    public Pt h;\n    public Pt F() { return h as Value<Pt>; }\n}\n").ok);
    const hotc::TranslateResult r = translate_value(
        "class H {\n    public Pt h;\n    public bool F() { return h is Pt; }\n    public Pt G() { return h as Pt; }\n"
        "    public bool F2() { return h is Pt; }\n    public Pt G2() { return h as Pt; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseTranslation, BareScriptClassCastIsTheHandleCast)
{
    const hotc::TranslateResult r =
        translate_value("class H {\n    public Pt h;\n    public Pt F() { return (Pt)h; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ValueUseLowering, UsingAliasOfAPlainScriptClassIsTheHandle)
{
    const hotc::TranslateResult r =
        translate_value("using P2 = Pt;\nusing P3 = Value<Pt>;\nclass H {\n    public P2 a;\n    public P3 b;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(emits(r, "using P2 = std::shared_ptr<Pt>;")) << r.cpp;
    EXPECT_TRUE(emits(r, "using P3 = hot::InlineValue<Pt_Shell>;")) << r.cpp;
}

// hot::In<T> needs sizeof(T). A struct is incomplete in its own member declarations, so a struct
// parameter goes by "const T&". An array is a std::array: it never becomes a C array parameter.
TEST(ValueUseTranslation, StructParameterOfItsOwnTypeIsAConstReference)
{
    const hotc::TranslateResult r = translate_text(
        "struct A { public int x; public bool same(A o) { return o.x == x; } public bool maybe(A? o) { return o != null; } "
        "public int sum(int[3] a) { return a[0]; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("bool same(const A& o)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("const std::optional<A>& o"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::In<A>"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::In<std::array<int32_t, 3>> a"), std::string::npos) << r.cpp;
}

// A value object cannot be copied (HOT-159).
TEST(ValueUseTranslation, ImplicitCopyIsAnError)
{
    const std::string msg = "a value object cannot be copied";
    expect_error("class H {\n    public Value<Pt> a;\n    public void F() { Value<Pt> b = a; }\n}\n", msg);
    expect_error("class H {\n    public Value<Pt> a;\n    public void F() { var b = a; }\n}\n", msg);
    expect_error("class H {\n    public Value<Pt> a;\n    public Value<Pt> b;\n    public void F() { b = a; }\n}\n", msg);
    expect_error("class H {\n    public Value<Pt> a;\n    public void F(H o) { o.a = a; }\n}\n", msg);
    expect_error("class H {\n    public void F() { Value<Pt> l = new Pt(); var f = () => l.x; }\n}\n",
        "the lambda captures 'l' by copy");
    expect_error("class H {\n    public int F(std.vector<Value<Pt>> v) { foreach (var p in v) { } return 0; }\n}\n", msg);
}

// HOT-141: a chain with a type head or a call through a field keeps a valid output.
TEST(ValueUseTranslation, ChainWithFieldHeadKeepsOtherForms)
{
    const hotc::TranslateResult r = translate_value(
        "enum Mode { A, B }\nclass Inner { public int Get() { return 1; } }\nclass Holder { public Value<Inner> a; }\n"
        "class A { public Holder h; public int go() { h = new Holder(); Mode m = Mode.A; return h.a.Get(); } }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}
