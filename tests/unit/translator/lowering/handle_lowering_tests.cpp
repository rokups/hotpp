// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of the handle types: storage types and "new".
#include "emit.h"
#include "lower.h"
#include "parser/expression.h"
#include "parser/parser.h"
#include "parser/statement.h"
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace hotc;
using namespace lowering_test;

TEST(HandleLowering, HandleLocalUsesStorageType)
{
    std::vector<ast::Stub> stubs(1);
    stubs[0].name = "Weapon";
    stubs[0].is_native = true;
    stubs[0].handle = "std::shared_ptr<$T>";
    LineMap smap("");
    Diagnostics sdiag;
    TypeModel types;
    types.add_stubs(stubs, sdiag, smap);
    ASSERT_TRUE(sdiag.items.empty());

    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.body("Weapon x = null; var y = 1; int k;"),
        "std::shared_ptr<Weapon> x = nullptr; auto y = 1; int32_t k = int32_t();");
    EXPECT_EQ(f.body("foreach (Weapon w in ws) { }"), "for (auto __it0 = hot::iter(ws); __it0.next();) { std::shared_ptr<Weapon> w = __it0.current(); {} }");

    // Without a type model the output does not change.
    Fixture g;
    EXPECT_EQ(g.body("Weapon x = null;"), "Weapon x = nullptr;");
}

TEST(HandleLowering, NewHandle)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.expr("new Weapon(1)"), "std::make_shared<Weapon>(1)");
    EXPECT_EQ(f.expr("new Weapon(this.n)"), "std::make_shared<Weapon>(__st->n)");
    // Without a type model the type stays as written.
    Fixture g;
    EXPECT_EQ(g.expr("new Weapon(1)"), "Weapon(1)");
}

TEST(HandleLowering, NewValue)
{
    const TypeModel types = stub_model("Vec3", "", true);
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.expr("new Vec3(1, 2, 3)"), "Vec3(1, 2, 3)");
    Fixture g;
    EXPECT_EQ(g.expr("new Vec3(1, 2, 3)"), "Vec3(1, 2, 3)");
}

TEST(HandleLowering, NewCustomHandle)
{
    const TypeModel types = stub_model("Texture", "TexPtr<$T>");
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.expr("new Texture(\"a\")"), "TexPtr<Texture>(new Texture(\"a\"))");
}

TEST(HandleLowering, NewScriptClassCallsTheNewFunction)
{
    Fixture f;
    f.cx.script_classes.insert("Player");
    f.cx.new_classes.insert("Player");
    EXPECT_EQ(f.expr("new Player(1, f)"), "Player__new(1, f)");
    EXPECT_TRUE(f.errors().empty());
}

TEST(HandleLowering, NewScriptClassBeforeItsDefinitionIsAnError)
{
    Fixture f;
    f.cx.script_classes.insert("Player");
    f.expr("new Player()");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_NE(f.errors()[0].find("must come before the class that builds it with 'new'"), std::string::npos);
}

// The call-site conversion of a handle to a native parameter (task 33, phase 3).
TEST(HandleLowering, HandleToNativePointerAndReference)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    std::string carrier;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Use"); };
    f.cx.native_carrier = [&carrier](const std::string&, size_t arg, size_t) { return arg == 0 ? carrier : std::string(); };

    carrier = "p:Weapon";
    EXPECT_EQ(f.body("Weapon w = null; Use(w);"), "std::shared_ptr<Weapon> w = nullptr; Use(hot::as_ptr(w));");
    carrier = "r:Weapon";
    EXPECT_EQ(f.body("Weapon w = null; Use(w, 1);"), "std::shared_ptr<Weapon> w = nullptr; Use(hot::as_ref(w), 1);");
    // The handle form, a disagreement and another handle type keep the argument.
    carrier = "h:Weapon";
    EXPECT_EQ(f.body("Weapon w = null; Use(w);"), "std::shared_ptr<Weapon> w = nullptr; Use(w);");
    carrier = "";
    EXPECT_EQ(f.body("Weapon w = null; Use(w);"), "std::shared_ptr<Weapon> w = nullptr; Use(w);");
    carrier = "p:Shield";
    EXPECT_EQ(f.body("Weapon w = null; Use(w);"), "std::shared_ptr<Weapon> w = nullptr; Use(w);");
    // An explicit form and a non-handle argument are not converted.
    carrier = "p:Weapon";
    EXPECT_EQ(f.body("Weapon w = null; Use((Weapon*)w); Use(3);"),
        "std::shared_ptr<Weapon> w = nullptr; Use(hot::cast_ptr<Weapon*>(w.get())); Use(3);");
}

