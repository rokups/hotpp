// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the rules of static methods and free functions: the names, the calls and the bodies.
// The translator checks them and makes the code. The code has a prototype and a definition.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <regex>
#include <sstream>
#include <set>
#include <string>

using namespace translator_test;

namespace
{

const char* kHeader =
    "#include <string>\n"
    "class Unit { public:\n"
    "    Unit() {}\n"
    "    virtual ~Unit() {}\n"
    "    virtual void Update(float dt) {}\n"
    "};\n";

hotc::TranslateResult translate_script(const std::string& body)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    return hotc::translate(temp_options(dir, "using \"u.h\";\nusing <string>;\n" + body));
}

void expect_error(const std::string& body, const std::string& msg)
{
    const hotc::TranslateResult r = translate_script(body);
    EXPECT_FALSE(r.ok) << body;
    EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << r.diagnostics;
}

void expect_ok(const std::string& body)
{
    const hotc::TranslateResult r = translate_script(body);
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The overload keys of "name" in the text "cpp": "<name>__ov_<sig>".
std::set<std::string> overload_keys(const std::string& cpp, const std::string& name)
{
    std::set<std::string> keys;
    const std::regex re("\\b" + name + "__ov_[A-Za-z0-9_]*");
    for (auto it = std::sregex_iterator(cpp.begin(), cpp.end(), re); it != std::sregex_iterator(); ++it)
    {
        std::string k = it->str();
        // The suffixes of the virtual slot and of the thunk are not a part of the key.
        for (const char* suffix : {"__thunk", "_virt"})
            if (const size_t at = k.find(suffix, name.size() + 5); at != std::string::npos)
                k.erase(at);
        keys.insert(k);
    }
    return keys;
}

// Two overloads with other parameter types have two keys. "_" in a type name, the "_" between
// two parameters and the handle "$" do not give one key for two signatures.
TEST(StaticFunctionTranslation, OverloadKeysOfOtherSignaturesDiffer)
{
    const hotc::TranslateResult r = translate_script(
        "struct Foo_Bar { public int a = 0; }\nstruct Foo { public int a = 0; }\nstruct Bar { public int a = 0; }\n"
        "class Kid : Unit { }\nstruct KidH { public int a = 0; }\n"
        "int f(Foo_Bar x) { return 1; }\nint f(Foo x, Bar y) { return 2; }\n"
        "class K : Unit {\n"
        "    public virtual int g(Foo_Bar x) { return 1; }\n    public virtual int g(Foo x, Bar y) { return 2; }\n"
        "    public int h($Kid k) { return 1; }\n    public int h(KidH k) { return 2; }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(overload_keys(r.cpp, "f").size(), 2u) << r.cpp;
    EXPECT_EQ(overload_keys(r.cpp, "g").size(), 2u) << r.cpp;
    EXPECT_EQ(overload_keys(r.cpp, "h").size(), 2u) << r.cpp;
}

} // namespace

TEST(StaticFunctionTranslation, ValidFreeFunctionAndStaticAreAccepted)
{
    expect_ok("int Twice(int x) { return x * 2; }\n"
              "class A : Unit {\n"
              "    public static int Make(int x) { return x + 1; }\n"
              "    public static int Both() { return Make(1) + Twice(2); }\n"
              "    public int Use() { return A.Make(2) + Make(3) + Twice(4); }\n"
              "}\n"
              "class B : A {\n"
              "    public int Other() { return A.Make(1) + B.Make(2) + Both(); }\n"
              "}\n"
              "class C : Unit {\n"
              "    public int Run() { return A.Make(1); }\n"
              "}\n");
}

// Two overloads with the same parameter types (gap G17). The pass mode does not count.
TEST(StaticFunctionTranslation, FreeFunctionTwiceIsAnError)
{
    expect_error("int F(int y) { return 1; }\nint F(int x) { return x; }\nclass A : Unit { }\n",
        "function 'F' is declared twice with the same parameter types");
}

TEST(StaticFunctionTranslation, StaticTwiceIsAnError)
{
    expect_error("class A : Unit {\n    public static int F(int y) { return 1; }\n    public static int F(ref int x) { return x; }\n}\n",
        "function 'F' is declared twice with the same parameter types");
}

TEST(StaticFunctionTranslation, StaticAndInstanceMethodWithOneNameIsAnError)
{
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n    public int F(int x) { return x; }\n}\n",
        "function 'F' is declared twice (a static method and a method)");
    expect_error("class A : Unit {\n    public int F(int x) { return x; }\n    public static int F() { return 1; }\n}\n",
        "function 'F' is declared twice (a static method and a method)");
}

