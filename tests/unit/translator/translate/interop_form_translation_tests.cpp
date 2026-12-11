// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the interop forms of design 04: "readonly T*", the "out T" result, "unsafe { }" and the
// conversions between a borrow and a plain counted "T".
#include "hot/hotc_lib.h"
#include "parser/migrate_marks.h" // MIGRATION-TEMP: remove after migration (the old form "const T*")
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

const char* kHeader = "#include <memory>\n"
                      "struct Owned : std::enable_shared_from_this<Owned> { virtual ~Owned() {} int n = 0; };\n"
                      "struct Rc { void AddRef(); void Release(); virtual ~Rc() {} int n = 0; };\n"
                      "struct Pt { int x = 0; };\n";

const char* kStubs = "[native, handle(\"std::shared_ptr<{T}>\")] class Owned;\n"
                     "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Rc;\n";

hotc::TranslateResult run(const std::string& members)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "s.h", kHeader);
    return hotc::translate(temp_options(*dir, "using \"s.h\";\n" + std::string(kStubs) + "class Foo {\n" + members + "}\n"));
}

} // namespace

// "readonly T*" gives the same C++ as the old spelling "const T*".
TEST(InteropForms, ReadonlyPtrIsConstPointer)
{
    const hotc::TranslateResult r = run("    public void N(readonly Pt* p) { readonly Pt* q = p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "void N(const Pt* p);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const Pt* const q = p;")) << r.cpp;
    const hotc::TranslateResult a = run("    public void N(readonly Pt* p) { }\n");
    hotc::OldInteropFormsAllowedScope old; // MIGRATION-TEMP: remove after migration (rule "const_ptr")
    const hotc::TranslateResult b = run("    public void N(const Pt* p) { }\n");
    ASSERT_TRUE(a.ok && b.ok) << a.diagnostics << b.diagnostics;
    EXPECT_EQ(a.cpp, b.cpp);
}

// "out T" as a result is the readonly borrow "const T&", beside "ref T" ("T&").
TEST(InteropForms, OutReturnIsConstReference)
{
    const hotc::TranslateResult r =
        run("    public Pt pt;\n    public out Pt P() => this.pt;\n    public ref Pt R() => this.pt;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const Pt& P();")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Pt& R();")) << r.cpp;
    // The rules of a "ref" return apply: a class type is an error.
    const hotc::TranslateResult c = run("    public Owned o;\n    public out Owned P() => this.o;\n");
    EXPECT_FALSE(c.ok);
    EXPECT_TRUE(has(c.diagnostics, "'out Owned' return is not allowed")) << c.diagnostics;
}

// "unsafe { ... }" emits a plain C++ block.
TEST(InteropForms, UnsafeBlockIsAPlainBlock)
{
    const hotc::TranslateResult r = run("    public void Q() { unsafe { int a = 1; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "{ HOT_TRACE_LINE(); const int32_t a = 1; }")) << r.cpp;
}

// A "T*" to a plain counted "T" takes a count through the weak source (a dead object gives null at
// run time). An intrusive class takes the count in the object, so it needs no weak source.
TEST(BorrowToOwner, PointerToPlainUsesTheWeakSource)
{
    const hotc::TranslateResult r = run("    public void A(Owned* p) { Owned s = p; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "s = hot::handle_from_raw<std::shared_ptr<Owned>>(p);")) << r.cpp;
    const hotc::TranslateResult c = run("    public void C(Rc* p) { Rc s = p; }\n");
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_TRUE(has(c.cpp, "s = hot::handle_from_raw<")) << c.cpp;
}

// A "Value<T>" of a native counted class is a value object: it cannot become a plain "T".
TEST(BorrowToOwner, ValueSourceOfANativeCountedClassIsAnError)
{
    const hotc::TranslateResult r = run("    public void M() { Value<Owned> v; Owned s = v; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "a value object has no owner")) << r.diagnostics;
    EXPECT_FALSE(has(r.diagnostics, "hot::Value<")) << r.diagnostics;
}

// A plain "T" to a "T*" local or a "T*" parameter of a script method is implicit.
TEST(BorrowToOwner, PlainToPointerOfAScriptCall)
{
    const hotc::TranslateResult r =
        run("    public void E(Owned s) { Owned* p = s; J(s); }\n    public void J(Owned* r) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Owned* const p = hot::as_ptr(s);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Foo__J(__self, hot::as_ptr(s));")) << r.cpp;
}
