// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with the kinds of script classes: shell class, plain class, class.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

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
    EXPECT_NE(r.diagnostics.find(msg), std::string::npos) << body << "\n" << r.diagnostics;
}

bool has(const hotc::TranslateResult& r, const std::string& text)
{
    return r.cpp.find(text) != std::string::npos;
}

const char* kStats =
    "struct Stats {\n"
    "    public float hp = 1.0;\n"
    "    public Stats(float h) { this.hp = h; }\n"
    "    public float Twice() { return this.hp * 2.0; }\n"
    "}\n";

} // namespace

TEST(ScriptKindsTranslation, NewOfAShellClassGivesAHandle)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit { public int size = 5; public Squad(int n) { this.size = n; } }\n"
        "class Boss : Unit {\n"
        "    public $Squad kid;\n"
        "    public override void Update(float dt) { this.kid = new $Squad(3); }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "std::shared_ptr<Squad> kid")) << r.cpp;
    EXPECT_TRUE(has(r, "std::shared_ptr<Squad>(Squad__new_shared(3))")) << r.cpp;
}

TEST(ScriptKindsTranslation, PlainClassUsesThePlainObjectBase)
{
    const hotc::TranslateResult r = translate_script(
        "class Counter { public int count = 0; public Counter(int c) { this.count = c; } }\n"
        "class Boss : Unit {\n"
        "    public $Counter c;\n"
        "    public override void Update(float dt) { this.c = new $Counter(1); }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "hot::PlainObject")) << r.cpp;
    EXPECT_TRUE(has(r, "std::shared_ptr<Counter>(Counter__new_shared(1))")) << r.cpp;
}

TEST(ScriptKindsTranslation, ValueClassIsAStructWithCopySemantics)
{
    const hotc::TranslateResult r = translate_script(
        std::string(kStats) +
        "class Boss : Unit {\n"
        "    public Stats s = Stats(2.0);\n"
        "    public override void Update(float dt) { Stats t = this.s; var u = new Stats(3.0); }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "struct Stats")) << r.cpp;
    EXPECT_TRUE(has(r, "Stats(3.0f)")) << r.cpp;
    EXPECT_FALSE(has(r, "Stats__new")) << r.cpp;
    EXPECT_FALSE(has(r, "shared_ptr<Stats>")) << r.cpp;
    EXPECT_TRUE(has(r, "Stats_layout")) << r.cpp;
}

TEST(ScriptKindsTranslation, ValueClassErrors)
{
    expect_error("struct V : Unit { public int a = 0; }\n", "a struct 'V' has no base class");
    expect_error("struct V { public int a = 0; public ~V() { } }\n", "cannot have a destructor");
    expect_error("struct V { public int a = 0; public virtual void F() { } }\n", "has no virtual methods");
    expect_error("struct V { public int a = 0; public void onReload() { } }\n", "cannot have the hook 'onReload'");
}

TEST(ScriptKindsTranslation, CatchOrderWalksTheBasesWithALimit)
{
<<<<<<< HEAD
    const std::string body = "class C { public void F() { try { } catch (ScriptError e) { } catch (E e) { } } }\n";
    // A base written hot.ScriptError counts as a ScriptError subtype.
    hotc::TranslateResult r = translate_script("struct E : hot.ScriptError { public int c = 0; }\n" + body);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("this catch clause cannot run"), std::string::npos) << r.diagnostics;
    // A cycle of bases must end (the call returns), whatever the diagnostics are.
    r = translate_script("struct A : B { public int c = 0; }\nstruct B : A { public int c = 0; }\n"
                         "class C { public void F() { try { } catch (ScriptError e) { } catch (A e) { } } }\n");
=======
    const std::string body = "class C { void F() { try { } catch (Exception e) { } catch (E e) { } } }\n";
    // A base written hot.ScriptError counts as a ScriptError subtype.
    hotc::TranslateResult r = translate_script("struct E : hot.Exception { int c = 0; }\n" + body);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("this catch clause cannot run"), std::string::npos) << r.diagnostics;
    // A cycle of bases must end (the call returns), whatever the diagnostics are.
    r = translate_script("struct A : B { int c = 0; }\nstruct B : A { int c = 0; }\n"
                         "class C { void F() { try { } catch (Exception e) { } catch (A e) { } } }\n");
>>>>>>> master
    SUCCEED();
}

