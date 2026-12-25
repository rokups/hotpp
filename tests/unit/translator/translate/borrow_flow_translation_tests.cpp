// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the stale rule of the borrows (design 06, "Stale borrows"; borrow_flow.h).
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader = "#include <vector>\n"
                      "struct Bone { int id = 0; };\n"
                      "struct Skel {\n"
                      "    const Bone& GetBone(int i) const { return bones_[i]; }\n"
                      "    const int& GetCount() const { return count_; }\n"
                      "    void SetNumBones(int n) { bones_.resize(n); }\n"
                      "    int Size() const { return (int)bones_.size(); }\n"
                      "    std::vector<Bone> bones_;\n"
                      "    int count_ = 0;\n"
                      "};\n"
                      "class Unit { public:\n"
                      "    Unit() {}\n"
                      "    virtual ~Unit() {}\n"
                      "    void Reset() {}\n"
                      "    int Peek() const { return 0; }\n"
                      "};\n";

// The body goes into the method "T" of the class "A". The method starts at line 6.
hotc::TranslateResult run(const std::string& body)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    return hotc::translate(temp_options(dir,
        "using \"u.h\";\nusing <vector>;\n[native, value] class Skel;\nclass A : Unit {\n"
        "    public Skel skel; public std.vector<int> xs; public int n = 0; public std.vector<Skel> skels;\n"
        "    public void T(std.vector<int> other) {\n"
            + body + "\n    }\n    public int Count() { return this.n; }\n}\n"));
}

bool has(const std::string& s, const std::string& text)
{
    return s.find(text) != std::string::npos;
}

TEST(BorrowFlow, UseAfterANonConstNativeCallIsStale)
{
    const hotc::TranslateResult r = run("out var b = skel.GetBone(0);\nskel.SetNumBones(8);\nvar k = b.id;");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics,
        "'b' is stale: 'skel.SetNumBones()' at line 8 can free its target. Copy the value with 'var', or move the use "
        "before the call"))
        << r.diagnostics;
    const hotc::TranslateResult c = run("out var b = skel.GetBone(0);\nvar s = skel.Size();\nvar k = b.id;");
    EXPECT_TRUE(c.ok) << c.diagnostics; // a const member is readonly
}

TEST(BorrowFlow, UseAfterAnAssignmentIsStale)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\nthis.xs = other;\ne = 1;");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: assignment to 'xs' at line 8")) << r.diagnostics;
}

// "?." changes its root the same as ".".
TEST(BorrowFlow, SafeMemberAccessIsAKill)
{
    auto script = [](const std::string& body)
    {
        return "using <vector>;\nclass Bag { public std.vector<int> v; }\nBag gBag;\n"
               "class P {\n    public void T(Bag other) {\n"
            + body + "\n    }\n}\n";
    };
    for (const std::string b : {"bag", "gBag"})
    {
        const std::string decl = b == "bag" ? "Bag bag = new Bag();\n" : "gBag = new Bag();\n";
        const std::string head = decl + "ref var e = " + b + ".v[0];\n";
        const hotc::TranslateResult call = translate_text(script(head + b + "?.v.push_back(1);\ne = 5;"));
        EXPECT_TRUE(has(call.diagnostics, "'e' is stale: '" + b + "?.v.push_back()'")) << call.diagnostics;
        const hotc::TranslateResult set = translate_text(script(head + b + "?.v = other.v;\ne = 5;"));
        EXPECT_TRUE(has(set.diagnostics, "'e' is stale: assignment to '" + b + "'")) << set.diagnostics;
    }
}

TEST(BorrowFlow, ModuleFunctionThatAssignsThroughSafeMemberIsAKill)
{
    for (const char* change : {"gBag?.v = o.v;", "gBag.v = o.v;"})
    {
        const hotc::TranslateResult r = translate_text(
            "using <vector>;\nclass Bag { public std.vector<int> v; }\nBag gBag;\nvoid Grow(Bag o) { "
            + std::string(change) + " }\nclass P {\n    public void T(Bag other) {\n"
            "gBag = new Bag();\nref var e = gBag.v[0];\nGrow(other);\ne = 5;\n    }\n}\n");
        EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'Grow()'")) << change << r.diagnostics;
    }
}

