// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with properties: auto accessors, custom accessors and errors.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

std::string prop_script(const std::string& members)
{
    return "using \"w.h\";\nclass Foo : Widget {\n" + members + "\n}\n";
}

hotc::TranslateResult translate_props(const std::string& members)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    return hotc::translate(temp_options(dir, prop_script(members)));
}

void expect_prop_error(const std::string& members, const std::string& msg)
{
    const hotc::TranslateResult r = translate_props(members);
    EXPECT_FALSE(r.ok) << members;
    EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << members << "\n" << r.diagnostics;
}

} // namespace

TEST(PropertyTranslation, AutoPropertyLowersToAccessorCalls)
{
    const hotc::TranslateResult r = translate_props(
        "    public int N { get; set; } = 3;\n"
        "    public void run() { N = 1; this.N += 2; N++; int k = this.N + N; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("    int32_t __p_N;\n"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("new (f) T(3);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("static int32_t Foo__get_N(Foo_Shell* __self)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("static void Foo__set_N(Foo_Shell* __self, int32_t value)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("return __st->__p_N;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("__st->__p_N = value;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Foo__set_N(__self, 1);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Foo__set_N(__self, Foo__get_N(__self) + (2));"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Foo__set_N(__self, Foo__get_N(__self) + 1);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("int32_t k = Foo__get_N(__self) + Foo__get_N(__self);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.slots_out.find("Foo::get_N 1"), std::string::npos) << r.slots_out;
    EXPECT_NE(r.slots_out.find("Foo::set_N 1"), std::string::npos) << r.slots_out;
}

TEST(PropertyTranslation, CustomAccessorsBecomeFunctions)
{
    const hotc::TranslateResult r = translate_props(
        "    public int raw = 0;\n"
        "    public int V { get { return this.raw * 2; } set { this.raw = value / 2; } }\n"
        "    public int run(int value) { V = value; return V; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("__p_V"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("return __st->raw * 2;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("__st->raw = value / 2;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Foo__set_V(__self, value);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("return Foo__get_V(__self);"), std::string::npos) << r.cpp;
}

TEST(PropertyTranslation, LocalHidesProperty)
{
    const hotc::TranslateResult r = translate_props("    public int N { get; set; }\n    public void run() { int N = 2; N = 3; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("N = 3;"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("Foo__set_N(__self, 3)"), std::string::npos) << r.cpp;
}

// "w.N" on another object of the class calls the accessors through hot::shell_of.
TEST(PropertyTranslation, OtherObjectUsesAccessors)
{
    const hotc::TranslateResult r = translate_props(
        "    public int N { get; set; }\n"
        "    public int hp = 0;\n"
        "    public int run(ref Widget w, Widget* q) {\n"
        "        if (q == null) return 0;\n"
        "        w.N = 1;\n"
        "        q.N += 2;\n"
        "        w.N++;\n"
        "        int a = this.N = q.N = 4;\n"
        "        int b = (w.N = 5);\n"
        "        return w.N + q.N;\n"
        "    }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string w = "hot::shell_of<Foo_Shell>(w, \"Foo\")";
    const std::string q = "hot::shell_of<Foo_Shell>(q, \"Foo\")";
    EXPECT_NE(r.cpp.find("Foo__set_N(" + w + ", 1);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::prop_update<hot::op_add>(Foo__get_N, Foo__set_N, " + q + ", 2);"), std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("hot::prop_update<hot::op_add>(Foo__get_N, Foo__set_N, " + w + ", 1);"), std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("int32_t a = hot::prop_set(Foo__set_N, __self, hot::prop_set(Foo__set_N, " + q + ", 4));"),
        std::string::npos)
        << r.cpp;
    EXPECT_NE(r.cpp.find("int32_t b = (hot::prop_set(Foo__set_N, " + w + ", 5));"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("return Foo__get_N(" + w + ") + Foo__get_N(" + q + ");"), std::string::npos) << r.cpp;
}

// A member that is not a property keeps the native member access.
TEST(PropertyTranslation, OtherObjectPlainMemberIsNotRewritten)
{
    const hotc::TranslateResult r = translate_props(
        "    public int N { get; set; }\n"
        "    public void run(ref Foo2 p) { p.hp = 1; p.hp += p.n; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::deref(p).hp = 1;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::deref(p).hp += hot::deref(p).n;"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("Foo__set_hp"), std::string::npos) << r.cpp;
}

TEST(PropertyTranslation, Errors)
{
    expect_prop_error("    public int N { get; }\n    public void run(ref Widget w) { w.N = 1; }", "property 'N' has no 'set' accessor");
    expect_prop_error("    public int N { get; }\n    public void run(Widget* w) { if (w == null) return; w.N++; }", "property 'N' has no 'set' accessor");
    expect_prop_error(
        "    public int N { set; }\n    public int run(ref Widget w) { return w.N; }", "property 'N' has no 'get' accessor");
    expect_prop_error("    public int N { get; }\n    public void run() { N = 1; }", "property 'N' has no 'set' accessor");
    expect_prop_error("    public int N { get; }\n    public void run() { this.N += 1; }", "property 'N' has no 'set' accessor");
    expect_prop_error("    public int N { set; }\n    public int run() { return N; }", "property 'N' has no 'get' accessor");
    expect_prop_error("    public int N { }", "a property needs a 'get' or a 'set' accessor");
    expect_prop_error("    public int N { get; get; }", "duplicate 'get' accessor");
    expect_prop_error("    public int N { get; set { } }", "a property cannot mix auto and custom accessors");
    expect_prop_error("    public int N { get { return 1; } } = 2;", "only an auto property can have an initializer");
    expect_prop_error("    public int N { get; fetch; }", "expected 'get' or 'set'");
    expect_prop_error("    public int N;\n    public int N { get; }", "'N' is a field and a property");
    expect_prop_error("    public int N { get; }\n    public void N() { }", "'N' is a method and a property");
    expect_prop_error("    public int N { get; }\n    public int N { set; }", "property 'N' is declared twice");
    expect_prop_error("    public int N { get; }\n    public int get_N() { return 1; }",
        "method 'get_N' collides with the 'get' accessor of property 'N'");
    expect_prop_error("    public int N { get; set; }\n    public int m = N;", "property 'N' is not allowed in a field initializer");
    expect_prop_error("    public override int N { get; }", "'override' is only valid on a method");
    expect_prop_error("    public int get;", "'get' is a reserved word");
    expect_prop_error("    public void set() { }", "'set' is a reserved word");
    expect_prop_error("    public void f(int get) { }", "'get' is a reserved word");
    expect_prop_error("    public int get { get; }", "'get' is a reserved word");
}

namespace
{
// HOT-176: a class with properties of a value type and of a handle type.
hotc::TranslateResult translate_copy_props(const std::string& body)
{
    TempDir dir;
    write_file(dir.path() / "w.h",
        std::string("#include <vector>\n#include <string>\n#include <memory>\n#include <functional>\n") + kHeaderV1
            + "struct V3 { float x = 0; V3* ptr = nullptr; int* ip = nullptr; void Set(float a) { x = a; } "
              "float Len() const { return x; } };\n"
              "struct Node { int val = 0; void SetV(int v) { val = v; } };\n"
              "struct Ptr { int x = 0; Ptr* operator->() { return this; } void Set(int a) { x = a; } };\n"
              // HOT-182: a forward declaration before the definition, a base class and a template base. A
              // name of "Ft<int>" before the definition ties the instance to the forward declaration.
              "struct Fw;\nstruct Fw { int x = 0; void Put(int a) { x = a; } int Peek() const { return x; } };\n"
              "template <class T> struct Ft;\nusing FtInt = Ft<int>;\n"
              "template <class T> struct Ft { T x{}; void Put(T a) { x = a; } T Peek() const { return x; } };\n"
              "struct B0 { int x = 0; void Poke() { x = 1; } int Read() const { return x; } };\nstruct D0 : B0 {};\n"
              "struct D1 : Ft<int> {};\n");
    const std::string script =
        "using \"w.h\";\n"
        "struct S { public int x; public void Bump() { x++; } public int Get() { return x; } }\n"
        "class Foo : Widget {\n"
        "    public std.vector<int> L { get; set; }\n"
        "    public S P { get; set; }\n"
        "    public V3 N { get; set; }\n"
        "    public std.string T { get; set; }\n"
        "    public Foo H { get; set; }\n"
        "    public std.shared_ptr<Node> SP { get; set; }\n"
        "    public std.unique_ptr<Node> UP { get; set; }\n"
        "    public Ptr PT { get; set; }\n"
        "    public std.function<void()> F { get; set; }\n"
        "    public Fw W { get; set; }\n"
        "    public Ft<int> FT { get; set; }\n"
        "    public D0 DB { get; set; }\n"
        "    public D1 DT { get; set; }\n"
        "    public static S SS { get; set; }\n"
        "    public static std.vector<int> SV { get; set; }\n"
        "    public static std.shared_ptr<Node> SPtr { get; set; }\n"
        "    public void run(Foo o) {\n"
        + body + "\n    }\n}\n";
    return hotc::translate(temp_options(dir, script));
}
} // namespace

TEST(PropertyTranslation, WriteThroughAValueCopyIsAnError)
{
    const char* msg = "gives a copy of its value, so this change has no effect";
    for (const char* body : {"L.push_back(1);", "L.clear();", "L.resize(3);", "this.L.clear();", "L[0] = 1;",
             "T[0] = 'a';", "P.x = 1;", "P.x += 2;", "P.x++;", "this.P.x = 1;", "o.P.x = 1;", "P.Bump();", "N.x = 2;",
             "N.Set(3);", "ref var r = L;", "ref var r = P.x;", "foreach (ref var e in L) { e = 1; }", "H.P.x = 1;",
             "T.push_back('a');", "T.clear();", "T.append(\"x\");", "W.Put(1);", "FT.Put(1);", "DB.Poke();", "DT.Put(1);",
             // HOT-181: a static property gives a copy too.
             "SS.x = 1;", "SS.x++;", "SS.Bump();", "SV.push_back(1);", "SV[0] = 1;", "Foo.SS.x = 1;", "Foo.SS.Bump();",
             "Foo.SV.push_back(1);", "o.H.P.x = 1;"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << body << "\n" << r.diagnostics;
    }
}

TEST(PropertyTranslation, ReadAndWholeWriteOfAValuePropertyStayValid)
{
    for (const char* body : {"L = new std.vector<int>();", "T += \"x\";", "int n = (int)L.size(); n++;",
             "float f = N.Len(); f++;", "int g = P.Get(); g++;", "var c = L; c.clear(); L = c;",
             "foreach (var e in L) { int k = e; k++; }", "H.T = \"y\";", "H.L.size();", "o.T = \"z\";",
             // A pointer member, a smart pointer and "operator->" pass the write to another object.
             "N.ptr.x = 1;", "N.ip[0] = 1;", "N.ptr.Set(1);", "SP.val = 1;", "SP.SetV(2);", "UP.val = 1;",
             "UP.SetV(1);", "PT.x = 1;", "PT.Set(1);", "F();",
             "int s = (int)T.size(); s++;", "int w = W.Peek(); w++;", "int t = FT.Peek(); t++;",
             "int b = DB.Read(); b++;", "int d = DT.Peek(); d++;",
             "SS = new S();", "SS += 1;", "int a = SS.x; a++;", "int g2 = Foo.SS.Get(); g2++;", "int z = (int)SV.size(); z++;",
             "SPtr.val = 1;", "Foo.SPtr.SetV(1);", "var c = SV; c.clear(); SV = c;"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    }
}
