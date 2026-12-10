// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the module attribute [implicit_base("Class")] (HOT-159): a script class with no C++
// base translates as a class with the explicit base "Class".
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

using namespace translator_test;

namespace
{

const char* kHeader = "#include <memory>\n"
                      "struct Counted { void AddRef(); void Release(); virtual ~Counted(); };\n"
                      "struct Shared { virtual ~Shared(); };\n"
                      "class Widget { public: virtual ~Widget() {} virtual void Update(float dt) {} };\n";

const std::string kStubs = "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Counted;\n"
                           "[native, handle(\"std::shared_ptr<{T}>\")] class Shared;\n";

const std::string kCounted = "hot::Intrusive<Foo, &Counted::AddRef, &Counted::Release>";

// Translates "script" next to the header. "preludes" are the prelude texts. "files" are more
// scripts in the directory, for an import.
hotc::TranslateResult run(const std::string& script, const std::vector<std::string>& preludes = {},
    const std::vector<std::pair<std::string, std::string>>& files = {})
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "w.h", kHeader);
    }
    for (const auto& [name, text] : files)
        write_file(dir->path() / name, text);
    hotc::TranslateOptions o = temp_options(*dir, script);
    o.std_version = "c++20"; // the coroutine method
    for (size_t i = 0; i < preludes.size(); ++i)
        o.preludes.push_back({"p" + std::to_string(i) + ".prelude", preludes[i]});
    return hotc::translate(o);
}

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// The members use the class as a handle in each place: a field, "new", "this" as a handle, a
// lambda that captures "this", a weak field, a script interface and a coroutine.
const std::string kBody = "interface IFoo {\n    int Get();\n}\n"
                          "class Foo{BASE} {\n"
                          "    public Foo other;\n"
                          "    public {WEAK}<Foo> seen;\n"
                          "    public IFoo keep;\n"
                          "    public override int Get() { return 1; }\n"
                          "    public void Make() {\n"
                          "        other = new Foo();\n"
                          "        Foo me = this;\n"
                          "        seen = me;\n"
                          "        keep = this;\n"
                          "        var f = () => { return this.other; };\n"
                          "        other = f();\n"
                          "    }\n"
                          "    public async int Wait() { return 1; }\n"
                          "}\n";

// "weak" is "Weak", or "Foo" for an intrusive handle without a weak handle.
std::string body(const std::string& base, const std::string& weak = "Weak")
{
    std::string b = kBody;
    b.replace(b.find("{BASE}"), 6, base);
    b.replace(b.find("{WEAK}<Foo>"), 11, weak == "Weak" ? "Weak<Foo>" : weak);
    return b;
}

} // namespace

// The implicit base gives the same C++ as the explicit base. The attribute is on the line of the
// import, so the line numbers do not change.
TEST(ImplicitBaseTranslation, SameOutputAsTheExplicitBase)
{
    const hotc::TranslateResult imp = run("using \"w.h\"; [implicit_base(\"Counted\")];\n" + kStubs + body(" : IFoo", "Foo"));
    const hotc::TranslateResult exp = run("using \"w.h\";\n" + kStubs + body(" : Counted, IFoo", "Foo"));
    ASSERT_TRUE(exp.ok) << exp.diagnostics;
    ASSERT_TRUE(imp.ok) << imp.diagnostics;
    EXPECT_TRUE(has(imp.cpp, "    " + kCounted + " other;\n")) << imp.cpp;
    EXPECT_EQ(imp.cpp, exp.cpp);
    // A shared_ptr handle also has the weak field.
    const hotc::TranslateResult simp = run("using \"w.h\"; [implicit_base(\"Shared\")];\n" + kStubs + body(" : IFoo"));
    const hotc::TranslateResult sexp = run("using \"w.h\";\n" + kStubs + body(" : Shared, IFoo"));
    ASSERT_TRUE(sexp.ok) << sexp.diagnostics;
    ASSERT_TRUE(simp.ok) << simp.diagnostics;
    EXPECT_TRUE(has(simp.cpp, "std::weak_ptr<Foo> seen;")) << simp.cpp;
    EXPECT_EQ(simp.cpp, sexp.cpp);
}

