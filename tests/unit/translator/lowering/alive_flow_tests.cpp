// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the alive check of raw pointer locals and parameters (alive_flow.h). A read that an
// operation can reach that can free the object is "hot::alive(p, p__g)". The guard comes before
// the first such operation. A pointer without such a read gives the plain C++ text.
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader = "#include <memory>\n"
                      "struct Node : std::enable_shared_from_this<Node> { int v = 0; int Get(int x) { return v + x; } };\n"
                      "struct Mesh { int v = 0; Node* Find() { return nullptr; } virtual ~Mesh() {} };\n"
                      "inline Node* FindNode() { return nullptr; }\n";

// Translates one class Foo with the members "members". Foo has "Kill()", which can free objects.
hotc::TranslateResult translate(const std::string& members)
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "n.h", kHeader);
    }
    return hotc::translate(temp_options(*dir,
        "using \"n.h\";\nclass Foo {\n    public int n;\n    public int Kill() { return 0; }\n" + members + "\n}\n"));
}

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

size_t count(const std::string& text, const std::string& part)
{
    size_t n = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
        ++n;
    return n;
}

bool before(const std::string& text, const std::string& a, const std::string& b)
{
    const size_t i = text.find(a);
    return i != std::string::npos && text.find(b, i) != std::string::npos;
}

TEST(AliveFlow, ReadBeforeAnyCallIsPlain)
{
    const hotc::TranslateResult r = translate("public int A(Node* p) { return p.v + p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "AliveGuard"), 0u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive"), 0u) << r.cpp;
}

