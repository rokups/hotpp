// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with a handle stub on a base class: intrusive and shared handles.
#include "parser/migrate_marks.h"
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using namespace stub_translate_test;

TEST(InheritedHandleTranslation, IntrusiveField)
{
    const hotc::TranslateResult r = hier_translate(kIntrusiveStub, "    public Item item;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    " + kIntr + " item;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "using T = " + kIntr + "; new (f) T();")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "typeid(hot::typekey_t<" + kIntr + ">).name()")) << r.cpp;
}

TEST(InheritedHandleTranslation, OwnerIsTheStubClass)
{
    const hotc::TranslateResult r = hier_translate(kIntrusiveStub, "    public Gadget g = new Gadget();\n    public eng.Thing t = new eng.Thing();\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    hot::Intrusive<Gadget, &Object::AddRef, &Object::Release> g;\n")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "    hot::Intrusive<eng::Thing, &Object::AddRef, &Object::Release> t;\n")) << r.cpp;
}

TEST(InheritedHandleTranslation, ParamReturnLocalAndNew)
{
    const hotc::TranslateResult r = hier_translate(kIntrusiveStub,
        "    public Item item;\n"
        "    public void Put(Item i) { this.item = i; }\n"
        "    public Item Get() { Item x = this.item; return x; }\n"
        "    public void Make() { this.item = new Item(3); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const " + kIntr + "& i")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "static " + kIntr + " Foo__Get(Foo_Shell* __self);")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, kIntr + " x = __st->item;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "__st->item = " + kIntr + "(new Item(3));")) << r.cpp;
}

TEST(InheritedHandleTranslation, SharedPtrBase)
{
    const hotc::TranslateResult r = hier_translate(kSharedStub, "    public Item item;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    std::shared_ptr<Item> item;\n")) << r.cpp;
}

TEST(InheritedHandleTranslation, ExactStubWins)
{
    const std::string stubs = std::string(kIntrusiveStub) + "[native, handle(\"std::shared_ptr<{T}>\")] class Item;\n";
    const hotc::TranslateResult r = hier_translate(stubs, "    public Item item;\n    public Gadget g = new Gadget();\n    public Object o = new Object();\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    std::shared_ptr<Item> item;\n")) << r.cpp;
    // Gadget has no stub: the nearest base with a stub is Item.
    EXPECT_TRUE(has(r.cpp, "    std::shared_ptr<Gadget> g;\n")) << r.cpp;
}

TEST(InheritedHandleTranslation, ValueBaseIsNotInherited)
{
    const hotc::TranslateResult r = hier_translate("[native, value] class Flat;\n", "    public FlatKid kid;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "    FlatKid kid;\n")) << r.cpp;
}

TEST(InheritedHandleTranslation, PreludeGivesTheSameOutput)
{
    const std::string members = "    public Item item;\n    public eng.Thing t = new eng.Thing();\n    public void Put(Item i) { this.item = i; }\n";
    const hotc::TranslateResult a = hier_translate(kIntrusiveStub, members);
    const hotc::TranslateResult b = hier_translate(kIntrusiveStub, members, true);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_TRUE(has(b.cpp, "    " + kIntr + " item;\n")) << b.cpp;
    EXPECT_TRUE(has(b.cpp, "hot::Intrusive<eng::Thing, &Object::AddRef, &Object::Release> t;")) << b.cpp;
    EXPECT_TRUE(has(b.cpp, "const " + kIntr + "& i")) << b.cpp;
}

// A plain native class with a handle from its base ("Item : Object") is the handle "Item": in a
// field, a parameter, a local, a lambda parameter, a lambda local, a template argument and a
// function type. "ref Item" names the object, as in the old language.
TEST(InheritedHandleTranslation, PlainNativeClassFromTheBaseIsTheHandle)
{
    const hotc::OldHandleFormsAllowedScope old_forms; // MIGRATION-TEMP: remove after migration
    const auto members = [](const std::string& m)
    {
        return "    public " + m + "Item a = null;\n    public std.vector<" + m + "Item> v;\n    public std.function<" + m
            + "Item(int)> f;\n    public std.shared_ptr<Item> s;\n    public void F(" + m + "Item p, ref Item r) {\n"
            "        " + m + "Item l = p;\n        var g = (" + m + "Item q) => { " + m + "Item k = q; return k != null; };\n"
            "        if (l != null && g(l)) { v.push_back(l); }\n    }\n";
    };
    const hotc::TranslateResult a = hier_translate(kSharedStub, members("$"));
    const hotc::TranslateResult b = hier_translate(kSharedStub, members(""));
    ASSERT_TRUE(a.ok) << a.diagnostics;
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_EQ(a.cpp, b.cpp);
}

// A type callee ("std.vector<Item>()", "new std.vector<Item>()") flips a native counted class as the
// declaration does: a direct stub class and a class with the handle of its base. A native function
// template ("Make<Item>") keeps the class.
TEST(InheritedHandleTranslation, TypeCalleeFlipsTheNativeClass)
{
    const hotc::TranslateResult r = hier_translate(kSharedStub,
        "    public std.vector<Item> v = std.vector<Item>();\n    public std.vector<Object> o = std.vector<Object>();\n"
        "    public Holder<Item> h = Holder<Item>();\n"
        "    public void F() { var w = new std.vector<Item>(); var x = new Holder<Item>(); Item* p = Make<Item>(1); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::shared_ptr<Item>> v;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::shared_ptr<Item>>()")) << r.cpp;
    EXPECT_EQ(r.cpp.find("std::vector<Item>"), std::string::npos) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<std::shared_ptr<Object>>()")) << r.cpp;
    EXPECT_EQ(r.cpp.find("std::vector<Object>"), std::string::npos) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Holder<std::shared_ptr<Item>> h;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "T(Holder<std::shared_ptr<Item>>())")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "x = Holder<std::shared_ptr<Item>>()")) << r.cpp;
    EXPECT_EQ(r.cpp.find("Holder<Item>"), std::string::npos) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Make<Item>(1)")) << r.cpp;
}