TEST(StaticFunctionTranslation, StaticAndFieldWithOneNameIsAnError)
{
    expect_error("class A : Unit {\n    public int F;\n    public static int F() { return 1; }\n}\n", "'F' is a field and a function");
}

TEST(StaticFunctionTranslation, FreeFunctionNameClashes)
{
    expect_error("int F = 1;\nint F() { return 1; }\nclass A : Unit { }\n",
        "'F' is declared twice (a function and a module variable)");
    expect_error("int F() { return 1; }\nclass F : Unit { }\n", "'F' is declared twice (a function and a class)");
    expect_error("int F() { return 1; }\nstruct F { public int x; }\nclass A : Unit { }\n",
        "'F' is declared twice (a function and a struct)");
    expect_error("int F() { return 1; }\nenum F { A, B }\nclass A2 : Unit { }\n",
        "'F' is declared twice (a function and an enum)");
    expect_error("int F() { return 1; }\ninterface F { void M(); }\nclass A : Unit { }\n",
        "'F' is declared twice (a function and an interface)");
}

TEST(StaticFunctionTranslation, GeneratedNameCollision)
{
    expect_error("class C : Unit {\n    public static int F() { return 1; }\n    public int s_F() { return 2; }\n}\n",
        "the static method 'C.F' and the method 'C.s_F' have the same generated name 'C__s_F'. Rename one of them");
    expect_error("class C : Unit {\n    public int s_F() { return 2; }\n    public static int F() { return 1; }\n}\n",
        "have the same generated name 'C__s_F'");
}

// An imported script can have free functions (modules). The importer gets no copy of the body.
// It gets a declaration that calls the function through the function table of the owner unit.
TEST(StaticFunctionTranslation, ImportedScriptCanHaveFreeFunctions)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir, "using \"base.hot\";\nclass Kid : Base { }\n");
    o.modules.emplace_back("base.hot",
        "using \"w.h\";\nint Helper() { return 1; }\nclass Base : Widget { }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("return 1;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::call_fn<decltype(hot_fn_Helper)>(hot::unit_ref(\"base\"), __site, \"Helper\");"),
        std::string::npos)
        << r.cpp;
    EXPECT_EQ(r.cpp.find("reg.add_fn(\"Helper\""), std::string::npos) << r.cpp;
}

// A static method of an imported class goes with its class: the output has its prototype and its body.
TEST(StaticFunctionTranslation, ImportedClassKeepsItsStaticMethod)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o =
        temp_options(dir, "using \"base.hot\";\nclass Kid : Base { public int Use() { return Base.Make(2); } }\n");
    o.modules.emplace_back("base.hot",
        "using \"w.h\";\nclass Base : Widget { public static int Make(int x) { return x + 1; } }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("static int32_t Base__s_Make(int32_t x);"), std::string::npos);
    EXPECT_NE(r.cpp.find("static int32_t Base__s_Make(int32_t x)\n"), std::string::npos);
}

