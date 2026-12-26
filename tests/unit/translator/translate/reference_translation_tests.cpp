// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the reference types of the script: "T&" of a script class, reference locals
// ("ref"), the foreach with "ref", the hole of the borrowed field and the script text of
// the messages.
#include "builtin_types.h"
#include "hot/hotc_lib.h"
#include "parser/migrate_marks.h"
#include "support/check_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

using translator_test::translate_text;

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// A script class Weapon and a class Hero with the given members.
std::string hero(const std::string& members)
{
    return "class Weapon {\n    public int dmg = 1;\n}\nclass Hero {\n    public Weapon wp;\n    public int n = 0;\n" + members + "}\n";
}

} // namespace

TEST(ReferenceTranslation, ScriptClassRefParameterIsAReferenceToTheHandle)
{
    const hotc::TranslateResult r = translate_text(hero("    public void Make(ref Weapon w) { w = new Weapon(); }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "static void Hero__Make(Hero_Shell* __self, std::shared_ptr<Weapon>& w);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "void hot_state_Hero::Make(std::shared_ptr<Weapon>& w)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Weapon>& w)")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "Weapon& w")) << r.cpp;
}

TEST(ReferenceTranslation, ScriptClassRefParameterTakesAFieldAsTheArgument)
{
    const hotc::TranslateResult r =
        translate_text(hero("    public void Make(ref Weapon w) { w = new Weapon(); }\n    public void Run() { Make(this.wp); }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Hero__Make(__self, __st->wp);")) << r.cpp;
}

TEST(ReferenceTranslation, ConstScriptClassRefParameterIsAConstHandleReference)
{
    const hotc::TranslateResult r = translate_text(hero("    public void Look(in Weapon w) { }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "void hot_state_Hero::Look(const std::shared_ptr<Weapon>& w)")) << r.cpp;
}

TEST(ReferenceTranslation, MemberAccessThroughAScriptClassReferenceUsesTheClass)
{
    const std::string field = "    public int A(Weapon w) { if (w == null) return 0; return w.dmg; }\n";
    const std::string ref = "    public int B(ref Weapon w) { if (w == null) return 0; return w.dmg; }\n";
    const std::string cref = "    public int C(in Weapon w) { if (w == null) return 0; return w.dmg; }\n";
    const hotc::TranslateResult r = translate_text(hero(field + ref + cref));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The three forms lower the access in the same way.
    EXPECT_FALSE(has(r.cpp, "w.dmg")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return hot::deref(w).dmg;") || has(r.cpp, "hot::shell_of<Weapon_Shell>(w, \"Weapon\")"))
        << r.cpp;
}

TEST(ReferenceTranslation, ScriptClassRefLocalIsAReferenceToTheHandle)
{
    const hotc::TranslateResult r = translate_text(hero("    public void Run() { Weapon l = this.wp; ref Weapon w = l; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // A "ref" to a nullable field is an error (nullcheck.h): the reference binds to a local.
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Weapon>& w = l;")) << r.cpp;
}

TEST(ReferenceTranslation, PointerToAScriptClassIsAnError)
{
    for (const char* members : {"    public Weapon* p;\n", "    public void Run(Weapon* p) { }\n",
             "    public void Run() { Weapon* p = null; }\n", "    public Weapon* Get() { return null; }\n"})
    {
        const hotc::TranslateResult r = translate_text(hero(members));
        EXPECT_FALSE(r.ok) << members;
        EXPECT_TRUE(
            has(r.diagnostics, "a pointer to the script class 'Weapon' is not allowed: use 'Weapon' (a handle)"))
            << members << r.diagnostics;
    }
}

// "ref" is for locals, foreach and parameters. A field, a property and a nested type argument cannot use it.
TEST(ReferenceTranslation, RefIsNotAStorageType)
{
    for (const char* members : {"    public ref Weapon last;\n", "    public ref int P { get; set; }\n", "    public List<ref int> items;\n"})
    {
        const hotc::TranslateResult r = translate_text(hero(members));
        EXPECT_FALSE(r.ok) << members;
        EXPECT_TRUE(has(r.diagnostics, "'ref' cannot be stored in a field, a collection"))
            << members << r.diagnostics;
    }
    const hotc::TranslateResult m = translate_text("ref int g;\n");
    EXPECT_FALSE(m.ok);
    EXPECT_TRUE(has(m.diagnostics, "'ref' cannot be stored in a field, a collection")) << m.diagnostics;
}

TEST(ReferenceTranslation, VarRefLocalEmitsAutoRef)
{
    const hotc::TranslateResult r = translate_text(hero("    public void Run() { ref var r = this.n; r = 2; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto& r = ")) << r.cpp;
}

TEST(ReferenceTranslation, ReadOnlyRefLocalStaysNonConst)
{
    const hotc::TranslateResult r = translate_text(hero("    public int Run() { ref var r = this.n; return r; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto& r = ")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "const auto& r = ")) << r.cpp;
}

TEST(ReferenceTranslation, PlainVarStillCopies)
{
    const hotc::TranslateResult r = translate_text(hero("    public void Run() { var r = this.n; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto r = ")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "auto& r")) << r.cpp;
}

TEST(ReferenceTranslation, ForeachRefUsesTheGuard)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n"
        "    public void Run() { foreach (ref var x in this.xs) { x = 1; } }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "__it0.next();) { { HOT_TRACE_LINE(); __it0.ref() = 1; } }")) << r.cpp;
}

TEST(ReferenceTranslation, ForeachRefThatIsNotWrittenReadsTheGuard)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n    public int n = 0;\n"
        "    public void Run() { foreach (ref var x in this.xs) { this.n = x; } }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "__st->n = __it0.ref();")) << r.cpp;
}

TEST(ReferenceTranslation, ForeachPlainVarCopies)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n"
        "    public void Run() { foreach (var x in this.xs) { } }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto x = __it0.current();")) << r.cpp;
}

TEST(ReferenceTranslation, VarRefLocalIsABorrowedLocalForALambda)
{
    const hotc::TranslateResult r =
        translate_text(hero("    public void Run() { ref var r = this.n; var f = () => { r = 1; }; }\n"));
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the lambda captures the 'ref' 'r'")) << r.diagnostics;
}

TEST(ReferenceTranslation, ForeachVarRefIsABorrowedLocalForALambda)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n"
        "    public void Run() { foreach (ref var x in this.xs) { var f = () => { x = 1; }; } }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the lambda captures the 'ref' 'x'")) << r.diagnostics;
}

// The messages speak script names.
TEST(ReferenceMessages, BorrowedFieldNamesIntNotInt32)
{
    const hotc::TranslateResult r = check_translate_test::check_translate("", "    public int** p;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "a field cannot hold a borrowed pointer or reference to 'int'")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "Declare a stub with 'handle' or 'intrusive' for 'int'")) << r.diagnostics;
    EXPECT_FALSE(has(r.diagnostics, "int32_t")) << r.diagnostics;
}

TEST(ReferenceMessages, BorrowedReturnValueNamesUlongNotUint64)
{
    const hotc::TranslateResult r = check_translate_test::check_translate("", "    public ulong* Get() { return null; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "a return value cannot hold a borrowed pointer or reference to 'ulong'"))
        << r.diagnostics;
    EXPECT_FALSE(has(r.diagnostics, "uint64_t")) << r.diagnostics;
}

TEST(ReferenceMessages, TypeTextUsesScriptNames)
{
    EXPECT_EQ(hotc::script_type_text("int32_t&"), "int&");
    EXPECT_EQ(hotc::script_type_text("const uint8_t*"), "const byte*");
    EXPECT_EQ(hotc::script_type_text("std::vector<int64_t>"), "std::vector<long>");
    EXPECT_EQ(hotc::script_type_text("ns::int32_t"), "ns::int32_t");
}

// The hole of the borrowed field: "T*" of a native handle type is a borrowed pointer.
// The exception is the intrusive stub, where "T*" is the handle.
TEST(ReferenceHole, RawPointerOfANativeHandleFieldIsAFinding)
{
    const hotc::TranslateResult r = check_translate_test::check_translate(
        "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n", "    public Weapon** wp2;\n    public ~Foo() { wp2 = null; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "a field cannot hold a borrowed pointer or reference to 'Weapon'")) << r.diagnostics;
}

TEST(ReferenceHole, RawPointerOfANativeHandleIsAWarningByDefault)
{
    const hotc::TranslateResult r = check_translate_test::check_translate(
        "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n", "    public Weapon** wp2;\n    public ~Foo() { wp2 = null; }\n", {}, false);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.warnings, "warning: a field cannot hold a borrowed pointer")) << r.warnings;
}

TEST(ReferenceHole, ReferenceFieldOfANativeHandleIsAFinding)
{
    const hotc::TranslateResult r = check_translate_test::check_translate(
        "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n", "    public Weapon& w;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "\"&\" is not a type suffix; write ref T x")) << r.diagnostics;
}

