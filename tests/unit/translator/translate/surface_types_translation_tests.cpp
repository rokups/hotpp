// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the surface type names Value<C>, Weak<T> and Box<S>. A plain class name is the handle.
#include "parser/migrate_marks.h"
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

// The declarations that the bodies use: a script class, a struct and a class with a handle.
const char* kDecls =
    "class Pt { public int x = 1; }\n"
    "class Node { public int hp = 0; }\n"
    "struct Stats { public int a = 0; }\n";

hotc::TranslateResult run(const std::string& body)
{
    return translate_text(std::string(kDecls) + body);
}

// Both texts must translate and give the same C++.
void expect_same(const std::string& a_body, const std::string& b_body)
{
    const hotc::TranslateResult a = run(a_body);
    const hotc::TranslateResult b = run(b_body);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_FALSE(a.cpp.empty());
    EXPECT_EQ(a.cpp, b.cpp);
}

void expect_ok(const std::string& body)
{
    const hotc::TranslateResult r = run(body);
    EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    EXPECT_FALSE(r.cpp.empty());
}

void expect_error(const std::string& body, const std::string& message)
{
    const hotc::TranslateResult r = run(body);
    EXPECT_FALSE(r.ok) << body;
    EXPECT_NE(r.diagnostics.find(message), std::string::npos) << body << "\n" << r.diagnostics;
}

} // namespace

TEST(SurfaceTypes, ValueOnFieldParameterLocalAndReturn)
{
    expect_ok(
        "class H {\n"
        "    public Value<Pt> a;\n"
        "    public void F(Value<Pt> p) { Value<Pt> l; }\n"
        "    public Value<Pt> G() { return new Pt(); }\n"
        "}\n");
}

TEST(SurfaceTypes, PlainClassIsTheHandle)
{
    expect_ok(
        "class H {\n"
        "    public Pt a;\n"
        "    public std.vector<Pt> v;\n"
        "    public void F(Pt p) { Pt l = p; if (l is Pt) { } }\n"
        "    public Pt G() { return new Pt(); }\n"
        "}\n");
}

TEST(SurfaceTypes, ValueInTemplateArgument)
{
    expect_ok("class H { public std.vector<Value<Pt>> v; }\n");
}

TEST(SurfaceTypes, ValueForeachIsAnError)
{
    // A foreach variable of a class value copies the element.
    const hotc::TranslateResult b =
        run("class H { public std.vector<Value<Pt>> v; public void F() { foreach (Value<Pt> q in v) { } } }\n");
    EXPECT_FALSE(b.ok);
    EXPECT_NE(b.diagnostics.find("error:"), std::string::npos) << b.diagnostics;
}

TEST(SurfaceTypes, ValueWithSpacesInsideTheBrackets)
{
    expect_same("class H { public Value<Pt> a; }\n", "class H { public Value< Pt > a; }\n");
}

TEST(SurfaceTypes, WeakOnFieldParameterAndLocal)
{
    expect_ok(
        "class H {\n"
        "    public Weak<Node> w = null;\n"
        "    public void F(Weak<Node> p) { Weak<Node> l = null; }\n"
        "}\n");
}

TEST(SurfaceTypes, BoxOnFieldParameterLocalAndReturn)
{
    expect_ok(
        "class H {\n"
        "    public Box<Stats> s = null;\n"
        "    public void F(Box<Stats> p) { Box<Stats> l = new Box<Stats>(); }\n"
        "    public Box<Stats> G() { return new Box<Stats>(); }\n"
        "}\n");
}

TEST(SurfaceTypes, BoxInTemplateArgument)
{
    expect_ok(
        "class H {\n"
        "    public std.vector<Box<Stats>> v;\n"
        "    public void F() { foreach (Box<Stats> q in v) { } }\n"
        "}\n");
}

TEST(SurfaceTypes, BoxInACast)
{
    expect_ok("class H { public void F(Box<Stats> s) { Box<Stats> m = (Box<Stats>)s; } }\n");
}

// A cast "(T)x" to a class is the handle cast "($T)x": the same C++.
TEST(SurfaceTypes, PlainClassCastIsTheHandleCast)
{
    const hotc::OldHandleFormsAllowedScope old_forms; // MIGRATION-TEMP: remove after migration
    const auto body = [](const std::string& m)
    {
        return "class Mid : Node { public int k = 2; }\nclass H {\n    public int F(Node n) {\n        " + m + "Mid a = ("
            + m + "Mid)n;\n        int k = ((" + m + "Mid)n).k;\n        " + m + "Mid b = (" + m + "Mid)(n);\n"
            + "        return a.k + b.k + k;\n    }\n}\n";
    };
    expect_same(body("$"), body(""));
    // The old form has no generic class: "(Cell<int>)c" is new.
    expect_ok("class Cell<T> { public T v; }\nclass H { public int F(Cell<int> c) { Cell<int> d = (Cell<int>)c; return d.v; } }\n");
}

// A class in the template arguments of an expression is the handle, as in a declaration.
TEST(SurfaceTypes, PlainClassInExpressionTemplateArguments)
{
    const hotc::OldHandleFormsAllowedScope old_forms; // MIGRATION-TEMP: remove after migration
    const auto body = [](const std::string& m)
    {
        return "class H {\n    public std.vector<" + m + "Pt> F() {\n        std.vector<" + m + "Pt> v = std.vector<" + m
            + "Pt>();\n        var w = new std.vector<" + m + "Pt>();\n        v.push_back(new " + m + "Pt());\n"
            + "        return v;\n    }\n}\n";
    };
    expect_same(body("$"), body(""));
}

