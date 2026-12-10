// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with handle types: fields, parameters, "T&", "new" and preludes.
#include "parser/migrate_marks.h"
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using namespace stub_translate_test;

TEST(HandleTranslation, FieldStorage)
{
    const hotc::TranslateResult r = weapon_translate("    public Weapon w = null;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    std::shared_ptr<Weapon> w;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "using T = std::shared_ptr<Weapon>; new (f) T(nullptr);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "typeid(hot::typekey_t<std::shared_ptr<Weapon>>).name()")) << r.cpp;
}

TEST(HandleTranslation, ParamIsConstRef)
{
    // The handle is only read: the generation function keeps the const reference.
    const hotc::TranslateResult r = weapon_translate("    public Weapon w = null;\n    public void Hit(Weapon src) { src.Use(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string p = "const std::shared_ptr<Weapon>& src";
    EXPECT_TRUE(has(r.cpp, "static void Foo__Hit(Foo_Shell* __self, " + p + ");")) << r.cpp;
    // A "#line" directive maps the brace of the state member to the script line.
    EXPECT_TRUE(has(r.cpp, "void hot_state_Foo::Hit(" + p + ")\n#line 5 \"t.hot\"\n{")) << r.cpp;
    // The slot is the state member. No slot adapter exists.
    EXPECT_TRUE(has(r.cpp, "reinterpret_cast<hot::SlotFn>(&hot_state_Foo::Hit)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "Foo__Hit_slot")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "static void Foo__Hit__thunk(Widget* __a, " + p + ")")) << r.cpp;
}

TEST(HandleTranslation, StoredParamTakesACopyInTheBody)
{
    // The body stores the handle: the generation function takes a copy (design 7.10.5).
    // The state member and the thunk keep the canonical form, so a reload keeps the interface.
    const hotc::TranslateResult r =
        weapon_translate("    public Weapon w = null;\n    public void Hit(Weapon src) { this.w = src; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string p = "const std::shared_ptr<Weapon>& src";
    EXPECT_TRUE(has(r.cpp, "static void Foo__Hit(Foo_Shell* __self, std::shared_ptr<Weapon> src);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "void hot_state_Foo::Hit(" + p.substr(0, p.size() - 3) + "__src)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Weapon> const src = std::forward<" + p.substr(0, p.size() - 4) + ">(__src);"))
        << r.cpp;
    EXPECT_TRUE(has(r.cpp, "static void Foo__Hit__thunk(Widget* __a, " + p + ")")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "__st->w = src;")) << r.cpp;
}

// "ref Weapon" is the reference to a handle variable, the same as "ref Weapon".
TEST(HandleTranslation, ReferenceParamIsAReferenceToTheHandle)
{
    const hotc::TranslateResult r =
        weapon_translate("    public Weapon w = null;\n    public void Swap(ref Weapon wp, ref Vec3 v) { this.w = wp; ref Vec3 r = v; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string p = "std::shared_ptr<Weapon>& wp, Vec3& v";
    EXPECT_TRUE(has(r.cpp, "static void Foo__Swap(Foo_Shell* __self, " + p + ");")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "reinterpret_cast<hot::SlotFn>(&hot_state_Foo::Swap)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const std::shared_ptr<Weapon>& wp")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Vec3& r = v;")) << r.cpp;
}

TEST(HandleTranslation, ReferenceArgumentInACall)
{
    const hotc::TranslateResult r =
        weapon_translate("    public void Fill(ref Vec3 v) { }\n    public void Run() { Vec3 p; this.Fill(p); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Foo__Fill(__self, p);")) << r.cpp;
}

TEST(HandleTranslation, ParamPassedToAReferenceParamTakesACopyInTheBody)
{
    // "Fill(p)" can rebind "p" through the "T&" parameter: the body takes a copy (design 7.10.5).
    const hotc::TranslateResult r = weapon_translate(
        "    public void Fill(ref Weapon v) { }\n    public void Run(Weapon p) { this.Fill(p); }\n"
        "    public void Read(Weapon v) { }\n    public void Look(Weapon p) { this.Read(p); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Weapon> p = std::forward<")) << r.cpp;
    EXPECT_EQ(r.cpp.find("std::shared_ptr<Weapon> p = std::forward<"),
        r.cpp.rfind("std::shared_ptr<Weapon> p = std::forward<"))
        << r.cpp;
}

TEST(HandleTranslation, AddressOfAHandleIsTheGeneralError)
{
    const hotc::TranslateResult r = weapon_translate("    public void Run() { Weapon h = null; var q = &h; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'&' is valid only as a call argument")) << r.diagnostics;
}

TEST(HandleTranslation, CastOfAHandleToAPointerGivesTheRawPointer)
{
    const hotc::TranslateResult r =
        weapon_translate("    public void Take(Weapon* q) { }\n    public void Run() { Weapon h = null; this.Take((Weapon*)h); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::cast_ptr<Weapon*>(h.get())")) << r.cpp;
}

// The member that gives the raw pointer of a handle: "get" by default, else [raw_pointer].
TEST(HandleTranslation, RawPointerCastUsesTheConfiguredAccessor)
{
    const std::string members = "    public void Take(Weapon* q) { }\n    public void Run() { Weapon h = null; this.Take((Weapon*)h); }\n";
    const hotc::TranslateResult d = weapon_translate(members);
    ASSERT_TRUE(d.ok) << d.diagnostics;
    EXPECT_TRUE(has(d.cpp, "hot::cast_ptr<Weapon*>(h.get())")) << d.cpp;
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "w.h", kWeaponHeader);
    const char* const stub = "[native, handle(\"std::shared_ptr<{T}>\"), raw_pointer(\"Get\")] class Weapon;\n";
    const hotc::TranslateResult c = hotc::translate(temp_options(*dir, weapon_script(stub, members)));
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_TRUE(has(c.cpp, "hot::cast_ptr<Weapon*>(h.Get())")) << c.cpp;
    EXPECT_FALSE(has(c.cpp, "h.get()")) << c.cpp;
}


TEST(HandleTranslation, DereferenceAndMultiplyEmitCorrectly)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public void Hit(Weapon src) { }\n"
        "    public int Run(int* it, Weapon h) {\n"
        "        if (it == null || h == null) return 0;\n"
        "        int a = *it; int b = (*it) + 1; int n = 2; int c = n * *it; this.Hit(*h); return a + b + c;\n"
        "    }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t a = hot::star(it);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "(hot::star(it)) + 1")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "n * hot::star(it)")) << r.cpp;
}