TEST(ReferenceHole, IntrusivePointerFieldIsTheHandle)
{
    const hotc::TranslateResult r = check_translate_test::check_translate(
        "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Counted;\n", "    public Counted* c;\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.warnings.empty()) << r.warnings;
}

// ------------------------------------------------------------------ parameter modifiers
namespace
{
std::string one_param(const std::string& param)
{
    return "class P {\n    public void f(" + param + ") { }\n}\n";
}
} // namespace

TEST(ReferenceTranslation, ParameterModifiersSetTheCppParameterText)
{
    struct Case
    {
        const char* script;
        const char* cpp;
    };
    for (const Case& c : {Case{"in Vec3 v", "const Vec3& v"}, Case{"ref Vec3 v", "Vec3& v"},
             Case{"out Vec3 v", "Vec3& v"}, Case{"[byval] Vec3 v", "Vec3 v"}, Case{"Vec3 v", "hot::In<Vec3> v"}})
    {
        const std::string script = std::string("class P {\n    public void f(") + c.script + ") { }\n}\n";
        const bool is_out = std::string(c.script).rfind("out ", 0) == 0;
        const hotc::TranslateResult r = translate_text(is_out ? "class P {\n    public void f(out Vec3 v) { v = Vec3(); }\n}\n"
                                                              : script);
        ASSERT_TRUE(r.ok) << c.script << "\n" << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, std::string("P::f(") + c.cpp + ")")
            || has(r.cpp, std::string("f(") + c.cpp + ")")
            || has(r.cpp, std::string(c.cpp) + ")"))
            << c.script << "\n" << r.cpp;
    }
}

TEST(ReferenceTranslation, AmpersandIsNotATypeSuffix)
{
    const hotc::TranslateResult r = translate_text(one_param("Vec3& v"));
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "\"&\" is not a type suffix; write ref T x")) << r.diagnostics;
}

TEST(ReferenceTranslation, OutParameterAssignedOnEveryPathIsAccepted)
{
    const char* bodies[] = {
        "v = 1;",
        "if (c) { v = 1; } else { v = 2; }",
        "if (c) { v = 1; return; } v = 2;",
        "if (c) { throw 1; } v = 2;",
        "switch (c) { case 1: v = 1; break; default: v = 2; break; }",
        "try { v = 1; } catch (...) { v = 2; }",
        "v = 1; while (c) { v = v + 1; }",
    };
    for (const char* body : bodies)
    {
        const hotc::TranslateResult r = translate_text(
            std::string("class P {\n    public void f(bool c, out int v) { ") + body + " }\n}\n");
        EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    }
}

TEST(ReferenceTranslation, OutParameterNotAssignedOnEveryPathIsAnError)
{
    const char* bodies[] = {
        "",
        "if (c) { v = 1; }",
        "if (c) { v = 1; } else { return; }",
        "while (c) { v = 1; }",
        "for (int i = 0; i < 3; i++) { v = 1; }",
        "switch (c) { case 1: v = 1; break; }",
        "try { v = 1; } catch (...) { }",
        "do { if (c) { continue; } v = 1; } while (c);",
        "do { if (c) { continue; } v = 1; } while (c); return;",
    };
    for (const char* body : bodies)
    {
        const hotc::TranslateResult r = translate_text(
            std::string("class P {\n    public void f(bool c, out int v) { ") + body + " }\n}\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "out parameter \"v\" is not assigned on every path")) << body << "\n" << r.diagnostics;
    }
}

TEST(ReferenceTranslation, OutParameterAssignedBeforeEveryContinueInDoWhileIsAccepted)
{
    const char* bodies[] = {
        "do { v = 1; if (c) { continue; } } while (c);",
        "do { if (c) { v = 1; continue; } v = 2; } while (c);",
    };
    for (const char* body : bodies)
    {
        const hotc::TranslateResult r = translate_text(
            std::string("class P {\n    public void f(bool c, out int v) { ") + body + " }\n}\n");
        EXPECT_TRUE(r.ok) << body << "\n" << r.diagnostics;
    }
}

// The call site does not show the mode of the callee. A whole argument counts as assigned, so
// the walk does not report this read. This test documents the limit.
TEST(ReferenceTranslation, OutParameterAsWholeCallArgumentCountsAsAssigned)
{
    const hotc::TranslateResult r = translate_text(
        "class P {\n    public void g(int x) { }\n    public void f(out int v) { g(v); }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ReferenceTranslation, OutParameterReadBeforeAssignmentIsAnError)
{
    const hotc::TranslateResult r = translate_text("class P {\n    public void f(out int v) { int a = v; v = a; }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "out parameter \"v\" is read before it is assigned")) << r.diagnostics;
}

TEST(ReferenceTranslation, OutParameterReturnBeforeAssignmentIsAnError)
{
    const hotc::TranslateResult r =
        translate_text("class P {\n    public void f(bool c, out int v) { if (c) { return; } v = 1; }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "out parameter \"v\" is not assigned on every path")) << r.diagnostics;
}

// A "ref" local needs a place with a lifetime (R1). These forms name a place: no diagnostic.
TEST(ReferenceTranslation, RefLocalOfAPlaceIsAllowed)
{
    const char* const prelude =
        "using <vector>;\nstruct Pos {\n    public int x = 0;\n}\nclass A {\n    public std.vector<int> xs;\n    public Pos pos;\n    public int g = 0;\n";
    for (const char* body : {"ref var r = xs[i];", "ref var r = this.pos.x;", "ref var r = xs.back();", "ref var r = xs.front();",
             "ref var r = *p;", "ref var r = c ? a : b;", "ref var r = a; ref var s = r;", "ref var r = unknownGlobal;", "ref var r = (a);"})
    {
        const hotc::TranslateResult r = translate_text(
            std::string(prelude) + "    public void Run(int i, int* p, bool c, int a, int b) { " + body + " }\n}\n");
        EXPECT_FALSE(has(r.diagnostics, "binds to a temporary value")) << body << r.diagnostics;
    }
}

