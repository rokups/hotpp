// MIGRATION-TEMP: remove after migration (tests of the rules "const_ptr", "counted_ptr_type" and "override_sig")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rules of the C++ interop forms (design 04). Each test checks the new text, a
// second run that changes nothing, and the same C++ before and after (not for "override_sig").
#include "migrate.h"
#include "parser/migrate_marks.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

// "Node" is counted with the templates SharedPtr and WeakPtr. "Weapon" has a std::shared_ptr handle.
// "Item" has no count.
const char* kHeader =
    "#include <memory>\n"
    "template <class T> class SharedPtr { public: SharedPtr() {} SharedPtr(T* p) : p_(p) {} T* operator->() const { return p_; }\n"
    "    T* Get() const { return p_; } private: T* p_ = nullptr; };\n"
    "template <class T> class WeakPtr { public: WeakPtr() {} WeakPtr(T* p) : p_(p) {} T* Get() const { return p_; }\n"
    "    private: T* p_ = nullptr; };\n"
    "class Node { public: virtual ~Node() {} int id = 0; };\n"
    "struct Item { int n = 0; };\n"
    "template <class T> int Size() { return sizeof(T); }\n"
    "inline Node* FindNode() { return nullptr; }\n"
    "inline SharedPtr<Node> MakeNode() { return SharedPtr<Node>(); }\n"
    "struct Weapon : std::enable_shared_from_this<Weapon> { int dmg = 0; };\n"
    "class Widget {\n"
    "public:\n"
    "    virtual ~Widget() {}\n"
    "    virtual void Visit(Node* n) {}\n"
    "    virtual void Take(SharedPtr<Node> n) {}\n"
    "    virtual void HitP(Weapon* w) {}\n"
    "    virtual void HitR(const Weapon& w) {}\n"
    "    virtual void HitS(std::shared_ptr<Weapon> w) {}\n"
    "    virtual std::shared_ptr<Weapon> Spawn() { return nullptr; }\n"
    "};\n";

const char* kStubs = "[native, handle(\"SharedPtr<{T}>\"), weak_handle(\"WeakPtr<{T}>\")] class Node;\n"
                     "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n";

hotc::TranslateOptions options(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "n.h", kHeader);
    return temp_options(*dir, "using \"n.h\";\n" + std::string(kStubs) + body);
}

std::string cpp_of(const hotc::TranslateOptions& o, const std::string& text)
{
    hotc::TranslateOptions c = o;
    c.script_text = text;
    const hotc::TranslateResult r = hotc::translate(c);
    EXPECT_TRUE(r.ok) << r.diagnostics << "\n" << text;
    return r.cpp;
}

struct Migrated
{
    std::string text;
    std::vector<hotc::MigrateFinding> findings;
};

// Migrates the body. A second run must change nothing. "same_cpp": the old and the new text give the same C++.
Migrated migrated(const std::string& body, bool same_cpp = true)
{
    const hotc::TranslateOptions o = options(body);
    const hotc::MigrateResult r = hotc::migrate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    hotc::TranslateOptions again = o;
    again.script_text = r.text;
    const hotc::MigrateResult second = hotc::migrate(again);
    EXPECT_EQ(second.text, r.text);
    const std::string after = cpp_of(o, r.text);
    if (same_cpp)
    {
        hotc::OldInteropFormsAllowedScope old; // the old text is an error now
        EXPECT_EQ(cpp_of(o, o.script_text), after);
    }
    return {r.text.substr(options("").script_text.size()), r.findings};
}

} // namespace

// A leading "const" of a member or a local is a modifier, not a part of the type: the old text cannot
// have "const T*" there.
// A field, a result and a container element cannot hold "const T*" of a class with no count. A
// leading "const" of a local is a modifier.
TEST(MigrateConstPtr, ParameterTemplateArgumentAndCast)
{
    // The expression grammar does not read "(readonly T*)x" yet: the cast stays.
    EXPECT_EQ(migrated("class H {\n    public int G(const Item* p) { var c = (const Item*)p; return Size<const Item*>(); }\n}\n").text,
        "class H {\n    public int G(readonly Item* p) { var c = (const Item*)p; return Size<readonly Item*>(); }\n}\n");
}