// A struct and a class with a C++ base keep their form. The class of an import uses the value of
// its own file.
TEST(ImplicitBaseTranslation, OnlyRootClassesWithoutABase)
{
    const hotc::TranslateResult r = run("using \"w.h\";\n[implicit_base(\"Counted\")];\n" + kStubs
        + "struct P { public int x; }\n"
          "class W : Widget { }\n"
          "class Foo { }\n"
          "class Kid : Foo { }\n"
          "class User : Widget {\n    public P p;\n    public Foo f;\n    public Kid k;\n    public W w;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    P p;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    " + kCounted + " f;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::Intrusive<Kid, &Counted::AddRef, &Counted::Release> k;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<W> w;")) << r.cpp;
}

// Without the attribute a class with no base is a plain object, as before.
TEST(ImplicitBaseTranslation, NoAttributeNoChange)
{
    const hotc::TranslateResult r = run("using \"w.h\";\n" + kStubs + "class Foo { }\nclass User : Widget {\n    public Foo f;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Foo> f;")) << r.cpp;
}

// A prelude gives the default. The script overrides it.
TEST(ImplicitBaseTranslation, PreludeDefaultAndScriptOverride)
{
    const std::string script = "using \"w.h\";\nclass Foo { }\nclass User : Widget {\n    public Foo f;\n}\n";
    const hotc::TranslateResult pre = run(script, {kStubs + "[implicit_base(\"Counted\")];\n"});
    ASSERT_TRUE(pre.ok) << pre.diagnostics;
    EXPECT_TRUE(has(pre.cpp, "    " + kCounted + " f;\n")) << pre.cpp;
    const hotc::TranslateResult over = run("[implicit_base(\"Shared\")];\n" + script, {kStubs + "[implicit_base(\"Counted\")];\n"});
    ASSERT_TRUE(over.ok) << over.diagnostics;
    EXPECT_TRUE(has(over.cpp, "std::shared_ptr<Foo> f;")) << over.cpp;
    EXPECT_TRUE(has(over.cpp, "Shared")) << over.cpp;
}

// An imported script uses its own value: its class keeps the base of its file.
TEST(ImplicitBaseTranslation, ImportUsesItsOwnValue)
{
    const std::string lib = "using \"w.h\";\n[implicit_base(\"Shared\")];\n" + kStubs + "class Lib { }\n";
    const hotc::TranslateResult r = run("using \"w.h\";\nusing \"ib_lib.hot\";\n[implicit_base(\"Counted\")];\n" + kStubs
            + "class Foo { }\nclass User : Widget {\n    public Foo f;\n    public Lib l;\n}\n",
        {}, {{"ib_lib.hot", lib}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    " + kCounted + " f;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Lib> l;")) << r.cpp;
}

TEST(ImplicitBaseTranslation, NameWithoutAStubIsAnError)
{
    const hotc::TranslateResult r = run("using \"w.h\";\n[implicit_base(\"Widget\")];\nclass Foo { }\n");
    ASSERT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'implicit_base': the class 'Widget' has no native stub")) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, ":2:")) << r.diagnostics;
}

TEST(ImplicitBaseTranslation, BaseNotInTheHeadersNamesTheAttribute)
{
    const hotc::TranslateResult r
        = run("using \"w.h\";\n[native, handle(\"{T}*\")] class Missing;\n[implicit_base(\"Missing\")];\nclass Foo { }\n");
    ASSERT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "(from the attribute 'implicit_base'): import its header")) << r.diagnostics;
}

// Two native bases with different handle rules: the class cannot have one handle.
TEST(ImplicitBaseTranslation, TwoHandleRulesAreAnError)
{
    const hotc::TranslateResult r = run("using \"w.h\";\n[implicit_base(\"Counted\")];\n" + kStubs
        + "class Foo : Counted, Shared { }\n");
    ASSERT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "the bases 'Counted' and 'Shared' of the class 'Foo' have different handle rules"))
        << r.diagnostics;
}

// A header that the prelude lists with "using" reaches each script that gets the prelude: a script
// and its import with no header of their own get the implicit base.
TEST(ImplicitBaseTranslation, PreludeHeaderReachesTheScripts)
{
    const std::string prelude = "using \"w.h\";\n[implicit_base(\"Counted\")];\n" + kStubs;
    const hotc::TranslateResult r = run("using \"pb_lib.hot\";\nclass Foo {\n    public Bar b = new Bar();\n}\n", {prelude},
        {{"pb_lib.hot", "class Bar {\n    public int n;\n}\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "#include \"w.h\"")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::Intrusive<Bar, &Counted::AddRef, &Counted::Release> b")) << r.cpp;
}