TEST(BorrowFlow, ReadonlyCallOnAnOptionalIsNotAKill)
{
    for (const char* call : {"b?.Count();", "b.Count();"})
    {
        const hotc::TranslateResult r = translate_text(
            "using <vector>;\nclass Bag { public std.vector<int> v; public int Count() { return 1; } }\n"
            "class P {\n    public void T() {\nBag? b = new Bag();\nref var e = b.v[0];\n"
            + std::string(call) + "\ne = 5;\n    }\n}\n");
        EXPECT_TRUE(r.ok) << call << r.diagnostics;
    }
}

TEST(BorrowFlow, OwnMethodThroughSafeThisIsAKill)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nclass P {\n    public std.vector<int> items;\n    public void Grow() { items.push_back(1); }\n"
        "    public void T() {\nref var e = this.items[0];\nthis?.Grow();\ne = 5;\n    }\n}\n");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'Grow()'")) << r.diagnostics;
}

// A module function that writes a plain module variable changes that variable only.
TEST(BorrowFlow, ModuleWriteDoesNotKillOtherModuleBorrows)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nstd.vector<int> gList;\nint gN;\nvoid Set() { gN = 3; }\n"
        "class P {\n    public void T() {\ngList.push_back(1);\nref var e = gList[0];\nSet();\ne = 5;\n    }\n}\n");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The guard reads the range at each step: a kill in the body is a use of a borrow at the root.
TEST(BorrowFlow, KillInALoopOverABorrowIsStale)
{
    const hotc::TranslateResult r = run("ref var e = this.skels[0];\nforeach (var x in e.bones_) { skels.push_back(e); }");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'skels.push_back()' at line 8")) << r.diagnostics;
    const hotc::TranslateResult c = run("ref var e = this.xs;\nforeach (var x in e) { n = x; }");
    EXPECT_TRUE(c.ok) << c.diagnostics;
}

TEST(BorrowFlow, FieldPathIsStable)
{
    const hotc::TranslateResult r = run("ref var c = this.n;\nReset();\nxs.push_back(1);\nc = 1;");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(BorrowFlow, InlineGetterOfAFieldIsStable)
{
    const hotc::TranslateResult r = run("out var c = skel.GetCount();\nskel.SetNumBones(2);\nvar k = c;");
    EXPECT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.timing.body_parses, 1);
}

TEST(BorrowFlow, OutOfAValueIsNeverStale)
{
    const hotc::TranslateResult r = run("out var v = Count();\nxs.push_back(1);\nvar k = v;");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(BorrowFlow, KillInAForeachBodyReachesTheHead)
{
    const hotc::TranslateResult r = run("foreach (ref var e in xs) {\n    xs.push_back(1);\n}");
    EXPECT_TRUE(has(r.diagnostics, "t.hot:7:1: error: 'e' is stale: 'xs.push_back()' at line 8")) << r.diagnostics;
    // A "break" after the kill leaves the loop: the head does not run again.
    const hotc::TranslateResult ok = run("foreach (ref var e in xs) {\n    if (e == 0) { xs.push_back(1); break; }\n}");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(BorrowFlow, KillWithoutALaterUseIsValid)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\ne = 1;\nxs.push_back(2);");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(BorrowFlow, UnqualifiedCallOfANativeBaseMethodIsAKill)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\nReset();\ne = 1;");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'Reset()' at line 8")) << r.diagnostics;
    const hotc::TranslateResult c = run("ref var e = xs[0];\nPeek();\ne = 1;");
    EXPECT_TRUE(c.ok) << c.diagnostics;
}