// HOT-125: the sites of an implicit float to integer conversion: an argument, a return and a property.
TEST(ScriptKindsTranslation, ImplicitFloatToIntegerAtArgumentAndReturn)
{
    const hotc::TranslateResult r = translate_script(
        "class C {\n    public int n = 0;\n    public int G(int a) { return a; }\n    public int R(float x) { return x; }\n"
        "    public void F(float x) { this.n = G(x); }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "return hot::float_to_int<int32_t>(x);")) << r.cpp;
    EXPECT_TRUE(has(r, "(__self, hot::float_to_int<int32_t>(x))")) << r.cpp;
}

// HOT-125: the index of a sequence with a floating value; a map key keeps its own type.
TEST(ScriptKindsTranslation, ImplicitFloatIndexAndMethodArgument)
{
    const hotc::TranslateResult r = translate_script(
        "using <vector>;\nusing <map>;\nclass C {\n    public int G(int a) { return a; }\n"
        "    public int F(std.vector<int> v, std.map<float, int> m, float x) { var a = v[x]; var b = m[x]; return this.G(x) + a + b; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "hot::index(v, hot::float_to_int<int64_t>(x))")) << r.cpp;
    EXPECT_TRUE(has(r, "hot::index(m, x)")) << r.cpp;
    EXPECT_TRUE(has(r, "G(__self, hot::float_to_int<int32_t>(x))")) << r.cpp;
}

// HOT-135: the check of a write to a value loop variable knows the scope, the handles and the ref arguments.
TEST(ScriptKindsTranslation, ForeachValueVariableWriteCheck)
{
    const std::string head =
        "using <vector>;\nusing <map>;\nclass Node { public int n = 0; }\nclass Box { public $Node h; public std.vector<int> v; public int a = 0; }\n"
        "class C {\n    public void Bump(ref int a) { a = a + 1; }\n    public void ByVal(int a) { }\n"
        "    public void F(std.vector<int> xs, std.vector<$Node> hs, std.vector<$Box> bs, std.map<int, $Node> m, "
        "std.vector<std.vector<int>> vv) {\n";
    // Valid: a handle element, a path through a handle, a copy, a ref loop, a name that is declared again.
    for (const char* body : {"foreach (var h in hs) { h.n = 1; }", "foreach (var b in bs) { b.h.n = 2; }",
             "foreach (var b in bs) { b.v.push_back(1); }", "foreach (var b in bs) { b.a = 1; }",
             "foreach (var kv in m) { kv.second.n = 3; }", "foreach (var x in xs) { ByVal(x); var y = x; Bump(y); }",
             "foreach (ref x in xs) { Bump(x); x = 2; }",
             "foreach (var x in xs) { var f = (int x) => { x = 1; return x; }; }",
             "foreach (var x in xs) { { int x = 5; x = 6; } }",
             "foreach (var x in xs) { foreach (ref x in xs) { x = 2; } }"})
    {
        const hotc::TranslateResult r = translate_script(head + "        " + body + "\n    }\n}\n");
        EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    }
    // Errors: a ref argument, a value element that is a container, a handle that gets a new value.
    for (const char* body : {"foreach (var x in xs) { Bump(x); }", "foreach (var v in vv) { v.push_back(1); }",
             "foreach (var v in vv) { v[0] = 1; }", "foreach (var h in hs) { h = null; }",
             "foreach (var x in xs) { x++; }"})
    {
        const hotc::TranslateResult r = translate_script(head + "        " + body + "\n    }\n}\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_NE(r.diagnostics.find("copy of the element"), std::string::npos) << body << "\n" << r.diagnostics;
    }
}

TEST(ScriptKindsTranslation, ExceptionStructs)
{
<<<<<<< HEAD
    const std::string e = "struct E : ScriptError { public int code = 0; }\n";
=======
    const std::string e = "struct E : Exception { int code = 0; }\n";
>>>>>>> master
    hotc::TranslateResult r = translate_script(e);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "struct E : hot::ScriptError {")) << r.cpp;
    EXPECT_TRUE(has(r, "hot::ScriptError(\"E\")")) << r.cpp;
    EXPECT_FALSE(has(r, "hot::Construct")) << r.cpp;

<<<<<<< HEAD
    r = translate_script("struct E : hot.ScriptError { public int code = 0; }\n");
=======
    r = translate_script("struct E : hot.Exception { int code = 0; }\n");
>>>>>>> master
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "struct E : hot::ScriptError {")) << r.cpp;

    r = translate_script(e + "struct E2 : E { public int more = 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "struct E2 : E {")) << r.cpp;

<<<<<<< HEAD
    r = translate_script("struct E : ScriptError { public int c = 0; public E(int x) : base(\"boom\") { c = x; } }\n");
=======
    r = translate_script("struct E : Exception { int c = 0; E(int x) : base(\"boom\") { c = x; } }\n");
>>>>>>> master
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "hot::ScriptError(\"boom\")")) << r.cpp;
    EXPECT_FALSE(has(r, "hot::Construct")) << r.cpp;

    // A child without base(...) passes no argument: the message is the name of the first struct
    // in the chain whose base is ScriptError.
    r = translate_script(e + "struct E2 : E { public int more = 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, ": E()")) << r.cpp;
    EXPECT_FALSE(has(r, "hot::ScriptError(\"E2\")")) << r.cpp;
    // A child struct passes the arguments of base(...) to the parent constructor.
    r = translate_script(e + "struct E2 : E { public E2() : base(1, 2) { } }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;

    r = translate_script(e + "int F() { E e = E(); return e.code; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ScriptKindsTranslation, ExceptionStructErrors)
{
    const std::string need = "base() of an exception struct needs exactly one message argument";
<<<<<<< HEAD
    expect_error("struct E : ScriptError { public E() : base() { } }\n", need);
    expect_error("struct E : ScriptError { public E() : base(\"a\", \"b\") { } }\n", need);
    expect_error("struct V : Unit { public int a = 0; }\n", "a struct 'V' has no base class");
    expect_error("struct E : ScriptError { public int a = 0; }\nclass C : E { }\n", "cannot derive from the struct 'E'");
=======
    expect_error("struct E : Exception { E() : base() { } }\n", need);
    expect_error("struct E : Exception { E() : base(\"a\", \"b\") { } }\n", need);
    expect_error("struct V : Unit { int a = 0; }\n", "a struct 'V' has no base class");
    expect_error("struct E : Exception { int a = 0; }\nclass C : E { }\n", "cannot derive from the struct 'E'");
}

TEST(ScriptKindsTranslation, OldExceptionNameIsAnError)
{
    const std::string pre = "class C { void F() { try { } ";
    expect_error(pre + "catch (NullReference e) { } } }\n", "is old: write 'NullReferenceException' (run 'hotc --migrate')");
    expect_error(pre + "catch (hot.ScriptError e) { } } }\n", "is old: write 'Exception' (run 'hotc --migrate')");
    expect_error("class C { void F() { throw hot.TaskCancelled(\"x\"); } }\n", "is old: write 'TaskCanceledException'");
    expect_error("struct E : ScriptError { int c = 0; }\n", "a struct 'E' has no base class");
>>>>>>> master
}

TEST(ScriptKindsTranslation, ExceptionStructIsNotStored)
{
<<<<<<< HEAD
    const std::string e = "struct E : ScriptError { public int c = 0; }\n";
=======
    const std::string e = "struct E : Exception { int c = 0; }\n";
>>>>>>> master
    const std::string msg = "cannot have the exception type 'E': throw and catch it only";
    expect_error(e + "class C : Unit { public E last; }\n", msg);
    expect_error(e + "class C : Unit { public std.vector<E> all; }\n", msg);
    expect_error(e + "struct S { public E inner; }\n", msg);
    expect_error(e + "E g = E();\n", msg);
    hotc::TranslateResult r = translate_script(e + "int F() { E e = E(); return e.c; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
    r = translate_script(e + "void F(E e) { }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ScriptKindsTranslation, ThrowOfAScriptClassIsAnError)
{
<<<<<<< HEAD
    const std::string e = "struct E : ScriptError { public int c = 0; }\n";
    const std::string msg = "cannot throw the script class 'C': declare 'struct C : ScriptError' for an exception";
    expect_error("class C : Unit { public void F() { throw new $C(); } }\n", msg);
    expect_error("class C : Unit { public void F() { $C h = new $C(); throw h; } }\n", msg);
=======
    const std::string e = "struct E : Exception { int c = 0; }\n";
    const std::string msg = "cannot throw the script class 'C': declare 'struct C : Exception' for an exception";
    expect_error("class C : Unit { void F() { throw new $C(); } }\n", msg);
    expect_error("class C : Unit { void F() { $C h = new $C(); throw h; } }\n", msg);
>>>>>>> master
    for (const char* ok : {"throw E();", "throw std.runtime_error(\"x\");", "throw 42;"})
    {
        const hotc::TranslateResult r =
            translate_script(e + "using <stdexcept>;\nclass C : Unit { public void F() { " + ok + " } }\n");
        EXPECT_TRUE(r.ok) << ok << "\n" << r.diagnostics;
    }
}

TEST(ScriptKindsTranslation, SuperNeedsABase)
{
    expect_error("class P { public int a = 0; public P(int x) : base(x) { } }\n", "has no base class");
}

TEST(ScriptKindsTranslation, ClassOrderIsChecked)
{
    // A class is emitted first, so a later class is fine.
    const hotc::TranslateResult r = translate_script("class Boss : Unit { public Stats s; }\nstruct Stats { public int a = 0; }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ScriptKindsTranslation, HandleClassCanBeUsedBeforeItsDeclaration)
{
    // The translator sorts the classes by use. Squad is emitted before Boss.
    const hotc::TranslateResult r =
        translate_script("class Boss : Unit { public $Squad s; }\nclass Squad : Unit { public int a = 0; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_LT(r.cpp.find("struct Squad_Shell final"), r.cpp.find("struct Boss_Shell final")) << r.cpp;
}

TEST(ScriptKindsTranslation, ClassesCanUseEachOtherThroughHandles)
{
    // The forward block declares both shells. The function bodies come after the last block.
    const hotc::TranslateResult r = translate_script(
        "class A : Unit { public $B b; public int F() { $B x = b; if (x == null) return 0; return x.G(); } }\nclass B : Unit { public $A a; public int G() { return a != null ? 1 : 0; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_LT(r.cpp.find("struct B_Shell;"), r.cpp.find("struct A_Shell final")) << r.cpp;
    EXPECT_LT(r.cpp.find("struct B_Shell final"), r.cpp.find("int32_t hot_state_A::F(")) << r.cpp;
}

TEST(ScriptKindsTranslation, FieldInitializerNewOrdersTheCycle)
{
    // A "new" in a field initializer needs the "new" function of B in the block of A. So B comes
    // first, also when B comes first in the file and uses A.
    const hotc::TranslateResult r =
        translate_script("class B : Unit { public $A a = null; }\nclass A : Unit { public $B b = new $B(); public int x = 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_LT(r.cpp.find("struct B_Shell final"), r.cpp.find("struct A_Shell final")) << r.cpp;
}

TEST(ScriptKindsTranslation, FieldInitializerWithANewOfALaterClassIsAllowed)
{
    // The translator emits B first. A member read of the new object works too.
    const hotc::TranslateResult r = translate_script(
        "class A : Unit { public $B b = new $B(); public int k = (new $B()).v; }\nclass B : Unit { public int v = 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_LT(r.cpp.find("struct B_Shell final"), r.cpp.find("struct A_Shell final")) << r.cpp;
}

TEST(ScriptKindsTranslation, FieldInitializerWithANewOfAnEarlierClassIsAllowed)
{
    const hotc::TranslateResult r =
        translate_script("class B : Unit { public int v = 1; }\nclass A : Unit { public $B b = new $B(); }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ScriptKindsTranslation, FieldInitializersThatBuildEachOtherAreAnError)
{
    // Each class needs the "new" function of the other class in its own block: no order works.
    expect_error("class A : Unit { public int k = (new $B()).v; }\nclass B : Unit { public int v = (new $A()).k; }\n",
        "class 'B' must come before the class that builds it with 'new'");
}

TEST(ScriptKindsTranslation, CppBodyDoesNotSeeLaterDeclarations)
{
    // A ".cpp" script writes the bodies of a block before the next text of the file. So the body
    // of A calls pick(long), as in C++. The overload pick(int) after the class is not visible.
    hotc::TranslateOptions o;
    o.script_name = "t.cpp";
    o.script_text = "#include \"Actor.h\"\n\nstatic int pick(long) { return 1; }\n\n"
                    "class A : public Actor\n{\npublic:\n    int n = 0;\n"
                    "    void Tick(float dt) override { n = pick(0); }\n};\n\n"
                    "static int pick(int) { return 2; }\n";
    o.generation = 1;
    o.include_dirs = {std::string(HOT_SOURCE_DIR) + "/tests/engine", std::string(HOT_SOURCE_DIR) + "/include"};
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const size_t body = r.cpp.find("void hot_state_A::Tick(");
    ASSERT_NE(body, std::string::npos) << r.cpp;
    EXPECT_LT(r.cpp.find("static int pick(long)"), body) << r.cpp;
    EXPECT_LT(body, r.cpp.find("static int pick(int)")) << r.cpp;
}

TEST(ScriptKindsTranslation, StructsThatHoldEachOtherAreAnError)
{
    expect_error("struct A { public B b; }\nstruct B { public A a; }\n", "the structs use each other in a cycle: A -> B -> A");
}

TEST(ScriptKindsTranslation, TemplateArgumentThatIsAScriptClassUsesTheHandle)
{
    // A script class as a template argument is a handle (task 48). A struct stays a value.
    const std::string h = "std::shared_ptr<Squad>";
    const hotc::TranslateResult field = translate_script(
        "class Squad : Unit { public int a = 0; }\nclass Boss : Unit { public std.vector<$Squad> all; "
        "public std.map<int, std.vector<$Squad>> groups; }\n");
    ASSERT_TRUE(field.ok) << field.diagnostics;
    EXPECT_NE(field.cpp.find("std::vector<" + h + "> all;"), std::string::npos) << field.cpp;
    EXPECT_NE(field.cpp.find("std::map<int32_t, std::vector<" + h + ">> groups;"), std::string::npos) << field.cpp;
    EXPECT_EQ(field.cpp.find("std::vector<Squad>"), std::string::npos) << field.cpp;
    const hotc::TranslateResult param = translate_script(
        "class Squad : Unit { public int a = 0; }\nclass Boss : Unit { public int F(std.vector<$Squad> v) { return v.size(); } }\n");
    ASSERT_TRUE(param.ok) << param.diagnostics;
    EXPECT_NE(param.cpp.find("std::vector<" + h + ">"), std::string::npos) << param.cpp;
    EXPECT_EQ(param.cpp.find("std::vector<Squad>"), std::string::npos) << param.cpp;
    const hotc::TranslateResult value =
        translate_script("struct Stats { public int a = 0; }\nclass Boss : Unit { public std.vector<Stats> all; }\n");
    ASSERT_TRUE(value.ok) << value.diagnostics;
    EXPECT_NE(value.cpp.find("std::vector<Stats> all;"), std::string::npos) << value.cpp;
}

TEST(ScriptKindsTranslation, ElementOfAContainerOfScriptClassesIsAHandle)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit { public int a = 0; public void Hit() { this.a = this.a + 1; } }\n"
        "class Boss : Unit {\n"
        "    public std.vector<$Squad> all = std.vector<Squad>();\n"
        "    public int sum = 0;\n"
        "    public void Run() {\n"
        "        std.vector<$Squad> local;\n"
        "        local.push_back(new $Squad());\n"
        "        this.all.push_back(new $Squad());\n"
        "        this.all[0].Hit();\n"
        "        this.sum = this.all[0].a + local.front().a;\n"
        "        foreach (var s in this.all) { s.Hit(); this.sum += s.a; }\n"
        "    }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The element is a handle: the access goes through the shell, with the null and bounds checks.
    EXPECT_NE(r.cpp.find("shell_of<Squad_Shell>(hot::index(__st->all, 0)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("state_of(hot::shell_of<Squad_Shell>(hot::index(__st->all, 0)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("shell_of<Squad_Shell>(s, \"Squad\")"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("std::vector<std::shared_ptr<Squad>>()"), std::string::npos) << r.cpp;
}

// The functions that name the stored type take the handle type, as the container does.
TEST(ScriptKindsTranslation, VariantAccessFunctionsNameTheHandleType)
{
    const hotc::TranslateResult r = translate_script(
        "using <variant>;\nclass Squad : Unit { public int a = 0; }\n"
        "class Boss : Unit {\n"
        "    public std.variant<$Squad, int> v;\n"
        "    public bool Run() {\n"
        "        return std.holds_alternative<Squad>(this.v) && std.get<Squad>(this.v) != null;\n"
        "    }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string h = "std::shared_ptr<Squad>";
    EXPECT_NE(r.cpp.find("std::variant<" + h + ", int32_t>"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("holds_alternative<" + h + ">"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("get<" + h + ">"), std::string::npos) << r.cpp;
}

TEST(ScriptKindsTranslation, FunctionTypeWithAScriptClassUsesTheHandle)
{
    const hotc::TranslateResult r = translate_script(
        "using <functional>;\nclass Squad : Unit { public int a = 0; }\n"
        "class Boss : Unit {\n"
        "    public std.function<void($Squad)> on_hit;\n"
        "    public std.function<$Squad()> make;\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string h = "std::shared_ptr<Squad>";
    EXPECT_NE(r.cpp.find("std::function<void(" + h + ")> on_hit;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("std::function<" + h + "()> make;"), std::string::npos) << r.cpp;
}

// A cast "($C)x" to the handle of a script class is a cast of the handle. The bare "(C)x" is not a cast.
TEST(ScriptKindsTranslation, CastToAScriptHandle)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit { public int a = 0; }\nclass Boss : Unit {\n    public int Run($Unit u) {\n"
        "        $Squad s = ($Squad)u;\n        if (s == null) return 0;\n        return s.a;\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("std::shared_ptr<Squad> s = "), std::string::npos) << r.cpp;
    // A downcast is checked with the class record: a wrong class throws InvalidCast.
    EXPECT_NE(r.cpp.find("hot::cast_script<Squad_Shell>(u, \"Squad\")"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("static_pointer_cast<Squad>"), std::string::npos) << r.cpp;
}

TEST(ScriptKindsTranslation, UpcastAndSameTypeCastAreStatic)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit { public int a = 0; }\nclass Boss : Unit {\n    public int Run($Squad s) {\n"
        "        $Unit u = ($Unit)s;\n        $Squad t = ($Squad)s;\n        return 0;\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // A cast to the same type is the operand. A cast never tests for null.
    // The base "Unit" is not a script class, so that upcast stays a static cast.
    EXPECT_NE(r.cpp.find("std::static_pointer_cast<Unit>(s)"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("std::shared_ptr<Squad> t = s;"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::nonnull"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("static_pointer_cast<Squad>"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot::as_script<Unit_Shell>(s"), std::string::npos) << r.cpp;
}

TEST(ScriptKindsTranslation, UpcastToAScriptBaseHasNoNullTest)
{
    const hotc::TranslateResult r = translate_script(
        "class Base { public int a = 0; }\nclass Mid : Base { public int b = 0; }\nclass Boss {\n    public int Run($Mid m) {\n"
        "        $Base u = ($Base)m;\n        $Mid d = ($Mid)u;\n        return 0;\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("std::static_pointer_cast<Base>(m)"), std::string::npos) << r.cpp;
    // A downcast uses hot::cast_script: a wrong class throws InvalidCast.
    EXPECT_NE(r.cpp.find("hot::cast_script<Mid_Shell>(u, \"Mid\")"), std::string::npos) << r.cpp;
}

// A loop over a map gives pairs: the variable has no script type. The index of a map gives the mapped type.
TEST(ScriptKindsTranslation, LoopOverAMapDoesNotGiveTheMappedType)
{
    const hotc::TranslateResult r = translate_script(
        "using <map>;\nclass Squad : Unit { public int a = 0; }\n"
        "class Boss : Unit {\n"
        "    public std.map<int, $Squad> m;\n"
        "    public int sum = 0;\n"
        "    public void Run() {\n"
        "        this.sum = this.m[1].a;\n"
        "        foreach (var p in this.m) { this.sum += p.first; }\n"
        "    }\n"
        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("shell_of<Squad_Shell>(hot::index(__st->m, 1)"), std::string::npos) << r.cpp;
    // The loop variable "p" is not a Squad: no shell_of on it.
    EXPECT_EQ(r.cpp.find("shell_of<Squad_Shell>(p,"), std::string::npos) << r.cpp;
}

TEST(ScriptKindsTranslation, ClassesThatDeriveFromEachOtherAreAnError)
{
    expect_error("class A : B { public int x = 0; }\nclass B : A { public int y = 0; }\n", "derive from each other");
}

// HOT-81: a field of a class in the cycle makes the type lookup walk the cycle. It must not crash.
TEST(ScriptKindsTranslation, CycleOfBasesWithAFieldOfTheTypeIsAnError)
{
    expect_error("class A : B { }\nclass B : A { }\nclass C { public A a; public void f() { a = new A(); } }\n",
        "derive from each other");
}

TEST(ScriptKindsTranslation, ValueClassCannotUseAHandleClass)
{
    expect_error(
        "struct V { public $Squad s; }\nclass Squad : Unit { public int a = 0; }\n", "a struct can use only native types and structs");
}

TEST(ScriptKindsTranslation, ScriptClassCallWithoutNewIsAnError)
{
    const std::string hint = "'Helper' is a script class. Create it with 'new Helper()'.";
    const std::string cls = "class Helper : Unit { public int n = 0; }\n";
    expect_error(cls + "class User : Unit { public void run() { $Helper h = Helper(); } }\n", hint);
    expect_error(cls + "class User : Unit { public void run() { var h = Helper(); } }\n", hint);
    expect_error(cls + "class User : Unit { public void run() { $Helper h = Helper(3); } }\n", hint);
    expect_error(cls + "class User : Unit { public $Helper h = Helper(); }\n", hint);
}

TEST(ScriptKindsTranslation, ScriptClassWithNewAndStructCallStayValid)
{
    const hotc::TranslateResult r = translate_script(
        "struct P { public int a = 0; }\nclass Helper : Unit { public int n = 0; }\n"
        "class User : Unit { public $Helper g; public void run() { $Helper h = new $Helper(); P p = P(); } }\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A ".cpp" field with a declarator in parentheses (a pointer to an array, a function pointer, a
// member pointer) goes through an alias: "int (*) p[3];" is not C++. A std::atomic field builds in place.
TEST(ScriptKindsTranslation, CppFieldDeclaratorsAndInPlaceFields)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir,
        "#include \"u.h\"\n#include <atomic>\n"
        "class Q : public Unit { public:\n"
        "    int (*p)[3] = nullptr;\n    void (*cb)(int) = nullptr;\n    int (Q::*mp)(int) = nullptr;\n"
        "    std::atomic<int> n = {0};\n};\n");
    o.script_name = "t.cpp";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r, "using p__array_t = int (*)[3]; p__array_t p;")) << r.cpp;
    EXPECT_TRUE(has(r, "using cb__array_t = void (*)(int); cb__array_t cb;")) << r.cpp;
    EXPECT_TRUE(has(r, "using mp__array_t = int (Q::*)(int); mp__array_t mp;")) << r.cpp;
    EXPECT_FALSE(has(r, "int (*) p[3]")) << r.cpp;
    // The field has no copy constructor, so the migration runs its initializer (kNotMovable).
    EXPECT_TRUE(has(r, "hot::move_field<std::atomic<int>>")) << r.cpp;
}

// A ".cpp" parameter with a declarator in parentheses gets the name inside the parentheses:
// "int (*)(int) op" is not C++. The size of the array in "int (*p)[3]" is not a default value.
TEST(ScriptKindsTranslation, CppParameterDeclaratorsKeepTheNameInside)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir,
        "#include \"u.h\"\n"
        "class Q : public Unit { public:\n"
        "    Q(int (*op)(int), int (*p)[3]) : n(op(p[0][1])) {}\n"
        "    int run(int (*f)(int), int (Q::*mp)(int), int (&r)[3]) { return f(r[1]); }\n"
        "    int n = 0;\n};\n");
    o.script_name = "t.cpp";
    for (const bool optimized : {false, true})
    {
        o.aot = true;
        o.aot_optimized = optimized;
        const hotc::TranslateResult r = hotc::translate(o);
        ASSERT_TRUE(r.ok) << r.diagnostics;
        EXPECT_TRUE(has(r, "(int (*op)(int), int (*p)[3])")) << r.cpp;
        EXPECT_TRUE(has(r, "int (*f)(int), int (Q::*mp)(int), int (&r)[3]")) << r.cpp;
        EXPECT_FALSE(has(r, "(*)(int) op")) << r.cpp;
        EXPECT_FALSE(has(r, "(*)[3] p")) << r.cpp;
        EXPECT_FALSE(has(r, "(&)[3] r")) << r.cpp;
        EXPECT_FALSE(has(r, "(*p)[3] = 3")) << r.cpp;
        EXPECT_FALSE(has(r, "(int (*)[3]) = ")) << r.cpp;
    }
}

<<<<<<< HEAD
TEST(ScriptKindsTranslation, CastOfAnAssertedHandleCompiles)
{
    const hotc::TranslateResult r = translate_script(
        "class Node { public int hp = 0; public int Get() { return hp; } public $Node Self() { return this; } }\nclass Slab { public $Node node; }\n"
        "class Boss {\n    public int Run($Slab slab, $Node h) {\n"
        "        if (slab == null) return 0;\n"
        "        int a = (($Node)slab.node!).Get();\n        return a + (($Node)h!).Get();\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::nonnull("), std::string::npos) << r.cpp;
}

TEST(ScriptKindsTranslation, CastOfAPossiblyNullHandleDoesNotNarrow)
{
    const hotc::TranslateResult r = translate_script(
        "class Node { public int hp = 0; public $Node Self() { return this; } public int Get() { return hp; } }\n"
        "class Boss {\n    public int Run($Node h) {\n        return (($Node)h).Get();\n    }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("can be null here"), std::string::npos) << r.diagnostics;
=======
TEST(ScriptKindsTranslation, CastOfAPossiblyNullHandleDoesNotNarrow)
{
    const hotc::TranslateResult r = translate_script(
        "class Node { int hp = 0; $Node Self() { return this; } int Get() { return hp; } }\n"
        "class Boss {\n    int Run($Node h) {\n        return (($Node)h).Get();\n    }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics; // the null findings are off
>>>>>>> master
}

TEST(ScriptKindsTranslation, RawPointerOptionNeedsAHandle)
{
    const hotc::TranslateResult r = translate_script("[native, value, raw_pointer(\"Get\")] class Rc;\nclass Boss { }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("'raw_pointer' needs a handle"), std::string::npos) << r.diagnostics;
}

// HOT-129: a cast that is not an up-cast throws for a wrong class. "as" keeps the null result.
TEST(ScriptKindsTranslation, CastThrowsAndAsGivesNull)
{
    const hotc::TranslateResult r = translate_script(
        "class Squad : Unit { public int a = 0; }\nclass Boss : Unit {\n    public void Run($Unit u) {\n"
        "        $Squad s = ($Squad)u;\n        $Squad t = u as $Squad;\n    }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::cast_script<Squad_Shell>(u, \"Squad\")"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("hot::as_script<Squad_Shell>(u, \"Squad\")"), std::string::npos) << r.cpp;
}