TEST(ReferenceTranslation, RefLocalOfATemporaryIsAnError)
{
    for (const char* body : {"ref var r = 5;", "ref var r = a + b;", "ref var r = new Pos();", "ref var r = p?.x;", "ref var r = Make();",
             "ref var r = xs.size();"})
    {
        const hotc::TranslateResult r = translate_text(
            std::string("using <vector>;\nstruct Pos {\n    public int x = 0;\n}\nclass A {\n    public std.vector<int> xs;\n"
                        "    public int Make() { return 1; }\n    public void Run(Pos* p, int a, int b) { ")
            + body + " }\n}\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "'ref r' binds to a temporary value: it ends at the end of the statement"))
            << body << r.diagnostics;
    }
}

// R3: a lambda cannot capture a "ref". A copy is fine.
TEST(ReferenceTranslation, LambdaMayUseACopyOfARef)
{
    const hotc::TranslateResult r =
        translate_text(hero("    public void Run() { ref var r = this.n; var c = r; var f = () => { c = 1; }; }\n"));
    EXPECT_FALSE(has(r.diagnostics, "the lambda captures")) << r.diagnostics;
}

TEST(ReferenceTranslation, LambdaCannotCaptureARefParameter)
{
    const hotc::TranslateResult r = translate_text(hero("    public void Run(ref int v) { var f = () => { v = 1; }; }\n"));
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the lambda captures the 'ref' 'v'")) << r.diagnostics;
}

// HOT-232: a method of a script parent can make a "ref" of the child stale.
TEST(ReferenceTranslation, RefMadeStaleByAParentMethodIsAnError)
{
    const std::string decl[] = {
        // the container is a field of the parent
        "class A {\n public std.vector<int> items; public std.vector<int> other;\n",
        // the container is a module variable
        "std.vector<int> items;\nstd.vector<int> other;\nclass A {\n",
    };
    const std::string parent = " public void Clear() { items.clear(); }\n public void Other() { other.clear(); }\n"
                               " public int Size() { return (int)items.size(); }\n}\nclass Mid : A { }\n";
    auto run = [&](const std::string& head, const std::string& members, const std::string& call, const char* var)
    {
        hotc::TranslateOptions o;
        o.script_name = "t.hot";
        o.generation = 1;
        o.script_text = head + parent + "class B : Mid {\n" + members + " public int F() { items.push_back(7); " + var
            + " r = items[0]; " + call + "; return r; }\n}\n";
        return hotc::translate(o);
    };
    const std::pair<const char*, const char*> stale[] = {
        {"", "Clear()"},
        {"", "base.Clear()"},
        {" public void G() { Clear(); }\n", "G()"},
        {" public void G() { base.Clear(); }\n", "G()"},
        {"", "var x = () => { Clear(); }; x()"},
    };
    for (const std::string& head : decl)
    {
        for (const auto& [members, call] : stale)
        {
            const hotc::TranslateResult r = run(head, members, call, "ref var");
            EXPECT_FALSE(r.ok) << call << head;
            EXPECT_NE(r.diagnostics.find("'r' is stale"), std::string::npos) << call << ": " << r.diagnostics;
        }
        const hotc::TranslateResult copy = run(head, "", "Clear()", "var");
        EXPECT_TRUE(copy.ok) << copy.diagnostics;
        const hotc::TranslateResult hidden = run(head, " public new void Clear() { }\n", "Clear()", "ref var");
        EXPECT_TRUE(hidden.ok) << hidden.diagnostics;
    }
    // A field: a method that writes a different container or only reads keeps the "ref".
    for (const char* call : {"this.Clear()"})
        EXPECT_FALSE(run(decl[0], "", call, "ref var").ok);
    for (const char* call : {"Other()", "base.Other()", "Size()"})
    {
        const hotc::TranslateResult r = run(decl[0], "", call, "ref var");
        EXPECT_TRUE(r.ok) << call << ": " << r.diagnostics;
    }
}

// HOT-232: which body a call reaches, and what it can change. The parent is in the unit or in an import.
TEST(ReferenceTranslation, RefMadeStaleByACallThatReachesAParentOrAnOverride)
{
    const std::string game =
        "std.vector<int> shared;\nclass Game {\n public int logs = 0;\n"
        " public std.vector<int> items;\n public int Health { get; set; }\n"
        " public int Half { get { return Health / 2; } }\n public void Log() { logs += 1; }\n"
        " public readonly int Read() { return logs; }\n public static void Wipe() { shared.clear(); }\n"
        " public void Set(int a) { items.clear(); }\n public void Set(float a) { items.clear(); }\n"
        " public virtual void Hit() { }\n public void Fire() { Hit(); }\n"
        " public void Each(std.function<void()> f) { f(); }\n}\n";
    struct Case
    {
        const char* name;
        const char* before; // the text before the class
        const char* members;
        const char* source; // the container of the "ref"
        const char* call;
        const char* cause; // null: the script is valid
    };
    // The class is "Kid : Game". It has the container "mine".
    const Case imported[] = {
        {"b_autoprop", "", "", "mine", "k = Health", nullptr},
        {"b_getprop", "", "", "mine", "k = Half", nullptr},
        {"d_newimp", "", "", "mine", "Health = 3", nullptr},
        {"c_autoparent_items", "", "", "items", "Health += 3", nullptr},
        {"fp1", "", "", "mine", "Log()", nullptr},
        {"fp6", "", "", "mine", "base.Log()", nullptr},
        {"b_viaown", "", "private void Step() { Log(); }", "mine", "Step()", nullptr},
        {"own base call", "", "private void Step() { base.Log(); }", "mine", "Step()", nullptr},
        {"fp5", "std.vector<int> own;\n", "", "own", "Log()", nullptr},
        {"d_newimp_ro", "", "", "items", "k = Read()", nullptr},
        {"fp4", "", "", "mine", "Wipe()", nullptr},
        {"other override", "", "public override void Hit() { k = 1; }", "mine", "Fire()", nullptr},
        {"virtual of the unit", "class Mid : Game { public virtual void Own() { } }\n",
            "public new void Own() { mine.clear(); }", "mine", "Fire()", nullptr},
        {"readonly method", "", "public readonly int G() { return Read() + Health; }", "mine", "G()", nullptr},
        {"inherited field", "", "", "items", "Log()", "'Log()'"},
        {"d_impovl", "", "", "items", "Set(1)", "'Set()'"},
        {"b_swipe", "", "", "shared", "Wipe()", "'Wipe()'"},
        {"import variable", "", "", "shared", "Log()", "'Log()'"},
        {"un1", "", "public override void Hit() { mine.clear(); }", "mine", "Fire()", "'Fire()'"},
        {"un1 base", "", "public override void Hit() { mine.clear(); }", "mine", "base.Fire()", "'base.Fire()'"},
        // HOT-234: the rule does not see the lambda. The run-time guard does (RefGuardSeesAChangeThroughAnotherFile).
        {"lambda argument", "", "", "mine", "Each(() => { mine.clear(); })", nullptr},
        {"override of a variable", "std.vector<int> own;\n", "public override void Hit() { own.clear(); }", "own",
            "Fire()", "'Fire()'"},
        {"c_dele", "", "", "items", "Game me = this; me.items.clear()", "'me.items.clear()'"},
    };
    const auto check = [&](const Case& c, const std::string& script, const hotc::TranslateResult& r)
    {
        EXPECT_EQ(r.ok, c.cause == nullptr) << c.name << "\n" << script << r.diagnostics;
        if (c.cause)
            EXPECT_TRUE(has(r.diagnostics, std::string("'r' is stale: ") + c.cause)) << c.name << r.diagnostics;
    };
    const auto kid = [](const Case& c, const char* base)
    {
        return std::string(c.before) + "class Kid : " + base
            + " {\n private std.vector<int> mine;\n private int k = 0;\n " + c.members + "\n public int F() {\n  "
            + c.source + ".push_back(1);\n  ref var r = " + c.source + "[0];\n  " + c.call + ";\n  return r;\n }\n}\n";
    };
    for (const Case& c : imported)
    {
        hotc::TranslateOptions o;
        o.script_name = "t.hot";
        o.generation = 1;
        o.modules = {{"game.hot", game}};
        o.script_text = "using \"game.hot\";\n" + kid(c, has(c.before, "Mid") ? "Mid" : "Game");
        check(c, o.script_text, hotc::translate(o));
    }
    // The parent is in the unit, so each body is known.
    const std::string head = "std.vector<int> own;\nclass A {\n public std.vector<int> items;\n";
    const Case local[] = {
        {"c_autosame", "public int Health { get; set; } }", "", "mine", "Health = Health + 1", nullptr},
        {"newhide valid", "public void Impl() { } public void Clear() { Impl(); } }",
            "public new void Impl() { items.clear(); }", "items", "Clear()", nullptr},
        {"virtual new", "public virtual void Hit() { } public void Fire() { Hit(); } }",
            "public new void Hit() { items.clear(); }", "items", "Fire()", nullptr},
        {"base skips the override", "public virtual void Hit() { } }", "public override void Hit() { items.clear(); }",
            "items", "base.Hit()", nullptr},
        {"cycle", "public void P(int n) { if (n > 0) Q(n - 1); } public void Q(int n) { P(n); } }", "", "items", "P(1)",
            nullptr},
        {"other object", "public void Clear() { items.clear(); } }", "public A? other;", "items",
            "A me = this; me = other; me.Clear()", nullptr},
        {"alias read", "}", "", "items", "A me = this; k = (int)me.items.size()", nullptr},
        {"propm of another", "public int P { get { return 1; } set { items.clear(); } } }", "", "own", "P = 3",
            nullptr},
        {"c_ovlall", "}", "public void Clear() { items.clear(); } public void Clear(int a) { items.clear(); }", "items",
            "Clear(1)", "'Clear()'"},
        {"overload count", "public int Value() { return 1; } public void Value(int v) { items.clear(); } }", "",
            "items", "k = Value()", nullptr},
        {"overload in a method", "public int Value() { return 1; } public void Value(int v) { items.clear(); } }",
            "public void Step() { k = Value(); }", "items", "Step()", nullptr},
        {"overload writes", "public int Value() { return 1; } public void Value(int v) { items.clear(); } }", "",
            "items", "Value(3)", "'Value()'"},
        {"overload default", "public void Value(int v, int w = 2) { items.clear(); } public void Value() { } }", "",
            "items", "Value(3)", "'Value()'"},
        {"d_ovlnames", "public void Set(int a) { items.clear(); } public void Set(float a) { items.clear(); } }", "",
            "items", "base.Set(2)", "'base.Set()'"},
        {"d_ovlstep", "public void Set(int a) { items.clear(); } public void Set(float a) { items.clear(); } }",
            "public void Step() { Set(1); }", "items", "Step()", "'Step()'"},
        {"newhide", "public void Clear() { Impl(); } public void Impl() { items.clear(); } }",
            "public new void Impl() { }", "items", "Clear()", "'Clear()'"},
        {"newhide of a variable", "public void Clear() { Impl(); } public void Impl() { own.clear(); } }",
            "public new void Impl() { }", "own", "Clear()", "'Clear()'"},
        {"virt2", "public virtual void Hit() { } public void Fire() { Hit(); } }",
            "public override void Hit() { items.clear(); }", "items", "Fire()", "'Fire()'"},
        {"virtbase", "public virtual void Hit() { } public void Fire() { Hit(); } }",
            "public override void Hit() { items.clear(); }", "items", "base.Fire()", "'base.Fire()'"},
        {"prop", "public int P { get { return 1; } set { items.clear(); } } }", "", "items", "P = 3",
            "the property 'P'"},
        {"propm", "}", "public int P { get { return 1; } set { own.clear(); } }", "own", "P = 3", "the property 'P'"},
        {"m_propcall", "public void Clear() { own.clear(); } public int P { get { Clear(); return 1; } } }", "", "own",
            "k = P", "the property 'P'"},
        {"propm in a method", "public int P { get { return 1; } set { own.clear(); } } }", "public void G() { P = 1; }",
            "own", "G()", "'G()'"},
        {"m_castthis", "public void Clear() { items.clear(); } }", "", "items", "A me = this; me.Clear()",
            "'me.Clear()'"},
    };
    for (const Case& c : local)
    {
        const Case kid_only{c.name, "", c.members, c.source, c.call, c.cause};
        const std::string script = head + c.before + "\n" + kid(kid_only, "A");
        check(c, script, translate_text(script));
    }
    // m_foreachnewhide: the loop uses the "ref" again.
    EXPECT_TRUE(has(translate_text(head
                        + "public void Go() { Impl(); } public void Impl() { items.push_back(1); } }\n"
                          "class B : A { public new void Impl() { }\n public int F() { int s = 0; "
                          "foreach (ref var x in items) { Go(); s += x; } return s; } }\n")
                        .diagnostics,
        "'x' is stale: 'Go()'"));
    // al_master: a "ref" that starts at a name of "this". The last event is a new value of the name.
    for (const char* event : {"me.Clear()", "me.items.push_back(3)", "me.P = 3", "Clear()", "me = new K()"})
    {
        const std::string d = translate_text(
            "class K { public std.vector<int> items; public void Clear() { items.clear(); }\n"
            " public int P { get { return 1; } set { items.clear(); } }\n public int F() { "
            "items.push_back(1); K me = this; ref var r = me.items[0]; "
            + std::string(event) + "; return r; } }\n")
                                  .diagnostics;
        EXPECT_TRUE(has(d, "'r' is stale: ")) << event << d;
    }
    // Valid: a struct copy of "this", and an "is" binding or a "ref" that is not "this" any more.
    for (const char* script :
        {"struct S { public std.vector<int> items; public void Clear() { items.clear(); }\n public int F() { "
         "items.push_back(1); ref var r = items[0]; S me = this; me.Clear(); me.items.clear(); return r; } }\n",
            "class K { public std.vector<int> items; public void Clear() { items.clear(); }\n public int F(K o) { "
            "items.push_back(1); { K me = this; me.Clear(); } ref var r = items[0]; if (o is K me) { me.Clear(); } "
            "return r; }\n public int G(K o) { items.push_back(1); K me = this; ref K z = me; z = o; ref var r = "
            "items[0]; "
            "me.Clear(); return r; } }\n"})
    {
        const hotc::TranslateResult r = translate_text(script);
        EXPECT_TRUE(r.ok) << script << r.diagnostics;
    }
    // A "readonly" method reads an inherited container and calls one overload of a pair.
    const std::string bag =
        "class Bag { protected std.vector<int> xs; protected int gold = 5;\n"
        " public int Value() { return gold; } public void Value(int v) { gold = v; } }\n";
    const std::string shop =
        "class Shop : Bag { public readonly int A() { return (int)xs.size() + xs[0] + Value(); }\n"
        " public readonly bool B() { out var r = xs[0]; return xs.empty() || r == 1; } }\n";
    const hotc::TranslateResult one_file = translate_text(bag + shop);
    EXPECT_TRUE(one_file.ok) << one_file.diagnostics;
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.generation = 1;
    o.modules = {{"bag.hot", bag}};
    o.script_text = "using \"bag.hot\";\n" + shop;
    const hotc::TranslateResult two_files = hotc::translate(o);
    EXPECT_TRUE(two_files.ok) << two_files.diagnostics;
    EXPECT_TRUE(has(translate_text("class K { private int n = 0; public void Set() { n = 1; }\n"
                                   " public readonly int G() { Set(); return 1; } }\n")
                        .diagnostics,
        "readonly method 'G' changes the object"));
}

// HOT-237: a "readonly" method reads fields of each kind. The methods with "G" are valid.
TEST(ReferenceTranslation, ReadonlyMethodThatOnlyReadsIsValid)
{
    const std::string own = R"(
using <map>;
class N { public int V; public N? next; public std.vector<int> q; public readonly int Peek() { return (int)q.size(); } public int Get() { return V; } public static N? Create() { return null; } }
struct V { public float x; public readonly float Len() { return x * x; } }
class A {
    private std.vector<V> vs; private V[] va; private std.vector<N> ns; private V pos;
    private std.vector<int> xs; private std.map<int,int> m; private int n = 0; private N? h; private std.string name; private int[] arr;
    public int P { get; set; } public int L { get { return n + 1; } }
    public readonly int G1() { return (int)xs.size(); }
    public readonly int G2() { return xs[0]; }
    public readonly bool G3() { return xs.empty(); }
    public readonly int G4() { out var r = xs[0]; return r; }
    public readonly int G5() { int n = 0; n += 1; return n; }
    public readonly int G6() { return P + L; }
    public readonly int G7() { return (int)this.xs.size() + this.xs[0] + this.n; }
    public readonly int G8() { return xs.front() + xs.back() + xs.at(0); }
    public readonly int G9() { return m[3]; }
    public readonly int G10() { return h.Peek() + h.V; }
    public readonly int G11() { return h.Get(); }
    public readonly bool G12(A o) { return o == this; }
    public readonly A G13() { return this; }
    public readonly int G14() { int s = 0; foreach (var x in xs) { s += x; } foreach (out var y in xs) { s += y; } return s; }
    public readonly int G15() { var c = xs; c.clear(); return n << 2; }
    public readonly int G16() { return (int)name.length() + (int)arr.size(); }
    public int Ov(int a) { return n + a; } public int Ov(int a, int b) { n = a; return b; }
    public readonly int G17() { return Ov(1) + this.Ov(2); }
    public readonly int G18() { return Ov((int)xs.size()) + Ov(n); }
    public static int St(int a) { return a; }
    public readonly int G19() { return St(n) + A.St(n); }
    public readonly int G21() { return (int)vs.size() + (int)va.size() + (int)this.ns.size(); }
    public readonly float G22() { return pos.Len() + pos.x + vs[0].x + va[0].x; }
    public readonly bool G20() { return m.find(3) != m.end(); }
}
)";
    const hotc::TranslateResult r = translate_text(own);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    // An inherited method that does not surely write gives no error.
    const std::string inherited = R"(
using <map>;
class N { public int V; public void Add() { V++; } public std.vector<int> q; }
int freeFn(std.vector<int> v) { return 1; }
class P { protected std.vector<int> xs; protected std.map<int,int> m; protected int n = 0; protected N? h; protected std.vector<N> ns;
    public bool Has(int k) { return m.find(k) != m.end(); } public int Fr() { return freeFn(xs); } public int F0() { return xs.front(); }
    public void Touch() { h.V = 1; } public void Touch2() { ns[0].V = 1; } public void Touch3() { h.Add(); }
    public int L { get { return freeFn(xs); } } public int Ov(int a) { n = a; return 1; } public int Ov(float a) { return n; }
    public virtual int Vi() { n = 1; return 1; } public int Rr() { ref var r = xs[0]; return r; } }
class A : P {
    public override int Vi() { return 2; }
    public readonly int G1() { return (int)xs.size() + xs[0] + n; }
    public readonly bool G2() { return Has(1) && this.Has(2) && base.Has(1); }
    public readonly int G3() { return freeFn(xs) + Fr() + F0() + L; }
    public readonly int G4() { Touch(); Touch2(); Touch3(); return h.V; }
    public readonly int G5() { return Ov(1); }
    public readonly int G6() { return Vi(); }
    public readonly int G7() { int n = 0; n = 2; return n + Rr(); }
}
)";
    const hotc::TranslateResult p = translate_text(inherited);
    EXPECT_TRUE(p.ok) << p.diagnostics;
}

