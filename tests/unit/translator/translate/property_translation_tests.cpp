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

// HOT-219: "auto" is "var", so the members of a script class are known.
TEST(PropertyTranslation, AutoLocalIsAVarLocal)
{
    auto cpp = [](const std::string& word) {
        const hotc::TranslateResult r = translate_props("    public std.vector<Foo> all;\n    public Foo Me() => this;\n"
            "    public void Take(int n) { }\n    public void run() { "
            + word + " l = Me(); l.Take(4); ref " + word + " r = l; r.Take(5); foreach (" + word + " x in all) { x.Take(6); } }");
        EXPECT_TRUE(r.ok) << word << "\n" << r.diagnostics;
        return r.cpp;
    };
    EXPECT_EQ(cpp("auto"), cpp("var"));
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
        std::string("#include <vector>\n#include <string>\n#include <memory>\n#include <functional>\n#include <map>\n"
                    "#include <deque>\n#include <optional>\n") + kHeaderV1
            + "struct P3 { float x = 0; void Set(float a) { x = a; } float Len() const { return x; } };\n"
              "struct V3 { float x = 0; V3* ptr = nullptr; int* ip = nullptr; void Set(float a) { x = a; } "
              "float Len() const { return x; } P3 pos; P3* pp = nullptr; P3& pr; std::shared_ptr<P3> sp; "
              "struct In { P3 pos; } in; };\n"
              "struct Node { int val = 0; void SetV(int v) { val = v; } };\n"
              "struct Ptr { int x = 0; Ptr* operator->() { return this; } void Set(int a) { x = a; } };\n"
              // HOT-182: a forward declaration before the definition, a base class and a template base. A
              // name of "Ft<int>" before the definition ties the instance to the forward declaration.
              "struct Fw;\nstruct Fw { int x = 0; void Put(int a) { x = a; } int Peek() const { return x; } };\n"
              "template <class T> struct Ft;\nusing FtInt = Ft<int>;\n"
              "template <class T> struct Ft { T x{}; void Put(T a) { x = a; } T Peek() const { return x; } };\n"
              "struct B0 { int x = 0; void Poke() { x = 1; } int Read() const { return x; } };\nstruct D0 : B0 {};\n"
              "struct D1 : Ft<int> {};\nstruct Hd { int a[4] = {}; };\n");
    const std::string script =
        "using \"w.h\";\n"
        "struct S { public int x; public void Bump() { x++; } public int Get() { return x; } }\n"
        "struct Ab { public int x; public void Over(int k) { x = k; } public int Over() { return x; } }\n"
        "struct Ba { public int x; public int Over() { return x; } public void Over(int k) { x = k; } }\n"
        "class Foo : Widget {\n"
        "    public int fld;\n"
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
        // HOT-183: containers of values and of handles, optionals and a map.
        "    public std.vector<S> VS { get; set; }\n"
        "    public std.vector<Ab> AB { get; set; }\n"
        "    public std.vector<Ba> BA { get; set; }\n"
        "    public std.vector<V3> VN { get; set; }\n"
        "    public std.deque<S> DQ { get; set; }\n"
        "    public std.vector<Foo> VF { get; set; }\n"
        "    public std.vector<Foo?> VFO { get; set; }\n"
        "    public std.map<int, Foo> MF { get; set; }\n"
        "    public std.vector<std.shared_ptr<Node>> VSP { get; set; }\n"
        "    public S? Q { get; set; }\n"
        "    public std.optional<S> Q2 { get; set; }\n"
        "    public std.map<int, int> M { get; set; }\n"
        "    public std.map<int, S> MS { get; set; }\n"
        "    public Hd HD { get; set; }\n"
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
             "Foo.SV.push_back(1);", "o.H.P.x = 1;",
             // HOT-183: an element of a container of values, a value optional and a map value.
             "VS[0].x = 1;", "VS[0].x++;", "VS[0].Bump();", "VS[0] = new S();", "VN[0].x = 2;",
             "DQ[0].x = 1;", "Q.x = 1;", "Q.Bump();", "Q2.x = 1;", "M[1] = 2;", "MS[1].x = 1;", "L.front() = 1;",
             "L.back() = 1;", "L.at(0) = 1;", "VS.front().x = 1;", "VS.at(0).Bump();", "VS.back().Bump();",
             "foreach (ref var e in VS) { e.x = 1; }", "ref var r = VS[0];", "ref var r = L[0];", "ref var r = VS.front();"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << body << "\n" << r.diagnostics;
    }
}

