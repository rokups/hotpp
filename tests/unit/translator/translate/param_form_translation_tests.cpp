// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with plain parameters. A plain parameter is a read only input. One rule
// gives the C++ type (design: "Parameter defaults"). It does not depend on the body.
#include "hot/hotc_lib.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

// The struct "Vec3" is small. The struct "Big" has 5 floats. "Box" is a script class. The class "Foo" has the members.
hotc::TranslateResult script(const std::string& members)
{
    return translate_text(
        "struct Vec3 { public float x; public float y; public float z; }\n"
        "struct Big { public float a; public float b; public float c; public float d; public float e; }\n"
        "class Box { public int n; }\n"
        "class Foo {\n"
        + members + "}\n");
}

// The slot signature of the method "F" in the text of the translation.
std::string slot_of(const hotc::TranslateResult& r)
{
    const size_t at = r.cpp.find("Foo__F(");
    return at == std::string::npos ? std::string() : r.cpp.substr(at, r.cpp.find(')', at) - at + 1);
}

} // namespace

TEST(ParamFormTranslation, StructValueIsTheInTrait)
{
    const hotc::TranslateResult r = script("    public void F(Vec3 v) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<Vec3> v")) << r.cpp;
}

TEST(ParamFormTranslation, BigStructIsTheInTrait)
{
    const hotc::TranslateResult r = script("    public void F(Big b) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<Big> b")) << r.cpp;
}

TEST(ParamFormTranslation, HandleIsConstSharedPtrReference)
{
    const hotc::TranslateResult r = script("    public void F(Box h) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const std::shared_ptr<Box>& h")) << r.cpp;
}

TEST(ParamFormTranslation, InValueIsTheObject)
{
    const hotc::TranslateResult r = script("    public void F(in Value<Box> c) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "Box_Shell& c")) << r.cpp;
}

TEST(ParamFormTranslation, PrimitiveIsThePlainType)
{
    const hotc::TranslateResult r = script("    public void F(int x) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(slot_of(r), "int32_t x")) << r.cpp;
    EXPECT_FALSE(has(slot_of(r), "hot::In")) << r.cpp;
}

TEST(ParamFormTranslation, OptionalIsTheInTrait)
{
    const hotc::TranslateResult r = script("    public void F(int? x) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::optional<int32_t>> x")) << r.cpp;
}

TEST(ParamFormTranslation, ArrayIsSpanByValue)
{
    hotc::TranslateOptions o; // the default view type is hot::span
    o.script_name = "t.hot";
    o.script_text = "class Foo {\n    public void F(Span<int> xs) { }\n}\n";
    o.generation = 1;
    o.std_version = "c++20";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::span<int32_t> xs")) << r.cpp;
}

TEST(ParamFormTranslation, PointerIsPointer)
{
    const hotc::TranslateResult r = script("    public void F(int* p) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "int32_t* p")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::In<int32_t*>")) << r.cpp;
}

TEST(ParamFormTranslation, InRefAndByValKeepTheirForm)
{
    const hotc::TranslateResult r = script("    public void F(in Vec3 a, ref Vec3 b, [byval] Big c) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const Vec3& a")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Vec3& b")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Big c")) << r.cpp;
    EXPECT_FALSE(has(slot_of(r), "hot::In")) << r.cpp;
}

TEST(ParamFormTranslation, BodyThatAssignsTheParameterWorksOnACopy)
{
    const hotc::TranslateResult r = script("    public void F(Big b) { b.a = 1.0; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<Big> __b")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Big b = ")) << r.cpp;
}

TEST(ParamFormTranslation, BodyThatOnlyReadsKeepsTheRule)
{
    const hotc::TranslateResult r = script("    public float F(Big b) { return b.a; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<Big> b")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::In<Big> __b")) << r.cpp;
}

