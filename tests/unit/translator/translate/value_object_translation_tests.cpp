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
                      "struct Counted { Counted(); explicit Counted(int); void AddRef(); void Release(); virtual ~Counted(); "
                      "void Poke(); void Clone(); int refs; };\n"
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
    // An exception of the constructor ends the tasks of the object before it dies.
    const size_t end = r.cpp.find("hot::end_value_tasks(__self);");
    EXPECT_TRUE(end != std::string::npos && end < r.cpp.find("__self->~Toy_Shell();")) << r.cpp;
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
        {"class U : Widget { public void M() { Value<Pet> a; Pet b = a; } }\n", "Write 'in Value<Pet>' to borrow it"},
        // A field must not hold a value object in the state block: the block moves at a reload.
        {"class U : Widget { public std.array<Value<Pet>, 3> a; }\n", "'std.array' holds 'Value<Pet>' in the field"},
        {"class U : Widget { public std.optional<Value<Pet>> a; }\n", "'std.optional' holds 'Value<Pet>' in the field"},
        {"class U : Widget { public std.pair<Value<Pet>, int> a; }\n", "'std.pair' holds 'Value<Pet>' in the field"},
        {"class U : Widget { public std.vector<std.tuple<int, Value<Pet>>> a; }\n", "'std.tuple' holds 'Value<Pet>' in the field"},
        {"class U : Widget { public void M() { std.vector<Value<Pet>> vs; foreach (var p in vs) { } } }\n",
            "write 'foreach (ref var p in ...)'"},
        {"class U : Widget { public void M() { std.vector<Value<Pet>> vs; foreach (Pet p in vs) { } } }\n",
            "write 'foreach (ref var p in ...)'"},
        {"class U : Widget { public void M() { Value<Pet> a; Value<Pet> b; var c = a ?? b; } }\n",
            "a value object is never null"},
        {"class U : Widget { public int M(Pet p) { var q = p.Clone(); return 0; } }\n", "has no built-in 'Clone'"},
        {"class U : Widget { public void R(ref Pet p) { }\n public void M() { Value<Pet> a; R(a); } }\n", "a value object has no owner"},
        {"class U : Widget { public void M() { Value<Pet> a; Pet? b = a; } }\n", "a value object has no owner"},
        {"class U : Widget { public void M() { Value<Pet> a; Weak<Pet> b = a; } }\n", "a value object has no owner"},
        // "x = new C(args)" is the only assignment of a value object (HOT-159).
        {"class U : Widget { public void M() { Value<Pet> a; Value<Pet> b; a = b; } }\n", "a value object cannot be copied"},
        {"class U : Widget { public Pet Make() { return new Pet(); }\n public void M() { Value<Pet> a; a = Make(); } }\n",
            "must be 'new Pet(...)'"},
        {"class U : Widget { public void M() { Value<Pet> a; a = new Kid(); } }\n", "holds exactly a 'Pet'"},
        {"class U : Widget { public void M(in Value<Pet> p) { p = new Pet(); } }\n", "a borrowed value object"},
        {"class Rf : Counted { public Rf(ref int x) { } }\nclass U : Widget { public void M() { int k = 0; Value<Rf> a = new Rf(k);"
         " a = new Rf(k); } }\n", "a 'ref', 'out' or 'in Value<C>' parameter"},
        {"class U : Widget { public void M() { Value<Pet> a; a += new Pet(); } }\n", "operator '+=' needs 'operator+' in 'Pet'"},
        {"class U : Widget { public void M(bool c) { Value<Pet> a; a = c ? new Pet() : new Pet(); } }\n", "a value object cannot be copied"},
        // "x = new C(...)" destroys the old object in place: a ref into an object is stale after it.
        {"class U : Widget { public Value<Pet> f;\n public void G(in Value<Pet> p) { ref int r = p.v; f = new Pet(); r = 3; } }\n",
            "'r' is stale"},
        {"class U : Widget { public std.vector<Value<Pet>> vs;\n public void H() { foreach (ref var e in vs) { ref int r = e.v;"
         " vs[0] = new Pet(); r = 1; } } }\n", "'r' is stale"},
        {"class U : Widget { public std.vector<Value<Pet>> vs;\n public void H() { foreach (ref var e in vs) { vs[0] = new Pet();"
         " e.Bump(); } } }\n", "'e' is stale"},
        // A value object has no owner: a native parameter that can take an owner is an error.
        {"class U : Widget { public std.vector<Pet> hs; public Value<Pet> f;\n public void M() { hs.emplace_back(f); } }\n",
            "a value object goes to a native function only as"},
        {"class U : Widget { public void M() { std.vector<Pet> hs; Value<Pet> f; hs.emplace_back(f); } }\n",
            "a value object goes to a native function only as"},
        {"class U : Widget { public void M() { std.map<int, Pet> m; Value<Pet> f; m.try_emplace(1, f); } }\n",
            "a value object goes to a native function only as"},
        {"class U : Widget { public void M() { std.optional<Pet> o; Value<Pet> f; o.emplace(f); } }\n",
            "a value object goes to a native function only as"},
        {"interface IPet { int Get(); }\nclass U : Widget { public void M() { Value<IPet> a; } }\n",
            "is an interface"},
        // The advice names a form that compiles, and never the internal type "hot::Value".
        {"class U : Widget { public void M(ref Value<Counted> p) { } }\n",
            "a reference to a value of a class is not supported; write Counted"},
        {"class U : Widget { public void M(Value<Counted> p) { } }\n", "write 'in Value<Counted>' or 'ref Counted'"},
    };
    for (const auto& c : cases)
    {
        const hotc::TranslateResult r = run(c.body);
        EXPECT_FALSE(r.ok) << c.body;
        EXPECT_TRUE(has(r.diagnostics, c.msg)) << c.body << "\n" << c.msg << "\n" << r.diagnostics;
    }
}