// A value lvalue of type T goes to a native "T*" or "const T*" parameter: "hot::as_ptr(x)".
TEST(HandleLowering, ValueLvalueToNativeValuePointer)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    std::string carrier;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Nudge"); };
    f.cx.native_carrier = [&carrier](const std::string&, size_t arg, size_t) { return arg == 0 ? carrier : std::string(); };

    carrier = "v:Vec3";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(hot::as_ptr(v));");
    carrier = "v:float";
    EXPECT_EQ(f.body("Nudge(health);"), "Nudge(hot::as_ptr(health));");
    carrier = "v:int32_t";
    EXPECT_EQ(f.body("int n = 0; Nudge(n);"), "int32_t n = 0; Nudge(hot::as_ptr(n));");
    // A native namespace on the parameter type still matches the script name.
    carrier = "v:Urho3D::Vec3";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(hot::as_ptr(v));");
    // Another type and a handle keep the argument.
    carrier = "v:float";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(v);");
    carrier = "v:Weapon";
    EXPECT_EQ(f.body("Weapon w = null; Nudge(w);"), "std::shared_ptr<Weapon> w = nullptr; Nudge(w);");
}

// The parameter spelling can lack the namespace that the script type has (HOT-68). A field of
// such a type goes to the "T*" parameter too.
TEST(HandleLowering, ValueLvalueToNativeValuePointerScopeDiffers)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    std::string carrier;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Nudge"); };
    f.cx.native_carrier = [&carrier](const std::string&, size_t arg, size_t) { return arg == 0 ? carrier : std::string(); };

    carrier = "v:Vec3";
    EXPECT_EQ(f.body("Urho3D.Vec3 v; Nudge(v);"), "Urho3D::Vec3 v = Urho3D::Vec3(); Nudge(hot::as_ptr(v));");
    carrier = "v:Urho3D::Vec3";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(hot::as_ptr(v));");
    // A different last name keeps the argument.
    carrier = "v:Urho3D::Vec";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(v);");
    // A name that ends with the same letters, but not after "::", keeps the argument.
    carrier = "v:MyVec3";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(v);");
    carrier = "v:Urho3D::MyVec3";
    EXPECT_EQ(f.body("Vec3 v; Nudge(v);"), "Vec3 v = Vec3(); Nudge(v);");
    carrier = "v:Vec3";
    EXPECT_EQ(f.body("Urho3D.MyVec3 v; Nudge(v);"), "Urho3D::MyVec3 v = Urho3D::MyVec3(); Nudge(v);");
}

// A local "T*" goes to a native "T**" out-pointer parameter: "hot::as_out_ptr(p)".
TEST(HandleLowering, LocalPointerToNativeOutPointer)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Parse"); };
    f.cx.native_carrier = [](const std::string&, size_t arg, size_t) { return arg == 0 ? std::string("o:char*") : std::string(); };

    EXPECT_EQ(f.body("char* end = null; Parse(end);"), "char* end = nullptr; Parse(hot::as_out_ptr(end));");
}

// The explicit marker "&x" (HOT-70): the same call as the implicit form for a known native
// "T*" parameter, and the raw address "std::addressof(x)" elsewhere.
TEST(HandleLowering, AddressMarkerAsCallArgument)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    std::string carrier;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Nudge"); };
    f.cx.native_carrier = [&carrier](const std::string&, size_t arg, size_t) { return arg == 0 ? carrier : std::string(); };

    carrier = "v:Vec3";
    EXPECT_EQ(f.body("Vec3 v; Nudge(&v);"), "Vec3 v = Vec3(); Nudge(hot::as_ptr(v));");
    EXPECT_EQ(f.body("Vec3 v; Nudge((&v));"), "Vec3 v = Vec3(); Nudge((\x01std::addressof(v)));");
    carrier = "o:char*";
    EXPECT_EQ(f.body("char* end = null; Nudge(&end);"), "char* end = nullptr; Nudge(hot::as_out_ptr(end));");
    // The scope of the parameter type differs from the script type.
    carrier = "o:Urho3D::Vec3*";
    EXPECT_EQ(f.body("Urho3D.Vec3* p = null; Nudge(&p);"), "Urho3D::Vec3* p = nullptr; Nudge(hot::as_out_ptr(p));");
    carrier = "o:Vec3*";
    EXPECT_EQ(f.body("Urho3D.Vec3* p = null; Nudge(p);"), "Urho3D::Vec3* p = nullptr; Nudge(hot::as_out_ptr(p));");
    // "void*" (no known "T*"), another type, and a field "T**": the raw address.
    carrier = "";
    EXPECT_EQ(f.body("Vec3 v; Nudge(&v);"), "Vec3 v = Vec3(); Nudge(\x01std::addressof(v));");
    carrier = "v:float";
    EXPECT_EQ(f.body("Vec3 v; Nudge(&v);"), "Vec3 v = Vec3(); Nudge(\x01std::addressof(v));");
    carrier = "v:Vec3";
    EXPECT_EQ(f.body("Vec3 v; Vec3 w; Nudge(&v.x);"), "Vec3 v = Vec3(); Vec3 w = Vec3(); Nudge(\x01std::addressof(hot::deref(v).x));");
}