TEST(MigrateConstPtr, ReadonlyAndPlainPointerStay)
{
    const std::string s = "class H {\n    public void F(readonly Item* p, Item* q) { readonly Item* l = p; }\n}\n";
    EXPECT_EQ(migrated(s).text, s);
}

// Each top-level place: a field, a result, a parameter, a local, a cast and the type of "foreach".
TEST(MigrateCountedPtrType, TopLevelPositions)
{
    const Migrated m = migrated("class H {\n    public SharedPtr<Node> a;\n    public WeakPtr<Node> w;\n    public std.vector<Node> all;\n"
                                "    public SharedPtr<Node> G(SharedPtr<Node> p, WeakPtr<Node> q) {\n"
                                "        SharedPtr<Node> l = p; WeakPtr<Node> k = q; l = (SharedPtr<Node>)p;\n"
                                "        foreach (SharedPtr<Node> n in all) { l = n; }\n        return l;\n    }\n}\n");
    EXPECT_EQ(m.text,
        "class H {\n    public Node a;\n    public Weak<Node> w;\n    public std.vector<Node> all;\n"
        "    public Node G(Node p, Weak<Node> q) {\n"
        "        Node l = p; Weak<Node> k = q; l = (Node)p;\n"
        "        foreach (Node n in all) { l = n; }\n        return l;\n    }\n}\n");
    EXPECT_TRUE(m.findings.empty());
}

// A template argument, a mode, a constructor, a class with no count and a "WeakPtr<T>" result (no
// place of "Weak<T>") stay.
TEST(MigrateCountedPtrType, SkipsArgumentsModesConstructorsAndUncounted)
{
    const std::string s = "class H {\n    public std.vector<SharedPtr<Node>> v;\n    public SharedPtr<Item> i;\n"
                          "    public WeakPtr<Node> G(in SharedPtr<Node> p, ref SharedPtr<Node> r, Node* n) {\n"
                          "        Node m = SharedPtr<Node>(n);\n        return WeakPtr<Node>(n);\n    }\n}\n";
    EXPECT_EQ(migrated(s).text, s);
}

// Decision 4: "SharedPtr<T>" and "T" are the same type. A raw pointer, a native result and a weak
// place give the same C++ for the two spellings.
TEST(MigrateCountedPtrType, SameCppForBothSpellings)
{
    const auto body = [](const std::string& s, const std::string& w)
    {
        return "class H {\n    public " + s + " a;\n    public " + w + " b;\n    public void F(Node* raw) {\n"
            + "        a = raw; a = FindNode(); a = MakeNode(); b = raw; " + s + " l = FindNode(); b = l;\n    }\n}\n";
    };
    const hotc::TranslateOptions o = options("");
    EXPECT_EQ(cpp_of(o, o.script_text + body("SharedPtr<Node>", "WeakPtr<Node>")), cpp_of(o, o.script_text + body("Node", "Weak<Node>")));
}

TEST(MigrateOverrideSig, CarrierParameterGetsTheNativeForm)
{
    const Migrated m = migrated("class Foo : Widget {\n    public override void HitP(Weapon w) { }\n"
                                "    public override void HitR(Weapon w) { }\n    public override void HitS(Weapon w) { }\n"
                                "    public override void Visit(Node* n) { }\n    public override Weapon Spawn() { return null; }\n}\n",
        false);
    EXPECT_EQ(m.text, "class Foo : Widget {\n    public override void HitP(Weapon* w) { }\n"
                      "    public override void HitR(Weapon w) { }\n    public override void HitS(Weapon w) { }\n"
                      "    public override void Visit(Node* n) { }\n    public override Weapon Spawn() { return null; }\n}\n");
    // "in Weapon" is not yet the form of "const Weapon&": a person writes it later.
    ASSERT_EQ(m.findings.size(), 1u);
    EXPECT_EQ(m.findings[0].message, "the parameter 'w' of the override 'HitR' has the native form 'in Weapon': write it");
}