TEST(BorrowFlow, RefVarOfAReadonlySourceIsAnError)
{
    const hotc::TranslateResult r = run("}\n    public int G(in int k) {\nref var c = k;\nreturn c;");
    EXPECT_TRUE(has(r.diagnostics, "'ref var c' needs a source that permits writes: use 'out var c'")) << r.diagnostics;
    const hotc::TranslateResult ok = run("}\n    public int G(in int k) {\nout var c = k;\nreturn c;");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

// A stable getter on an element of a container is not stable: the change of the container ends it.
TEST(BorrowFlow, StableGetterOnAnElementIsNotStable)
{
    const hotc::TranslateResult r = run("ref var s = skels[0];\nout var c = s.GetCount();\nskels.resize(8);\nvar k = c;");
    EXPECT_TRUE(has(r.diagnostics, "'c' is stale: 'skels.resize()' at line 9")) << r.diagnostics;
}

// A read accessor with a const twin ("begin", "end", "data", "at") is not a kill.
TEST(BorrowFlow, ConstTwinAccessorIsARead)
{
    for (const char* body : {"ref var e = xs[0];\nvar it = xs.begin();\ne = 1;", "ref var e = xs[0];\nvar it = xs.end();\ne = 1;",
             "ref var e = xs[0];\nvar p = xs.data();\ne = 1;", "ref var e = xs[0];\nvar v = xs.at(1);\ne = 1;"})
    {
        const hotc::TranslateResult r = run(body);
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

TEST(BorrowFlow, WhileBackEdgeCarriesTheKill)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\nwhile (n < 3) {\n    e = 1;\n    xs.push_back(1);\n}");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'xs.push_back()' at line 10")) << r.diagnostics;
}

TEST(BorrowFlow, IfElseJoinsTheKills)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\nif (n > 0) { xs.clear(); } else { n = 1; }\ne = 1;");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'xs.clear()' at line 8")) << r.diagnostics;
    const hotc::TranslateResult ok = run("ref var e = xs[0];\nif (n > 0) { e = 2; xs.clear(); return; }\ne = 1;");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(BorrowFlow, ContinueReachesTheNextStep)
{
    const hotc::TranslateResult r = run("foreach (ref var e in xs) {\n    if (e == 0) { xs.clear(); continue; }\n}");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'xs.clear()' at line 8")) << r.diagnostics;
}

TEST(BorrowFlow, SwitchCaseKillReachesTheEnd)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\nswitch (n) {\ncase 1: xs.clear(); break;\ndefault: break;\n}\ne = 1;");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'xs.clear()' at line 9")) << r.diagnostics;
}

// A kill in a try block reaches the "finally", also when the try block returns.
TEST(BorrowFlow, TryKillReachesTheFinally)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\ntry { xs.clear(); Count(); return; } finally { e = 1; }");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'xs.clear()' at line 8")) << r.diagnostics;
}

// A kill in a loop condition reaches the code after the loop, also when each body pass ends.
TEST(BorrowFlow, KillInALoopConditionReachesTheExit)
{
    const hotc::TranslateResult r = run("ref var e = xs[0];\nwhile (xs.empty() || xs.erase(xs.begin()) == xs.end()) { return; }\ne = 1;");
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'xs.erase()' at line 8")) << r.diagnostics;
}

// The bodies parse runs only for a native call that initializes a borrow, and a session keeps its answer.
TEST(BorrowFlow, BodiesParseOnlyForANativeBorrow)
{
    const hotc::TranslateResult plain = run("ref var e = xs[0];\ne = 1;");
    EXPECT_TRUE(plain.ok) << plain.diagnostics;
    EXPECT_EQ(plain.timing.body_parses, 0);
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    const hotc::TranslateOptions o = temp_options(dir,
        "using \"u.h\";\n[native, value] class Skel;\nclass A : Unit {\n    public Skel skel;\n"
        "    public int T() { out var c = skel.GetCount(); return c; }\n}\n");
    hotc::TranslatorSession session;
    const hotc::TranslateResult first = hotc::translate(o, session);
    const hotc::TranslateResult second = hotc::translate(o, session);
    EXPECT_TRUE(first.ok) << first.diagnostics;
    EXPECT_EQ(first.timing.body_parses, 1);
    EXPECT_EQ(second.timing.body_parses, 0);
}