// HOT-237: each method with "B" changes the object.
TEST(ReferenceTranslation, ReadonlyMethodThatWritesIsAnError)
{
    const std::string own = R"(
class N { public int V; public std.vector<int> q; public void Add() { q.push_back(1); } public std.vector<int> back() { q.clear(); return q; } }
struct S { public int a; }
class A {
    private std.vector<int> xs; private std.vector<std.vector<int>> vv; private int n = 0; private N? h; private S s; private int[] arr;
    public int P { get; set; }
    public readonly void B1() { xs.clear(); }
    public readonly void B2() { xs[0] = 1; }
    public readonly void B3() { ref var r = xs[0]; r = 2; }
    public readonly void B4() { this.n = 1; }
    public readonly void B5(int n) { this.n = n; }
    public readonly void B6() { P = 1; }
    public readonly void B7() { h.V = 1; }
    public readonly void B8() { h.Add(); }
    public readonly void B9() { xs.front() = 3; }
    public readonly void B10() { vv.back().clear(); }
    public readonly void B11() { vv[0].clear(); }
    public readonly void B12() { this.xs.push_back(1); }
    public readonly void B13() { s.a = 1; }
    public void W() { n++; } public readonly void B14() { W(); }
    public readonly void B15() { this.W(); }
    public void Ov(int a) { n = a; } public void Ov(float a) { n = 3; }
    public readonly void B16() { Ov(1); }
    public void Fill(ref int x) { x = 1; }
    public readonly void B17() { Fill(n); }
    public readonly void B18() { foreach (ref var x in xs) { x = 1; } }
    public readonly void B19() { var f = () => { n = 2; }; f(); }
    public readonly void B20() { h.back(); }
    public readonly void B21() { arr.push_back(1); }
    public readonly void B22() { this.P = 2; }
    public readonly void B23() { xs.at(0)++; }
    public readonly void B24() { out var q = xs[0]; ref var z = xs.back(); z = 2; }
    private std.vector<S> ss;
    public readonly void B25() { ss.clear(); }
}
)";
    const std::string inherited = R"(
