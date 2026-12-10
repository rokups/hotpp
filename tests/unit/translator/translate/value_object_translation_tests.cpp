// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-159: "Value<C>" of a script class with a native base is the object by value. A local is
// hot::InlineValue<C_Shell>, a field is hot::CellValue<C_Shell> (inline_value.h).
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader = "#include <memory>\n"
                      "struct Counted { void AddRef(); void Release(); virtual ~Counted(); };\n"
                      "class Widget { public: virtual ~Widget() {} virtual void Update(float dt) {} };\n"
                      "struct RB { void AddRef(); void ReleaseRef(); virtual ~RB(); };\n"
                      "template <class T> struct RefP { RefP(T* p = nullptr); T* Get() const; T* operator->() const; };\n"
                      "template <class T> struct WeakP { T* Get() const; T* operator->() const; };\n";

const std::string kHead = "using \"w.h\";\n"
                          "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Counted;\n"
                          "class Pet : Counted {\n    public int v;\n    public void Bump() { v = v + 1; }\n}\n"
                          "class Toy : Counted {\n    public int n;\n    public Toy(int n0) { n = n0; }\n}\n"
                          "class Kid : Pet { }\n";

hotc::TranslateResult run(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "w.h", kHeader);
    }
    return hotc::translate(temp_options(*dir, kHead + body));
}

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

} // namespace

TEST(ValueObjectTranslation, LocalFieldAndContainer)
{
    const hotc::TranslateResult r = run("class User : Widget {\n"
                                        "    public Value<Pet> pet;\n"
                                        "    public Value<Toy> toy = new Toy(4);\n"
                                        "    public std.vector<Value<Pet>> many;\n"
                                        "    public std.vector<Pet> handles;\n"
                                        "    public void F() {\n"
                                        "        Value<Pet> a;\n"
                                        "        Value<Toy> b = new Toy(2);\n"
                                        "        Value<Toy> c = new Toy(3);\n"
                                        "        a.Bump();\n"
                                        "        int s = a.v + b.n + c.n + toy.n + pet.v;\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"hot::CellValue<Pet_Shell> pet;", "hot::CellValue<Toy_Shell> toy;",
             "std::vector<hot::InlineValue<Pet_Shell>> many;",
             "std::vector<hot::Intrusive<Pet, &Counted::AddRef, &Counted::Release>> handles;",
             "hot::InlineValue<Pet_Shell> a = hot::InlineValue<Pet_Shell>();", "hot::InlineValue<Toy_Shell> b = hot::InlineValue<Toy_Shell>(Toy__value(2));",
             "hot::InlineValue<Toy_Shell> c = hot::InlineValue<Toy_Shell>(Toy__value(3));",
             "hot::CellValue<Toy_Shell>(Toy__value(4))", "Toy__build_value(void* __mem, ", "hot::construct_value<Toy_Shell>(",
             "__self->~Toy_Shell();", "template <> struct hot::value_default<Pet_Shell>"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    // Toy has no constructor without arguments: no default.
    EXPECT_FALSE(has(r.cpp, "hot::value_default<Toy_Shell>")) << r.cpp;
}

// "in Value<C>" takes the object: a value object or a counted pointer. A plain "in C" and "ref C" are
// references to a counted pointer, so a value object cannot go there.
TEST(ValueObjectTranslation, InParameterTakesTheObject)
{
    const hotc::TranslateResult r = run("class User : Widget {\n"
                                        "    public Value<Pet> pet;\n"
                                        "    public Pet handle = new Pet();\n"
                                        "    public int I(in Value<Pet> p) { return p.v; }\n"
                                        "    public void F() {\n"
                                        "        Value<Pet> a;\n"
                                        "        int s = I(a) + I(pet) + I(handle);\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"Pet_Shell& p", "User__I(__self, *hot::shell_of<Pet_Shell>(a, \"Pet\"))"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
}

TEST(ValueObjectTranslation, Errors)
{
    const struct
    {
        const char* body;
        const char* msg;
    } cases[] = {
        {"class U : Widget { public Value<Pet> M() { Value<Pet> a; return a; } }\n", "cannot be a result"},
        {"class U : Widget { public void M(Value<Pet> p) { } }\n", "cannot be a parameter by value"},
        {"class U : Widget { public Value<Pet>[3] arr; }\n", "cannot be a field"},
        {"class U : Widget { public void M() { Value<Pet> a; Value<Pet> b = a; } }\n", "a value object cannot be copied"},
        {"class U : Widget { public void M() { Value<Pet> a = new Kid(); } }\n", "holds exactly a 'Pet'"},
        {"class U : Widget { public Pet Make() { return new Pet(); }\n public void M() { Value<Pet> a = Make(); } }\n",
            "must be 'new Pet(...)'"},
        {"class U : Widget { public void M() { Value<Pet> a; Pet b = a; } }\n", "a value object has no owner"},
        {"class U : Widget { public void R(ref Pet p) { }\n public void M() { Value<Pet> a; R(a); } }\n", "a value object has no owner"},
        {"class U : Widget { public void M() { Value<Pet> a; Pet? b = a; } }\n", "a value object has no owner"},
        {"class U : Widget { public void M() { Value<Pet> a; Weak<Pet> b = a; } }\n", "a value object has no owner"},
        {"class U : Widget { public void M() { Value<Pet> a; a = new Pet(); } }\n", "cannot get a new object by '='"},
        {"interface IPet { int Get(); }\nclass U : Widget { public void M() { Value<IPet> a; } }\n",
            "Value<C> needs a script class"},
    };
    for (const auto& c : cases)
    {
        const hotc::TranslateResult r = run(c.body);
        EXPECT_FALSE(r.ok) << c.body;
        EXPECT_TRUE(has(r.diagnostics, c.msg)) << c.body << "\n" << c.msg << "\n" << r.diagnostics;
    }
}

// A pin holds a counted pointer: a value object member in the place is no pin target (HOT-159).
TEST(ValueObjectTranslation, PinSkipsTheValueObject)
{
    const hotc::TranslateResult r = run("class Holder : Counted {\n    public Value<Pet> pet;\n}\n"
                                        "class User : Widget {\n"
                                        "    public Holder h = new Holder();\n"
                                        "    public void Inc(ref int x) { x = x + 1; }\n"
                                        "    public void F() { ref int r = h.pet.v; Inc(r); }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto r__pin = h;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "(r__pin, \"Holder\"))->pet, \"Pet\"))->v;")) << r.cpp;
}

// A handle template holds the class: "RefP<Bird>" and "Weak<Bird>" keep "Bird" (HOT-159).
TEST(ValueObjectTranslation, HandleTemplatesHoldTheClass)
{
    const hotc::TranslateResult r = run("[native, handle(\"RefP<{T}>\"), weak_handle(\"WeakP<{T}>\"), raw_pointer(\"Get\")] class RB;\n"
                                        "class Bird : RB { public int n; }\n"
                                        "class User : Widget {\n"
                                        "    public RefP<Bird> a;\n    public Weak<Bird> w;\n"
                                        "    public std.vector<Value<Bird>> vs;\n    public Value<Bird> b;\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"RefP<Bird> a;", "WeakP<Bird> w;", "std::vector<hot::InlineValue<Bird_Shell>> vs;",
             "hot::CellValue<Bird_Shell> b;"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
}