TEST(HandleLowering, AddressMarkerErrors)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Nudge"); };
    f.cx.native_carrier = [](const std::string&, size_t, size_t) { return std::string("v:Vec3"); };
    f.body("Vec3 v; var p = &v;");
    ASSERT_EQ(f.errors().size(), 1u);
    EXPECT_NE(f.errors()[0].find("'&' is valid only as a call argument"), std::string::npos) << f.errors()[0];
    Fixture g;
    g.cx.types = &types;
    g.body("Weapon w = null; Use(&w);");
    ASSERT_EQ(g.errors().size(), 1u);
    EXPECT_NE(g.errors()[0].find("'&' on the handle 'w'"), std::string::npos) << g.errors()[0];
    Fixture h;
    h.cx.types = &types;
    h.body("Weapon w = null; std.addressof(w);");
    ASSERT_EQ(h.errors().size(), 1u);
    EXPECT_NE(h.errors()[0].find("write &x"), std::string::npos) << h.errors()[0];
}

TEST(HandleLowering, HandleToNativeNeedsTheHooks)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Use"); };
    EXPECT_EQ(f.body("Weapon w = null; Use(w);"), "std::shared_ptr<Weapon> w = nullptr; Use(w);");
}

// A "T?" argument of a native call unwraps when an overload takes a "T" there and none takes an optional.
TEST(HandleLowering, OptionalToNativeParameterUnwraps)
{
    Fixture f;
    std::vector<std::vector<std::string>> overloads;
    f.cx.native_key = [](const ast::CallExpr&) { return std::string("Use"); };
    f.cx.native_overloads = [&overloads](const std::string&, size_t) { return overloads; };
    const auto unwrapped = [&f](const std::string& code)
    { return f.body(code).find("hot::nonnull(s, ") != std::string::npos; };

    overloads = {{"const std::string &"}};
    EXPECT_TRUE(unwrapped("string? s = null; Use(s);"));
    overloads = {{"std::string_view"}};
    EXPECT_TRUE(unwrapped("string? s = null; Use(s);"));
    overloads = {{"const std::vector<int> &"}};
    EXPECT_FALSE(unwrapped("string? s = null; Use(s);"));
    // The scope of the name can differ.
    overloads = {{"const Vector3 &"}};
    EXPECT_TRUE(unwrapped("Urho3D::Vector3? s = null; Use(s);"));
    // An overload with an optional keeps the argument. A non-const reference keeps it too.
    overloads = {{"const std::string &"}, {"const std::optional<std::string> &"}};
    EXPECT_FALSE(unwrapped("string? s = null; Use(s);"));
    overloads = {{"std::string &"}};
    EXPECT_FALSE(unwrapped("string? s = null; Use(s);"));
    // A pack place unwraps only after a string parameter.
    overloads = {{"const std::string &", "Args &&...", "+"}};
    EXPECT_TRUE(unwrapped("int? s = null; Use(\"a\", s);"));
    overloads = {{"int", "Args &&...", "+"}};
    EXPECT_FALSE(unwrapped("int? s = null; Use(1, s);"));
    // Without a hook the call stays.
    overloads = {{"const std::string &"}};
    f.cx.native_overloads = nullptr;
    EXPECT_FALSE(unwrapped("string? s = null; Use(s);"));
}

// A "std.function<R(A)>" callee converts the arguments to its parameter types.
TEST(HandleLowering, OptionalToFunctionObjectParameterUnwraps)
{
    Fixture f;
    const std::string out = f.body("std.function<void(string)> cb; string? s = null; cb(s);");
    EXPECT_NE(out.find("cb(hot::nonnull(s, "), std::string::npos) << out;
    Fixture g;
    const std::string keep = g.body("std.function<void(string?)> cb; string? s = null; cb(s);");
    EXPECT_NE(keep.find("cb(s)"), std::string::npos) << keep;
    // Another namespace and a parameter name in the signature.
    Fixture h;
    const std::string named = h.body("ea.function<bool(ea.string address, int n)> cb; ea.string? s = null; cb(s, 1);");
    EXPECT_NE(named.find("cb(hot::nonnull(s, "), std::string::npos) << named;
}

// A plain counted "T" to a "T*" or "readonly T*" is implicit (phase 4): "hot::as_ptr(x)". An
// intrusive handle converts in C++, so its text does not change.
TEST(BorrowToOwner, PlainToPointerIsImplicit)
{
    const TypeModel types = stub_model("Weapon", "std::shared_ptr<$T>");
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.body("Weapon w = null; Weapon* p = w; readonly Weapon* c = w; Weapon* n = null;"),
        "std::shared_ptr<Weapon> w = nullptr; Weapon* p = hot::as_ptr(w); const Weapon* c = hot::as_ptr(w); "
        "Weapon* n = nullptr;");
    EXPECT_TRUE(f.errors().empty());

    const TypeModel intrusive = stub_model("Texture", "TexPtr<$T>");
    Fixture g;
    g.cx.types = &intrusive;
    EXPECT_EQ(g.body("Texture t = null; Texture* p = t;"), "TexPtr<Texture> t = nullptr; Texture* p = t;");
}

// "unsafe { ... }" emits a plain C++ block.
TEST(UnsafeBlock, EmitsAPlainBlock)
{
    Fixture f;
    EXPECT_EQ(f.body("unsafe { var a = 1; }"), "{ auto a = 1; }");
}
