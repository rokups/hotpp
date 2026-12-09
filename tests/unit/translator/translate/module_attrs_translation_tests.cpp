// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the module attribute list: the STL entries, the removed "std" attribute and the old forms.
#include "hot/hotc_lib.h"
#include "std_entries.h"
#include "support/check_translate_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

using hotc::SourcePos;

using namespace check_translate_test;

namespace
{

const char* kDefaultHandle = "[native, default_handle(\"$std::shared_ptr<$T>\")] class *;\n";

} // namespace

TEST(ModuleAttrsTranslation, WithoutTheListTheNamespaceIsStd)
{
    const hotc::TranslateResult r = check_translate("", "    public std.string s;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::string s;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, PlainStdInAStubStaysLiteral)
{
    const hotc::TranslateResult r = check_translate("", "    public Mesh m;\n",
        {{"host.prelude", "[native, default_handle(\"std::shared_ptr<$T>\")] class *;\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::shared_ptr<Mesh> m;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, ABareSemicolonDoesNothing)
{
    const hotc::TranslateResult r = check_translate(";\n", "    public std.string s;\n", {{"host.prelude", ";\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::string s;")) << r.cpp;
}

// The attribute std("ns") is removed: each feature has its own entry.
TEST(ModuleAttrsTranslation, TheStdAttributeIsAnError)
{
    for (const char* text : {"[std(\"mystd\")];\n", "[std(\"not a name\")];\n"})
    {
        const hotc::TranslateResult r = check_translate("", "    public int x;\n", {{"host.prelude", text}});
        EXPECT_FALSE(r.ok);
        EXPECT_TRUE(has(r.diagnostics, "removed: write one lib(StdTypes.X, ...) entry per feature; run hotc --migrate for the hint"))
            << r.diagnostics;
    }
}

// A script name "std.x" is always the C++ name "std::x".
TEST(ModuleAttrsTranslation, ScriptStdIsAlwaysStd)
{
    const hotc::TranslateResult r = check_translate("using std;\n", "    public std.string s;\n    public void F() { this.s = std.to_string(3); }\n",
        {{"host.prelude", "[lib(StdTypes.String, type=\"mystd::string\"), lib(StdTypes.Move, type=\"mystd::move\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::string s;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::to_string(3)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "using namespace std;\n")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "mystd::string s;")) << r.cpp;
}

// The enum string helper returns the String entry type.
TEST(ModuleAttrsTranslation, EnumStringFollowsTheStringEntry)
{
    const hotc::TranslateResult r = check_translate("enum Mode { A, B }\n", "    public int x;\n",
        {{"host.prelude", "[lib(StdTypes.String, type=\"mock::string\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "static mock::string hot_enum_str(Mode v)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "const auto r = hot::enum_string(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return mock::string(r.data(), r.size());")) << r.cpp;
    const hotc::TranslateResult d = check_translate("enum Mode { A, B }\n", "    public int x;\n");
    ASSERT_TRUE(d.ok) << d.diagnostics;
    EXPECT_TRUE(has(d.cpp, "static std::string hot_enum_str(Mode v)")) << d.cpp;
}

TEST(ModuleAttrsTranslation, AnOtherAttributeIsAnError)
{
    const hotc::TranslateResult r = check_translate("", "    public int x;\n", {{"host.prelude", "[native];\n"}});
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'native' is not allowed in a module attribute list")) << r.diagnostics;
}

TEST(ModuleAttrsTranslation, TheAttributeStdIsValidOnlyInTheList)
{
    const hotc::TranslateResult r =
        check_translate("", "    public int x;\n", {{"host.prelude", "[std(\"mystd\"), native] class Foo2;\n"}});
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'std' is valid only on a module attribute list")) << r.diagnostics;
}

namespace
{

// The 1-based line and column of the first match of the text in the generated C++.
SourcePos pos_of(const std::string& text, const std::string& needle)
{
    const size_t at = text.find(needle);
    if (at == std::string::npos)
        return {0, 0};
    const int line = 1 + static_cast<int>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n'));
    return {line, static_cast<int>(at - (text.rfind('\n', at) + 1)) + 1};
}

// A string literal with "std::" is user text. It stays as it is, and the source map stays 1:1.
void expect_literal_is_kept(const std::vector<std::pair<std::string, std::string>>& preludes)
{
    const hotc::TranslateResult r = check_translate("",
        "    public int n = 0;\n    public void F() { std.string s = \"cost $std::x\"; this.n = 9; }\n", preludes);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "\"cost $std::x\"")) << r.cpp;
    // Script line 4: the "9" is at column 63, after the literal and the name "std.string".
    const SourcePos g = pos_of(r.cpp, "9;");
    ASSERT_GT(g.line, 0) << r.cpp;
    EXPECT_EQ(r.source_map.map_to_script(g.line, g.col), (SourcePos{4, 63})) << r.cpp;
    EXPECT_EQ(r.source_map.map_to_generated(4, 63), g) << r.cpp;
}

} // namespace

TEST(ModuleAttrsTranslation, ALiteralWithDollarStdKeepsItsTextInTheDefaultMode)
{
    expect_literal_is_kept({});
}

TEST(ModuleAttrsTranslation, ACppScriptStringWithDollarStdKeepsItsText)
{
    TempDir dir;
    write_file(dir.path() / "w.h", std::string("#include <string>\n") + kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir, "#include \"w.h\"\n"
                                                 "class A : public Widget { public: const char* s = \"cost $std::x\"; };\n");
    o.script_name = "t.cpp";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "\"cost $std::x\"")) << r.cpp;
}

// ---- the module attribute array: the template of the type "T[N]".

namespace
{

const char* kFixed = "[array(\"my::Fixed<$T, $N>\")];\n";

} // namespace

TEST(ModuleAttrsTranslation, TheArrayTypeIsStdArrayByDefault)
{
    const hotc::TranslateResult r = check_translate("", "    public int[3] a;\n    public void F() { int[2][4] b; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::array<int32_t, 3> a;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::array<std::array<int32_t, 4>, 2> b")) << r.cpp;
}

TEST(ModuleAttrsTranslation, TheArrayTemplateOfThePreludeIsTheDefault)
{
    const hotc::TranslateResult r = check_translate(
        "", "    public int[3] a;\n    public void F() { int[2][4] b; std.vector<int[2]> v; }\n", {{"host.prelude", kFixed}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "my::Fixed<int32_t, 3> a;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "my::Fixed<my::Fixed<int32_t, 4>, 2> b")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::vector<my::Fixed<int32_t, 2>> v")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::array")) << r.cpp;
}

TEST(ModuleAttrsTranslation, TheArrayTemplateInTheScriptOverridesThePreludeDefault)
{
    const hotc::TranslateResult r = check_translate(
        "[array(\"other::Arr<$N, $T>\")];\n", "    public int[3] a;\n", {{"host.prelude", kFixed}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "other::Arr<3, int32_t> a;")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "my::Fixed")) << r.cpp;
}

TEST(ModuleAttrsTranslation, TheArrayTemplateInTheScriptWorksAfterTheFirstUse)
{
    // The attribute list comes after the class. The parser reads the file again with the template.
    const hotc::TranslateResult r =
        check_translate("", "    public int[3] a;\n    public void F() { int[2] b; }\n}\n[array(\"my::Fixed<$T, $N>\")];\nclass Last {\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "my::Fixed<int32_t, 3> a;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "my::Fixed<int32_t, 2> b")) << r.cpp;
}

TEST(ModuleAttrsTranslation, ASyntaxErrorBeforeALateArrayAttributeIsReportedOnce)
{
    // The attribute list comes after the error. The parser reads the file twice, but the error appears once.
    const hotc::TranslateResult r = check_translate(
        "", "    public int[3] a;\n    public void F() { int y = ; }\n}\n[array(\"my::Fixed<$T, $N>\")];\nclass Last {\n");
    EXPECT_FALSE(r.ok);
    const std::string msg = "expected an expression";
    const size_t first = r.diagnostics.find(msg);
    ASSERT_NE(first, std::string::npos) << r.diagnostics;
    EXPECT_EQ(r.diagnostics.find(msg, first + 1), std::string::npos) << r.diagnostics;
    EXPECT_TRUE(has(r.diagnostics, "t.hot:4:")) << r.diagnostics;
}

TEST(ModuleAttrsTranslation, ANameThatStartsWithDollarTIsAnError)
{
    const hotc::TranslateResult r = check_translate("[array(\"my::Fixed<$Tag, $N>\")];\n", "    public int x;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "unknown '$' name")) << r.diagnostics;
    const hotc::TranslateResult n = check_translate("[array(\"my::Fixed<$T, $N1>\")];\n", "    public int x;\n");
    EXPECT_FALSE(n.ok);
    EXPECT_TRUE(has(n.diagnostics, "unknown '$' name")) << n.diagnostics;
}

// The old "$std::" of an attribute string is a literal "std::".
TEST(ModuleAttrsTranslation, DollarStdInTheArrayTemplateIsLiteralStd)
{
    const hotc::TranslateResult r = check_translate("[array(\"$std::array<$T, $N>\")];\n", "    public int[3] a;\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::array<int32_t, 3> a;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, ARepeatedArrayAttributeIsAnError)
{
    const hotc::TranslateResult one = check_translate(std::string(kFixed) + kFixed, "    public int x;\n");
    EXPECT_FALSE(one.ok);
    EXPECT_TRUE(has(one.diagnostics, "attribute 'array' is given twice in one file")) << one.diagnostics;
    const hotc::TranslateResult pre =
        check_translate("", "    public int x;\n", {{"a.prelude", std::string(kFixed) + kFixed}});
    EXPECT_FALSE(pre.ok);
    EXPECT_TRUE(has(pre.diagnostics, "attribute 'array' is given twice in one file")) << pre.diagnostics;
}

// A later prelude overrides the array template of an earlier prelude.
TEST(ModuleAttrsTranslation, ALaterPreludeOverridesTheArrayOfAnEarlierOne)
{
    const hotc::TranslateResult r = check_translate("", "    public int[3] a;\n",
        {{"a.prelude", kFixed}, {"b.prelude", "[array(\"$std::array<$T, $N>\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::array<int32_t, 3> a;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, AnArrayTemplateNeedsTheElementTypeAndTheSize)
{
    const hotc::TranslateResult no_n = check_translate("[array(\"my::Fixed<$T>\")];\n", "    public int x;\n");
    EXPECT_FALSE(no_n.ok);
    EXPECT_TRUE(has(no_n.diagnostics, "the array template needs '$N' (the size)")) << no_n.diagnostics;
    const hotc::TranslateResult no_t = check_translate("[array(\"my::Fixed<int, $N>\")];\n", "    public int x;\n");
    EXPECT_FALSE(no_t.ok);
    EXPECT_TRUE(has(no_t.diagnostics, "the array template needs '$T' (the element type)")) << no_t.diagnostics;
    const hotc::TranslateResult none = check_translate("[array(\"my::Fixed\")];\n", "    public int x;\n");
    EXPECT_FALSE(none.ok);
    EXPECT_TRUE(has(none.diagnostics, "the array template needs '$T' (the element type) and '$N' (the size)"))
        << none.diagnostics;
    const hotc::TranslateResult bad = check_translate("[array(\"my::Fixed<$T, $N, $X>\")];\n", "    public int x;\n");
    EXPECT_FALSE(bad.ok);
    EXPECT_TRUE(has(bad.diagnostics, "unknown '$' name")) << bad.diagnostics;
}

TEST(ModuleAttrsTranslation, TheAttributeArrayNeedsOneArgument)
{
    const hotc::TranslateResult r = check_translate("[array];\n", "    public int x;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'array' takes 1 arguments")) << r.diagnostics;
}

TEST(ModuleAttrsTranslation, TheAttributeArrayIsValidOnlyInTheList)
{
    const hotc::TranslateResult r =
        check_translate("", "    public int x;\n", {{"host.prelude", "[array(\"my::Fixed<$T, $N>\"), native] class Foo2;\n"}});
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'array' is valid only on a module attribute list")) << r.diagnostics;
}

// The entries and the bare stubs: a second library next to std.
namespace
{
// A script with a second library "lib2" in its header. A namespace alias does not work here: the
// decl query of the translator finds the declarations of a real namespace only.
hotc::TranslateResult translate_lib2(const std::string& script, const std::vector<std::pair<std::string, std::string>>& preludes = {})
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "lib2.h",
            "#include <array>\n#include <cstddef>\n#include <map>\n#include <vector>\n"
            "namespace lib2 { template <class T, class A = std::allocator<T>> struct vector : std::vector<T, A> {};\n"
            "template <class T, std::size_t N> struct array : std::array<T, N> {};\n"
            "template <class T> void pick() {}\ninline vector<int> items() { return {}; }\n"
            "struct Holder { vector<int> items; };\ninline Holder holder() { return {}; }\n"
            "inline std::map<int, vector<int>> table() { return {}; } }\n"
            "namespace lib5 { using namespace lib2; }\n"
            "namespace lib3 { template <class T> struct vector : std::vector<T> {}; }\n");
    }
    hotc::TranslateOptions o = temp_options(*dir, "using <vector>;\nusing \"lib2.h\";\n" + script);
    o.preludes = preludes;
    return hotc::translate(o);
}
} // namespace

// A bare stub with the note "checked" gives the bounds check of a type that the user writes. The
// Array entry gives the check of an array template with a non-type parameter.
TEST(ModuleAttrsTranslation, BareCheckedStubAndArrayEntryGiveTheBoundsCheck)
{
    const hotc::TranslateResult r = translate_lib2("[lib(StdTypes.Array, type=\"lib2::array<{T}, {N}>\")];\n"
        "[native, checked] lib2.vector;\nclass Foo {\n"
        "    public std.vector<int> a;\n    public lib2.vector<int> b;\n    public lib2.array<int, 2> c;\n"
        "    public int F() { return this.b[0] + this.a[0] + this.c[1]; }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::vector<int32_t> a;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "lib2::vector<int32_t> b;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib2::vector<A...>>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib2::array<T, N>>")) << r.cpp;
}

// The trait of a bare stub that names the type of an entry needs the header of the entry: the unit
// gets it also when the script does not use the entry (a vector only as a native return type).
TEST(ModuleAttrsTranslation, BareCheckedStubOfAnEntryTypeIncludesTheEntryHeader)
{
    TempDir dir;
    write_file(dir.path() / "lib4.h", "#include <vector>\nnamespace lib4 { template <class T> struct vector : std::vector<T> {}; }\n");
    hotc::TranslateOptions o = temp_options(dir, "class Foo {\n    public int n;\n}\n");
    o.preludes = {{"host.prelude", "[lib(StdTypes.Vector, type=\"lib4::vector<{T}>\", header=\"<lib4.h>\")];\n"
                                   "[native, checked] lib4.vector;\n"}};
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib4::vector<A...>>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "#include <lib4.h>")) << r.cpp;
}

TEST(ModuleAttrsTranslation, BareCheckedStubWithoutTheDeclarationsWritesNoSpec)
{
    const hotc::TranslateResult r = translate_lib2("[native, checked] nolib.vector;\nclass Foo {\n    public int n;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "nolib")) << r.cpp;
}

TEST(ModuleAttrsTranslation, WithoutAStubAnOtherVectorHasNoSpec)
{
    const hotc::TranslateResult r = translate_lib2("class Foo {\n    public lib2.vector<int> b;\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_FALSE(has(r.cpp, "checked_index< ::lib2")) << r.cpp;
}

// A later prelude overrides an earlier one, and the script overrides the preludes. The entry
// Vector gives "T[]", the bounds check and the free-of-code trait.
TEST(ModuleAttrsTranslation, EntryInTheScriptOverridesThePreludes)
{
    const hotc::TranslateResult r = translate_lib2(
        "[lib(StdTypes.Vector, type=\"lib3::vector<{T}>\")];\nclass Foo {\n    public int[] xs;\n}\n",
        {{"a.prelude", "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\")];\n"},
            {"b.prelude", "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "lib3::vector<int32_t> xs")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib3::vector<A...>>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "struct holds_no_code< ::lib3::vector<A...>> : holds_no_code<typename ::lib3::vector<A...>::value_type>"))
        << r.cpp;
    EXPECT_FALSE(has(r.cpp, "lib2::vector")) << r.cpp;
}

// The generated file includes the header of an entry only when the script uses the entry.
TEST(ModuleAttrsTranslation, OnlyTheHeadersOfUsedEntriesAreIncluded)
{
    const std::vector<std::pair<std::string, std::string>> prelude = {{"a.prelude",
        "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\", header=\"<list>\"), "
        "lib(StdTypes.Deque, type=\"lib2::deque<{T}>\", header=\"<forward_list>\"), "
        "lib(StdTypes.Optional, type=\"std::optional<{T}>\", header=\"<deque>\")];\n"}};
    const hotc::TranslateResult used =
        translate_lib2("class Foo {\n    public int[] xs;\n    public int? o;\n}\n", prelude);
    ASSERT_TRUE(used.ok) << used.diagnostics;
    EXPECT_TRUE(has(used.cpp, "#include <list>")) << used.cpp;
    EXPECT_TRUE(has(used.cpp, "#include <deque>")) << used.cpp;
    EXPECT_FALSE(has(used.cpp, "<forward_list>")) << used.cpp;
    const hotc::TranslateResult unused = translate_lib2("class Foo {\n    public int n;\n}\n", prelude);
    ASSERT_TRUE(unused.ok) << unused.diagnostics;
    EXPECT_FALSE(has(unused.cpp, "#include <list>")) << unused.cpp;
    EXPECT_FALSE(has(unused.cpp, "<forward_list>")) << unused.cpp;
    // Two headers need a "#line" after them: the line of the runtime include does not change.
    const std::string rt = "\n#include \"hot/runtime.h\"";
    const size_t line = std::count(unused.cpp.begin(), unused.cpp.begin() + unused.cpp.find(rt), '\n') + 2;
    EXPECT_TRUE(has(used.cpp, "\n#line " + std::to_string(line) + " \"")) << used.cpp;
}

// The trait of an entry needs the header of the entry. The generated file writes the trait only
// when the script uses the entry, because only then it includes the header (HOT-157).
TEST(ModuleAttrsTranslation, OnlyUsedEntriesGiveTraits)
{
    const std::vector<std::pair<std::string, std::string>> prelude = {
        {"a.prelude", "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\"), lib(StdTypes.Optional, type=\"lib3::vector<{T}>\")];\n"}};
    const hotc::TranslateResult r = translate_lib2("class Foo {\n    public int[] xs;\n}\n", prelude);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib2::vector<A...>>")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "lib3")) << r.cpp;
}

// A "var" local from a native call has no written type. The probe gives the head of its type, so
// a vector of the entry type uses the entry and keeps the bounds check (HOT-161).
TEST(ModuleAttrsTranslation, InferredLocalOfTheEntryTypeUsesTheEntry)
{
    const hotc::TranslateResult r = translate_lib2("class Foo {\n"
        "    public int F() { var v = lib2.items(); return v[0]; }\n}\n",
        {{"a.prelude", "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\", header=\"<list>\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib2::vector<A...>>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "#include <list>")) << r.cpp;
}

// An index or a foreach directly on a native expression has no written type either. The probe gives
// the head of the receiver, so the entry keeps the bounds check (HOT-161).
TEST(ModuleAttrsTranslation, NativeReceiverOfAnIndexOrAForeachUsesTheEntry)
{
    const std::vector<std::pair<std::string, std::string>> prelude = {
        {"a.prelude", "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\", header=\"<list>\")];\n"}};
    for (const char* body : {"return lib2.items()[0];", "var h = lib2.holder(); return h.items[0];",
             "int n = 0; foreach (var x in lib2.items()) { n += x; } return n;",
             "var m = lib2.table(); return m[1][0];"})
    {
        const hotc::TranslateResult r =
            translate_lib2(std::string("class Foo {\n    public int F() { ") + body + " }\n}\n", prelude);
        ASSERT_TRUE(r.ok) << body << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib2::vector<A...>>")) << body << r.cpp;
        EXPECT_TRUE(has(r.cpp, "#include <list>")) << body << r.cpp;
    }
}

// The head of a written type follows "using ns;" of the script and a C++ "using namespace" (HOT-161).
TEST(ModuleAttrsTranslation, WrittenTypeAfterAUsingDirectiveUsesTheEntry)
{
    const std::vector<std::pair<std::string, std::string>> prelude = {
        {"a.prelude", "[lib(StdTypes.Vector, type=\"lib2::vector<{T}>\", header=\"<list>\")];\n"}};
    for (const char* script : {"using lib2;\nclass Foo {\n    public vector<int> b;\n"
                               "    public int F() { return this.b[0]; }\n}\n",
             "class Foo {\n    public lib5.vector<int> b;\n    public int F() { return this.b[0]; }\n}\n"})
    {
        const hotc::TranslateResult r = translate_lib2(script, prelude);
        ASSERT_TRUE(r.ok) << r.diagnostics;
        EXPECT_TRUE(has(r.cpp, "struct checked_index< ::lib2::vector<A...>>")) << script << r.cpp;
        EXPECT_TRUE(has(r.cpp, "#include <list>")) << script << r.cpp;
    }
}

TEST(ModuleAttrsTranslation, SharedPtrEntriesGiveTheWeakPtrAndMakeShared)
{
    const hotc::TranslateResult r = check_translate(
        "[lib(StdTypes.SharedPtr, type=\"mystd::shared_ptr<{T}>\"), lib(StdTypes.WeakPtr, type=\"mystd::weak_ptr<{T}>\"), "
        "lib(StdTypes.MakeShared, type=\"mystd::make_shared<{T}>\")];\n[native, handle(\"mystd::shared_ptr<{T}>\")] class Mesh;\n",
        "    public Weak<Mesh> w;\n    public Mesh m;\n    public void Make() { this.m = new Mesh(); this.w = this.m; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "mystd::weak_ptr<Mesh> w;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "mystd::make_shared<Mesh>()")) << r.cpp;
}

TEST(ModuleAttrsTranslation, WithoutEntriesAnOtherSharedPtrHasNoWeakHandle)
{
    const hotc::TranslateResult r = check_translate(
        "[native, handle(\"mystd::shared_ptr<$T>\")] class Mesh;\n", "    public Weak<Mesh> w;\n");
    EXPECT_FALSE(r.ok) << r.cpp;
}

TEST(ModuleAttrsTranslation, EntryErrors)
{
    struct Case
    {
        const char* stubs;
        const char* msg;
    };
    for (const Case& c : {Case{"[lib(\"eastl\")];\n", "'lib(\"eastl\")' is removed"},
             Case{"[ptr_args(\"std::get\")];\n", "run hotc --migrate"},
             Case{"[lib(StdTypes.Vector, type=\"my::Vec<{X}>\")];\n", "unknown placeholder '{X}'"},
             Case{"[lib(StdTypes.Vector, type=\"my::Vec<{T}>\"), lib(StdTypes.Vector, type=\"my::Vec<{T}>\")];\n",
                 "the entry StdTypes.Vector is given twice in one file"}})
    {
        const hotc::TranslateResult r = check_translate(c.stubs, "    public int n;\n");
        EXPECT_FALSE(r.ok) << c.stubs;
        EXPECT_TRUE(has(r.diagnostics, c.msg)) << r.diagnostics;
    }
}

// A bare stub with the note "ptr_args" names a function template that takes types: a plain
// counted class there is the counted pointer.
TEST(ModuleAttrsTranslation, BarePtrArgsStubMakesAFunctionTemplateTakeTypes)
{
    const hotc::TranslateResult r = translate_lib2(
        "[native, ptr_args] lib2.pick;\nclass Node { }\nclass Foo {\n    public void F() { lib2.pick<Node>(); }\n}\n");
    EXPECT_FALSE(has(r.diagnostics, "is a type, not a function template")) << r.diagnostics;
}

// The note must fit the kind of the name that the probe finds.
TEST(ModuleAttrsTranslation, NoteThatDoesNotFitTheKindIsAnError)
{
    const hotc::TranslateResult t = translate_lib2("[native, ptr_args] lib2.vector;\nclass Foo {\n    public int n;\n}\n");
    EXPECT_FALSE(t.ok);
    EXPECT_TRUE(has(t.diagnostics, "'ptr_args' on 'lib2::vector': it is a type, not a function template")) << t.diagnostics;
    const hotc::TranslateResult f = translate_lib2("[native, checked] lib2.pick;\nclass Foo {\n    public int n;\n}\n");
    EXPECT_FALSE(f.ok);
    EXPECT_TRUE(has(f.diagnostics, "'checked' on 'lib2::pick': it is a function template, not a type")) << f.diagnostics;
    const hotc::TranslateResult o = translate_lib2("[native, checked] lib2.array;\nclass Foo {\n    public int n;\n}\n");
    EXPECT_FALSE(o.ok);
    EXPECT_TRUE(has(o.diagnostics, "use the entry StdTypes.Array")) << o.diagnostics;
}

// The entries Format and Formatter: an interpolated string and the formatter of an enum.
TEST(ModuleAttrsTranslation, FormatAndFormatterEntries)
{
    TempDir dir;
    write_file(dir.path() / "myfmt.h",
        "namespace myfmt { template <class T> struct formatter {}; template <class... A> int format(A&&...) { return 0; } }\n");
    hotc::TranslateOptions o = temp_options(dir,
        "enum Mode { A, B }\nclass Foo {\n    public string F(Mode m) { return $\"{m}\"; }\n}\n");
    o.preludes = {{"host.prelude", "[lib(StdTypes.Format, type=\"myfmt::format\", header=\"<myfmt.h>\"), "
                                   "lib(StdTypes.Formatter, type=\"myfmt::formatter<{T}>\", header=\"<myfmt.h>\")];\n"}};
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "#include <myfmt.h>")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "#include <format>")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "HOT_ENUM_FORMATTER_AS(myfmt::formatter<Mode>, myfmt::formatter<std::string_view>, Mode)"))
        << r.cpp;
}

// ---- the module attribute optional: the namespace of "T?" and "null" for a "T?".

namespace
{

const char* kFake = "[optional(\"fake\")];\n";
const char* kOptShared = "[native, default_handle(\"$std::shared_ptr<$T>\")] class *;\n";
const char* kOptNode = "class Node { public Node next; public int v; }\n";
const char* kOptBody =
    "    public int? o;\n    public void F(int? p) { int? l = p; this.o = null; }\n    public void G(Node n) { var x = n?.v; }\n";

std::string opt_head(const char* attrs)
{
    return std::string(attrs) + kOptShared + kOptNode;
}

} // namespace

TEST(ModuleAttrsTranslation, TheOptionalTypeIsStdOptionalByDefault)
{
    const hotc::TranslateResult r = check_translate(opt_head(""), kOptBody);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::optional<int32_t> o;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::In<std::optional<int32_t>> p")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::optional<int32_t> l = p;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "o = std::nullopt;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access(n, ")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "hot::safe_access<")) << r.cpp;
}

TEST(ModuleAttrsTranslation, TheOptionalAttributeSetsTheNamespace)
{
    const hotc::TranslateResult r = check_translate(opt_head(kFake), kOptBody);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "fake::optional<int32_t> o;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::In<fake::optional<int32_t>> p")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "fake::optional<int32_t> l = p;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "o = fake::nullopt;")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "hot::safe_access<fake::optional>(n, ")) << r.cpp;
}

TEST(ModuleAttrsTranslation, TheOptionalAttributeInAPrelude)
{
    const hotc::TranslateResult r =
        check_translate("", "    public int? o;\n", {{"host.prelude", "[optional(\"ea\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "ea::optional<int32_t> o;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, ALaterPreludeOverridesTheOptionalOfAnEarlierOne)
{
    const hotc::TranslateResult r = check_translate(
        "", "    public int? o;\n", {{"a.prelude", "[optional(\"one\")];\n"}, {"b.prelude", "[optional(\"two\")];\n"}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "two::optional<int32_t> o;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, TheScriptOverridesTheOptionalOfThePrelude)
{
    const hotc::TranslateResult r =
        check_translate("[optional(\"mine\")];\n", "    public int? o;\n", {{"host.prelude", kFake}});
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "mine::optional<int32_t> o;")) << r.cpp;
}

TEST(ModuleAttrsTranslation, AnEmptyOptionalNameIsAnError)
{
    const hotc::TranslateResult r = check_translate("[optional(\"\")];\n", "    public int x;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "is not a C++ namespace name")) << r.diagnostics;
}

TEST(ModuleAttrsTranslation, ARepeatedOptionalAttributeIsAnError)
{
    const hotc::TranslateResult one = check_translate(std::string(kFake) + kFake, "    public int x;\n");
    EXPECT_FALSE(one.ok);
    EXPECT_TRUE(has(one.diagnostics, "attribute 'optional' is given twice in one file")) << one.diagnostics;
    const hotc::TranslateResult pre = check_translate("", "    public int x;\n", {{"a.prelude", std::string(kFake) + kFake}});
    EXPECT_FALSE(pre.ok);
    EXPECT_TRUE(has(pre.diagnostics, "attribute 'optional' is given twice in one file")) << pre.diagnostics;
}

TEST(ModuleAttrsTranslation, TheAttributeOptionalNeedsOneArgument)
{
    const hotc::TranslateResult r = check_translate("[optional];\n", "    public int x;\n");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'optional' takes 1 arguments")) << r.diagnostics;
}

TEST(ModuleAttrsTranslation, TheAttributeOptionalIsValidOnlyInTheList)
{
    const hotc::TranslateResult r =
        check_translate("", "    public int x;\n", {{"host.prelude", "[optional(\"fake\"), native] class Foo2;\n"}});
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(has(r.diagnostics, "attribute 'optional' is valid only on a module attribute list")) << r.diagnostics;
}

TEST(ModuleAttrsTranslation, NullInComparisonCoalesceAndNonNullUsesTheOptionalNamespace)
{
    const hotc::TranslateResult r = check_translate(kFake,
        "    public int? o;\n    public bool A() { return o == null; }\n    public int B() { return o ?? 5; }\n   \n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "fake::nullopt")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::nullopt")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::optional")) << r.cpp;
}

TEST(ModuleAttrsTranslation, ANameOptionalStaysAVariableAndAType)
{
    const hotc::TranslateResult r = check_translate(kFake,
        "    public int optional = 3;\n    public void F() { int? o = null; this.optional = 4; }\n}\nclass optional2 {\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "fake::optional<int32_t> o")) << r.cpp;
    const hotc::TranslateResult t = check_translate("struct optional { public int x; }\n", "    public optional v;\n    public optional? w;\n");
    ASSERT_TRUE(t.ok) << t.diagnostics;
}

// ---- the helper entries (Get, MakeTuple, MakePair, Apply, Move, Forward, Addressof, Data)

namespace
{

// "eastl" and "mock" are aliases of std, so the probe compiles the redirected names.
const char* kHelpersHeader =
    "#include <array>\n#include <deque>\n#include <exception>\n#include <format>\n#include <functional>\n"
    "#include <iterator>\n#include <list>\n#include <map>\n#include <memory>\n#include <optional>\n#include <span>\n"
    "#include <string>\n#include <tuple>\n#include <unordered_map>\n#include <utility>\n#include <vector>\n"
    "namespace eastl = std;\nnamespace mock = std;\n"
    "struct Taker { virtual ~Taker() {} virtual void Take(std::string&& s) {} };\n";
const char* kHelpersScript =
    "using \"w.h\";\nclass A : Taker {\n    public std.map<int, int> m;\n"
    "    public int Score(int x) { return x; }\n    public int Score(float x) { return 1; }\n"
    "    public void F() { foreach (ref var (k, v) in this.m) v += 1; var g = () => { this.m.clear(); }; g(); }\n}\n"
    "class B : A {\n    public B() : base() { }\n}\n";

hotc::TranslateResult translate_helpers(const std::string& prelude)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHelpersHeader);
    hotc::TranslateOptions o = temp_options(dir, kHelpersScript);
    if (!prelude.empty())
        o.preludes = {{"host.prelude", prelude}};
    return hotc::translate(o);
}

} // namespace

// The default helper text is the std function.
TEST(ModuleAttrsTranslation, HelperEntriesDefaultToStd)
{
    const hotc::TranslateResult r = translate_helpers("");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "(__self, std::forward<decltype(x)>(x))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::get<1>(__it")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "Taker::Take(std::move(a0))")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "eastl::")) << r.cpp;
}

// The user-visible helper text follows the entries.
TEST(ModuleAttrsTranslation, HelperEntriesRedirectTheHelpers)
{
    const hotc::TranslateResult r = translate_helpers(
        "[lib(StdTypes.Move, type=\"eastl::move\"), lib(StdTypes.Get, type=\"eastl::get\"), "
        "lib(StdTypes.Forward, type=\"eastl::forward\"), lib(StdTypes.Tuple, type=\"eastl::tuple<{Args}>\"), "
        "lib(StdTypes.Pair, type=\"eastl::pair<{A}, {B}>\")];\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "(__self, eastl::forward<decltype(x)>(x))")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::get<1>(__it")) << r.cpp; // the range is a std.map: see the next test
    EXPECT_TRUE(has(r.cpp, "Taker::Take(eastl::move(a0))")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "std::forward<decltype(x)>(x)")) << r.cpp;
}

// A "ref" destructure of a std element writes literal "std::get": the Get entry does not take a std
// pair. An element of another library reads the Get entry.
TEST(ModuleAttrsTranslation, RefDestructureGetFollowsTheElementLibrary)
{
    TempDir dir;
    write_file(dir.path() / "w.h", "#include <map>\n#include <tuple>\n#include <vector>\nnamespace eastl = std;\n");
    hotc::TranslateOptions o = temp_options(dir,
        "using \"w.h\";\nclass A {\n    public std.map<int, int> m;\n    public eastl.map<int, int> e;\n"
        "    public void F(std.vector<std.tuple<int, int>> p) {\n"
        "        foreach (ref var (k, v) in this.m) v += 1;\n"
        "        foreach (ref var (k, v) in this.e) v += 2;\n"
        "        foreach (ref var (k, v) in p) v += 3;\n"
        "        eastl.map<int, int> loc = this.e;\n"
        "        foreach (ref var (k, v) in loc) v += 4;\n    }\n}\n");
    o.preludes = {{"host.prelude", "[lib(StdTypes.Get, type=\"eastl::get\")];\n"}};
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "std::get<1>(__it0.ref()) += 1")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "eastl::get<1>(__it1.ref()) += 2")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::get<1>(__it2.ref()) += 3")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "eastl::get<1>(__it3.ref()) += 4")) << r.cpp;
}

// The runtime-internal code (the capture block of a lambda, the shell construction and the plan
// of the super arguments) matches the std types of the runtime. It stays literal "std::" when all
// 27 entries name another library.
TEST(ModuleAttrsTranslation, RuntimeInternalCodeStaysStd)
{
    const hotc::StdEntries defaults = hotc::StdEntries::defaults();
    std::string prelude = "[";
    for (size_t i = 0; i < hotc::kStdTypesCount; ++i)
    {
        std::string type = defaults.entry[i].text;
        type = type.rfind("std::", 0) == 0 ? "mock::" + type.substr(5) : "mock::span<{T}>"; // Span: hot::span
        prelude += std::string(i ? ", " : "") + "lib(StdTypes." + std::string(hotc::kStdTypesNames[i]) + ", type=\"" + type + "\")";
    }
    const hotc::TranslateResult r = translate_helpers(prelude + "];\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(has(r.cpp, "mock::forward<decltype(x)>(x)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "= std::get<0>(__c)")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "return std::make_pair(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::apply(")) << r.cpp;
    EXPECT_TRUE(has(r.cpp, "std::forward<A>(a)...")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "mock::tuple<>")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "mock::make_pair")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "mock::make_tuple")) << r.cpp;
    EXPECT_FALSE(has(r.cpp, "mock::apply")) << r.cpp;
}