// With "allow_body_parse" off the "stable" fact is unknown: no bodies parse, and no stale error for a getter borrow.
TEST(BorrowFlow, NoBodiesParseMakesTheStableFactUnknown)
{
    TempDir dir;
    write_file(dir.path() / "u.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir,
        "using \"u.h\";\n[native, value] class Skel;\nclass A : Unit {\n    public Skel skel;\n"
        "    public int T() { out var c = skel.GetCount(); skel.SetNumBones(2); return c; }\n}\n");
    o.allow_body_parse = false;
    hotc::TranslatorSession session;
    const hotc::TranslateResult off = hotc::translate(o, session);
    EXPECT_TRUE(off.ok) << off.diagnostics;
    EXPECT_EQ(off.timing.body_parses, 0);
    EXPECT_EQ(off.timing.body_unknown, 1);
    o.allow_body_parse = true; // the warm run answers it, the same session
    const hotc::TranslateResult warm = hotc::translate(o, session);
    EXPECT_EQ(warm.timing.body_parses, 1);
    o.allow_body_parse = false;
    const hotc::TranslateResult later = hotc::translate(o, session);
    EXPECT_EQ(later.timing.body_unknown, 0);
}

// The moved local: "std.move(x)" of a whole local or parameter makes it unassigned until "x = e".
const char* kMoved = "'other' is unassigned after 'std.move(other)' at line 7: assign it before this use";

TEST(MovedLocal, ReadAfterMoveIsAnError)
{
    const hotc::TranslateResult r = run("var a = std.move(other);\nvar n = other.size();");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, kMoved)) << r.diagnostics;
    const hotc::TranslateResult l = run("std.vector<int> v;\nvar a = std.move(v);\nvar n = v.size();");
    EXPECT_TRUE(has(l.diagnostics, "'v' is unassigned after 'std.move(v)' at line 8")) << l.diagnostics;
}