// A function is not in the manifest. A prototype comes before the first body. The default argument
// is on the prototype only.
TEST(StaticFunctionTranslation, FunctionsHaveAPrototypeAndNoManifestEntry)
{
    const hotc::TranslateResult r = translate_script(
        "int Add(int a, int b = 4) { return a + b; }\n"
        "class A : Unit {\n"
        "    public static int Make(int x) { return x + 1; }\n"
        "    public int Use() { return A.Make(1) + Add(1); }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const size_t proto = r.cpp.find("static int32_t hot_fn_Add(int32_t a, int32_t b = 4);");
    const size_t body = r.cpp.find("static int32_t hot_fn_Add(int32_t a, int32_t b)\n");
    const size_t call = r.cpp.find("hot_fn_Add(1)");
    ASSERT_NE(proto, std::string::npos);
    ASSERT_NE(body, std::string::npos);
    ASSERT_NE(call, std::string::npos);
    EXPECT_LT(proto, call);
    EXPECT_LT(call, body);
    EXPECT_NE(r.cpp.find("static int32_t A__s_Make(int32_t x);"), std::string::npos);
    for (const char* name : {"Add", "Make", "hot_fn_", "__s_"})
        EXPECT_EQ(r.slots_out.find(name), std::string::npos) << name << "\n" << r.slots_out;
    EXPECT_EQ(r.cpp.find("hot_fn_Add\""), std::string::npos); // no table entry by name
}

TEST(StaticFunctionTranslation, ThisIsNotAllowedInAStaticBody)
{
    expect_error("class A : Unit {\n    public int hp;\n    public static int F() { this.hp = 1; return 0; }\n}\n",
        "'this' is not allowed in a static method");
    expect_error("class A : Unit {\n    public static $A F() { return this; }\n}\n", "'this' is not allowed in a static method");
}

TEST(StaticFunctionTranslation, BareMembersNeedAnObject)
{
    expect_error("class A : Unit {\n    public int hp;\n    public static int F() { return hp; }\n}\n",
        "'hp' needs an object: 'F' is a static method");
    expect_error("class A : Unit {\n    public int hp;\n    public static void F() { hp = 2; }\n}\n",
        "'hp' needs an object: 'F' is a static method");
    expect_error("class A : Unit {\n    public int Hp { get; set; }\n    public static int F() { return Hp; }\n}\n",
        "'Hp' needs an object: 'F' is a static method");
    expect_error("class A : Unit {\n    public void Inst() { }\n    public static void F() { Inst(); }\n}\n",
        "'Inst' needs an object: 'F' is a static method");
}

TEST(StaticFunctionTranslation, StaticBodyCanUseAnotherObject)
{
    expect_ok("class A : Unit {\n    public int hp;\n    public int Hp { get; set; }\n    public void Inst() { }\n"
              "    public static int F($A other)\n    {\n        if (other == null)\n            return 0;\n"
              "        other.Inst();\n        return other.hp + other.Hp;\n    }\n}\n");
}

TEST(StaticFunctionTranslation, FreeFunctionHasNoThis)
{
    expect_error("int F() { return this.x; }\nclass A : Unit { }\n", "'this' is not allowed in a free function");
}

TEST(StaticFunctionTranslation, FreeFunctionBodyIsChecked)
{
<<<<<<< HEAD
    // The null check runs on the body of a free function and of a static method.
    expect_error("class A : Unit { public int v; }\nint F($A a) { return a.v; }\n", "can be null here");
    expect_error("class A : Unit {\n    public int v;\n    public static int F($A a) { return a.v; }\n}\n", "can be null here");
=======
    // The null findings are off: a free function and a static method give no finding.
    expect_ok("class A : Unit { int v; }\nint F($A a) { return a.v; }\n");
    expect_ok("class A : Unit {\n    int v;\n    static int F($A a) { return a.v; }\n}\n");
>>>>>>> master
}

TEST(StaticFunctionTranslation, InstanceCallOfAStaticIsAnError)
{
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n}\n"
                 "class B : Unit {\n    public int G() { var a = new $A(); return a.F(); }\n}\n",
        "'F' is a static method; call it as 'A.F(...)'");
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n    public int G() { return this.F(); }\n}\n",
        "'F' is a static method; call it as 'A.F(...)'");
}

TEST(StaticFunctionTranslation, FunctionNameWithoutACallIsAnError)
{
    expect_error("int F() { return 1; }\nclass A : Unit {\n    public void G() { var f = F; }\n}\n",
        "'F' is a function; call it, or write a lambda");
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n}\n"
                 "class B : Unit {\n    public void G() { var f = A.F; }\n}\n",
        "'F' is a function; call it, or write a lambda");
}

TEST(StaticFunctionTranslation, AccessOfAStaticIsChecked)
{
    expect_error("class A : Unit {\n    private static int F() { return 1; }\n}\n"
                 "class B : Unit {\n    public int G() { return A.F(); }\n}\n",
        "'F' is private in 'A'");
    expect_ok("class A : Unit {\n    private static int F() { return 1; }\n    public int G() { return A.F() + F(); }\n}\n");
}

TEST(StaticFunctionTranslation, ModuleInitializerCannotCallAFunction)
{
    expect_error("int F() { return 1; }\nint v = F();\nclass A : Unit { }\n",
        "a module variable initializer cannot call the function 'F': the module state is not complete yet");
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n}\nint v = A.F();\n",
        "a module variable initializer cannot call the function 'F': the module state is not complete yet");
}

TEST(StaticFunctionTranslation, ConvertHookCannotCallAFunction)
{
    expect_error("int F() { return 1; }\nint v;\nint convert_v(float old) { return F(); }\nclass A : Unit { }\n",
        "a convert hook cannot call the function 'F': the new module state is not complete yet");
}

