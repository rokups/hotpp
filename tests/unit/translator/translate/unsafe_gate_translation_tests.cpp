// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the "unsafe" gates (design 06 "Unsafe code"). Each unsafe operation outside an
// "unsafe { }" block is an error that names the gate. The same code in the block is valid.
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace stub_translate_test;
using namespace translator_test;

namespace
{

const char* kHeader = "#include <memory>\n"
                      "struct Owned : std::enable_shared_from_this<Owned> { virtual ~Owned() {} int n = 0; };\n"
                      "struct Derived : Owned { int d = 0; };\n"
                      "struct Pt { int x = 0; };\n"
                      "union Bits { int i; float f; };\n"
                      "struct Proxy { Pt p; Pt& operator*() { return p; } Pt* operator->() { return &p; } };\n"
                      "using PtPtr = std::shared_ptr<Pt>;\n"
                      "struct Res { int r = 0; };\n"
                      "template <class T, class R = int> struct RPtr { RPtr() {} RPtr(T* q) : p(q) {} T* p = nullptr;\n"
                      "    T* operator->() const { return p; } T& operator*() const { return *p; } T* Get() const { return p; } };\n"
                      "using ResPtr = RPtr<Res, int>;\n";

const char* kStubs = "[native, handle(\"std::shared_ptr<{T}>\")] class Owned;\n"
                     "[native, handle(\"std::shared_ptr<{T}>\")] class Derived;\n"
                     "[native, handle(\"RPtr<{T}>\")] class Res;\n";

hotc::TranslateResult run(const std::string& members)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "gates.h", kHeader);
    return hotc::translate(
        temp_options(*dir, "using \"gates.h\";\n" + std::string(kStubs) + "class Foo {\n" + members + "}\n"));
}

// The body is an error with the message outside "unsafe { }", and valid inside it.
void gated(const std::string& params, const std::string& body, const std::string& message)
{
    const hotc::TranslateResult r = run("    public void F(" + params + ") { " + body + " }\n");
    EXPECT_FALSE(r.ok) << body;
    EXPECT_TRUE(has(r.diagnostics, message + " needs an 'unsafe { }' block")) << r.diagnostics;
    const hotc::TranslateResult u = run("    public void F(" + params + ") { unsafe { " + body + " } }\n");
    EXPECT_TRUE(u.ok) << body << "\n" << u.diagnostics;
}

void safe(const std::string& members)
{
    const hotc::TranslateResult r = run(members);
    EXPECT_TRUE(r.ok) << members << "\n" << r.diagnostics;
}

} // namespace

TEST(UnsafeGate, PointerArithmetic)
{
    gated("Pt* p, int n", "Pt* q = p + n;", "pointer arithmetic");
    gated("Pt* p", "p++;", "pointer arithmetic");
    gated("Pt* p", "p -= 2;", "pointer arithmetic");
    gated("Pt* p, Pt* q", "long d = p - q;", "pointer arithmetic");
    safe("    public int F(Pt* p, int n) { Pt* q = p; return q == p ? n + 1 : n - 1; }\n");
}

TEST(UnsafeGate, PointerIndex)
{
    gated("Pt* p", "int x = p[1].x;", "a pointer index");
    safe("    public int F(std.vector<Pt> v) { int[4] a; a[1] = 2; return v[0].x + a[1]; }\n");
}

TEST(UnsafeGate, PointerCast)
{
    gated("void* v", "Pt* a = (Pt*)v;", "a cast from 'void*'");
    gated("Pt* p", "Owned* b = (Owned*)p;", "a pointer cast");
    gated("int n", "Pt* c = (Pt*)n;", "a pointer cast");
    // A pointer, a handle or a smart pointer of the same or a related class stays safe.
    safe("    public Owned h;\n    public std.shared_ptr<Pt> sp;\n"
         "    public int F(Owned* o, Derived* d) {\n"
         "        Owned* a = (Owned*)o; Derived* b = (Derived*)o; Owned* c = (Owned*)d; Owned* e = (Owned*)h;\n"
         "        Pt* f = (Pt*)sp; return a.n + b.d + c.n + e.n + f.x;\n    }\n");
}

TEST(UnsafeGate, UnionField)
{
    gated("Bits b", "b.i = 1;", "a union field");
    gated("Bits* b", "float f = b.f;", "a union field");
}

TEST(UnsafeGate, OperatorStarWithoutContract)
{
    gated("Proxy px", "Pt v = *px;", "'operator*' of a type without a safety contract");
    // std::unique_ptr, std::shared_ptr and a stub handle have a contract. A pointer has a null test.
    safe("    public std.unique_ptr<Pt> up;\n    public std.shared_ptr<Pt> sp;\n    public Owned h;\n"
         "    public int F(Pt* p) { Pt a = *up; Pt b = *sp; Pt c = *p; return a.x + b.x + c.x + h.n + up.x; }\n");
    // A C++ alias of a stub handle template ("ResPtr" of "RPtr<$T>") has the contract.
    safe("    public int F(ResPtr q) { Res a = *q; return a.r; }\n");
    // A C++ alias of a shared pointer has the contract too. "auto" has no known type, as "var".
    safe("    public int F(PtPtr q, std.vector<Pt> v) { Pt a = *q; auto it = v.begin(); Pt b = *it; return a.x + b.x; }\n");
}

// A "T*" field of a counted class stays safe (decision 11): a member access through it needs no block.
TEST(UnsafeGate, PointerFieldStaysSafe)
{
    safe("    public Owned* o;\n    public ~Foo() { o = null; }\n    public int F() { return o == null ? 0 : o.n; }\n");
}

// The language server makes the range from the line and the column of the error: the start of "p + n".
TEST(UnsafeGate, ErrorHasTheLineAndColumn)
{
    const hotc::TranslateResult r = run("    public void F(Pt* p, int n) { Pt* q = p + n; }\n");
    EXPECT_TRUE(has(r.diagnostics, "t.hot:6:43: error: pointer arithmetic")) << r.diagnostics;
}

// Accessor bodies, field initializers and the lambdas in them have the gates too.
TEST(UnsafeGate, AccessorsAndInitializers)
{
    const auto error = [](const std::string& members, const std::string& message)
    {
        const hotc::TranslateResult r = run(members);
        EXPECT_TRUE(has(r.diagnostics, message + " needs an 'unsafe { }' block")) << members << "\n" << r.diagnostics;
    };
    error("    public Owned* o;\n    public ~Foo() { o = null; }\n    public Owned* P { get { return o + 1; } }\n",
        "pointer arithmetic");
    error("    public int Q { set { Pt* r = (Pt*)value; } }\n", "a pointer cast");
    error("    public std.function<int(Pt*)> f = (Pt* p) => p[1].x;\n", "a pointer index");
    safe("    public Owned* o;\n    public ~Foo() { o = null; }\n    public int P { get { unsafe { Owned* q = o + 1; } return 0; } }\n");
}