// shortcut: "Cell<$Pt>" and "Cell<Pt>" have the same members but two instance names (the parser
// names the instance before the flip); upgrade when the generic key reads the flipped tree.
TEST(SurfaceTypes, PlainClassInAGenericArgument)
{
    const hotc::OldHandleFormsAllowedScope old_forms; // MIGRATION-TEMP: remove after migration
    const auto body = [](const std::string& m)
    {
        return "class Cell<T> { public T v; }\nclass H {\n    public Cell<" + m + "Pt> c = new Cell<" + m + "Pt>();\n}\n";
    };
    expect_ok(body("$"));
    expect_ok(body(""));
}

// "(f)(x)" with a callable value "f" (a lambda local, a std.function field) is a call, not a cast.
TEST(SurfaceTypes, CallOfAParenthesizedCallableValueIsACall)
{
    const hotc::TranslateResult r = run("class H {\n    public std.function<int(int)> fcb;\n    public int F() {\n"
                                        "        var cb = (int a) => a * 2;\n        int r = (cb)(2) + (cb)(2 + 1);\n"
                                        "        return r + (fcb)(3) + (this.fcb)(4);\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("cast_script"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("(cb)(2)"), std::string::npos) << r.cpp;
}

TEST(SurfaceTypes, PlainCastOfOtherTypes)
{
    expect_ok("class H { public void F(Stats s) { Stats a = (Stats)s; std.string t = (std.string)\"x\"; } }\n");
}

TEST(SurfaceTypes, NewForms)
{
    // The new forms are types, also after "new".
    const hotc::TranslateResult r = run("class H { public Box<Stats> s = new Box<Stats>(); public Value<Pt> p = new Pt(); }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(SurfaceTypes, WeakNeedsTheTopLevel)
{
    const std::string msg = "Weak<T> is valid only as the full type of a field, a parameter or a local";
    expect_error("class H { public std.vector<Weak<Node>> v; }\n", msg);
    expect_error("class H { public Weak<Node> F() { return null; } }\n", msg);
    expect_error("class H { public void F(in Weak<Node> p) { } }\n", msg);
    expect_error("class H { public Weak<Node> p { get; set; } }\n", msg);
    expect_error("class H { public void F() { var x = new std.vector<Weak<Node>>(); } }\n", msg);
}

TEST(SurfaceTypes, ValueNeedsAScriptClass)
{
    expect_error("class H { public Value<Stats> s; }\n", "Value<C> needs a script class: 'Stats' is a struct");
    expect_error("class H { public Value<int> s; }\n", "Value<C> needs a script class with no native base: 'int32_t' is not one");
    expect_error("class H { public void F() { Value<Stats> s; } }\n", "Value<C> needs a script class: 'Stats' is a struct");
}

TEST(SurfaceTypes, BoxNeedsAStruct)
{
    expect_error("class H { public Box<Pt> s; }\n", "Box<S> needs a struct of the script: 'Pt' is not one");
    expect_error("class H { public Box<int> s; }\n", "Box<S> needs a struct of the script: 'int32_t' is not one");
}

TEST(SurfaceTypes, AnalyzeGivesTheSameErrors)
{
    // The language server calls analyze(): it reports the errors of the new names too.
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.generation = 1;
    o.script_text = std::string(kDecls) + "class H { public std.vector<Weak<Node>> v; }\n";
    const hotc::AnalyzeResult weak = hotc::analyze(o.script_text, o);
    ASSERT_FALSE(weak.errors.empty());
    EXPECT_NE(weak.errors[0].message.find("Weak<T> is valid only as the full type"), std::string::npos);
    o.script_text = std::string(kDecls) + "class H { public Value<Stats> s; }\n";
    const hotc::AnalyzeResult value = hotc::analyze(o.script_text, o);
    EXPECT_NE(value.diagnostics.find("Value<C> needs a script class: 'Stats' is a struct"), std::string::npos)
        << value.diagnostics;
}

TEST(SurfaceTypes, GenericDeclarationWithTheSameNameWins)
{
    // A generic of the script is not a surface type.
    const hotc::TranslateResult r = translate_text(
        "struct Box<T> { public T value; }\nint F() { Box<int> b; b.value = 3; return b.value; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// "(T)(x)" is a cast when "T" names a type: an enum, a struct, std.string and "(const T)(x)". The
// operand keeps its group. A local lambda "(cb)(2)" stays a call.
TEST(SurfaceTypes, CallOfAParenthesizedTypeIsACast)
{
    const hotc::TranslateResult r = run("enum E { A, B }\nclass H {\n    public E F(int i, Stats s, std.string t) {\n"
                                        "        E e = (E)(i + 1);\n        Stats c = (Stats)(s);\n"
                                        "        std.string u = (std.string)(t);\n        Stats d = (const Stats)(s);\n"
                                        "        var cb = (int a) => a * 2;\n        int k = (cb)(2);\n        return e;\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("E e = (E)(i + 1);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("const Stats c = (Stats)(s);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("const std::string u = (std::string)(t);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("const Stats d = (const Stats)(s);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("const int32_t k = (cb)(2);"), std::string::npos) << r.cpp;
}

// The template arguments of a type callee are the C++ of the declaration's type, for a script class.
TEST(SurfaceTypes, TypeCalleeOfAScriptClassMatchesTheDeclaration)
{
    const hotc::TranslateResult r = run("class Gen<T> { public T v; }\nclass H {\n"
                                        "    public std.vector<Pt> v = std.vector<Pt>();\n    public Gen<Pt> g = new Gen<Pt>();\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("std::vector<std::shared_ptr<Pt>> v;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("std::vector<std::shared_ptr<Pt>>()"), std::string::npos) << r.cpp;
}