class P { protected std.vector<int> xs; protected int n = 0; private int c = 0; protected int[] arr;
    public int H { get; set; } public int Lazy { get { c += 1; return c; } } public void Clear() { xs.clear(); } public void Set2() { Set1(); } public void Set1() { xs[0] = 1; }
    public void Ov(int a) { n = a; } public void Ov(float a) { n = 1; } public virtual void Vi() { } public void CallVi() { Vi(); } }
class A : P {
    public override void Vi() { n = 1; }
    public readonly void B1() { n = 1; }
    public readonly void B2() { xs.clear(); }
    public readonly void B3() { Clear(); }
    public readonly void B4() { base.Clear(); }
    public readonly void B5() { this.Set2(); }
    public readonly void B6() { H = 1; }
    public readonly void B7() { Ov(1); }
    public readonly void B8() { CallVi(); }
    public readonly void B9() { arr.push_back(1); }
    public readonly void B10() { this.n++; }
    public readonly void B11() { xs[0] += 1; }
}
)";
    for (const auto& [script, count] : {std::pair{own, 25}, std::pair{inherited, 11}})
    {
        const std::string d = translate_text(script).diagnostics;
        for (int i = 1; i <= count; ++i)
            EXPECT_TRUE(has(d, "readonly method 'B" + std::to_string(i) + "' changes the object")) << i << "\n" << d;
    }
    EXPECT_TRUE(has(translate_text(own).diagnostics, "readonly method 'B1' changes the object through 'xs.clear()'"));
}

// HOT-237: a call that gives write access to the elements is a write, and "find" is a read.
TEST(ReferenceTranslation, ReadonlyMethodThatGivesAwayItsElementsIsAnError)
{
    const std::string d = translate_text(
        "using <map>; using <algorithm>;\n"
        "class K { private std.vector<int> xs; private std.map<int, int> m;\n"
        " public readonly void B1() { std.sort(xs.begin(), xs.end()); }\n"
        " public readonly void B2() { var p = xs.data(); p[0] = 3; }\n"
        " public readonly void B3() { var it = m.begin(); it.second = 3; }\n"
        " public readonly void B4() { std.reverse(xs.rbegin(), xs.rend()); }\n"
        " public readonly bool G() { return m.find(3) != m.end(); } }\n")
                              .diagnostics;
    for (const char* c : {"'B1' changes the object through 'xs.begin()'", "'B2' changes the object through 'xs.data()'",
             "'B3' changes the object through 'm.begin()'", "'B4' changes the object through 'xs.rbegin()'"})
        EXPECT_TRUE(has(d, c)) << c << d;
    EXPECT_FALSE(has(d, "'G'")) << d;
}

// HOT-237, HOT-233: a container with the name "ea." has the rules of "eastl.".
TEST(ReferenceTranslation, EaContainersHaveTheWriteFactsOfEastl)
{
    translator_test::TempDir dir;
    translator_test::write_file(
        dir.path() / "w.h", "#include <map>\n#include <vector>\nnamespace eastl = std;\nnamespace ea = eastl;\n");
    const auto diagnostics = [&](const std::string& script)
    { return hotc::translate(translator_test::temp_options(dir, "using \"w.h\";\n" + script)).diagnostics; };
    const std::string parent = "class A { protected ea.vector<int> items; public virtual void Hit() { }";
    EXPECT_TRUE(has(diagnostics(parent
                        + " public int F() { ref var r = items[0]; Hit(); return r; } }\n"
                          "class B : A { public override void Hit() { items.clear(); } }\n"),
        "'r' is stale: 'Hit()'"));
    EXPECT_TRUE(has(diagnostics(parent + " }\nclass B : A { public readonly void I() { items.clear(); } }\n"),
        "readonly method 'I' changes the object through 'items.clear()'"));
    const std::string d = diagnostics(
        "class K { private ea.vector<int> xs; private ea.map<int, int> m;\n"
        " public readonly bool G() { return m.find(3) != m.end(); }\n"
        " public readonly void H() { var p = xs.data(); p[0] = 3; } }\n");
    EXPECT_FALSE(has(d, "'G'")) << d;
    EXPECT_TRUE(has(d, "readonly method 'H' changes the object through 'xs.data()'")) << d;
}

// HOT-237: "readonly" is about the object only. A method of an import can change a variable of its module.
TEST(ReferenceTranslation, ReadonlyMethodOfAnImportCanWriteAModuleVariable)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.generation = 1;
    o.modules = {{"bag.hot",
        "std.vector<int> shared;\nclass Bag { protected int n = 0; public readonly void Wipe() { shared.clear(); }\n"
        " public int Count() { return n; } public int H { get; set; } }\n"}};
    o.script_text =
        "using \"bag.hot\";\nclass K : Bag { public int A() { ref var r = shared[0]; Wipe(); return r; } }\n";
    EXPECT_TRUE(has(hotc::translate(o).diagnostics, "'r' is stale: 'Wipe()'"));
    // The body of "Count" is not known here, so it is not an error. The setter surely writes.
    o.script_text = "using \"bag.hot\";\nclass K : Bag { public readonly int A() { return Count() + n + H; } }\n";
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    o.script_text = "using \"bag.hot\";\nclass K : Bag { public readonly void A() { H = 1; } }\n";
    EXPECT_TRUE(has(hotc::translate(o).diagnostics, "readonly method 'A' changes the object through 'H'"));
}

