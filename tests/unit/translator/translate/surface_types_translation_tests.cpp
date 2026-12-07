// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the surface type names Value<C>, Weak<T> and Box<S>. Each new form gives the same C++
// as the old form: the test translates both texts and compares the results. A plain class name is
// the handle: a test reads an old text with a plain class name in the meaning of the old language.
#include "hot/hotc_lib.h"
#include "parser/migrate_marks.h"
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

// "old_meaning": a plain class name has the meaning of the old language (the box of a script class).
hotc::TranslateResult run(const std::string& body, bool old_meaning = false)
{
    hotc::g_old_class_meaning = old_meaning; // MIGRATION-TEMP: remove after migration (the old meaning)
    hotc::TranslateResult r = translate_text(std::string(kDecls) + body);
    hotc::g_old_class_meaning = false;
    return r;
}

// Both texts must translate and give the same C++.
void expect_same(const std::string& old_body, const std::string& new_body, bool old_meaning = false)
{
    const hotc::TranslateResult a = run(old_body, old_meaning);
    const hotc::TranslateResult b = run(new_body);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_FALSE(a.cpp.empty());
    EXPECT_EQ(a.cpp, b.cpp);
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
    expect_same(
        "class H {\n"
        "    public Pt a;\n"
        "    public void F(Pt p) { Pt l; }\n"
        "    public Pt G() { return new $Pt(); }\n"
        "}\n",
        "class H {\n"
        "    public Value<Pt> a;\n"
        "    public void F(Value<Pt> p) { Value<Pt> l; }\n"
        "    public Value<Pt> G() { return new $Pt(); }\n"
        "}\n",
        true);
}

TEST(SurfaceTypes, PlainClassIsTheHandle)
{
    expect_same(
        "class H {\n"
        "    public $Pt a;\n"
        "    public std.vector<$Pt> v;\n"
        "    public void F($Pt p) { $Pt l = p; if (l is $Pt) { } }\n"
        "    public $Pt G() { return new $Pt(); }\n"
        "}\n",
        "class H {\n"
        "    public Pt a;\n"
        "    public std.vector<Pt> v;\n"
        "    public void F(Pt p) { Pt l = p; if (l is Pt) { } }\n"
        "    public Pt G() { return new Pt(); }\n"
        "}\n");
}

TEST(SurfaceTypes, ValueInTemplateArgument)
{
    expect_same("class H { public std.vector<Pt> v; }\n", "class H { public std.vector<Value<Pt>> v; }\n", true);
}

TEST(SurfaceTypes, ValueForeachGivesTheDiagnosticOfTheOldForm)
{
    // A foreach variable of a class value copies the element: both forms give the same error.
    const hotc::TranslateResult a = run("class H { public std.vector<Pt> v; public void F() { foreach (Pt q in v) { } } }\n", true);
    const hotc::TranslateResult b =
        run("class H { public std.vector<Value<Pt>> v; public void F() { foreach (Value<Pt> q in v) { } } }\n");
    EXPECT_FALSE(a.ok);
    EXPECT_FALSE(b.ok);
    // The columns differ: the new text is longer.
    EXPECT_EQ(a.diagnostics.substr(a.diagnostics.find("error:")), b.diagnostics.substr(b.diagnostics.find("error:")));
}

TEST(SurfaceTypes, ValueWithSpacesInsideTheBrackets)
{
    expect_same("class H { public Value<Pt> a; }\n", "class H { public Value< Pt > a; }\n");
}

TEST(SurfaceTypes, WeakOnFieldParameterAndLocal)
{
    expect_same(
        "class H {\n"
        "    [weak]\n"
        "    public $Node w = null;\n"
        "    public void F([weak] $Node p) { [weak] $Node l = null; }\n"
        "}\n",
        "class H {\n"
        "    \n"
        "    public Weak<Node> w = null;\n"
        "    public void F(Weak<Node> p) { Weak<Node> l = null; }\n"
        "}\n");
}

TEST(SurfaceTypes, BoxOnFieldParameterLocalAndReturn)
{
    expect_same(
        "class H {\n"
        "    public $Stats s = null;\n"
        "    public void F($Stats p) { $Stats l = new $Stats(); }\n"
        "    public $Stats G() { return new $Stats(); }\n"
        "}\n",
        "class H {\n"
        "    public Box<Stats> s = null;\n"
        "    public void F(Box<Stats> p) { Box<Stats> l = new $Stats(); }\n"
        "    public Box<Stats> G() { return new $Stats(); }\n"
        "}\n");
}

TEST(SurfaceTypes, BoxInTemplateArgument)
{
    expect_same(
        "class H {\n"
        "    public std.vector<$Stats> v;\n"
        "    public void F() { foreach ($Stats q in v) { } }\n"
        "}\n",
        "class H {\n"
        "    public std.vector<Box<Stats>> v;\n"
        "    public void F() { foreach (Box<Stats> q in v) { } }\n"
        "}\n");
}

TEST(SurfaceTypes, BoxInACast)
{
    expect_same(
        "class H { public void F($Stats s) { $Stats m = ($Stats)s; } }\n",
        "class H { public void F(Box<Stats> s) { Box<Stats> m = (Box<Stats>)s; } }\n");
}

TEST(SurfaceTypes, NewForms)
{
    // The new forms are types. "new" keeps the old spelling.
    const hotc::TranslateResult r = run("class H { public Box<Stats> s = new $Stats(); public Value<Pt> p = new $Pt(); }\n");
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