namespace
{

const char* kVirtualHeader =
    "struct Vec3 { float x, y, z; };\n"
    "class Base {\n"
    "public:\n"
    "    virtual ~Base() {}\n"
    "    virtual void ByConstRef(const Vec3& v) {}\n"
    "    virtual void ByValue(Vec3 v) {}\n"
    "    virtual void ByRef(Vec3& v) {}\n"
    "};\n";

hotc::TranslateResult override_translate(const std::string& members)
{
    TempDir dir;
    write_file(dir.path() / "v.h", kVirtualHeader);
    return hotc::translate(temp_options(dir, "using \"v.h\";\nclass Foo : Base {\n" + members + "}\n"));
}

} // namespace

TEST(ParamFormTranslation, OverrideWithPlainParameterCopiesTheBaseByValue)
{
    const hotc::TranslateResult r = override_translate("    public override void ByValue(Vec3 v) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "::ByValue(Vec3 v")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::In<Vec3>")) << r.cpp;
}

TEST(ParamFormTranslation, OverrideWithInParameterCopiesTheBaseConstReference)
{
    const hotc::TranslateResult r = override_translate("    public override void ByConstRef(in Vec3 v) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "::ByConstRef(const Vec3& v")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::In<Vec3>")) << r.cpp;
}

TEST(ParamFormTranslation, OverrideWithRefParameterCopiesTheBaseReference)
{
    const hotc::TranslateResult r = override_translate("    public override void ByRef(ref Vec3 v) { }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "::ByRef(Vec3& v")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::In<Vec3>")) << r.cpp;
}

TEST(ParamFormTranslation, OverrideThatDoesNotMatchTheBaseFormIsAnError)
{
    // "ByValue" takes "Vec3". An "in" parameter is "const Vec3&": no native virtual has it.
    EXPECT_FALSE(override_translate("    public override void ByValue(in Vec3 v) { }\n").ok);
    EXPECT_FALSE(override_translate("    public override void ByRef(Vec3 v) { }\n").ok);
    EXPECT_FALSE(override_translate("    public override void ByConstRef(ref Vec3 v) { }\n").ok);
}

namespace
{

// A script class with the members of "members". The standard vector and string are in the scope.
hotc::TranslateResult std_script(const std::string& members)
{
    return translate_text("using <vector>;\nusing <string>;\nclass Foo {\n" + members + "}\n");
}

} // namespace

TEST(ParamFormTranslation, MemberCallOnInVectorParameter)
{
    const hotc::TranslateResult r = std_script("    public int F(in std.vector<int> xs) { return xs.size(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const std::vector<int32_t>& xs")) << r.cpp;
}