TEST(HandleTranslation, AmpersandAndAndAreUnchanged)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public int Run(int m, int n, bool x, bool y) { int c = m & n; if (x && y) { c = c & 3; } return c; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t c = m & n;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "x && y")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "c = c & 3;")) << r.cpp;
    // A "&" after a binary "&" is a prefix "&" outside a call argument.
    const hotc::TranslateResult q = weapon_translate("    public int Run(int m, int n) { int c = m & &n; return c; }\n");
    EXPECT_FALSE(q.ok);
    EXPECT_TRUE(has(q.diagnostics, "'&' is valid only as a call argument")) << q.diagnostics;
}

TEST(HandleTranslation, NewAssignsAField)
{
    const hotc::TranslateResult r =
        weapon_translate("    public Weapon w = null;\n    public void Arm() { this.w = new Weapon(3); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "__st->w = std::make_shared<Weapon>(3);")) << r.cpp;
}

TEST(HandleTranslation, LocalAndReturn)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public Weapon w = null;\n"
        "    public Weapon Get() { Weapon x = this.w; return x; }\n"
        "    public int Dmg() { return this.w.dmg; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "static std::shared_ptr<Weapon> Foo__Get(Foo_Shell* __self);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Weapon> x = __st->w;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::deref(__st->w)")) << r.cpp;
}

TEST(HandleTranslation, PreludeStub)
{
    const std::string members =
        "    public Weapon w = null;\n    public void Hit(Weapon src) { this.w = src; }\n"
        "    public Weapon Get() { Weapon x = this.w; return x; }\n";
    const hotc::TranslateResult a = weapon_translate(members);
    const hotc::TranslateResult b = weapon_translate(members, true);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    // The stub lines do not change the generated text, except the "#line" numbers.
    EXPECT_TRUE(has(b.cpp, "    std::shared_ptr<Weapon> w;\n")) << b.cpp;
    EXPECT_TRUE(has(b.cpp, "const std::shared_ptr<Weapon>& src")) << b.cpp;
    EXPECT_TRUE(has(b.cpp, "std::shared_ptr<Weapon> x = __st->w;")) << b.cpp;
}