// HOT-187: a method that changes a struct changes only the copy of a value loop variable.
TEST(PropertyTranslation, WriterMethodOnAValueLoopVariableIsAnError)
{
    for (const char* body : {"foreach (var v in VS) { v.Bump(); }", "foreach (S v in VS) { (v).Bump(); }",
             "foreach (var v in this.VS) { v.x = 1; }",
             "foreach (var v in AB) { v.Over(1); }", "foreach (var v in BA) { v.Over(1); }"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find("changes a copy of the element"), std::string::npos) << body << "\n" << r.diagnostics;
    }
    for (const char* body : {"foreach (var v in VS) { int g = v.Get(); g++; }", "foreach (var v in VSP) { v.SetV(1); }",
             "foreach (ref var v in this.VS) { v.Bump(); }",
             "foreach (var v in VS) { ref readonly S r = v; int g = r.x; g++; }", "foreach (var v in AB) { v.Over(); }",
             "foreach (var v in BA) { v.Over(); }"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_EQ(r.diagnostics.find("changes a copy of the element"), std::string::npos) << body << "\n" << r.diagnostics;
    }
}

// HOT-205: the same for a native struct. The probe tells if the method writes.
TEST(PropertyTranslation, WriterMethodOnANativeValueLoopVariableIsAnError)
{
    for (const char* body : {"foreach (V3 v in VN) { v.Set(1); }", "foreach (var v in VN) { v.Set(1); }",
             "foreach (var v in this.VN) { v.Set(1); }", "foreach (var v in VN) { (v).Set(1); }",
             "foreach (var v in VN) { v.pos.Set(1); }", "foreach (V3 v in VN) { v.in.pos.Set(1); }",
             "foreach (var v in VN) { (v.pos).Set(1); }"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find("changes a copy of the element"), std::string::npos) << body << "\n" << r.diagnostics;
    }
    for (const char* body : {"foreach (V3 v in VN) { float g = v.Len(); g++; }", "foreach (var v in VN) { v.Nope(); }",
             "foreach (ref var v in this.VN) { v.Set(1); }", "foreach (var v in VSP) { v.reset(); }",
             "foreach (var v in VSP) { v.SetV(1); }", "foreach (var v in VN) { float g = v.pos.Len(); g++; }",
             "foreach (var v in VN) { v.pp.Set(1); }", "foreach (var v in VN) { v.pr.Set(1); }",
             "foreach (var v in VN) { v.sp.reset(); }", "foreach (var v in VN) { v.nope.Set(1); }",
             "foreach (var v in VN) { v.ptr.pos.Set(1); }", "foreach (ref var v in this.VN) { v.pos.Set(1); }"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_EQ(r.diagnostics.find("changes a copy of the element"), std::string::npos) << body << "\n" << r.diagnostics;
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
             "SPtr.val = 1;", "Foo.SPtr.SetV(1);", "var c = SV; c.clear(); SV = c;",
             // HOT-183: an element handle or smart pointer passes the write on. A read and a local copy are valid.
             "VF[0].T = \"a\";", "VF[0].run(o);", "VSP[0].val = 1;", "VSP[0].SetV(1);",
             "int a = VS[0].x; a++;", "var s = VS[0]; s.x = 1;", "int f = L.front(); f++;",
             "int g = VS.at(0).Get(); g++;", "int n = (int)VS.size(); n++;", "VS = new std.vector<S>();",
             "HD.a[1] = 2;",
             // A "ref" to a handle or smart pointer element writes through it to the object.
             "foreach (ref var e in VF) { e.fld = 1; }", "foreach (ref var e in VSP) { e.val = 1; }",
             "foreach (ref var e in VFO) { e.fld = 1; }", "foreach (ref var kv in MF) { kv.second.fld = 1; }",
             "ref var r = VF[0]; r.fld = 1;", "ref var r = VF.front(); r.fld = 1;"})
    {
        const hotc::TranslateResult r = translate_copy_props(body);
        EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    }
}