TEST(ParamFormTranslation, MemberCallOnInStringParameter)
{
    const hotc::TranslateResult r = std_script("    public int F(in std.string s) { return s.size(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "const std::string& s")) << r.cpp;
}

TEST(ParamFormTranslation, NestedMemberCallOnInParameter)
{
    const hotc::TranslateResult r = std_script(
        "    public int F(in std.vector<int> xs) { return xs.size() + 1; }\n"
        "    public int G(in std.string s) { return s.substr(1).substr(1).size() + s.length(); }\n"
        "    public int H(in std.string s) { var n = s.substr(1).size(); return n; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
}

TEST(ParamFormTranslation, MemberCallOnRefParameter)
{
    const hotc::TranslateResult r = std_script(
        "    public int F(ref std.vector<int> xs) { return xs.size() + 1; }\n"
        "    public int G(ref std.string s) { return s.size() + 1; }\n"
        "    public void H(ref std.vector<int> xs) { xs.push_back(1); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<int32_t>& xs")) << r.cpp;
}

TEST(ParamFormTranslation, MemberCallOnOutParameter)
{
    const hotc::TranslateResult r = std_script(
        "    public void F(out std.vector<int> xs) { xs = std.vector<int>(); xs.push_back(xs.size() + 1); }\n"
        "    public void G(out std.string s) { s = std.string(); s.push_back('a'); int n = s.size(); }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<int32_t>& xs")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::string& s")) << r.cpp;
}

namespace
{

const char* const kInfo = "struct Info { public std.string name; public int n; }\n"
                          "struct Outer { public Info inner; }\n"
                          "struct Bag { public std.vector<std.string> names; }\n"
                          "struct Node { public std.vector<Node> kids; }\n"
                          "class Base { public std.string title; }\n"
                          "class Item : Base { public int n; }\n"
                          "class Holder { public std.vector<Info> L { get; set; } }\n"
                          "class Other { public static std.vector<Info> L; }\n"
                          "std.vector<Info> shared;\n";

hotc::TranslateResult info_script(const std::string& fields, const std::string& body)
{
    return translate_text("using <vector>;\nusing <string>;\nusing <optional>;\n" + std::string(kInfo) + "class Foo {\n    "
        + fields + "\n    public void F(std.string s) { " + body + " }\n}\n");
}

} // namespace

// A write of a field that holds a script class can free the argument: the body takes a copy.
TEST(ParamFormTranslation, StructFieldCanHoldTheArgument)
{
    const std::pair<const char*, const char*> cases[] = {
        {"private std.vector<Info> infos;", "infos.clear();"},
        {"private std.vector<Info> infos;", "infos = std.vector<Info>();"},
        {"private Info info;", "info = Info();"},
        {"private Outer outer;", "outer = Outer();"},
        {"private Bag bag;", "bag = Bag();"},
        {"private Info[2] infos;", "infos[0] = Info();"},
        {"private std.optional<Info> info;", "info.reset();"},
        {"private Info? info;", "info = null;"},
        {"private std.pair<Info, int> p;", "p = std.pair<Info, int>();"},
        {"private Value<Item> item;", "item = new Item();"},
        {"private std.vector<Value<Item>> items;", "items.clear();"},
        {"private Item item;", "item = new Item();"},
        {"private Item? item;", "item = null;"},
        {"private std.vector<Item> items;", "items.clear();"},
        {"private static std.vector<Info> L;", "L.clear();"},
        {"public std.vector<Info> L { get; set; }", "L.clear();"},
        {"public std.vector<Info> L { get; set; }", "this.L = std.vector<Info>();"},
        {"private Holder h;", "h.L = std.vector<Info>();"},
        {"private Holder h;", "h.L.clear();"},
        {"", "Other.L.clear();"},
        {"private int unused;", "shared.clear();"},
        {"private std.vector<Info> infos; public int N { get => 0; set { infos.clear(); } }", "N = 1;"},
        {"private std.vector<Info> infos; public int N { get => 0; set { infos.clear(); } }", "this.N += 1;"},
    };
    for (const auto& [field, body] : cases)
    {
        const hotc::TranslateResult r = info_script(field, body);
        EXPECT_TRUE(r.ok) << field << " " << body << ": " << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << field << " " << body << ": " << r.cpp;
    }
}

TEST(ParamFormTranslation, NoCopyWhenNoFieldCanHoldTheArgument)
{
    const std::pair<const char*, const char*> cases[] = {
        {"private std.vector<Info> infos; private int count;", "count = 1;"},
        {"private Node node;", "node = Node();"},
        {"private Weak<Item> w; private Item it;", "w = it;"},
    };
    for (const auto& [field, body] : cases)
    {
        const hotc::TranslateResult r = info_script(field, body);
        EXPECT_TRUE(r.ok) << field << " " << body << ": " << r.diagnostics;
        EXPECT_FALSE(has(r.cpp, "hot::In<std::string> __s")) << field << " " << body << ": " << r.cpp;
    }
}

TEST(ParamFormTranslation, PropertyOfAnotherObjectCanHoldTheArgument)
{
    for (const char* const body : {"h.L = std.vector<Info>();", "h.L.clear();"})
    {
        const hotc::TranslateResult r = translate_text("using <vector>;\nusing <string>;\n"
            "struct Info { public std.string name; }\n"
            "class Holder {\n    public std.vector<Info> L { get; set; }\n}\n"
            "class Foo {\n    public void F(Holder h, std.string s) { " + std::string(body) + " }\n}\n");
        ASSERT_TRUE(r.ok) << body << ": " << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << body << ": " << r.cpp;
    }
}

TEST(ParamFormTranslation, ImportedStructFieldCanHoldTheArgument)
{
    const TempDir dir;
    write_file(dir.path() / "lib.hot", "using <string>;\nstruct Info { public std.string name; }\n");
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using <vector>;\nusing <string>;\nusing \"lib.hot\";\n"
        "class Foo {\n    private std.vector<Info> infos;\n    public void F(std.string s) { infos.clear(); }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << r.cpp;
}

// A call writes the field: the writes of the called function count for the caller (HOT-174).
TEST(ParamFormTranslation, WriteOfACalledFunctionCanHoldTheArgument)
{
    const std::string holder = "class Holder { private std.vector<Info> infos; public void Clr() { infos.clear(); } }\n";
    const std::string foo = "class Foo { private Holder h; public void F(std.string s) { h.Clr(); } }\n";
    const std::string cases[] = {
        holder + foo,
        foo + holder, // the class order does not matter
        "class Foo { private std.vector<Info> infos; public void F(std.string s) { A(); }\n"
        "    private void A() { B(); } private void B() { C(); } private void C() { infos.clear(); } }\n",
        "class Foo { private std.vector<Info> infos; public void F(std.string s) { A(2); }\n"
        "    private void A(int n) { B(n); } private void B(int n) { if (n > 0) A(n - 1); infos.clear(); } }\n",
        "class Cfg { public static std.vector<Info> All { get; set; } }\n"
        "class Foo { public void F(std.string s) { Cfg.All = std.vector<Info>(); } }\n",
        "class Base { public virtual void V() { } public void Run() { V(); } }\n"
        "class Foo : Base { private std.vector<Info> infos; public override void V() { infos.clear(); }\n"
        "    public void F(std.string s) { Run(); } }\n",
        "class Foo { private std.vector<Info> infos; private int n;\n"
        "    public void F(std.string s) { Fill(infos); }\n"
        "    private void Fill(ref std.vector<Info> v) { } }\n",
        "class Foo { private std.vector<Info> infos;\n"
        "    public void F(std.string s) { Pass(infos); }\n"
        "    private void Pass(ref std.vector<Info> v) { Fill(v); } private void Fill(ref std.vector<Info> v) { v.clear(); } }\n",
    };
    for (const std::string& c : cases)
    {
        const hotc::TranslateResult r =
            translate_text("using <vector>;\nusing <string>;\nstruct Info { public std.string name; }\n" + c);
        ASSERT_TRUE(r.ok) << c << ": " << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << c << ": " << r.cpp;
    }
}

TEST(ParamFormTranslation, WriteOfAnImportedFunctionCanHoldTheArgument)
{
    const TempDir dir;
    write_file(dir.path() / "lib.hot",
        "using <vector>;\nusing <string>;\nstruct Info { public std.string name; }\n"
        "std.vector<Info> all;\nvoid Drop() { all.clear(); }\n");
    for (const char* const body : {"all.clear();", "Drop();"})
    {
        const hotc::TranslateResult r = hotc::translate(temp_options(dir,
            "using <vector>;\nusing <string>;\nusing \"lib.hot\";\n"
            "class Foo { public void F(std.string s) { " + std::string(body) + " } }\n"));
        ASSERT_TRUE(r.ok) << body << ": " << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << body << ": " << r.cpp;
    }
}

TEST(ParamFormTranslation, NoCopyWhenTheCalledFunctionWritesNoSuchField)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nusing <string>;\nstruct Info { public std.string name; }\n"
        "class Foo { private std.vector<Info> infos; private int n;\n"
        "    public void F(std.string s) { A(); Fill(n); }\n"
        "    private void A() { n = 1; } private void Fill(ref int v) { } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "hot::In<std::string> __s")) << r.cpp;
}