// HOT-233: an override in a later class of the file, and the destructor of an object that a handle releases.
TEST(ReferenceTranslation, RefMadeStaleByALaterOverrideOrADestructor)
{
    struct Case
    {
        const char* name;
        const char* before; // the text before the class "A"
        const char* call;
        const char* later; // the text after the class "A"
        const char* cause; // null: the script is valid
        const char* source = "items"; // the container of the "ref"
    };
    const char* dtor = "class T { ~T() { pool.clear(); } }\nclass U : T { }\n";
    const Case cases[] = {
        {"override", "", "Hit()", "class B : A { public override void Hit() { items.clear(); } }", "'Hit()'"},
        {"override two levels down", "", "Hit()",
            "class B : A { }\nclass C : B { public override void Hit() { Do(); } private void Do() { "
            "items.push_back(1); } }",
            "'Hit()'"},
        {"through an own method", "", "Fire()", "class B : A { public override void Hit() { items.clear(); } }",
            "'Fire()'"},
        {"property", "", "P = 1", "class B : A { public override void Hit() { items.clear(); } }", "the property 'P'"},
        {"module variable", "", "Hit()", "class B : A { public override void Hit() { pool.clear(); } }", "'Hit()'",
            "pool"},
        {"other object", "", "o.Hit()", "class B : A { public override void Hit() { items.clear(); } }", "'o.Hit()'",
            "o.items"},
        {"override of another field", "", "Hit()", "class B : A { public override void Hit() { n = 1; } }", nullptr},
        {"override that reads", "", "Hit()",
            "class B : A { public override void Hit() { n = (int)items.size() + items[0]; out var q = items[0]; } }",
            nullptr},
        {"own field of the later class", "", "Hit()",
            "class B : A { private std.vector<int> mine; public override void Hit() { mine.clear(); } }", nullptr},
        {"override that writes an element", "", "Hit()",
            "class B : A { public override void Hit() { items[0] = 1; pool[0] = 2; } }", nullptr},
        {"override that writes an element of a variable", "", "Hit()",
            "class B : A { public override void Hit() { items[0] = 1; pool[0] = (int)pool.size(); } }", nullptr,
            "pool"},
        {"elements of a script type", "", "Hit()", "class B : A { public override void Hit() { ts.clear(); } }",
            "'Hit()'", "ts"},
        {"a read of elements of a script type", "", "Hit()",
            "class B : A { public override void Hit() { n = (int)ts.size() + (int)vts.size(); } }", nullptr, "vts"},
        {"a variable with elements of a script type", "", "Hit()",
            "class B : A { public override void Hit() { vts.clear(); } }", "'Hit()'", "vts"},
        {"new method", "", "Hit()", "class B : A { public new void Hit() { items.clear(); } }", nullptr},
        {"a class that is not derived", "", "Hit()",
            "class B { private std.vector<int> items; public void Hit() { items.clear(); } }", nullptr},
        {"other object, another field", "", "o.Hit()", "class B : A { public override void Hit() { n = 1; } }", nullptr,
            "o.items"},
        {"other object, a container of the later class", "", "o.Hit()",
            "class B : A { private std.vector<int> mine; public override void Hit() { mine.clear(); } }", nullptr,
            "o.items"},
        {"destructor", dtor, "t = null", "", "the destructor of 'T'", "pool"},
        {"destructor of the parent", dtor, "u = null", "", "the destructor of 'U'", "pool"},
        {"destructor of a derived class", "class T { }\nclass U : T { ~U() { pool.clear(); } }\n", "t = null", "",
            "the destructor of 'T'", "pool"},
        {"destructor of a local", dtor, "T? x = new T(); x = null", "", "the destructor of 'T'", "pool"},
        {"destructor of a module variable", dtor, "gt = null", "", "the destructor of 'T'", "pool"},
        {"destructor, another variable", dtor, "t = null", "", nullptr},
        {"destructor that reads", "class T { ~T() { count = (int)pool.size(); } }\nclass U : T { }\n", "t = null", "",
            nullptr, "pool"},
        {"no destructor", "class T { }\nclass U : T { }\n", "t = null", "", nullptr, "pool"},
        {"weak field", dtor, "w = null", "", nullptr, "pool"},
    };
    for (const Case& c : cases)
    {
        const std::string before = *c.before ? c.before : "class T { }\nclass U : T { }\n";
        const std::string script = "std.vector<int> pool;\nint count = 0;\nstruct P { public int v; }\nstd.vector<P> vts;\nT? gt;\n" + before
            + "class A {\n protected std.vector<int> items;\n protected std.vector<P> ts;\n protected int n = 0;\n"
              " public T? t;\n public U? u;\n public Weak<T> w;\n public int P { get { return 1; } set { Hit(); } }\n"
              " public virtual void Hit() { }\n public void Fire() { Hit(); }\n"
              " public int F(A o) { ref var r = "
            + c.source + "[0]" + (has(c.source, "ts") ? ".v; " : "; ") + c.call + "; return r; }\n}\n" + c.later + "\n";
        const hotc::TranslateResult r = translate_text(script);
        EXPECT_EQ(r.ok, c.cause == nullptr) << c.name << "\n" << script << r.diagnostics;
        if (c.cause)
            EXPECT_TRUE(has(r.diagnostics, std::string("'r' is stale: ") + c.cause)) << c.name << r.diagnostics;
    }
    EXPECT_TRUE(has(translate_text("abstract class A { public std.vector<int> items; public abstract void Hit();\n"
                                   " public int F() { ref var r = items[0]; Hit(); return r; } }\n"
                                   "class B : A { public override void Hit() { items.clear(); } }\n")
                        .diagnostics,
        "'r' is stale: 'Hit()'"));
}

// R3: a "ref" cannot be live across an "await".
static hotc::TranslateResult translate_cpp20(const std::string& script)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = script;
    o.generation = 1;
    o.std_version = "c++20";
    return hotc::translate(o);
}

TEST(ReferenceTranslation, RefInABlockThatEndsBeforeAwaitIsAllowed)
{
    const hotc::TranslateResult r = translate_cpp20(hero(
        "    public async int Get() { return 1; }\n"
        "    public async void Run() { { ref var r = this.n; r = 2; } var v = await this.Get(); }\n"));
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ReferenceTranslation, RefLiveAcrossAwaitIsAnError)
{
    const hotc::TranslateResult r = translate_cpp20(hero(
        "    public async int Get() { return 1; }\n"
        "    public async void Run() { ref var r = this.n; var v = await this.Get(); r = 2; }\n"));
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the 'ref' 'r' is live across 'await'")) << r.diagnostics;
}

// R2: a change of the shape of a container while a "ref" points to an element.
TEST(ReferenceTranslation, ShapeChangeAfterTheRefBlockIsAllowed)
{
    const char* const prelude = "using <vector>;\nclass P {\n    public int hp = 0;\n    public P* next = null;\n}\n"
                                "class A {\n    public std.vector<int> xs;\n    public std.vector<int> ys;\n    public Value<P> p;\n";
    for (const char* body : {"{ ref var r = xs[0]; r = 1; } xs.push_back(1);", "ref var r = xs[0]; ys.push_back(r);",
             "ref var r = this.p.hp; p.hp = 2;", "foreach (ref var x in xs) { x = x + 1; }", "foreach (ref var x in xs) { ys.push_back(x); }",
             "foreach (ref var x in xs) { x = 1; } xs.clear();"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void Run() { " + body + " }\n}\n");
        EXPECT_FALSE(has(r.diagnostics, "can move or remove")) << body << r.diagnostics;
        EXPECT_FALSE(has(r.diagnostics, "the loop variable can dangle")) << body << r.diagnostics;
    }
}

// The foreach rule for "var": element writes and a change of a different container are allowed.
TEST(ReferenceTranslation, ForeachVarElementWriteAndOtherContainerAreAllowed)
{
    const char* const prelude = "using <vector>;\nclass P {\n    public int hp = 0;\n}\n"
                                "class A {\n    public std.vector<int> xs;\n    public std.vector<int> ys;\n    public std.vector<Value<P>> ps;\n";
    for (const char* body : {"foreach (var x in xs) { ys.push_back(x); ys.clear(); }", "foreach (var x in xs) { xs[0] = x; }",
             "foreach (var p in ps) { p.hp = 1; ps[0].hp = 2; }", "foreach (ref var x in xs) { x = 1; }",
             "foreach (var x in xs) { xs[0] += 1; } xs.push_back(1);",
             "foreach (var x in xs) { var f = () => { xs.clear(); }; }",
             "foreach (var x in xs) { } xs = ys; xs.clear();",
             "foreach (var x in xs) { var xs = ys; xs.clear(); }"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void Run() { " + body + " }\n}\n");
        EXPECT_FALSE(has(r.diagnostics, "inside the 'foreach' over")) << body << r.diagnostics;
    }
}