// C++17 calculates the value of an assignment before its target.
TEST(MovedLocal, TargetAfterAMoveInTheValueIsAnError)
{
    const hotc::TranslateResult r = run("other[0] = std.move(other).size();");
    EXPECT_TRUE(has(r.diagnostics, kMoved)) << r.diagnostics;
    const hotc::TranslateResult ok = run("xs[0] = std.move(other).size();");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(MovedLocal, AssignmentMakesItValidAgain)
{
    const hotc::TranslateResult r = run("var a = std.move(other);\nother = a;\nvar n = other.size();");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(MovedLocal, MoveOnOneBranchReachesTheRead)
{
    const hotc::TranslateResult r = run("if (n > 0) { var a = std.move(other); }\nvar k = other.size();");
    EXPECT_TRUE(has(r.diagnostics, kMoved)) << r.diagnostics;
    const hotc::TranslateResult ok = run("if (n > 0) { var a = std.move(other); return; }\nvar k = other.size();");
    EXPECT_TRUE(ok.ok) << ok.diagnostics; // the moving path returns
}

TEST(MovedLocal, MoveInALoopReachesTheNextRound)
{
    const hotc::TranslateResult r = run("while (n < 3) {\n    var a = std.move(other);\n    n += 1;\n}");
    EXPECT_TRUE(has(r.diagnostics, "'other' is unassigned after")) << r.diagnostics;
    const hotc::TranslateResult ok = run("while (n < 3) {\n    var a = std.move(other);\n    other = a;\n}");
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}

TEST(MovedLocal, WholeNameArgumentIsAnOutAssignment)
{
    const hotc::TranslateResult r = run("var a = std.move(other);\nxs.push_back(1);\nReset();\nvar k = a.size();");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A lambda copies its captures when it is made: a read of a moved local in the body is a read at the lambda.
TEST(MovedLocal, LambdaCaptureIsARead)
{
    const hotc::TranslateResult r = run("var a = std.move(other);\nvar f = () => { var k = other.size(); };");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, kMoved)) << r.diagnostics;
    const hotc::TranslateResult ok = run("var f = () => { var k = other.size(); };\nvar a = std.move(other);\nf();");
    EXPECT_TRUE(ok.ok) << ok.diagnostics; // the capture copies before the move
}

// A name that the lambda declares again, or assigns before the read, is not the moved local.
TEST(MovedLocal, LambdaNameThatIsNotTheMovedLocal)
{
    const char* bodies[] = {
        "var f = () => { foreach (var other in this.xs) { n = other; } };",
        "var f = () => { foreach (var (other, k) in enumerate(this.xs)) { n = other + k; } };",
        "var f = (int other) => { n = other; };",
        "var f = () => { var other = this.xs; var k = other.size(); };",
        "var f = () => { other = this.xs; var k = other.size(); };",
        "var f = () => { var g = (int other) => { n = other; }; };",
    };
    for (const char* b : bodies)
    {
        const hotc::TranslateResult r = run(std::string("var a = std.move(other);\n") + b);
        EXPECT_FALSE(has(r.diagnostics, "is unassigned")) << b << "\n" << r.diagnostics;
    }
    const hotc::TranslateResult nested = run("var a = std.move(other);\nvar f = () => { var g = () => { var k = other.size(); }; };");
    EXPECT_TRUE(has(nested.diagnostics, kMoved)) << nested.diagnostics;
}

TEST(MovedLocal, FieldIsNotTracked)
{
    const hotc::TranslateResult r = run("var a = std.move(this.xs);\nvar k = xs.size();");
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// A call that can run script code which changes a module variable kills an element borrow of it.
TEST(BorrowFlow, CallThatChangesAModuleVariableIsAKill)
{
    auto script = [](const std::string& body)
    {
        return "using <vector>;\nusing <functional>;\nstd.vector<int> gList;\n"
               "void Refill() { gList.clear(); gList.push_back(1); }\nint Peek() { int n = 1; return n; }\n"
               "class P {\n    public std.vector<int> items;\n    public std.function<void()> onDone;\n"
               "    public void Grow() { gList.push_back(2); }\n    public void T() {\n"
            + body + "\n    }\n}\n";
    };
    const hotc::TranslateResult a = translate_text(script("gList.push_back(1);\nref var x = gList[0];\nRefill();\nx = 2;"));
    EXPECT_TRUE(has(a.diagnostics, "'x' is stale: 'Refill()' at line 13")) << a.diagnostics;
    const hotc::TranslateResult b = translate_text(script("gList.push_back(1);\nref var x = gList[0];\nGrow();\nx = 2;"));
    EXPECT_TRUE(has(b.diagnostics, "'x' is stale: 'Grow()' at line 13")) << b.diagnostics;
    const hotc::TranslateResult c =
        translate_text(script("items.push_back(1);\nref var x = this.items[0];\nthis.onDone();\nx = 2;"));
    EXPECT_TRUE(has(c.diagnostics, "'x' is stale: 'onDone()' at line 13")) << c.diagnostics;
    const hotc::TranslateResult d = translate_text(script("gList.push_back(1);\nref var x = gList[0];\nint k = Peek();\nx = k;"));
    EXPECT_TRUE(d.ok) << d.diagnostics; // a module function that does not change the variable
}

// An "out" borrow of a part of a temporary dangles at once. A whole temporary lives for the scope.
TEST(BorrowFlow, OutOfAPartOfATemporaryIsAnError)
{
    auto script = [](const std::string& body)
    {
        return "using <vector>;\nstd.vector<int> Make() { std.vector<int> v = [1, 2]; return v; }\n"
               "class P {\n    public void T() {\n"
            + body + "\n    }\n}\n";
    };
    for (const char* body : {"out var n = Make()[0];", "out var n = Make().front();"})
        EXPECT_TRUE(has(translate_text(script(body)).diagnostics, "'out n' borrows a part of a temporary value"))
            << body;
    const hotc::TranslateResult r = translate_text(script("out var m = Make();\nint k = m[0];"));
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// HOT: an accessor body, a "this" argument and an owner argument can change the object.
std::string stale_script(const std::string& body)
{
    return "using <vector>;\nclass Bag { public std.vector<int> v; }\nvoid Grow(Bag b) { b.v.push_back(1); }\n"
           "void Touch(P p) { p.items.push_back(1); }\nvoid Log(int k) { }\n"
           "class P {\n    public std.vector<int> items; public std.vector<int> other; public int n = 0;\n"
           "    public int Auto { get; set; }\n"
           "    public int Lazy { get { items.push_back(1); return 1; } }\n"
           "    public int Top { get { return n; } set { items.clear(); } }\n"
           "    public void T() {\n        Bag bag = new Bag();\n"
        + body + "\n    }\n}\n";
}

TEST(BorrowFlow, AccessorThisAndOwnerArgumentAreKills)
{
    const char* head = "ref var e = items[0];\n";
    for (const char* use : {"int k = Lazy;", "int k = this.Lazy;", "Top = 2;", "this.Top += 1;", "Top++;",
             "Touch(this);", "Touch((this));", "Touch((P)this);"})
    {
        const hotc::TranslateResult r = translate_text(stale_script(head + std::string(use) + "\ne = 5;"));
        EXPECT_TRUE(has(r.diagnostics, "'e' is stale")) << use << r.diagnostics;
    }
    const hotc::TranslateResult r = translate_text(stale_script("ref var e = bag.v[0];\nGrow(bag);\ne = 5;"));
    EXPECT_TRUE(has(r.diagnostics, "'e' is stale: 'Grow(bag)'")) << r.diagnostics;
}

TEST(BorrowFlow, HarmlessAccessorAndArgumentAreNotKills)
{
    const char* head = "ref var e = items[0];\n";
    for (const char* use : {"int k = Auto;", "Auto = 2;", "int k = Top;", "Log(n);", "Log(items[0]);"})
    {
        const hotc::TranslateResult r = translate_text(stale_script(head + std::string(use) + "\ne = 5;"));
        EXPECT_TRUE(r.ok) << use << r.diagnostics;
    }
}

// A local that changes and occurs again in one expression has no fixed value in C++.
TEST(EvalOrder, ChangeAndUseInOneExpressionIsAnError)
{
    auto script = [](const std::string& body)
    {
        return "using <vector>;\nvoid F(int a, int b) { }\nclass P {\n    public void T(int i, std.vector<int> l, bool "
               "c) {\n"
            + body + "\n    }\n}\n";
    };
    const std::string message = "'i' changes and is used again in one expression: put the change in its own statement";
    for (const char* body : {"int k = i++ + i;", "F(i++, i);", "l[i] += i++;", "l[i++] = i;", "i += i++;",
             "P p = new P(); p.Add(i++).Add(i++);"})
        EXPECT_TRUE(has(translate_text(script(body)).diagnostics, message)) << body;
    for (const char* body : {"int k = c ? i++ : i;", "i = i + 1;", "bool b = i++ < 3 && l[i] > 0;", "i = i++;",
             "var f = () => { int j = 0; j++; }; F(i, 1);", "F(i++, 1);"})
    {
        const hotc::TranslateResult r = translate_text(script(body));
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

TEST(Unsafe, VarPointersNeedUnsafe)
{
    TempDir dir;
    write_file(dir.path() / "n.h",
        "#pragma once\n#include <vector>\nstruct W { int v; };\ninline int* Ints() { static int a[2]; return a; }\n"
        "struct It { using iterator = int*; int a[2]; iterator begin() { return a; } iterator erase_first(int) { "
        "return a; } };\n");
    auto run = [&](const std::string& body)
    {
        return hotc::translate(temp_options(dir,
            "using \"n.h\";\nusing <vector>;\nclass P {\n    private W* Own() { return null; }\n"
            "    public void T(int* p, W* w, It it, std.vector<int> l) {\n"
                + body + "\n    }\n}\n"));
    };
    for (const char* body :
        {"var q = Ints(); int k = q[1];", "var q = Ints(); var r = q; r++;", "var q = p; int k = q[1];",
            "var q = (int*)p; int k = *(q + 1);", "var q = Own(); int k = q[1].v;", "int k = Own()[1].v;"})
    {
        const hotc::TranslateResult r = run(body);
        EXPECT_TRUE(has(r.diagnostics, "needs an 'unsafe { }' block")) << body << r.diagnostics;
    }
    for (const char* body :
        {"var q = it.begin(); q++;", "var q = it.erase_first(1); q++;", "var q = l.begin(); ++q; int k = *q;",
            "var q = p;", "unsafe { var q = Ints(); int k = q[1]; }", "var q = w; var r = (W*)q;"})
    {
        const hotc::TranslateResult r = run(body);
        EXPECT_TRUE(r.ok) << body << r.diagnostics;
    }
}

// HOT: a call that only reads a field is no change. A setter write through an own method is one.
std::string reader_script(const std::string& body)
{
    return "using <vector>;\nclass P {\n    public std.vector<int> items;\n"
           "    public int Count { get { return (int)items.size(); } }\n"
           "    public bool Any { get { return !items.empty(); } }\n"
           "    public int Last { get { return items.back() + items[items.size() - 1]; } }\n"
           "    public int Top { get { return Size(); } set { int k = Size() + value; } }\n"
           "    public int Clear { get { return 0; } set { items.clear(); } }\n"
           "    public int Size() { return (int)this.items.size(); }\n"
           "    public void Set() { Clear = 1; }\n"
           "    public void Set2() { Set(); }\n"
           "    public void Read() { int k = Count; }\n"
           "    public void T() {\n"
        + body + "\n    }\n}\n";
}

TEST(BorrowFlow, ReaderCallsInAccessorsAreNotKills)
{
    for (const char* use :
        {"int k = Count;", "bool k = Any;", "int k = Last;", "Top = 2;", "int k = Top;", "int k = Size();", "Read();"})
    {
        const hotc::TranslateResult r =
            translate_text(reader_script("ref var e = items[0];\n" + std::string(use) + "\ne = 5;"));
        EXPECT_TRUE(r.ok) << use << r.diagnostics;
    }
    const hotc::TranslateResult r =
        translate_text(reader_script("foreach (ref var e in items) { if (e < Count) e = 5; }"));
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

TEST(BorrowFlow, OwnMethodThatWritesThroughASetterIsAKill)
{
    for (const char* use : {"Set();", "Set2();", "this.Set2();"})
    {
        const hotc::TranslateResult r =
            translate_text(reader_script("ref var e = items[0];\n" + std::string(use) + "\ne = 5;"));
        EXPECT_TRUE(has(r.diagnostics, "'e' is stale")) << use << r.diagnostics;
    }
}

// HOT: a write through "front", "back" or "at" is a write of the container.
TEST(BorrowFlow, WritesThroughAnElementCallAreKills)
{
    const char* writes[] = {"grid.back().clear();", "this.grid.at(0).push_back(1);",
        "ref var b = grid.back(); b.push_back(1);", "Fill(grid.front());", "grid.front() = grid.back();"};
    auto script = [](const std::string& write, const std::string& use)
    {
        return "using <vector>;\nclass P {\n    public std.vector<std.vector<int>> grid;\n"
               "    public void Fill(ref std.vector<int> v) { v.push_back(1); }\n"
               "    public void Wb() { " + write + " }\n"
               "    public int Prop { get { return 0; } set { " + write + " } }\n"
               "    public int Last { get { return grid.back().back(); } }\n"
               "    public void T() {\n        ref var e = grid[0][0];\n" + use + "\n        e = 5;\n    }\n}\n";
    };
    for (const char* write : writes)
        for (const char* use : {"Wb();", "Prop = 1;"})
        {
            const hotc::TranslateResult r = translate_text(script(write, use));
            EXPECT_TRUE(has(r.diagnostics, "'e' is stale")) << write << use << r.diagnostics;
        }
    const hotc::TranslateResult direct = translate_text(script("", "grid.back().clear();"));
    EXPECT_TRUE(has(direct.diagnostics, "'e' is stale")) << direct.diagnostics;
    for (const char* use : {"int k = Last;", "grid.back() = grid.front();", "int k = grid.back().back();"})
    {
        const hotc::TranslateResult r = translate_text(script("", use));
        EXPECT_TRUE(r.ok) << use << r.diagnostics;
    }
}

TEST(BorrowFlow, OwnMethodThatWritesAModuleElementIsAKill)
{
    auto script = [](const std::string& body)
    {
        return "using <vector>;\nstd.vector<std.vector<int>> gGrid;\nclass P {\n    public void Ob() { " + body
            + " }\n    public void T() {\n        ref var e = gGrid[0][0];\n        Ob();\n        e = 5;\n    }\n}\n";
    };
    const hotc::TranslateResult write = translate_text(script("gGrid.back().clear();"));
    EXPECT_TRUE(has(write.diagnostics, "'e' is stale")) << write.diagnostics;
    const hotc::TranslateResult read = translate_text(script("int k = gGrid.back().back();"));
    EXPECT_TRUE(read.ok) << read.diagnostics;
}

} // namespace