// A module function and a static method get the copy in the body. The signature does not change.
TEST(ParamFormTranslation, StaticFunctionCopiesAnAliasedParameter)
{
    const std::string cases[] = {
        "std.vector<std.string> all;\nvoid F(std.string s) { all.clear(); }\n",
        "std.vector<std.string> all;\nvoid Drop() { all.clear(); }\nvoid F(std.string s) { Drop(); }\n",
        "class Foo { private static std.vector<std.string> all; public static void F(std.string s) { all.clear(); } }\n",
    };
    for (const std::string& c : cases)
    {
        const hotc::TranslateResult r = translate_text("using <vector>;\nusing <string>;\n" + c);
        ASSERT_TRUE(r.ok) << c << ": " << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << c << ": " << r.cpp;
        EXPECT_TRUE(has(r.cpp, "std::string s = ")) << c << ": " << r.cpp;
    }
}

TEST(ParamFormTranslation, StaticFunctionWithNoAliasingWriteKeepsTheReference)
{
    const hotc::TranslateResult r = translate_text(
        "using <vector>;\nusing <string>;\nstd.vector<std.string> all;\nint n;\n"
        "void F(std.string s) { n = 1; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "__s")) << r.cpp;
}

// A handle of a base class or of an interface can hold an object of a derived class (HOT-174).
TEST(ParamFormTranslation, HandleOfABaseOrInterfaceCanAliasAFieldOfTheDerivedClass)
{
    const std::string cases[] = {
        "class Base { } class Derived : Base { public Info keep; }\n"
        "class Foo { private Base b; public void F(Info s) { b = null; } }\n",
        "interface IThing { } class Impl : IThing { public Info keep; }\n"
        "class Foo { private IThing b; public void F(Info s) { b = null; } }\n",
    };
    for (const std::string& c : cases)
    {
        const hotc::TranslateResult r = translate_text("struct Info { public int n; }\n" + c);
        ASSERT_TRUE(r.ok) << c << ": " << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "> __s")) << c << ": " << r.cpp;
    }
}