TEST(HandleTranslation, PreludeWithClassIsAnError)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kWeaponHeader);
    hotc::TranslateOptions o = temp_options(dir, weapon_script("", "    public int n = 0;\n"));
    o.preludes.push_back({"bad.prelude", "class Foo : Widget {\n}\n"});
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "bad.prelude")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "a prelude can hold only stubs")) << r.diagnostics;
}

// "h.get()" on a handle calls "get" of the pointee, so the member must exist there.
TEST(HandleTranslation, GetOnAHandleIsAMemberOfThePointee)
{
    const hotc::TranslateResult r = weapon_translate("    public void Run() { Weapon h = null; h.get(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::deref(h)")) << r.cpp;
}

// "this" is a handle where a script handle parameter is expected.
TEST(HandleTranslation, ThisIsAHandleArgumentForAScriptHandleParameter)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public void Hurt(Foo h, float d) { }\n    public void Run(Foo other) { if (other == null) return; other.Hurt(this, 2.0); this.Hurt(this, 1.0); "
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::handle_from_this<std::shared_ptr<Foo>>(__self), 2.0f")) << r.cpp;
}

// "var me = this;" is a handle. "this" for a native pointer parameter stays the pointer.
TEST(HandleTranslation, VarOfThisIsAHandle)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public void Join(Foo h) { }\n    public void Nat(Actor* a) { }\n"
        "    public void Run() { var me = this; Join(me); Join(this); Nat(this); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto me = hot::handle_from_this<std::shared_ptr<Foo>>(__self);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__Join(__self, hot::handle_from_this<std::shared_ptr<Foo>>(__self));")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__Nat(__self, __self);")) << r.cpp;
}

// "T&" of a script class is a reference to a handle. "this" is not a variable: hotc says so.
TEST(HandleTranslation, ThisCannotBindToAScriptClassReferenceParameter)
{
    const hotc::TranslateResult r =
        weapon_translate("    public void Take(ref Foo h) { }\n    public void Run(Foo other) { if (other == null) return; other.Take(this); }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'this' cannot bind to the reference parameter 'h' of the script class '$Foo'"))
        << r.diagnostics;
    const hotc::TranslateResult ok =
        weapon_translate("    public void Take(ref Foo h) { }\n    public void Run(Foo other) { if (other == null) return; Foo me = this; other.Take(me); }\n");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

// A reload moves a move-only field of a class. The field record uses hot::move_field.
TEST(HandleTranslation, UniquePtrFieldOfAClassMoves)
{
    const hotc::TranslateResult r =
        weapon_translate("    public std.unique_ptr<Weapon> u;\n    public std.vector<std.unique_ptr<Weapon>> all;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::move_field<std::unique_ptr<Weapon>>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::move_field<std::vector<std::unique_ptr<Weapon>>>")) << r.cpp;
    const hotc::TranslateResult loc =
        weapon_translate("    public void Run(ref std.unique_ptr<Weapon> p) { std.unique_ptr<Weapon> q; }\n");
    EXPECT_TRUE(loc.ok) << loc.diagnostics;
}

// The parameter of a lambda is not a local of the function after the lambda.
TEST(HandleTranslation, LambdaParameterDoesNotLeakItsType)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public void Take(int* q) { }\n    public void F(Foo f) { }\n"
        "    public void Run() { int h = 0; var l = (Weapon h) => 1; this.Take(h); }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A cast to "T&", "T**" or a script class pointer would reinterpret the handle. "(T*)h" of a handle is allowed.
TEST(HandleTranslation, CastToAHandleReferenceOrDoublePointerIsAnError)
{
    const char* hint = "use 'as' or '(";
    for (const char* cast : {"(Weapon**)h", "(Foo*)f"})
    {
        const hotc::TranslateResult r =
            weapon_translate(std::string("    public void Run(Weapon h, Foo f) { var x = ") + cast + "; }\n");
        EXPECT_FALSE(r.ok) << cast;
        EXPECT_TRUE(has(r.diagnostics, hint)) << cast << "\n" << r.diagnostics;
    }
}