// R4: a method with a "ref T" return. The C++ return type is "T&" and the return keeps the place.
TEST(ReferenceTranslation, RefReturnOfAFieldEmitsAReferenceReturn)
{
    const hotc::TranslateResult r = translate_text(hero(
        "    public ref int N() { return this.n; }\n    public virtual ref int V() => this.n;\n"
        "    public void Run() { ref var a = this.N(); a = 1; ref var b = this.V(); b = 2; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t& hot_state_Hero::N()")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int32_t& hot_state_Hero::V()")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return __st->n;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "auto& a = ")) << r.cpp;
}

TEST(ReferenceTranslation, RefReturnOfAStructElementKeepsTheReference)
{
    const hotc::TranslateResult r = translate_text(
        "struct Vec3 {\n    public float[3] data;\n    public ref float At(int i) { return this.data[i]; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "static float& Vec3__At(Vec3* __self, int32_t i)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return hot::index(__st->data, i);")) << r.cpp;
}

TEST(ReferenceTranslation, RefReturnOfAStaticAndAFreeFunctionEmitsAReference)
{
    const hotc::TranslateResult r = translate_text(hero(
        "    public static ref int Pick(ref int a, ref int b) { return a > 0 ? a : b; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t& Hero__s_Pick(int32_t& a, int32_t& b)")) << r.cpp;
    const hotc::TranslateResult f = translate_text("ref int First(ref int a, ref int b) { return a; }\n");
    ASSERT_TRUE(f.ok) << f.diagnostics;
    EXPECT_TRUE(has(f.cpp, "int32_t& ")) << f.cpp;
}

// R5: the roots of a call result are the object and the arguments at "ref" parameters.
TEST(ReferenceTranslation, RefReturnThroughACallOfARefMethodFollowsTheRoots)
{
    const char* const id = "    public ref int Id(ref int a) { return a; }\n";
    const hotc::TranslateResult ok = translate_text(
        hero(std::string(id) + "    public ref int G(ref int k) { return this.Id(k); }\n"
                               "    public ref int H() { return this.Id(this.n); }\n"
                               "    public void Run() { int x = 0; ref var r = this.Id(x); r = 1; }\n"));
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
    const hotc::TranslateResult local = translate_text(
        hero(std::string(id) + "    public ref int F() { int x = 0; return this.Id(x); }\n"));
    EXPECT_FALSE(local.ok);
    EXPECT_TRUE(has(local.diagnostics, "'return' of a 'ref' to the local 'x'")) << local.diagnostics;
    const hotc::TranslateResult param = translate_text(
        hero(std::string(id) + "    public ref int F(int p) { return this.Id(p); }\n"));
    EXPECT_FALSE(param.ok);
    EXPECT_TRUE(has(param.diagnostics, "'return' of a 'ref' to the parameter 'p'")) << param.diagnostics;
}

TEST(ReferenceTranslation, RefReturnOfARefLocalFollowsItsRoot)
{
    const hotc::TranslateResult ok = translate_text(
        hero("    public ref int A(ref int k) { ref var r = k; return r; }\n    public ref int B() { ref var r = this.n; return r; }\n"));
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
    const hotc::TranslateResult bad = translate_text(hero("    public ref int A() { int x = 0; ref var r = x; return r; }\n"));
    EXPECT_FALSE(bad.ok);
    EXPECT_TRUE(has(bad.diagnostics, "'return' of a 'ref' to the local 'x'")) << bad.diagnostics;
}

TEST(ReferenceTranslation, RefReturnOfAContainerElementOfAFieldIsAllowed)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n    public ref int At(int i) { return this.xs[i]; }\n"
        "    public ref int Last() { return xs.back(); }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// R5: the result of a call of a "ref" method can be inside any field of the object.
TEST(ReferenceTranslation, ShapeChangeAfterARefCallIsAnError)
{
    const char* const prelude = "using <vector>;\nclass A {\n    public std.vector<int> xs;\n    public std.vector<int> ys;\n    public int n = 0;\n"
                                "    public ref int Item(int i) { return this.xs[i]; }\n";
    for (const char* body : {"ref var r = this.Item(0); this.xs.push_back(2); r = 9;",
             "ref var r = this.Item(0); this.xs = o; r = 9;", "ref var r = this.Item(0); xs.clear(); r = 9;",
             "ref var r = Item(0); ys.push_back(1); r = 9;"})
    {
        const hotc::TranslateResult r = translate_text(
            std::string(prelude) + "    public void T(std.vector<int> o) { " + body + " }\n}\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "'r' is stale: ")) << body << r.diagnostics;
    }
}

TEST(ReferenceTranslation, ARefCallIsValidWhileNoFieldChangesItsShape)
{
    const char* const prelude = "using <vector>;\nclass A {\n    public std.vector<int> xs;\n    public int n = 0;\n"
                                "    public ref int Item(int i) { return this.xs[i]; }\n";
    for (const char* body : {"ref var r = this.Item(0); this.n = 3; r = 9;", "{ ref var r = this.Item(0); r = 9; } this.xs.push_back(2);"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void T() { " + body + " }\n}\n");
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

// HOT-121: a call of a method that changes the owner ends a "ref" local. A member chain callee counts.
TEST(ReferenceTranslation, NonConstOwnerCallAndMemberChainEndARef)
{
    const char* const prelude = "using <vector>;\nstruct Box {\n    public std.vector<int> items;\n    public ref int Item(int i) { return this.items[i]; }\n    public void Grow() { this.items.push_back(1); }\n}\nclass A {\n"
                                "    public std.vector<int> xs;\n    public Box box;\n"
                                "    public ref int Item(int i) { return this.xs[i]; }\n"
                                "    public void Grow() { this.xs.push_back(1); }\n    public int Count() { return this.n; }\n";
    for (const char* body : {"ref var r = this.Item(0); Grow(); r = 9;", "ref var r = this.Item(0); this.Grow(); r = 9;",
             "Box c; ref var r = c.Item(0); c.items.push_back(1); r = 9;", "Box c; ref var r = c.Item(0); c.Grow(); r = 9;"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void T() { " + body + " }\n}\n");
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "'r' is stale: ")) << body << r.diagnostics;
    }
    for (const char* body : {"ref var r = this.Item(0); Count(); r = 9;", "ref var r = this.Item(0); ref var q = this.Item(1); r = 9;"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void T() { " + body + " }\n}\n");
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

// B3 and B4: the replacement of the owner of a "ref" makes the "ref" stale (design 06, "Stale borrows").
TEST(ReferenceTranslation, ReplacingTheOwnerOfARefMakesItStale)
{
    const char* const prelude = "class P {\n    public int hp = 0;\n}\nclass A {\n    public Value<P> p;\n    public P hp;\n    public int? o;\n";
    for (const char* body : {"ref var r = this.p.hp; this.p = new P(); r = 1;", "ref var r = this.hp.hp; this.hp = new P(); r = 1;",
             "P h = new P(); ref var v = h.hp; h = null; v = 1;", "int? h = 1; ref var v = *h; h = null; v = 1;",
             "ref var v = *this.o; this.o = null; v = 1;", "Value<P> u = new P(); ref var h = u.hp; u = new P(); h = 1;",
             "var u = this.o; ref var v = *u; u = null; v = 1;", "ref var u = this.p; ref var h = u.hp; this.p = new P(); h = 1;"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void T() { " + body + " }\n}\n");
        // A use after "= null" is a null error of the static null check, also a defined failure.
        if (has(r.diagnostics, "can be null here"))
            continue;
        EXPECT_TRUE(has(r.diagnostics, " is stale: ")) << body << r.diagnostics;
    }
}

TEST(ReferenceTranslation, ReplacingAStructOwnerOfARefIsAllowed)
{
    const hotc::TranslateResult r = translate_text(
        "struct S {\n    public int x = 0;\n}\nclass A {\n    public S s;\n    public void T() { ref var r = this.s.x; this.s = new S(); r = 1; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A root "this.name" and a parameter or a local with the same name are two places.
TEST(ReferenceTranslation, RefReturnOfAFieldIsNotAParameterOfTheSameName)
{
    const hotc::TranslateResult r = translate_text(
        "class A {\n    public int hp = 0;\n    public int n = 0;\n    public ref int F(int hp) { return this.hp; }\n"
        "    public ref int G() { { var n = 1; } return this.n; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ReferenceTranslation, RefToAMemberOfARefLocalFollowsTheLocal)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nstruct W {\n    public int damage = 0;\n}\nstruct Pl {\n    public std.vector<W> weapons;\n}\n"
        "class A {\n    public ref int D(ref Pl p) { ref var w = p.weapons[0]; return w.damage; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(ReferenceTranslation, ForeachVariableThatHidesARefGivesItBack)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n    public std.vector<int> ys;\n"
        "    public void T() { ref var r = xs[0]; foreach (var r in ys) { } r = 2; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "auto& r = __el0.ref();")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "HOT_TRACE_LINE(); __el0(r) = 2;")) << r.cpp;
}

// A "ref" argument of a call through "this" or the class name can change the shape of the container.
// A later use of the "ref" is an error (the stale rule).
TEST(ReferenceTranslation, RefArgumentOfAMemberOrStaticCallChangesTheShape)
{
    const char* const prelude = "using <vector>;\nclass A {\n    public std.vector<int> xs;\n"
                                "    public void Fill(ref std.vector<int> v) { v.push_back(1); }\n"
                                "    public static void SFill(ref std.vector<int> v) { v.push_back(1); }\n";
    for (const char* body : {"ref var r = xs[0]; this.Fill(xs); r = 1;", "ref var r = xs[0]; A.SFill(this.xs); r = 1;"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void T() { " + body + " }\n}\n");
        EXPECT_TRUE(has(r.diagnostics, "'r' is stale: 'xs' passed by 'ref'")) << body << r.diagnostics;
    }
}

// The entry type of an interface method that returns "ref int" is "int32_t&", as in the class.
TEST(ReferenceTranslation, InterfaceMethodWithARefReturnUsesAReferenceType)
{
    const hotc::TranslateResult r = translate_text(
        "interface I { ref int Get(); }\nclass A : I {\n    public int n = 0;\n    public sealed override ref int Get() { return this.n; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "inline int32_t& I__Get(const hot::Iface<I__iface>& h)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "int32_t& Get();")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "ref int32_t")) << r.cpp;
}

// A struct field can hold a container: a ref call can point into it.
TEST(ReferenceTranslation, ReplacingAStructFieldThatHoldsAContainerEndsARefCall)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nstruct Inv {\n    public std.vector<int> items;\n}\nclass A {\n    public Inv inv;\n"
        "    public ref int Item(int i) { return this.inv.items[i]; }\n"
        "    public void T() { ref var r = this.Item(0); this.inv = Inv(); r = 1; }\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "assignment to 'inv'")) << r.diagnostics;
}

TEST(ReferenceTranslation, RefToAStructFieldThroughARefLocalAllowsReplacingTheStruct)
{
    const hotc::TranslateResult r = translate_text(
        "struct S {\n    public int x = 0;\n}\nclass A {\n    public S s;\n"
        "    public void T() { ref var t = this.s; ref var r = t.x; this.s = S(); r = 1; }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The flags of the object do not go to the roots of the arguments.
TEST(ReferenceTranslation, RefArgumentOfARefCallKeepsItsOwnFlags)
{
    const char* const prelude = "class A {\n    public int n = 0;\n    public ref int Id(ref int a) { return a; }\n";
    for (const char* body : {"int x = 0; ref var r = this.Id(x); x = 5; r = 1;", "ref var r = this.Id(this.n); this.n = 3; r = 1;"})
    {
        const hotc::TranslateResult r = translate_text(std::string(prelude) + "    public void T() { " + body + " }\n}\n");
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

TEST(ReferenceTranslation, RefInALambdaOfAFieldInitializerIsChecked)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass A {\n    public std.vector<int> xs;\n"
        "    public std.function<void()> f = () => { ref var r = xs[0]; xs.push_back(1); r = 1; };\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "a lambda is not allowed in a field initializer")) << r.diagnostics;
}

namespace
{

// The C++ text of a method body of the class Hero. The class has an int field "n" and a vector "xs".
hotc::TranslateResult run_body(const std::string& body)
{
    return translate_text("class Hero {\n    public int n = 0;\n    public std.vector<int> xs;\n    public int Get() { return 1; }\n"
                          "    public void Run() { " + body + " }\n}\n");
}

} // namespace

// The old form "ref x" and the new form "ref var x" give the same C++ text.
TEST(RefVarTranslation, NewSpellingGivesTheCppOfTheOldSpelling)
{
    const hotc::TranslateResult o = run_body("ref var x = this.n; x = 2;");
    const hotc::TranslateResult n = run_body("ref var x = this.n; x = 2;");
    ASSERT_TRUE(o.ok) << o.diagnostics;
    ASSERT_TRUE(n.ok) << n.diagnostics;
    EXPECT_EQ(o.cpp, n.cpp);
    EXPECT_TRUE(has(n.cpp, "auto& x = ")) << n.cpp;
    EXPECT_TRUE(run_body("ref int x = this.n; x = 2;").ok);
}

TEST(RefVarTranslation, BindingNewSpellingGivesTheCppOfTheOldSpelling)
{
    const hotc::OldRefDeclAllowedScope old_form; // MIGRATION-TEMP: remove after migration
    auto make = [](const std::string& head)
    {
        return translate_text("struct Pair { public int a = 0; public int b = 0; }\nclass Hero {\n    public Pair p;\n"
                              "    public void Run() { " + head + " (a, b) = this.p; }\n}\n");
    };
    const hotc::TranslateResult o = make("ref");
    const hotc::TranslateResult n = make("ref var");
    ASSERT_TRUE(n.ok) << n.diagnostics;
    EXPECT_EQ(o.cpp, n.cpp);
}

TEST(RefVarTranslation, VarWithAValueIsStillAnError)
{
    const hotc::TranslateResult r = run_body("ref var x = this.Get();");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "binds to a temporary value")) << r.diagnostics;
}

TEST(OutVarTranslation, IsAConstReference)
{
    for (const char* head : {"out var x = this.n;", "out int x = this.n;"})
    {
        const hotc::TranslateResult r = run_body(std::string(head) + " var y = x;");
        ASSERT_TRUE(r.ok) << head << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "const ") && has(r.cpp, "& x = ")) << r.cpp;
    }
}

TEST(OutVarTranslation, ValueResultIsValid)
{
    const hotc::TranslateResult r = run_body("out var x = this.Get(); var y = x;");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(OutVarTranslation, WriteThroughTheBorrowIsAnError)
{
    for (const char* body : {"out var x = this.n; x = 2;", "out var x = this.n; x += 2;", "out var x = this.n; x++;",
             "foreach (out var e in this.xs) { e = 1; }"})
    {
        const hotc::TranslateResult r = run_body(body);
        EXPECT_FALSE(r.ok) << body;
        EXPECT_TRUE(has(r.diagnostics, "is an 'out' borrow")) << body << r.diagnostics;
    }
}

TEST(OutVarTranslation, WriteAfterTheScopeOrToAShadowIsNotAnError)
{
    for (const char* body : {"{ out var x = this.n; var y = x; } var x = 0; x = 2;",
             "out var x = this.n; { var x = 1; x = 2; }", "foreach (out var e in this.xs) { } var e = 0; e = 1;"})
    {
        const hotc::TranslateResult r = run_body(body);
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

// The call site has no "out" argument: "out var" is a statement form only.
TEST(OutVarTranslation, OutAsACallArgumentStaysAnError)
{
    const hotc::TranslateResult r = run_body("this.Get(out var k);");
    EXPECT_FALSE(r.ok);
}

TEST(ForeachOutTranslation, SpellingsGiveTheCppOfTheOldSpelling)
{
    const hotc::TranslateResult o = run_body("foreach (ref var e in this.xs) { this.n = e; }");
    const hotc::TranslateResult n = run_body("foreach (ref var e in this.xs) { this.n = e; }");
    ASSERT_TRUE(o.ok) << o.diagnostics;
    ASSERT_TRUE(n.ok) << n.diagnostics;
    EXPECT_EQ(o.cpp, n.cpp);
    for (const char* head : {"foreach (out var e in this.xs)", "foreach (out int e in this.xs)"})
    {
        const hotc::TranslateResult r = run_body(std::string(head) + " { this.n = e; }");
        ASSERT_TRUE(r.ok) << head << r.diagnostics;
        EXPECT_EQ(r.cpp, o.cpp) << head; // the lowering reads the container with a checked iterator
    }
}

// Design 06, "Pin": only a counted pointer is a pin target. A container of handles is not, and a
// class name at the head of a static is not an object.
TEST(ReferenceTranslation, PinTargetIsACountedPointerOnly)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nusing <memory>;\nclass Box {\n    public int hp = 0;\n    public static Box inst = null;\n"
        "    public static int count = 0;\n}\nclass A {\n    public std.vector<std.shared_ptr<int>> list;\n"
        "    public void T() { ref var e = this.list[0]; e = std.make_shared<int>(1); }\n"
        "    public void U() { ref var hp = Box.inst.hp; hp = 1; ref var c = Box.count; c = 2; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "e__pin")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "c__pin")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const auto hp__pin = hot_mod()->Box__inst;")) << r.cpp;
}