// A callee writes an instance auto property: the module function and the static method copy (HOT-174).
TEST(ParamFormTranslation, AutoPropertyWrittenByACalleeAliasesTheParameter)
{
    const std::string holder =
        "class Holder { public std.vector<std.string> All { get; set; } public void Reset() { All = std.vector<std.string>(); } }\n";
    const std::string cases[] = {
        holder + "void M(Holder k, std.string s) { k.Reset(); }\n",
        holder + "class Foo { public static void S(Holder k, std.string s) { k.Reset(); } }\n",
    };
    for (const std::string& c : cases)
    {
        const hotc::TranslateResult r = translate_text("using <vector>;\nusing <string>;\n" + c);
        ASSERT_TRUE(r.ok) << c << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << c << r.cpp;
    }
}

TEST(ParamFormTranslation, AutoPropertyOfAnImportAliasesTheParameter)
{
    const TempDir dir;
    write_file(dir.path() / "lib.hot",
        "using <vector>;\nusing <string>;\n"
        "class Holder { public std.vector<std.string> All { get; set; } public void Reset() { All = std.vector<std.string>(); } }\n");
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using <string>;\nusing \"lib.hot\";\nvoid M(Holder k, std.string s) { k.Reset(); }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << r.cpp;
}

// A lambda parameter with the name of a field does not hide a write of the field in the same body.
TEST(ParamFormTranslation, LambdaParameterDoesNotHideAFieldWrite)
{
    const hotc::TranslateResult r = translate_text("using <vector>;\nusing <string>;\n"
        "class Foo { private std.vector<std.string> items;\n"
        "  public void F(std.string s) { Clr(); }\n"
        "  private void Clr() { auto f = (int items) => items + 1; items.clear(); } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << r.cpp;
}

// An enum parameter is a value: no body copy, also when a field of the same type is written (HOT-171).
// A string parameter in the same shape keeps the copy.
TEST(ParamFormTranslation, EnumParameterGetsNoBodyCopy)
{
    const hotc::TranslateResult r = translate_text("using <string>;\nenum Part : int { A, B }\n"
        "class Foo { private Part part; private std.string name;\n"
        "  public void F(Part p) { part = Part.B; }\n"
        "  public void G(std.string s) { name = \"x\"; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<Part> p")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::In<Part> __p")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << r.cpp;
}

// "f.M()" is no write of "f" when each script M writes nothing. A script M that writes, or a native M, keeps it (HOT-171).
TEST(ParamFormTranslation, ReadOnlyMethodCallIsNoWriteOfTheReceiver)
{
    const auto copies = [](const std::string& decls, const std::string& call)
    {
        const hotc::TranslateResult r = translate_text("using <string>;\n" + decls
            + "class Foo { private Holder next; private std.vector<std.string> v;\n"
              "  public void F(std.string s) { " + call + " } }\n");
        EXPECT_TRUE(r.ok) << r.diagnostics;
        return has(r.cpp, "hot::In<std::string> __s");
    };
    const std::string cls = "using <vector>;\nclass Holder { public std.string name; public int n; public int Tick() { return n; } }\n";
    const std::string st = "using <vector>;\nstruct Holder { public std.string name; public int n; public int Tick() { return n; } }\n";
    EXPECT_FALSE(copies(cls, "next.Tick();"));
    EXPECT_FALSE(copies(st, "next.Tick();"));
    EXPECT_TRUE(copies("using <vector>;\nclass Holder { public std.string name; public void Tick() { name = \"x\"; } }\n", "next.Tick();"));
    EXPECT_TRUE(copies("using <vector>;\nclass Holder { public std.string name; public void Tick() { Go(); }private void Go() { name = \"x\"; } }\n", "next.Tick();"));
    EXPECT_TRUE(copies(cls, "v.clear();")); // a native method can write
    // A virtual M: a derived class can override it (HOT-171 review).
    EXPECT_TRUE(copies("using <vector>;\nclass Holder { public std.string name; public virtual int Tick() { return 1; } }\n", "next.Tick();"));
    // Another script class with a writing method of the same name: all entries must read only.
    EXPECT_TRUE(copies(cls + "class Other { public std.string name; public void Tick() { name = \"y\"; } }\n", "next.Tick();"));
}

// 200 classes call a read only method: none of them copies.
TEST(ParamFormTranslation, TwoHundredClassesWithAReadOnlyCallHaveNoCopy)
{
    std::string text = "using <string>;\nclass Node { public std.string name; public int n; public int Tick() { return n; } }\n";
    for (int i = 0; i < 200; ++i)
        text += "class C" + std::to_string(i) + " { private Node next; public void F(std.string s) { next.Tick(); } }\n";
    const hotc::TranslateResult r = translate_text(text);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "> __s"));
}