TEST(AliveFlow, ReadAfterACallIsChecked)
{
    const hotc::TranslateResult r = translate("public int A(Node* p) { int a = p.v; Kill(); return a + p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
    // The guard comes after the first read and before the call.
    EXPECT_TRUE(before(r.cpp, "a = hot::deref(p).v;", "hot::AliveGuard p__g(p);")) << r.cpp;
    EXPECT_TRUE(before(r.cpp, "hot::AliveGuard p__g(p);", "Foo__Kill(__self)")) << r.cpp;
}

TEST(AliveFlow, CallInABranchMarksTheReadAfterTheJoin)
{
    const hotc::TranslateResult r = translate("public int A(Node* p, bool c) { if (c) { Kill(); } return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
}

TEST(AliveFlow, CallInALoopMarksTheReadOfTheNextStep)
{
    const hotc::TranslateResult r = translate(
        "public int A(Node* p, int k) { int s = 0; while (s < k) { s += p.v; Kill(); } return s; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
    // One guard for the function, before the loop.
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
    EXPECT_TRUE(before(r.cpp, "hot::AliveGuard p__g(p);", "while (")) << r.cpp;
}

// Documented limit: the receiver is read before the argument "Kill()" runs. No check.
TEST(AliveFlow, KillInTheSameExpressionIsNotChecked)
{
    const hotc::TranslateResult r = translate("public int A(Node* p) { return p.Get(Kill()); }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive"), 0u) << r.cpp;
}

TEST(AliveFlow, ClassWithoutAWeakSourceHasNoGuard)
{
    const hotc::TranslateResult r = translate("public int A(Mesh* m) { Kill(); return m.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "AliveGuard"), 0u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive"), 0u) << r.cpp;
}

TEST(AliveFlow, RefParameterUsesAliveRef)
{
    const hotc::TranslateResult r = translate("public int A(ref Node r) { Kill(); return r.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard r__g(&r);"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive_ref(r, r__g)"), 1u) << r.cpp;
}

TEST(AliveFlow, AssignmentRearmsTheGuard)
{
    const hotc::TranslateResult r =
        translate("public int A(Node* p, Node* q) { Kill(); p = q; Kill(); return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::rearm(p = "), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, ", p__g)"), 2u) << r.cpp; // the re-arm and the read
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

TEST(AliveFlow, AssignmentWithoutACheckedReadIsPlain)
{
    const hotc::TranslateResult r = translate("public int A(Node* p, Node* q) { p = q; return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "AliveGuard"), 0u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "rearm"), 0u) << r.cpp;
}

TEST(AliveFlow, NewIsAKill)
{
    const hotc::TranslateResult r = translate("public int A(Node* p) { var f = new Foo(); return p.v + f.n; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

TEST(AliveFlow, FieldWriteIsAKill)
{
    const hotc::TranslateResult r = translate("public int A(Node* p) { n = 1; return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

TEST(AliveFlow, LocalGuardComesAfterTheDeclaration)
{
    const hotc::TranslateResult r = translate("public int A() { Node* p = FindNode(); Kill(); return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(before(r.cpp, "FindNode()", "hot::AliveGuard p__g(p);")) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

// shortcut: the class facts come only for a written type, so "Node*" is written once here.
TEST(AliveFlow, VarLocalOfANativePointerIsTracked)
{
    const hotc::TranslateResult r = translate("public int A(Mesh* m, Node* q) { var p = m.Find(); Kill(); return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

TEST(AliveFlow, ReturnInABranchEndsThePath)
{
    const hotc::TranslateResult r =
        translate("public int A(Node* p, bool c) { if (c) { Kill(); return 0; } return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::alive"), 0u) << r.cpp;
}

// A declaration in a "case" has no block for the guard: no check.
TEST(AliveFlow, PointerOfACaseIsNotTracked)
{
    const hotc::TranslateResult r = translate(
        "public int A(int k, Node* q) { switch (k) { case 1: Node* p = q; Kill(); return p.v; } return 0; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "p__g"), 0u) << r.cpp;
}

// A loop body runs twice in the pass: one pointer, one guard.
TEST(AliveFlow, LocalInALoopHasOneGuard)
{
    const hotc::TranslateResult r = translate(
        "public int A(int k) { int s = 0; while (s < k) { Node* p = FindNode(); s += p.Get(1); s += p.v; } return s; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

TEST(AliveFlow, LocalInANestedLoopHasOneGuard)
{
    const hotc::TranslateResult r = translate("public int A(int k) { int s = 0; int a = 0; while (a < k) { "
                                              "while (s < k) { Node* p = FindNode(); s += p.Get(1); s += p.v; } a += 1; } "
                                              "return s; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

// The kill of one step reaches the read of "q" in the next step. "p" is new in each step.
TEST(AliveFlow, KillReachesTheNextStep)
{
    const hotc::TranslateResult r =
        translate("public int A(Node* q, int k) { int s = 0; while (s < k) { Node* p = q; s += p.v; Kill(); } return s; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard q__g(q);"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(q, q__g)"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "p__g"), 0u) << r.cpp;
}

TEST(AliveFlow, AssignmentInFinallyRearms)
{
    const hotc::TranslateResult r =
        translate("public int A(Node* p, Node* o) { try { Kill(); } finally { p = o; } return p.v; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::rearm(p = "), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 1u) << r.cpp;
}

// The init of the "for" moves into a block, the guard comes before the "for".
TEST(AliveFlow, PointerOfAForInitIsChecked)
{
    const hotc::TranslateResult r = translate(
        "public int A(Node* q, int k) { int s = 0; for (Node* p = q; s < k; s += 1) { s += p.Get(1); s += p.v; } return s; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
    EXPECT_TRUE(before(r.cpp, "hot::AliveGuard p__g(p);", "for (")) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(p, p__g)"), 2u) << r.cpp; // the next step reads "p" after "Get"
}

TEST(AliveFlow, ForeachPointerIsChecked)
{
    const hotc::TranslateResult r = translate(
        "public int A(in std.vector<Node*> nodes) { int s = 0; foreach (Node* n in nodes) { s += n.Get(1); s += n.v; } return s; }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard n__g(n);"), 1u) << r.cpp;
    EXPECT_EQ(count(r.cpp, "hot::alive(n, n__g)"), 1u) << r.cpp;
}

// A lambda body has no check: a lambda cannot capture a borrowed pointer (design 06).
TEST(AliveFlow, LambdaCannotCaptureAPointer)
{
    const hotc::TranslateResult r = translate("public int A(Node* p) { var f = () => p.v; Kill(); return f(); }");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the lambda captures 'p', a borrowed pointer or reference")) << r.diagnostics;
}

// A native stub with a weak handle (Urho3D form): the weak pointer has an explicit constructor from
// "T*", so the traits make the guard weak from the raw pointer (custom_weak_ref::weak_from_raw).
TEST(AliveFlow, NativeStubWithRawWeakConstructorIsTracked)
{
    TempDir dir;
    write_file(dir.path() / "u.h",
        "template <class T> class SharedPtr { public: SharedPtr() {} explicit SharedPtr(T* p) : p_(p) {}\n"
        "    T* Get() const { return p_; } T* operator->() const { return p_; }\n"
        "    explicit operator bool() const { return p_; } private: T* p_ = nullptr; };\n"
        "template <class T> class WeakPtr { public: WeakPtr() {} explicit WeakPtr(T* p) : p_(p) {}\n"
        "    explicit WeakPtr(const SharedPtr<T>& p) : p_(p.Get()) {}\n"
        "    T* Get() const { return p_; } SharedPtr<T> Lock() const { return SharedPtr<T>(p_); }\n"
        "    private: T* p_ = nullptr; };\n"
        "class Panel { public: virtual ~Panel() {} void Send() {} };\n"
        "struct Frame { Panel* owner = nullptr; };\n");
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"u.h\";\n"
        "[native, nonnull, handle(\"SharedPtr<{T}>\"), weak_handle(\"WeakPtr<{T}>\"), raw_pointer(\"Get\")] class Panel;\n"
        "class Foo {\n"
        "    public int Kill() { return 0; }\n"
        "    public void Run(Frame f, Panel* q) { var p = f.owner; Kill(); p.Send(); }\n"
        "}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::AliveGuard p__g(p);"), 1u) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::custom_weak_ref<U, ::SharedPtr<U>, ::WeakPtr<U>>")) << r.cpp;
}

} // namespace