TEST(StaticFunctionTranslation, FieldInitializerCannotCallAFunction)
{
    const std::string msg = "a field initializer cannot call the function 'F': ";
    expect_error("int F() { return 1; }\nclass A : Unit {\n    public int v = F();\n}\n", msg);
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n    public int v = F();\n}\n", msg);
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n}\n"
                 "class B : Unit {\n    public int v = A.F();\n}\n",
        msg);
    expect_error("int F() { return 1; }\nstruct S {\n    public int v = F();\n}\nclass A : Unit { }\n", msg);
}

TEST(StaticFunctionTranslation, DefaultArgumentCannotCallAFunction)
{
    const std::string msg = "a default argument cannot call the function 'F': ";
    expect_error("int F() { return 1; }\nclass A : Unit {\n    public int M(int a = F()) { return a; }\n}\n", msg);
    expect_error("int F() { return 1; }\nint H(int a = F()) { return a; }\nclass A : Unit { }\n", msg);
    expect_error("class A : Unit {\n    public static int F() { return 1; }\n"
                 "    public static int S(int a = F()) { return a; }\n}\n",
        msg);
}

TEST(StaticFunctionTranslation, ErrorInInitializerHasNoWrongSymbol)
{
    const hotc::TranslateResult r =
        translate_script("int F() { return 1; }\nint H(int a = F()) { return a; }\nclass A : Unit { }\n");
    EXPECT_EQ(r.diagnostics.find("HotFns__s_F"), std::string::npos) << r.diagnostics;
}

// The module attribute [fn_invoker("MACRO")]: the table of the unit gets "<name>@call".
namespace
{
const char* kInvokerFns =
    "int Add(int a, int b) { return a + b; }\n"
    "private int Hidden(int a) { return a; }\n"
    "int Half(int v) { return v / 2; }\n"
    "int Half(std.string s) { return 70; }\n"
    "T Larger<T>(T a, T b) => a > b ? a : b;\n"
    "int UseLarger() { return Larger<int>(1, 2); }\n"
    "void main() { }\n"
    "class A : Unit { }\n";

hotc::TranslateResult translate_invoker(const std::string& attr, bool aot = false, bool optimized = false)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir, "using \"u.h\";\nusing <string>;\n" + attr + kInvokerFns);
    o.aot = aot;
    o.aot_optimized = optimized;
    return hotc::translate(o);
}

bool has_text(const hotc::TranslateResult& r, const std::string& part)
{
    return r.cpp.find(part) != std::string::npos;
}
} // namespace

TEST(StaticFunctionTranslation, InvokerRegistersEachPublicFunctionWithoutOverloads)
{
    const hotc::TranslateResult r = translate_invoker("[fn_invoker(\"MY_INVOKER\")];\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has_text(r, "auto hot_inv = MY_INVOKER(hot_fn_Add); reg.add_fn(\"Add@call\", typeid(hot_inv).name()")) << r.cpp;
    EXPECT_TRUE(has_text(r, "MY_INVOKER(hot_fn_UseLarger)")) << r.cpp;
    EXPECT_FALSE(has_text(r, "MY_INVOKER(hot_fn_Hidden)")) << r.cpp;
    EXPECT_FALSE(has_text(r, "MY_INVOKER(hot_fn_main)")) << r.cpp;
    EXPECT_FALSE(has_text(r, "MY_INVOKER(hot_fn_Half")) << r.cpp;
    EXPECT_FALSE(has_text(r, "MY_INVOKER(hot_fn_Larger")) << r.cpp;
    EXPECT_EQ(r.cpp.find("Half@call"), std::string::npos) << r.cpp;
    // The normal entries stay.
    EXPECT_TRUE(has_text(r, "reg.add_fn(\"Add\", ")) << r.cpp;
}

// The golden tests keep the output of a unit without the attribute equal.
TEST(StaticFunctionTranslation, UnitWithoutInvokerHasNoCallEntry)
{
    const hotc::TranslateResult none = translate_invoker("");
    ASSERT_TRUE(none.ok) << none.diagnostics;
    EXPECT_EQ(none.cpp.find("@call"), std::string::npos) << none.cpp;
    EXPECT_EQ(none.cpp.find("hot_inv"), std::string::npos) << none.cpp;
}