// A callee that writes only its own plain value parameter copies it: the caller needs no copy (HOT-171).
// A "ref" callee and a virtual callee keep the copy in the caller.
TEST(ParamFormTranslation, CalleeThatCopiesItsParameterNeedsNoCopyInTheCaller)
{
    const auto copies = [](const std::string& writes, const std::string& param)
    {
        const hotc::TranslateResult r = translate_text("using <vector>;\nstruct M { public std.vector<float> a; }\n"
            "class Foo { public void F2(M m) { Writes(m); }\n" + writes + "}\n");
        EXPECT_TRUE(r.ok) << r.diagnostics;
        return has(r.cpp, "hot::In<M> __" + param);
    };
    EXPECT_FALSE(copies("  public void Writes(M w) { w.a[0] = 1.0f; }\n", "m"));
    EXPECT_TRUE(copies("  public void Writes(M w) { w.a[0] = 1.0f; }\n", "w")); // the callee has its copy
    EXPECT_TRUE(copies("  public void Writes(ref M w) { w.a[0] = 1.0f; }\n", "m"));
    EXPECT_TRUE(copies("  public virtual void Writes(M w) { w.a[0] = 1.0f; }\n", "m"));
}

// "field = p" of the same type with no other write of the field is a self assignment when p aliases the
// field: one copy only, made by the assignment (HOT-171).
TEST(ParamFormTranslation, PlainAssignmentOfTheParameterNeedsNoBodyCopy)
{
    const auto copies = [](const std::string& members, const std::string& param_text)
    {
        const hotc::TranslateResult r = translate_text("using <string>;\nusing <vector>;\n"
            "struct Node { public std.vector<Node> kids; }\n"
            "class Foo { private std.string name; private Node root;\n" + members + "}\n");
        EXPECT_TRUE(r.ok) << r.diagnostics;
        return has(r.cpp, param_text);
    };
    EXPECT_FALSE(copies("  public void Set(std.string s) { name = s; }\n", "hot::In<std::string> __s"));
    EXPECT_FALSE(copies("  public void Set(std.string s) { this.name = s; }\n", "hot::In<std::string> __s"));
    EXPECT_FALSE(copies("  public Foo(std.string s) { name = s; }\n", "std::string s"));
    EXPECT_TRUE(copies("  public void Set(std.string s) { name = s; name += \"x\"; }\n", "hot::In<std::string> __s"));
    EXPECT_TRUE(copies("  public void Set(std.string s) { name = s; Go(); }\n  private void Go() { name = \"y\"; }\n", "hot::In<std::string> __s"));
    // A type that can hold itself: p can be a part of the field, the assignment would free it.
    EXPECT_TRUE(copies("  public void Set(Node n) { root = n; }\n", "hot::In<Node> __n"));
}