// "x = new C(args)" on a value object: the builder keeps copies of the arguments, then the storage
// destroys the old object and builds the new one at the same place (HOT-159, inline_value.h).
TEST(ValueObjectTranslation, AssignmentOfANewObject)
{
    const hotc::TranslateResult r = run("class Box : Counted {\n    public Value<Toy> toy = new Toy(1);\n}\n"
                                        "class User : Widget {\n"
                                        "    public Value<Toy> toy = new Toy(4);\n"
                                        "    public Box box = new Box();\n"
                                        "    public std.vector<Value<Pet>> many;\n"
                                        "    public void F() {\n"
                                        "        Value<Toy> a = new Toy(2);\n"
                                        "        a = new Toy(a.n + 1);\n"
                                        "        this.toy = new Toy(toy.n);\n"
                                        "        toy = new Toy(3);\n"
                                        "        box.toy = new Toy(5);\n"
                                        "        many[0] = new Pet();\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"hot::rebuild_value(a, Toy__value_kept(", "hot::rebuild_value(toy, Toy__value_kept(3))",
             "->toy, Toy__value_kept(5))", "Pet__value_kept())", "static auto Toy__value_kept(__A&&... __a)",
             "hot::kept_value_args<"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
}

// A heap container may hold value objects in a field; a local keeps all forms. "foreach (ref p ...)" borrows.
TEST(ValueObjectTranslation, HeapContainerFieldsAndLocalForms)
{
    const hotc::TranslateResult r = run("class U : Widget {\n"
                                        "    public std.map<int, Value<Pet>> m;\n"
                                        "    public std.deque<Value<Pet>> d;\n"
                                        "    public std.array<std.vector<Value<Pet>>, 2> av;\n"
                                        "    public std.array<Pet, 2> handles;\n"
                                        "    public void M() {\n"
                                        "        std.array<Value<Pet>, 3> a;\n"
                                        "        foreach (ref var p in a) { p.Bump(); }\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

// HOT-234: a reference argument of a script call holds its object. A local handle, "this", a value
// parameter and a native call get no copy.
TEST(ValueObjectTranslation, ReferenceArgumentHoldsTheObject)
{
    const auto body = [](const std::string& call)
    {
        const hotc::TranslateResult r = run("class Thing : Counted {\n    public int v = 1;\n}\n"
                                            "class User : Widget {\n"
                                            "    public Thing t = new Thing();\n    public int k = 0;\n"
                                            "    public void Inc(ref int x) { x = x + 1; }\n"
                                            "    public int Get(in int x) { return x; }\n"
                                            "    public int Val(int x) { return x; }\n"
                                            "    public void F(Thing p) { Thing l = t; " + call + " }\n"
                                            "}\n");
        EXPECT_TRUE(r.ok) << call << r.diagnostics;
        return r.cpp;
    };
    for (const char* call : {"Inc(t.v);", "Inc(this.t.v);", "Get(t.v);", "Inc(p.v);", "ref var r = l; Inc(r.v);"})
        EXPECT_TRUE(has(body(call), "hot::held(")) << call;
    for (const char* call : {"Inc(l.v);", "Inc(k);", "Val(t.v);", "std.max(t.v, k);"})
        EXPECT_FALSE(has(body(call), "hot::held(")) << call;
}

// A std::shared_ptr gets a pin. A place behind a std::unique_ptr is outside the element: no guard.
TEST(ValueObjectTranslation, PlaceThroughASmartPointer)
{
    const hotc::TranslateResult r =
        run("using <memory>; using <vector>;\n"
            "struct S { public int x = 1; public std.vector<int> list; }\n"
            "class User : Widget {\n"
            "    public std.vector<std.shared_ptr<S>> sp;\n"
            "    public std.vector<std.unique_ptr<S>> up;\n"
            "    public void F() { ref var a = sp[0].x; a = 1; }\n"
            "    public void G() { ref var b = up[0].x; b = 1; }\n"
            "    public void H() { ref var c = up[0].list[1]; c = 1; }\n"
            "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto a__pin = hot::index(sp, 0); auto& a = hot::deref(a__pin).x; a = 1;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "auto& b = hot::deref(hot::index(up, 0)).x; b = 1;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "(c) = 1;")) << r.cpp;
}

// A pin holds a counted pointer: a value object member in the place is no pin target (HOT-159).
TEST(ValueObjectTranslation, PinSkipsTheValueObject)
{
    const hotc::TranslateResult r = run("class Holder : Counted {\n    public Value<Pet> pet;\n}\n"
                                        "class User : Widget {\n"
                                        "    public Holder h = new Holder();\n"
                                        "    public void Inc(ref int x) { x = x + 1; }\n"
                                        "    public void F() { ref int r = h.pet.v; Inc(r); }\n"
                                        "    public void G(bool b) { if (b) ref int q = h.pet.v; }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto r__pin = h;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "(r__pin, \"Holder\"))->pet, \"Pet\"))->v;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "if (b) { const auto q__pin = h; ")) << r.cpp; // one statement in C++ too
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

namespace
{

// The unit "pets.hot". A .hot script has no namespace, and a .hot script cannot import a .cpp script.
const std::string kPets = "using \"w.h\";\n"
                          "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Counted;\n"
                          "class Gem : Counted {\n    public int n = 2;\n    public Gem() { }\n    public Gem(int n0) { n = n0; }\n}\n"
                          "class Cat : Counted {\n    public int lives = 9;\n}\n";

const std::string kPetsUser = "using \"w.h\";\nusing \"pets.hot\";\n"
                              "class User : Widget {\n"
                              "    public Value<Gem> gem;\n"
                              "    public Value<Gem> big = new Gem(5);\n"
                              "    public Value<Cat> cat;\n"
                              "    public int Read(in Value<Gem> g) { return g.n; }\n"
                              "    public void F() {\n"
                              "        Value<Gem> a = new Gem(3);\n"
                              "        Value<Cat> c;\n"
                              "        int s = Read(a) + Read(gem) + big.n + cat.lives + c.lives;\n"
                              "        gem = new Gem(gem.n + 1);\n"
                              "    }\n"
                              "}\n";

hotc::TranslateResult run_import(bool aot, bool optimized)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir, kPetsUser);
    o.modules.emplace_back("pets.hot", kPets);
    o.aot = aot;
    o.aot_optimized = optimized;
    return hotc::translate(o);
}

} // namespace

// "Value<C>" of a class of another unit: the importer builds the object in its own storage. Hot code
// calls the constructor of the owner unit through the record (hot::construct_at). Optimized AOT code
// calls the exported forwarder "build_value" of the owner unit.
TEST(ValueObjectTranslation, ClassOfAnotherUnit)
{
    const hotc::TranslateResult r = run_import(false, false);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"hot::CellValue<Gem_Shell> gem;", "hot::CellValue<Gem_Shell>(Gem__value(5))",
             "hot::InlineValue<Gem_Shell>(Gem__value(3))", "hot::construct_at<Gem_Shell, int32_t>(__mem, hot::class_ref(\"Gem\")",
             "template <> struct hot::value_default<Gem_Shell>", "template <> struct hot::value_default<Cat_Shell>",
             "hot::CellValue<Cat_Shell> cat;", "Gem_Shell& g", "Gem__value_kept("})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    const hotc::TranslateResult o = run_import(true, true);
    ASSERT_TRUE(o.ok) << o.diagnostics;
    EXPECT_TRUE(has(o.cpp, "Gem_Shell* hot_fn_pets__Gem__build_value(void* __mem, int32_t n0);")) << o.cpp;
    EXPECT_TRUE(has(o.cpp, "Gem__value_kept(")) << o.cpp;
}

// The owner unit gives a constructor table entry that builds in caller memory ("make_at"), also
// when the unit itself has no "Value<C>". Optimized AOT code exports the forwarder.
TEST(ValueObjectTranslation, OwnerUnitBuildsInCallerMemory)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeader);
    hotc::TranslateOptions o = temp_options(dir, kPets);
    o.script_name = "pets.hot";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"Gem__build_value(void* __mem, ", "Cat__build_value(void* __mem)", "&Gem__make_at_1}"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    o.aot = o.aot_optimized = true;
    const hotc::TranslateResult a = hotc::translate(o);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    EXPECT_TRUE(has(a.cpp, "Gem_Shell* hot_fn_pets__Gem__build_value(void* __mem, int32_t n0)\n{")) << a.cpp;
}

// A script class with no native base is a value object too: "Value<C>" is the C++ "C foo;".
// "Clone()" is a plain method that the class writes: no built-in copy exists.
TEST(ValueObjectTranslation, ClassWithNoNativeBase)
{
    const std::string plain = "class Pl {\n    public int v;\n    public void Bump() { v = v + 1; }\n}\n"
                              "class Pn {\n    public int n;\n    public Pn(int n0) { n = n0; }\n    public Pn Clone() { return new Pn(n); }\n}\n"
                              "class Ps : Pl { }\n";
    const hotc::TranslateResult r = run(plain
        + "class User : Widget {\n"
          "    public Value<Pl> pl;\n"
          "    public Value<Pn> pn = new Pn(4);\n"
          "    public std.vector<Value<Pl>> many;\n"
          "    public std.vector<Pl> handles;\n"
          "    public int I(in Value<Pl> p) { return p.v; }\n"
          "    public void F() {\n"
          "        Value<Pl> a;\n"
          "        Value<Pn> b = new Pn(2);\n"
          "        a.Bump();\n"
          "        b = new Pn(b.n + 1);\n"
          "        Pn h = b.Clone();\n"
          "        int s = I(a) + I(pl) + a.v + b.n + pn.n + h.n;\n"
          "    }\n"
          "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"hot::CellValue<Pl_Shell> pl;", "hot::CellValue<Pn_Shell>(Pn__value(4))",
             "std::vector<hot::InlineValue<Pl_Shell>> many;", "std::vector<std::shared_ptr<Pl>> handles;",
             "hot::InlineValue<Pl_Shell> a = hot::InlineValue<Pl_Shell>();",
             "hot::InlineValue<Pn_Shell> b = hot::InlineValue<Pn_Shell>(Pn__value(2));", "hot::rebuild_value(b, Pn__value_kept(",
             "hot::construct_value<Pn_Shell>(", "template <> struct hot::value_default<Pl_Shell>", "Pl_Shell& p"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    for (const char* s : {"hot::Value<", "clone_shell", "hot::as_value"})
        EXPECT_FALSE(has(r.cpp, s)) << s << "\n" << r.cpp;

    const struct
    {
        const char* body;
        const char* msg;
    } cases[] = {
        {"class U { public Value<Pl> M() { Value<Pl> a; return a; } }\n", "cannot be a result"},
        {"class U { public void M(Value<Pl> p) { } }\n", "cannot be a parameter by value"},
        {"class U { public void M() { Value<Pl> a; Value<Pl> b = a; } }\n", "a value object cannot be copied"},
        {"class U { public void M() { Value<Pl> a; Value<Pl> b; a = b; } }\n", "a value object cannot be copied"},
        {"class U { public void M() { Value<Pl> a = new Ps(); } }\n", "holds exactly a 'Pl'"},
        {"class U { public void M() { Value<Pn> a = new Pn(1); Value<Pn> b = a.Clone(); } }\n", "must be 'new Pn(...)'"},
        {"class U { public void M() { Value<Pl> a; Pl b = a; } }\n", "Write 'in Value<Pl>' to borrow it"},
        {"class U { public void M() { Value<Pl> a; Weak<Pl> b = a; } }\n", "a value object has no owner"},
        {"class U { public int M(Pl p) { var q = p.Clone(); return 0; } }\n", "has no built-in 'Clone'"},
        {"class U { public Value<Pl> operator+(in Value<Pl> o) { return new Pl(); } }\n", "cannot be a result"},
    };
    for (const auto& c : cases)
    {
        const hotc::TranslateResult e = run(plain + c.body);
        EXPECT_FALSE(e.ok) << c.body;
        EXPECT_TRUE(has(e.diagnostics, c.msg)) << c.body << "\n" << c.msg << "\n" << e.diagnostics;
    }
}

TEST(ValueObjectTranslation, NativeClassIsAValueObject)
{
    const hotc::TranslateResult r = run("class U : Widget {\n"
                                        "    public Value<Counted> f;\n"
                                        "    public std.vector<Value<Counted>> many;\n"
                                        "    public std.vector<Counted> handles;\n"
                                        "    public std.vector<std.shared_ptr<Counted>> shared;\n"
                                        "    public void M() {\n"
                                        "        Value<Counted> a;\n"
                                        "        auto s = std.make_shared<Counted>();\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"hot::CellValue<Counted> f;", "std::vector<hot::InlineValue<Counted>> many;",
             "std::vector<hot::Intrusive<Counted, &Counted::AddRef, &Counted::Release>> handles;",
             "hot::InlineValue<Counted> a", "std::make_shared<Counted>()"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    EXPECT_FALSE(has(r.cpp, "InlineValue<std::shared_ptr")) << r.cpp;
}

// "Value<T>" of a native counted class: the runtime builds the object, member use goes through hot::deref.
TEST(ValueObjectTranslation, NativeLocalFieldAndNew)
{
    const hotc::TranslateResult r = run("class U : Widget {\n"
                                        "    public Value<Counted> f = new Counted(1);\n"
                                        "    public Value<Counted> g;\n"
                                        "    public std.vector<Value<Counted>> many;\n"
                                        "    public void M() {\n"
                                        "        Value<Counted> a;\n"
                                        "        Value<Counted> x = new Counted(2);\n"
                                        "        x = new Counted(x.refs + 1);\n"
                                        "        f = new Counted(3);\n"
                                        "        a.Poke();\n"
                                        "        int s = x.refs + g.refs + this.f.refs + many[0].refs;\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"hot::CellValue<Counted>(hot::native_value<Counted>(1))",
             "hot::InlineValue<Counted> a = hot::InlineValue<Counted>();",
             "hot::InlineValue<Counted>(hot::native_value<Counted>(2))",
             "hot::rebuild_value(x, hot::native_value<Counted>(hot::kept_value(", "hot::rebuild_value(f, hot::native_value<Counted>(hot::kept_value(3)))",
             "hot::deref(a).Poke()", "hot::deref(x).refs"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    EXPECT_FALSE(has(r.cpp, "kNeverNull")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "Counted__value")) << r.cpp;
}

// HOT-172: a pair member and a map loop pair are value objects: "&", member use and "= new" see the object.
TEST(ValueObjectTranslation, PairMemberAndMapLoopPair)
{
    const hotc::TranslateResult r = run("class U : Widget {\n"
                                        "    public void Take(Counted* c) { }\n"
                                        "    public void M() {\n"
                                        "        std.pair<int, Value<Counted>> p;\n"
                                        "        std.map<int, Value<Counted>> m;\n"
                                        "        this.Take(&p.second);\n"
                                        "        int a = p.second.refs;\n"
                                        "        p.second = new Counted(1);\n"
                                        "        int k = p.first;\n"
                                        "        foreach (ref var kv in m) { this.Take(&kv.second); kv.second.Poke(); }\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"std::addressof(hot::deref(hot::deref(p).second))", "hot::deref(hot::deref(p).second).refs",
             "hot::rebuild_value(hot::deref(p).second, ", "int32_t k = hot::deref(p).first;",
             "std::addressof(hot::deref(hot::deref(__it0.ref()).second))",
             "hot::deref(hot::deref(__it0.ref()).second).Poke()"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
}

// HOT-184: "std.get<N>(t)" of a tuple has the N-th type: "&", member use and "= new" see the object.
TEST(ValueObjectTranslation, TupleGetElement)
{
    const hotc::TranslateResult r = run("class U : Widget {\n"
                                        "    public void Take(Counted* c) { }\n"
                                        "    public void M() {\n"
                                        "        std.tuple<int, Value<Counted>> t;\n"
                                        "        this.Take(&std.get<1>(t));\n"
                                        "        int a = std.get<1>(t).refs;\n"
                                        "        std.get<1>(t) = new Counted(1);\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"std::addressof(hot::deref(std::get<1>(", "hot::deref(std::get<1>(", "hot::rebuild_value("})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
}

// "x = new T(args)" of a native class copies each argument but a plain local and another field of "this".
TEST(ValueObjectTranslation, NativeAssignCopiesEachArgumentThatCanBeOld)
{
    const hotc::TranslateResult r = run("class U : Widget {\n"
                                        "    public Value<Counted> item;\n"
                                        "    public int style;\n"
                                        "    public void M(int p) {\n"
                                        "        int st = 1;\n"
                                        "        int* q = null;\n"
                                        "        ref int r = st;\n"
                                        "        item = new Counted(this.item.refs);\n"
                                        "        this.item = new Counted(st);\n"
                                        "        item = new Counted(p);\n"
                                        "        item = new Counted(*q);\n"
                                        "        item = new Counted(this.style);\n"
                                        "        item = new Counted(style);\n"
                                        "        item = new Counted(r);\n"
                                        "    }\n"
                                        "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"native_value<Counted>(hot::kept_value(hot::deref(__st->item).refs))",
             "native_value<Counted>(st)", "native_value<Counted>(hot::kept_value(p))",
             "native_value<Counted>(hot::kept_value(hot::star(q)))", "native_value<Counted>(__st->style)",
             "native_value<Counted>(style)", "native_value<Counted>(hot::kept_value(r))"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
}

// A generic instance and an alias are value objects too: no silent handle.
TEST(ValueObjectTranslation, GenericAndAliasValueHaveNoOwner)
{
    const char* cases[] = {
        "class Cell<T> { public T v; }\nclass U { public void M() { Value<Cell<int>> a = new Cell<int>(); Cell<int> b = a; } }\n",
        "class Cell<T> { public T v; }\nclass U {\n    public Value<Cell<int>> f;\n    public void M() { Cell<int> b = f; }\n}\n",
        "using N = Pet;\nclass U { public void M() { Value<N> a; N b = a; } }\n",
    };
    for (const char* body : cases)
    {
        const hotc::TranslateResult r = run(body);
        EXPECT_FALSE(r.ok) << r.cpp;
        EXPECT_TRUE(has(r.diagnostics, "a value object has no owner")) << r.diagnostics;
    }
}

// The compiler of the C++ code rejects an abstract class and a missing constructor (inline_value.h).
TEST(ValueObjectTranslation, NativeAbstractAndNoCtor)
{
    const hotc::TranslateResult r = run("class U { public void M() { Value<Counted> a = new Counted(); } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::InlineValue<Counted>(hot::native_value<Counted>())")) << r.cpp;
    const struct
    {
        const char* body;
        const char* msg;
    } cases[] = {
        {"class U { public void M() { Value<Counted> a; Value<Counted> b = a; } }\n", "a value object cannot be copied"},
        {"class U { public void M() { Value<Counted> a = new Pet(); } }\n", "holds exactly a 'Counted'"},
        {"class U { public void M() { Value<Counted> a; Counted b = a; } }\n", "a value object has no owner"},
        {"class U { public void M() { Value<Counted> a; ref int r = a.refs; a = new Counted(1); r = 2; } }\n",
            "'a = new Counted(...)'"},
    };
    for (const auto& c : cases)
    {
        const hotc::TranslateResult e = run(c.body);
        EXPECT_FALSE(e.ok) << c.body;
        EXPECT_TRUE(has(e.diagnostics, c.msg)) << c.body << "\n" << c.msg << "\n" << e.diagnostics;
    }
    // "Clone" of a native class is a method of the class: the check of the built-in copy does not apply.
    const hotc::TranslateResult c = run("class U { public void M() { Value<Counted> a; a.Clone(); } }\n");
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_TRUE(has(c.cpp, "hot::deref(a).Clone()")) << c.cpp;
}

// A lambda cannot read a local native value object, as for a script value object. The capture is a copy,
// so it is an error. No capture takes a strong count on the object.
TEST(ValueObjectTranslation, NativeValueInLambda)
{
    const std::string head = "class U : Widget {\n"
                             "    public void M() {\n"
                             "        Value<Counted> a;\n"
                             "        Value<Toy> t = new Toy(1);\n";
    const hotc::TranslateResult e = run(head + "        auto f = () => a.refs + t.n;\n    }\n}\n");
    EXPECT_FALSE(e.ok);
    EXPECT_TRUE(has(e.diagnostics, "the lambda captures 'a' by copy")) << e.diagnostics;
    EXPECT_TRUE(has(e.diagnostics, "the lambda captures 't' by copy")) << e.diagnostics;
}

// A bare native class in "sizeof" is the handle.
TEST(ValueObjectTranslation, SizeofNativeClassIsTheHandle)
{
    const hotc::TranslateResult r = run("class U { public void M() { auto n = sizeof(Counted); } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "sizeof(hot::Intrusive<Counted")) << r.cpp;
}

namespace
{

// "Item" has the handle of its base, "Weapon" has a stub handle, "Gadget" gets its handle from the
// class facts ("class *;" in "head").
const char* kHeader2 = "#include <memory>\n"
                       "struct Counted { void AddRef(); void Release(); virtual ~Counted(); };\n"
                       "struct Item : Counted { Item(); explicit Item(int); int k; };\n"
                       "struct Weapon { Weapon(); virtual ~Weapon(); int w; };\n"
                       "struct Gadget { Gadget(); virtual ~Gadget(); int g; };\n";

hotc::TranslateResult run2(const std::string& head, const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "w2.h", kHeader2);
    }
    return hotc::translate(temp_options(*dir,
        "using \"w2.h\";\n[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Counted;\n"
        "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n"
            + head + body));
}

} // namespace

// HOT-159: only a declared "Value<C>" is the value object. A bare "C" keeps the meaning it has.
TEST(ValueObjectTranslation, NativeBareNameKeepsItsMeaning)
{
    const hotc::TranslateResult r = run2("", "class U {\n"
                                             "    public std.vector<Value<Item>> many;\n"
                                             "    public std.vector<Item> handles;\n"
                                             "    public void RefT(ref Item r, ref Item s) { r = s; }\n"
                                             "    public void W(ref Weapon w) { }\n"
                                             "    public void M() { Weapon w = new Weapon(); }\n"
                                             "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* s : {"std::vector<hot::InlineValue<Item>> many;",
             "std::vector<hot::Intrusive<Item, &Counted::AddRef, &Counted::Release>> handles;", "Item& r",
             "std::shared_ptr<Weapon>& w", "std::shared_ptr<Weapon> w = std::make_shared<Weapon>();"})
        EXPECT_TRUE(has(r.cpp, s)) << s << "\n" << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::Value<")) << r.cpp;

    const hotc::TranslateResult e = run2("", "class U { public void F(ref Item s) { Value<Item> v; v = s; } }\n");
    EXPECT_FALSE(e.ok);
    EXPECT_TRUE(has(e.diagnostics, "a value object cannot be copied")) << e.diagnostics;
    EXPECT_FALSE(has(e.diagnostics, "hot::Value<")) << e.diagnostics;
}

// A class with a handle from the class facts ("class *;") has a value object too.
TEST(ValueObjectTranslation, NativeValueOfAClassWithAFactsHandle)
{
    const hotc::TranslateResult r = run2("[native, default_handle(\"std::shared_ptr<{T}>\")] class *;\n",
        "class U { public void M() { Value<Gadget> a; Gadget h = new Gadget(); } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::InlineValue<Gadget> a")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Gadget> h")) << r.cpp;
}

// "G<Value<Item>>" and "G<Item>" are two instances of the generic class.
TEST(ValueObjectTranslation, NativeValueIsAnotherGenericArgument)
{
    const hotc::TranslateResult r = run2("", "class G<T> { public T v; }\n"
                                             "class U { public G<Value<Item>> a; public G<Item> b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::CellValue<Item> v;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::Intrusive<Item, &Counted::AddRef, &Counted::Release> v;")) << r.cpp;
}

// The script cannot write the internal form of a native value object.
TEST(ValueObjectTranslation, HandWrittenInternalValueIsAnError)
{
    const hotc::TranslateResult r = run2("", "class U { public hot.Value<Item> a; }\n");
    EXPECT_FALSE(r.ok) << r.cpp;
    EXPECT_TRUE(has(r.diagnostics, "'hot.Value' is not a script type")) << r.diagnostics;
}

// "Value<C>" of a native counted class has the conversions of a script value object.
TEST(ValueObjectTranslation, NativeConversions)
{
    const hotc::TranslateResult r = run2("", "class U {\n"
                                             "    public Value<Item> f;\n"
                                             "    public Item handle;\n"
                                             "    public std.vector<Value<Item>> many;\n"
                                             "    public int I(in Value<Item> p) { return p.k; }\n"
                                             "    public void M() {\n"
                                             "        Value<Item> a = new Item(1);\n"
                                             "        ref var b = a;\n"
                                             "        a = new Item(2);\n"
                                             "        int s = I(a) + I(f) + I(handle);\n"
                                             "        foreach (ref var e in many) { s = s + I(e); }\n"
                                             "    }\n"
                                             "}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;

    const struct
    {
        const char* body;
        const char* msg;
    } cases[] = {
        {"class U { public void M() { Value<Item> a; Item b = a; } }\n", "a value object has no owner"},
        {"class U { public void M() { Value<Item> a; Item? b = a; } }\n", "a value object has no owner"},
        {"class U { public Item h; public void M() { Value<Item> a; h = a; } }\n", "a value object has no owner"},
        {"class U { public Item M() { Value<Item> a; return a; } }\n", "a value object has no owner"},
        {"class U { public void R(ref Item p) { }\n public void M() { Value<Item> a; R(a); } }\n", "a value object has no owner"},
        {"class U { public void R(Item p) { }\n public void M() { Value<Item> a; R(a); } }\n", "a value object has no owner"},
        {"class U { public void M() { Value<Item> a; std.vector<Item> v; v.push_back(a); } }\n",
            "a value object goes to a native function only as"},
        {"class U { public void M() { Value<Item> a; Value<Item> b = a; } }\n", "a value object cannot be copied"},
        {"class U { public void M() { Value<Item> a; Value<Item> b; a = b; } }\n", "a value object cannot be copied"},
        {"class U { public Value<Item> M() { Value<Item> a; return a; } }\n", "'Value<Item>' cannot be a result"},
        {"class U { public void M(Value<Item> p) { } }\n", "'Value<Item>' cannot be a parameter by value"},
        {"class U { public Value<Item>[3] arr; }\n", "a fixed array of 'Value<Item>' cannot be a field"},
        {"class U { public std.array<Value<Item>, 3> a; }\n", "'std.array' holds 'Value<Item>' in the field"},
        {"class U { public std.optional<Value<Item>> a; }\n", "'std.optional' holds 'Value<Item>' in the field"},
        {"class U { public std.pair<Value<Item>, int> a; }\n", "'std.pair' holds 'Value<Item>' in the field"},
        {"class U { public std.vector<std.tuple<int, Value<Item>>> a; }\n", "'std.tuple' holds 'Value<Item>' in the field"},
        {"class U { public void M() { Value<Item> a; var c = a ?? a; } }\n", "a value object is never null"},
    };
    for (const auto& c : cases)
    {
        const hotc::TranslateResult e = run2("", c.body);
        EXPECT_FALSE(e.ok) << c.body;
        EXPECT_TRUE(has(e.diagnostics, c.msg)) << c.body << "\n" << c.msg << "\n" << e.diagnostics;
        EXPECT_FALSE(has(e.diagnostics, "hot::Value<")) << e.diagnostics;
    }
}

// A member path to a native value object: "x.item = new C()" makes a ref into it stale, and the pin
// takes the holder.
TEST(ValueObjectTranslation, NativeValueMemberPath)
{
    const std::string holder = "class Holder : Counted { public Value<Item> item; }\n"
                               "class U { public Holder h = new Holder();\n public void Inc(ref int x) { x = x + 1; }\n";
    const hotc::TranslateResult r = run2("", holder + "public void F() { ref int r = h.item.k; Inc(r); } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const auto r__pin = h;")) << r.cpp;
    // The value object is not a pin target: the use reads it through the pinned holder.
    EXPECT_TRUE(has(r.cpp, "hot::deref(state_of(hot::shell_of<Holder_Shell>(r__pin, \"Holder\"))->item).k;")) << r.cpp;

    const hotc::TranslateResult e = run2("", holder + "public void F() { ref int r = h.item.k; h.item = new Item(); r = 2; } }\n");
    EXPECT_FALSE(e.ok);
    EXPECT_TRUE(has(e.diagnostics, "'r' is stale")) << e.diagnostics;
}