TEST(StaticFunctionTranslation, OptimizedAotKeepsTheFunctionTableOnlyWithInvoker)
{
    const hotc::TranslateResult aot = translate_invoker("[fn_invoker(\"MY_INVOKER\")];\n", true, false);
    ASSERT_TRUE(aot.ok) << aot.diagnostics;
    EXPECT_TRUE(has_text(aot, "MY_INVOKER(hot_fn_Add)")) << aot.cpp;
    EXPECT_FALSE(aot.keeps_fn_table);
    // The optimized AOT code with the attribute keeps the table and the @call entries.
    const hotc::TranslateResult opt = translate_invoker("[fn_invoker(\"MY_INVOKER\")];\n", true, true);
    ASSERT_TRUE(opt.ok) << opt.diagnostics;
    EXPECT_TRUE(opt.keeps_fn_table);
    EXPECT_TRUE(has_text(opt, "MY_INVOKER(hot_fn_Add)")) << opt.cpp;
    EXPECT_TRUE(has_text(opt, "reg.add_fn(\"Add@call\", ")) << opt.cpp;
    EXPECT_TRUE(has_text(opt, "reg.add_fn(\"Add\", ")) << opt.cpp;
    // Without the attribute the optimized code has no table and no @call entry.
    const hotc::TranslateResult none = translate_invoker("", true, true);
    ASSERT_TRUE(none.ok) << none.diagnostics;
    EXPECT_FALSE(none.keeps_fn_table);
    EXPECT_EQ(none.cpp.find("@call"), std::string::npos) << none.cpp;
    EXPECT_EQ(none.cpp.find("reg.add_fn("), std::string::npos) << none.cpp;
    // The text with the attribute differs from the text without it only by the table lines and the
    // "#line" lines (the attribute line moves the script lines).
    auto without_table = [](const std::string& text)
    {
        std::string out;
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);)
            if (line.find("reg.add_fn(") == std::string::npos && line.rfind("#line ", 0) != 0)
                out += line + "\n";
        return out;
    };
    EXPECT_EQ(without_table(opt.cpp), without_table(none.cpp));
}

TEST(StaticFunctionTranslation, InvokerNeedsAMacroName)
{
    for (const char* bad : {"\"\"", "\"A B\"", "\"1A\"", "\"A(\""})
    {
        const hotc::TranslateResult r = translate_invoker(std::string("[fn_invoker(") + bad + ")];\n");
        EXPECT_FALSE(r.ok) << bad;
        EXPECT_NE(r.diagnostics.find("is not a macro name"), std::string::npos) << r.diagnostics;
    }
    const hotc::TranslateResult twice = translate_invoker("[fn_invoker(\"A\")];\n[fn_invoker(\"B\")];\n");
    EXPECT_FALSE(twice.ok);
    EXPECT_NE(twice.diagnostics.find("attribute 'fn_invoker' is given twice in one file"), std::string::npos)
        << twice.diagnostics;
    const hotc::TranslateResult stub = translate_invoker("[native, fn_invoker(\"A\")] class *;\n");
    EXPECT_FALSE(stub.ok);
    EXPECT_NE(stub.diagnostics.find("attribute 'fn_invoker' is valid only on a module attribute list"), std::string::npos)
        << stub.diagnostics;
}

// Other signatures. The generated line takes only the address of the function, so a default
// argument, a "ref" parameter and a handle parameter register an entry: the macro decides what it
// accepts. A free function cannot be "async" and a script has no namespace block, so these two
// cases have no entry.
TEST(StaticFunctionTranslation, InvokerRegistersDefaultRefAndHandleSignatures)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir,
        "using \"u.h\";\nusing <string>;\n[fn_invoker(\"MY_INVOKER\")];\n"
        "class Node { public int hp = 0; }\n"
        "int Scaled(int v, int k = 3) { return v * k; }\n"
        "void Inc(ref int v) { v = v + 1; }\n"
        "int Weight($Node n) { return 1; }\n"
        "class A : Unit { }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* n : {"Scaled", "Inc", "Weight"})
        EXPECT_TRUE(has_text(r, std::string("MY_INVOKER(hot_fn_") + n + ")")) << n << "\n" << r.cpp;
}

TEST(StaticFunctionTranslation, InvokerHasNoEntryForAnAsyncFunction)
{
    const hotc::TranslateResult r = translate_invoker("[fn_invoker(\"MY_INVOKER\")];\nasync int Wait() { return 1; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.cpp.find("Wait@call"), std::string::npos) << r.cpp;
}