// "f = p" is no alias write only when each plain write of f comes from p. A write from another parameter, from
// a lambda or from a recursive call can alias p too (HOT-171 review).
TEST(ParamFormTranslation, PlainAssignmentSkipNeedsEveryWriteFromTheSameParameter)
{
    const std::string cases[] = {
        "  public int Set(std.string p, std.string q) { items = p; items = q; return 0; }\n",
        "  public int Set(std.string p, std.string q) { items = p; var g = () => { items = q; }; return 0; }\n",
        "  public int Set(std.string p, std.string q) { var g = () => { items = p; }; return 0; }\n",
        "  public int Set(std.string p, int n) { items = p; if (n > 0) Set(items, n - 1); return 0; }\n",
        "  public int Set(std.string p, int n) { items = p; if (n > 0) Other(n); return 0; }\n"
        "  public void Other(int n) { Set(items, n - 1); }\n",
    };
    for (const std::string& c : cases)
    {
        const hotc::TranslateResult r = translate_text("using <string>;\nclass Foo { private std.string items;\n" + c + "}\n");
        ASSERT_TRUE(r.ok) << c << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __p")) << c << r.cpp;
    }
}

// A field that goes to a native function can be written there by "T&": a plain "f = p" does not hide it (HOT-171 review).
TEST(ParamFormTranslation, FieldPassedToANativeCallIsAnOtherWriteOfThePlainAssignment)
{
    const hotc::TranslateResult r = translate_text("using <string>;\nusing <vector>;\nusing <utility>;\n"
        "class Foo { private std.vector<std.string> items;\n"
        "  public int Set(std.vector<std.string> p) { items = p; std.swap(items, items); return 0; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::vector<std::string>> __p")) << r.cpp;
}

// A method that passes its field to a native function is no read only method: the native "T&" can write it
// (HOT-171 review).
TEST(ParamFormTranslation, MethodThatPassesAFieldToANativeCallIsNoReadOnlyMethod)
{
    const hotc::TranslateResult r = translate_text("using <string>;\nusing <vector>;\nusing <utility>;\n"
        "class Holder { public std.string name; public void Tick() { std.swap(name, name); } }\n"
        "class Foo { private Holder next; public int F(std.string s) { next.Tick(); return s[0]; } }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::string> __s")) << r.cpp;
}