TEST(HandleTranslation, CastToABuiltinOrNativeValueTypeIsAllowed)
{
    const hotc::TranslateResult r = weapon_translate(
        "    public void Run(Vec3* v, float f, int* n) { var a = (Vec3*)v; var c = (int*)n; var d = "
        "(int)f; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// "ref T*" of a script class is a reference to a handle too: "this" cannot bind to it.
TEST(HandleTranslation, ThisCannotBindToAPointerReferenceParameter)
{
    const hotc::TranslateResult r =
        weapon_translate("    public void Take(ref Foo* h) { }\n    public void Run(Foo other) { if (other == null) return; other.Take(this); }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "'this' cannot bind to the reference parameter 'h' of the script class 'Foo'"))
        << r.diagnostics;
}

namespace
{
const char* const kGetStub = "[native, handle(\"std::shared_ptr<{T}>\"), raw_pointer(\"Get\")] class Weapon;\n";

hotc::TranslateResult get_stub_translate(const std::string& members, const std::string& prelude_stub = "")
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "w.h", kWeaponHeader);
    hotc::TranslateOptions o = temp_options(*dir, weapon_script(prelude_stub.empty() ? kGetStub : kWeaponStub, members));
    if (!prelude_stub.empty())
        o.preludes.push_back({"get.prelude", prelude_stub});
    return hotc::translate(o);
}
} // namespace

TEST(HandleTranslation, RawPointerCastOfAWeakHandleUsesTheAccessor)
{
    const hotc::TranslateResult r =
        get_stub_translate("    public void Take(Weapon* q) { }\n    public Weak<Weapon> w;\n    public void Run() { this.Take((Weapon*)this.w); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::lock(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, ").Get())")) << r.cpp;
}

TEST(HandleTranslation, RawPointerCastOfARefPointerHasNoAccessor)
{
    const hotc::TranslateResult r = get_stub_translate("    public void Take(Weapon* q) { }\n    public void Run(ref Weapon* p) { this.Take((Weapon*)p); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::cast_ptr<Weapon*>(p)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, ".Get()")) << r.cpp;
}

TEST(HandleTranslation, ANewHandleInALaterStubDropsTheOldAccessor)
{
    // The prelude states raw_pointer("Get"). The script stub states another handle form without it.
    const hotc::TranslateResult r = get_stub_translate(
        "    public void Take(Weapon* q) { }\n    public void Run() { Weapon h = null; this.Take((Weapon*)h); }\n",
        "[native, handle(\"Other<{T}>\"), raw_pointer(\"Get\")] class Weapon;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "h.get()")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "h.Get()")) << r.cpp;
}

TEST(HandleTranslation, RefPointerLocalOfAnInnerScopeDoesNotHideTheField)
{
    const hotc::TranslateResult r = get_stub_translate(
        "    public Weapon w;\n    public void Take(Weapon* q) { }\n    public void Run(Weapon* q) { { ref Weapon* w = q; } this.Take((Weapon*)w); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, ".Get())")) << r.cpp;
}

TEST(HandleTranslation, PlainHandleTypeIsTheMarkedOne)
{
    const std::string body = "    public %s w = new Weapon();\n    public void Hit() { %s a = new Weapon(); }\n";
    auto text = [&](const char* t)
    {
        std::string s = body;
        for (size_t p; (p = s.find("%s")) != std::string::npos;)
            s.replace(p, 2, t);
        return weapon_translate(s);
    };
    const hotc::TranslateResult bare = text("Weapon");
    const hotc::TranslateResult marked = text("Weapon");
    ASSERT_TRUE(bare.ok) << bare.diagnostics;
    ASSERT_TRUE(marked.ok) << marked.diagnostics;
    // The field row has no flag kNeverNull: the plain handle can be null.
    EXPECT_FALSE(has(bare.cpp, "kNeverNull")) << bare.cpp;
    EXPECT_EQ(bare.cpp, marked.cpp);
}

TEST(HandleTranslation, PlainHandleCanBeNull)
{
    const hotc::OldHandleFormsAllowedScope old_forms; // MIGRATION-TEMP: remove after migration
    const hotc::TranslateResult r = weapon_translate(
        "    public Weapon w = null;\n    public Weapon z;\n    public Weapon Get() { Weapon l; return null; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "hot::nonnull")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "kNeverNull")) << r.cpp;
    const hotc::TranslateResult w = weapon_translate("    [weak] public Weapon w;\n    public Weak<Weapon> v;\n");
    EXPECT_TRUE(w.ok) << w.diagnostics;
}