// The form of a finding is a form that the virtual matcher accepts: "in Weapon" overrides "const Weapon&".
TEST(MigrateOverrideSig, FindingFormMatchesTheVirtual)
{
    const Migrated m = migrated("class Foo : Widget {\n    public override void HitR(Weapon w) { }\n}\n", false);
    ASSERT_EQ(m.findings.size(), 1u);
    const std::string fixed = "class Foo : Widget {\n    public override void HitR(in Weapon w) { int d = w.dmg; }\n}\n";
    const hotc::TranslateOptions o = options(fixed);
    const std::string cpp = cpp_of(o, o.script_text);
    EXPECT_NE(cpp.find("void HitR(const Weapon& a0) override"), std::string::npos) << cpp;
    EXPECT_TRUE(migrated(fixed).findings.empty());
}

TEST(MigrateInterop, RulesTogether)
{
    EXPECT_EQ(migrated("class Foo : Widget {\n    public void F(const Item* a) { }\n    public SharedPtr<Node> b;\n"
                       "    public override void Take(SharedPtr<Node> n) { b = n; }\n    public override void Visit(Node* n) { }\n}\n")
                  .text,
        "class Foo : Widget {\n    public void F(readonly Item* a) { }\n    public Node b;\n"
        "    public override void Take(Node n) { b = n; }\n    public override void Visit(Node* n) { }\n}\n");
}

// Step 5: the old forms are errors outside "hotc --migrate". The error names the rule and the form to write.
hotc::AnalyzeError first_error(const std::string& body, size_t& at)
{
    const hotc::TranslateOptions o = options(body);
    at = o.script_text.size() - body.size();
    const hotc::AnalyzeResult r = hotc::analyze(o.script_text, o);
    EXPECT_FALSE(r.errors.empty()) << body << r.diagnostics;
    return r.errors.empty() ? hotc::AnalyzeError{} : r.errors[0];
}

TEST(MigrateConstPtr, OldFormIsAnError)
{
    const std::string body = "class H {\n    public int G(const Item* p) { return 0; }\n}\n";
    size_t at = 0;
    const hotc::AnalyzeError e = first_error(body, at);
    EXPECT_EQ(e.message, "write 'readonly T*' for 'const T*' (rule 'const_ptr'): run hotc --migrate");
    EXPECT_EQ(e.offset, at + body.find("const"));
    hotc::OldInteropFormsAllowedScope old;
    EXPECT_TRUE(hotc::translate(options(body)).ok);
}

TEST(MigrateOverrideSig, OldFormIsAnError)
{
    // A translation error goes to the diagnostics of analyze(). The column is the start of the parameter type.
    const std::string body = "class Foo : Widget {\n    public override void HitP(Weapon w) { }\n}\n";
    const hotc::TranslateOptions o = options(body);
    EXPECT_NE(hotc::analyze(o.script_text, o).diagnostics.find(
                  ":5:31: error: the parameter 'w' of the override 'HitP' must have the native form: write 'Weapon* w' (rule 'override_sig')"),
        std::string::npos);
    // "in Weapon" is not yet the C++ type "const Weapon&": the relaxed match stays valid for it.
    const hotc::TranslateResult r = hotc::translate(options("class Foo : Widget {\n    public override void HitR(Weapon w) { }\n}\n"));
    EXPECT_TRUE(r.ok) << r.diagnostics;
    hotc::OldInteropFormsAllowedScope old;
    EXPECT_TRUE(hotc::translate(o).ok);
}

TEST(MigrateOverrideSig, NativeFormAndCountedPointerStayValid)
{
    // Decision 4: "SharedPtr<Node>" is the same type as "Node".
    const hotc::TranslateResult r = hotc::translate(options("class Foo : Widget {\n    public override void HitP(Weapon* w) { }\n"
                                                            "    public override void Take(SharedPtr<Node> n) { }\n"
                                                            "    public override void Visit(Node* n) { }\n}\n"));
    EXPECT_TRUE(r.ok) << r.diagnostics;
}
