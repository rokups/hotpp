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

TEST(SurfaceTypes, ValueOnFieldParameterAndLocal)
{
    expect_ok(
        "class H {\n"
        "    public Value<Pt> a;\n"
        "    public void F(in Value<Pt> p) { Value<Pt> l; }\n"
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

// Value<X> of a struct or a builtin is X. A script class is the object (a value object).
TEST(SurfaceTypes, ValueOfAnyTypeIsTheTypeOrTheBox)
{
    const hotc::TranslateResult r = run("class H {\n    public Value<Stats> s;\n    public Value<int> x;\n    public Value<Pt> p;\n"
                                        "    public void F() { Value<Stats> l = s; Value<int> i = x; }\n}\n"
                                        "class Gen<T> { public Value<T> v; }\nclass U {\n    public Gen<Stats> a;\n    public Gen<Pt> b;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"Stats s;", "int32_t x;", "hot::CellValue<Pt_Shell> p;", "Stats v;", "hot::CellValue<Pt_Shell> v;"})
        EXPECT_NE(r.cpp.find(s), std::string::npos) << s << "\n" << r.cpp;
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
    o.script_text = std::string(kDecls) + "class H { public Box<Pt> s; }\n";
    const hotc::AnalyzeResult box = hotc::analyze(o.script_text, o);
    EXPECT_NE(box.diagnostics.find("Box<S> needs a struct of the script: 'Pt' is not one"), std::string::npos)
        << box.diagnostics;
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

namespace
{

// "Node" is a native class with the counted templates SharedPtr and WeakPtr. "Find<T>" is a native
// function template.
const char* kNativeHeader =
    "#include <functional>\n#include <map>\n#include <memory>\n#include <optional>\n#include <string>\n"
    "#include <utility>\n#include <variant>\n#include <vector>\n"
    "template <class T> class SharedPtr { public: SharedPtr() {} SharedPtr(T* p) : p_(p) {} T* operator->() const { return p_; }\n"
    "    T* Get() const { return p_; } private: T* p_ = nullptr; };\n"
    "template <class T> class WeakPtr { public: WeakPtr() {} WeakPtr(T* p) : p_(p) {} T* Get() const { return p_; }\n"
    "    private: T* p_ = nullptr; };\n"
    "class Node { public: virtual ~Node() {} int id = 0; template <class T> int Count2() { return 0; } };\n"
    "template <class T> T* Find() { return nullptr; }\n"
    "template <class T> int Count() { return 0; }\n"
    "template <class T, int N> int CountN() { return N; }\n"
    "namespace Urho3D { class StaticModel { public: virtual ~StaticModel() {} }; }\n"
    "template <class T> SharedPtr<T> MakeShared() { return SharedPtr<T>(new T()); }\n";

hotc::TranslateResult run_native(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "n.h", kNativeHeader);
    return hotc::translate(temp_options(*dir,
        "using \"n.h\";\n[native, handle(\"SharedPtr<{T}>\"), weak_handle(\"WeakPtr<{T}>\")] class Node;\n"
        "class Pt { public int x = 1; }\n"
            + body));
}

} // namespace

// A C++ template reads a plain counted class as the handle: the two spellings give the same C++.
// A handle template ("std.unique_ptr<C>") holds the class.
TEST(SurfaceTypesTemplateArgs, CppTemplateReadsThePlainClassAsTheHandle)
{
    const auto body = [](const std::string& n, const std::string& p)
    {
        return "class H {\n    public std.vector<" + n + "> a;\n    public std.map<std.string, " + n + "> b;\n"
            + "    public std.function<void(" + n + ")> c;\n    public std.optional<" + n + "> e;\n"
            + "    public std.vector<std.vector<" + n + ">> f;\n    public std.pair<" + n + ", int> g;\n"
            + "    public std.vector<" + p + "> h;\n    public std.map<" + p + ", " + n + "> i;\n"
            + "    public std.unique_ptr<Node> u;\n"
            + "    public void F() { var x = std.vector<" + n + ">(); var y = new std.vector<" + p + ">(); }\n}\n";
    };
    const hotc::TranslateResult a = run_native(body("Node", "Pt"));
    const hotc::TranslateResult b = run_native(body("SharedPtr<Node>", "std.shared_ptr<Pt>"));
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_EQ(a.cpp, b.cpp);
    for (const char* s : {"std::vector<SharedPtr<Node>> a;", "std::map<std::string, SharedPtr<Node>> b;",
             "std::function<void(SharedPtr<Node>)> c;", "std::optional<SharedPtr<Node>> e;",
             "std::vector<std::vector<SharedPtr<Node>>> f;", "std::pair<SharedPtr<Node>, int32_t> g;",
             "std::vector<std::shared_ptr<Pt>> h;", "std::unique_ptr<Node> u;", "std::vector<SharedPtr<Node>>()"})
        EXPECT_NE(a.cpp.find(s), std::string::npos) << s << "\n" << a.cpp;
}

// A function template reads a native class as the class ("Find<Node>" gives a "Node*").
TEST(SurfaceTypesTemplateArgs, FunctionTemplateKeepsTheNativeClass)
{
    const hotc::TranslateResult r = run_native("class H {\n    public std.variant<Node, int> v;\n"
                                               "    public void F() {\n        Node* p = Find<Node>();\n"
                                               "        var s = std.make_shared<Node>();\n"
                                               "        var g = std.get<SharedPtr<Node>>(v);\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s :
        {"Find<Node>()", "std::make_shared<Node>()", "std::get<SharedPtr<Node>>(", "std::variant<SharedPtr<Node>, int32_t> v;"})
        EXPECT_NE(r.cpp.find(s), std::string::npos) << s << "\n" << r.cpp;
}

// A generic of the script reads the argument as the base type. Each modifier gives its own stable instance.
TEST(SurfaceTypesTemplateArgs, GenericInstancesOfModifiersAreDistinct)
{
    const std::string body = "struct MyGen<T> { public T v; }\nclass H {\n    public MyGen<Node> a;\n    public MyGen<Node*> b;\n"
                             "    public MyGen<Node?> c;\n}\n";
    const hotc::TranslateResult r = run_native(body);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp, run_native(body).cpp);
    for (const char* s : {"SharedPtr<Node> v;", "hot::CheckedPtr<Node> v;", "std::optional<SharedPtr<Node>> v;",
             "MyGen_G_Node a;", "MyGen_G_Node_M0P b;", "MyGen_G_Node_M0O c;"})
        EXPECT_NE(r.cpp.find(s), std::string::npos) << s << "\n" << r.cpp;
    // A struct holds no script class: a class generic does.
    const hotc::TranslateResult v =
        run_native("class Cell<T> { public T v; }\nclass H {\n    public Cell<Value<Pt>> d;\n    public Cell<Pt> e;\n}\n");
    ASSERT_TRUE(v.ok) << v.diagnostics;
    EXPECT_NE(v.cpp.find("Cell_G_Value_Pt"), std::string::npos) << v.cpp;
    EXPECT_NE(v.cpp.find("Cell_G_Pt"), std::string::npos) << v.cpp;
    // A mark inside a template argument also gives its own name.
    const hotc::TranslateResult n = run_native("struct MyGen<T> { public T v; }\nclass H {\n    public MyGen<std.function<void(Node*, Node)>> a;\n"
                                               "    public MyGen<std.function<void(Node, Node*)>> b;\n}\n");
    ASSERT_TRUE(n.ok) << n.diagnostics;
}

// In a generic, "T" of a counted class is the handle: a null test and "T?" work.
TEST(SurfaceTypesTemplateArgs, GenericMemberOfACountedClassIsTheHandle)
{
    const hotc::TranslateResult r = run_native(
        "class Holder<T> {\n    public T v;\n    public bool Has() { return v != null; }\n    public T? Opt() { return v; }\n}\n"
        "class H {\n    public Holder<Node> a;\n    public Holder<Pt> b;\n    public bool F() { return a.Has() && b.Has(); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("SharedPtr<Node> v;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("std::shared_ptr<Pt> v;"), std::string::npos) << r.cpp;
}

TEST(SurfaceTypesTemplateArgs, ValueOfANativeClassIsTheObject)
{
    for (const char* body :
        {"class H { public std.vector<Value<Node>> v; }\n", "class G<T> { public T v; }\nclass H { public G<Value<Node>> g; }\n",
            "class Q<T> { public Value<T> v; }\nclass H { public Q<Node> q; }\n"})
    {
        const hotc::TranslateResult r = run_native(body);
        EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    }
    const hotc::TranslateResult r = run_native("class H { public std.vector<Value<Node>> v; }\n");
    EXPECT_NE(r.cpp.find("std::vector<hot::InlineValue<Node>> v;"), std::string::npos) << r.cpp;
}

// HOT-156: a type reads a plain counted class as the counted pointer. A C++ function call reads a top-level
// template argument as the class. The note [ptr_args] ("std.get") and Ptr<T> give the counted pointer.
TEST(SurfaceTypesTemplateArgs, FunctionCallReadsTheClassAndPtrIsThePointer)
{
    const hotc::TranslateResult r = run_native("int Size<T>() => 1;\n"
                                               "class H {\n"
                                               "    public std.vector<Node> a;\n    public std.vector<Pt> b;\n"
                                               "    public std.variant<Node, int> v;\n    public std.variant<Pt, int> w;\n"
                                               "    public Ptr<Node> pn;\n    public Ptr<Pt> pp;\n"
                                               "    public std.vector<Ptr<Node>> vn;\n    public std.vector<std.vector<Ptr<Pt>>> vv;\n"
                                               "    public void F(Node n) {\n"
                                               "        var g = std.get<Node>(v);\n        var h = std.get<Pt>(w);\n"
                                               "        bool b1 = std.holds_alternative<Pt>(w);\n"
                                               "        Node* p = Find<Node>();\n        int c1 = Count<Pt>();\n"
                                               "        int c2 = Count<std.vector<Pt>>();\n        int c3 = Count<std.vector<Node>>();\n"
                                               "        int c4 = Count<Ptr<Node>>();\n        int c5 = Count<Ptr<Pt>>();\n"
                                               "        var m = MakeShared<Node>();\n        var s = std.make_shared<Pt>();\n"
                                               "        int k = n.Count2<Pt>();\n        int k2 = n.Count2<Node>();\n"
                                               "        var x = std.vector<Node>();\n        var y = std.vector<Pt>();\n"
                                               "        int z = Size<Pt>() + Size<Node>();\n"
                                               "    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"std::vector<SharedPtr<Node>> a;", "std::vector<std::shared_ptr<Pt>> b;",
             "std::variant<SharedPtr<Node>, int32_t> v;", "std::variant<std::shared_ptr<Pt>, int32_t> w;",
             "SharedPtr<Node> pn;", "std::shared_ptr<Pt> pp;", "std::vector<SharedPtr<Node>> vn;",
             "std::vector<std::vector<std::shared_ptr<Pt>>> vv;", "std::get<SharedPtr<Node>>(", "std::get<std::shared_ptr<Pt>>(",
             "std::holds_alternative<std::shared_ptr<Pt>>(", "Find<Node>()", "Count<Pt>()",
             "Count<std::vector<std::shared_ptr<Pt>>>()", "Count<std::vector<SharedPtr<Node>>>()", "Count<SharedPtr<Node>>()",
             "Count<std::shared_ptr<Pt>>()", "MakeShared<Node>()", "std::make_shared<Pt>()", "Count2<Pt>()", "Count2<Node>()",
             "std::vector<SharedPtr<Node>>()", "std::vector<std::shared_ptr<Pt>>()", "Size_G_Pt()", "Size_G_Node()"})
        EXPECT_NE(r.cpp.find(s), std::string::npos) << s << "\n" << r.cpp;
}

// Ptr<T> is the same type as the plain counted class and as SharedPtr<T>.
TEST(SurfaceTypesTemplateArgs, PtrIsTheSameTypeAsThePlainClass)
{
    const auto body = [](const std::string& n, const std::string& p)
    {
        return "class H {\n    public " + n + " a;\n    public " + p + " b;\n    public std.vector<" + n + "> c;\n"
            + "    public void F(" + n + " x, " + p + " y) { " + n + " l = x; " + p + " m = y; }\n}\n";
    };
    const hotc::TranslateResult a = run_native(body("Node", "Pt"));
    const hotc::TranslateResult b = run_native(body("Ptr<Node>", "Ptr<Pt>"));
    const hotc::TranslateResult c = run_native(body("SharedPtr<Node>", "Ptr<Pt>"));
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_EQ(a.cpp, b.cpp);
    EXPECT_EQ(a.cpp, c.cpp);
}

TEST(SurfaceTypesTemplateArgs, PtrOfATypeWithNoCountIsAnError)
{
    const std::string msg = "Ptr<T> needs a counted class: 'int32_t' has no counted pointer";
    for (const char* body : {"class H { public Ptr<int> v; }\n", "class H { public std.vector<Ptr<int>> v; }\n",
             "class H { public void F() { int c = Count<Ptr<int>>(); } }\n"})
    {
        const hotc::TranslateResult r = run_native(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << body << "\n" << r.diagnostics;
    }
}

// HOT-156 review: a value object stays a value object in a call, a constant argument keeps the class rule, and the
// template arguments of a type map one by one.
TEST(SurfaceTypesTemplateArgs, BoxAndConstantArgumentsInACall)
{
    const hotc::TranslateResult r = run_native("const int kN = 3;\nclass H {\n    public void F() {\n"
                                               "        var y = std.vector<Value<Pt>>();\n"
                                               "        var z = std.vector<std.vector<Value<Pt>>>();\n"
                                               "        int c = Count<Value<Pt>>();\n        int d = CountN<Pt, kN>();\n        int e = CountN<std.vector<Node>, kN>();\n"
                                               "        var a = std.array<int, 3>();\n        var m = std.map<std.string, Node>();\n"
                                               "    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"std::vector<hot::InlineValue<Pt_Shell>>()", "std::vector<std::vector<hot::InlineValue<Pt_Shell>>>()", "Count<hot::InlineValue<Pt_Shell>>()",
             "CountN<Pt, ", "CountN<std::vector<SharedPtr<Node>>, ", "std::array<int32_t, 3>()", "std::map<std::string, SharedPtr<Node>>()"})
        EXPECT_NE(r.cpp.find(s), std::string::npos) << s << "\n" << r.cpp;
    EXPECT_EQ(r.cpp.find("CountN<hot::InlineValue"), std::string::npos) << r.cpp;
}

// A bare native name of "using Urho3D;" in Ptr<T> is the counted class.
TEST(SurfaceTypesTemplateArgs, PtrOfABareNativeName)
{
    const hotc::TranslateResult r = run_native("[native, handle(\"SharedPtr<{T}>\")] class Urho3D.StaticModel;\nusing Urho3D;\n"
                                               "class H { public Ptr<StaticModel> m; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("SharedPtr<Urho3D::StaticModel> m;"), std::string::npos) << r.cpp;
}

// The probe knows the std headers of the runtime: a std function template with no "using <memory>;"
// takes the class, and a bare "vector" of "using std;" is a type.
TEST(SurfaceTypesTemplateArgs, StdNamesOfTheRuntimeHeaders)
{
    const hotc::TranslateResult r = run("class H {\n    public void F() {\n        var s = std.make_shared<Pt>();\n"
                                        "        Pt a = s;\n        var b = std.static_pointer_cast<Pt>(a);\n"
                                        "        var c = std.dynamic_pointer_cast<Pt>(a);\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"std::make_shared<Pt>()", "std::static_pointer_cast<Pt>(", "std::dynamic_pointer_cast<Pt>("})
        EXPECT_NE(r.cpp.find(s), std::string::npos) << s << "\n" << r.cpp;
    const hotc::TranslateResult v = run("using std;\nclass H {\n    public void F() { var v = vector<Pt>(); }\n}\n");
    ASSERT_TRUE(v.ok) << v.diagnostics;
    EXPECT_NE(v.cpp.find("vector<std::shared_ptr<Pt>>()"), std::string::npos) << v.cpp;
}
