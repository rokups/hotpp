// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Translation tests of script imports (S20a, design 4.5 and 4.10): "using "parent.hot";" adds the
// classes of another script module to the generation. The child can derive from them.
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <set>
#include <string>

namespace
{

using namespace translator_test;

const char* kParent =
    "using \"w.h\";\n"
    "class Base : Widget {\n"
    "    public int hp = 1;\n"
    "    public virtual int Power() { return 1; }\n"
    "}\n";

const char* kChild =
    "using \"base.hot\";\n"
    "class Kid : Base {\n"
    "    public override int Power() { return 2; }\n"
    "}\n";

hotc::TranslateOptions options(const TempDir& dir, const std::string& parent)
{
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir, kChild);
    o.modules.emplace_back("base.hot", parent);
    return o;
}

// The child derives from the class of the imported module. The copied declarations of the parent
// name the generated file: a body edit of the parent does not change the text of the child.
TEST(ScriptImportTranslation, ChildDerivesFromAClassOfAnotherModule)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(options(dir, kParent));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("struct Kid_Shell"), std::string::npos);
    EXPECT_NE(r.cpp.find("&Base_record"), std::string::npos) << "the child record points to the parent record";
    EXPECT_EQ(r.cpp.find("#line 4 \"base.hot\""), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("\"base.hot\""), std::string::npos) << "an include of the import names the generated file";
    EXPECT_NE(r.cpp.find("#line 3 \"t.hot\""), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("#include \"base.hot\""), std::string::npos) << "a script import is not a C++ include";
    EXPECT_NE(r.slots_out.find("Base::Power"), std::string::npos) << r.slots_out;
}

// The source map has segments for the imported script too. The file number tells the script.
TEST(ScriptImportTranslation, SourceMapHasSegmentsOfTheImportedScript)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(options(dir, kParent));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string child = kChild, parent = kParent;
    ASSERT_EQ(r.source_map.files().size(), 1u);
    EXPECT_EQ(r.source_map.files()[0].name, "base.hot");
    EXPECT_EQ(r.source_map.files()[0].text, parent);
    ASSERT_EQ(r.imports.size(), 1u);
    EXPECT_EQ(r.imports[0].first, "base.hot");
    size_t imported = 0, main = 0;
    for (const hotc::SourceSegment& s : r.source_map.segments())
    {
        if (s.file == 0)
        {
            ++main;
            EXPECT_LE(s.script_begin + s.script_len, child.size());
        }
        else
        {
            ++imported;
            EXPECT_EQ(s.file, 1u);
            EXPECT_LE(s.script_begin + s.script_len, parent.size());
        }
    }
    EXPECT_GT(main, 0u);
    EXPECT_GT(imported, 0u);
}

// A generated position of the imported script maps back to the real line and column of that
// script. map_to_script() gives no value for it, because it is not in the main script.
TEST(ScriptImportTranslation, LocateGivesTheImportedFileLineAndColumn)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(options(dir, kParent));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // kParent line 4: "    virtual int Power() { return 1; }". The name "Power" is at column 24.
    const auto gen = r.source_map.map_to_generated(1, 4, 24);
    ASSERT_TRUE(gen.has_value());
    const auto loc = r.source_map.locate(gen->line, gen->col);
    ASSERT_TRUE(loc.has_value());
    EXPECT_EQ(loc->file, 1u);
    EXPECT_EQ(loc->pos.line, 4);
    EXPECT_EQ(loc->pos.col, 24);
    EXPECT_FALSE(r.source_map.map_to_script(gen->line, gen->col).has_value());
    // The same position in the main script does not hit the imported segment.
    EXPECT_FALSE(r.source_map.map_to_generated(3, 24).has_value() && r.source_map.map_to_generated(3, 24) == gen);
    // The main script still maps. kChild line 3: "    public override int Power() { return 2; }".
    const auto mg = r.source_map.map_to_generated(3, 25);
    ASSERT_TRUE(mg.has_value());
    const auto mloc = r.source_map.locate(mg->line, mg->col);
    ASSERT_TRUE(mloc.has_value());
    EXPECT_EQ(mloc->file, 0u);
    EXPECT_EQ(mloc->pos.line, 3);
}

// A translator error in the imported script names its file, line and column and shows its line.
TEST(ScriptImportTranslation, TranslatorErrorHasRealFileLineColumnAndSnippet)
{
    TempDir dir;
    const std::string bad = "using \"w.h\";\nclass Base : Widget {\n    public int hp = 1;\n    public int hp = 2;\n}\n";
    const hotc::TranslateResult r = hotc::translate(options(dir, bad));
    ASSERT_FALSE(r.ok);
    ASSERT_EQ(r.imports.size(), 1u) << "the imports are there also when the translation fails";
    const std::string out = hotc::rewrite_translator_diagnostic(r.diagnostics, hotc::script_texts("t.hot", kChild, r));
    EXPECT_NE(out.find("base.hot:4:16: error:"), std::string::npos) << out;
    EXPECT_NE(out.find("    4 |     public int hp = 2;\n"), std::string::npos) << out;
}

// An error in the imported script names the file and the line of that script.
TEST(ScriptImportTranslation, ErrorInTheImportNamesItsFile)
{
    TempDir dir;
    const std::string bad = "using \"w.h\";\nclass Base : Widget {\n    public int hp = 1;\n    public int hp = 2;\n}\n";
    const hotc::TranslateResult r = hotc::translate(options(dir, bad));
    ASSERT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("base.hot:4:"), std::string::npos) << r.diagnostics;
}

// The import is read from the directory of the script when TranslateOptions::modules has no text.
TEST(ScriptImportTranslation, ImportFromDisk)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    // A copied struct keeps the lines of the import. The copied class names the generated file.
    write_file(dir.path() / "base.hot", std::string(kParent) + "struct Pt {\n    public int v = 1;\n}\n");
    hotc::TranslateOptions o = temp_options(dir, kChild);
    o.script_name = (dir.path() / "t.hot").string();
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The "#line" directive of the struct has the path of the import. On Windows the path can have "/" or
    // "\\" (a C string) for each "\". The test changes both to "/" before the search.
    const std::filesystem::path base = dir.path() / "base.hot";
    std::string cpp;
    for (size_t i = 0; i < r.cpp.size(); ++i)
    {
        if (r.cpp[i] != '\\')
            cpp += r.cpp[i];
        else
        {
            cpp += '/';
            if (i + 1 < r.cpp.size() && r.cpp[i + 1] == '\\')
                ++i;
        }
    }
    const bool found = cpp.find(base.generic_string() + "\"") != std::string::npos;
    EXPECT_TRUE(found) << base.generic_string() << "\n" << r.cpp.substr(0, 2000);
}

// An import of an import is read from the directory of the script that imports it.
// One file through two relative paths is one module.
TEST(ScriptImportTranslation, NestedImportIsRelativeToItsImporter)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    std::filesystem::create_directories(dir.path() / "lib");
    std::filesystem::create_directories(dir.path() / "app");
    write_file(dir.path() / "lib" / "base.hot", kParent);
    write_file(dir.path() / "lib" / "mid.hot", "using \"base.hot\";\nclass Mid : Base { }\n");
    hotc::TranslateOptions o = temp_options(dir,
        "using \"../lib/mid.hot\";\n"
        "using \"../lib/base.hot\";\n"
        "class Kid : Mid {\n"
        "    public override int Power() { return 2; }\n"
        "}\n");
    o.script_name = (dir.path() / "app" / "t.hot").string();
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.imports.size(), 2u);
}

// The unit name rule (doc/module-level.md). The host gives the unit name of the main script. Without
// it, the name is the stem. An import found next to its importer gets the directory of the importer
// unit and the import path, without ".hot". AOT code and other code give the same names.
TEST(ScriptImportTranslation, AotAndOtherCodeGiveTheSameUnitNames)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    std::filesystem::create_directories(dir.path() / "lib");
    std::filesystem::create_directories(dir.path() / "app");
    write_file(dir.path() / "lib" / "base.hot", std::string(kParent) + "int Twice(int v) { return v * 2; }\n");
    write_file(dir.path() / "lib" / "mid.hot", "using \"./base.hot\";\nclass Mid : Base { }\n");
    for (const bool aot : {false, true})
        for (const std::string& unit : {std::string("game/app/t"), std::string()})
        {
            hotc::TranslateOptions o = temp_options(dir,
                "using \"../lib/base.hot\";\n"
                "using \"../lib/mid.hot\";\n"
                "class Kid : Mid {\n"
                "    public override int Power() { return Twice(2); }\n"
                "}\n");
            o.script_name = (dir.path() / "app" / "t.hot").string();
            o.unit_name = unit;
            o.aot = aot;
            const hotc::TranslateResult r = hotc::translate(o);
            ASSERT_TRUE(r.ok) << r.diagnostics;
            const std::string root = unit.empty() ? std::string("../lib/") : std::string("game/lib/");
            EXPECT_EQ(r.unit, unit.empty() ? std::string("t") : unit);
            ASSERT_EQ(r.import_hashes.size(), 2u) << aot;
            EXPECT_EQ(r.import_hashes[0].first, root + "base") << aot;
            EXPECT_EQ(r.import_hashes[1].first, root + "mid") << aot;
            EXPECT_NE(r.cpp.find("hot::unit_ref(\"" + root + "base\")"), std::string::npos) << aot;
        }
}

// The units of TranslateOptions::modules are the module names without ".hot".
TEST(ScriptImportTranslation, UnitOfANamedModuleIsItsNameWithoutTheExtension)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, kParent);
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    ASSERT_EQ(r.import_hashes.size(), 1u);
    EXPECT_EQ(r.import_hashes[0].first, "base");
}

// The "-D" flags of TranslateOptions::defines reach the parse of the native headers.
TEST(ScriptImportTranslation, DefinesReachTheHeaderParse)
{
    TempDir dir;
    write_file(dir.path() / "plat.h", "#ifndef HOT_TEST_PLATFORM\n#error no platform\n#endif\n" + std::string(kHeaderV1));
    hotc::TranslateOptions o = temp_options(dir, "using \"plat.h\";\nclass Kid : Widget { }\n");
    EXPECT_FALSE(hotc::translate(o).ok);
    o.defines = {"-DHOT_TEST_PLATFORM=1"};
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The unit of an import has the entries of the preludes and of its own file. Another helper entry
// does not change a struct layout: it is valid.
TEST(ScriptImportTranslation, ImportWithAnotherHelperEntryIsValid)
{
    TempDir dir;
    write_file(dir.path() / "ns.h", "#include <utility>\nnamespace other_std = std;\n");
    hotc::TranslateOptions o =
        options(dir, std::string("[lib(StdTypes.Move, type=\"other_std::move\")];\nusing \"ns.h\";\n") + kParent);
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The own helper entries of an import have no effect on the program: the entries of the main script
// apply to the generated code of the import too.
TEST(ScriptImportTranslation, HelperEntriesOfTheMainScriptApplyToTheImport)
{
    TempDir dir;
    write_file(dir.path() / "ns.h", "#include <string>\n#include <utility>\nnamespace other_std = std;\n"
                                    "struct Taker { virtual ~Taker() {} virtual void Take(std::string&& s) {} };\n");
    hotc::TranslateOptions o = options(dir,
        std::string("[lib(StdTypes.Move, type=\"other_std::move\")];\nusing \"ns.h\";\n") + kParent
            + "class T : Taker { }\n");
    o.script_text = "using \"ns.h\";\n" + o.script_text + "class K : T { }\n";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("Take(std::move(a0))"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("other_std::"), std::string::npos) << r.cpp;
}

// Another Format entry does not change a struct layout either.
TEST(ScriptImportTranslation, ImportWithAnotherFormatEntryIsValid)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, std::string("[lib(StdTypes.Format, type=\"fmt::format\")];\n") + kParent);
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// The main script sets the Vector entry and the import does not: "int[]" has two layouts. That is an error.
TEST(ScriptImportTranslation, VectorEntryOnlyInTheMainScriptIsAnError)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, std::string(kParent) + "struct Data { public int[] items; }\n");
    o.script_text = "[lib(StdTypes.Vector, type=\"my::Vec<{T}>\")];\n" + o.script_text;
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("the imported script 'base.hot' has the entry StdTypes.Vector 'std::vector<{T}>' but "
                                 "the program uses 'my::Vec<{T}>': the struct layouts differ"),
        std::string::npos)
        << r.diagnostics;
}

// The layout check compares the trees and the probe heads, not the text: another spacing and an alias
// of the same class template are the same layout.
TEST(ScriptImportTranslation, ImportWithAnAliasOfTheVectorEntryIsValid)
{
    TempDir dir;
    write_file(dir.path() / "v.h", "namespace my { template <class T> struct Vec { T* p; }; }\nnamespace al = my;\n");
    hotc::TranslateOptions o = options(dir,
        std::string("[lib(StdTypes.Vector, type=\"al::Vec< {T} >\")];\nusing \"v.h\";\n") + kParent
            + "struct Data { public int[] items; }\n");
    o.script_text = "[lib(StdTypes.Vector, type=\"my::Vec<{T}>\")];\nusing \"v.h\";\n" + o.script_text;
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
}

// Two class templates with the same arguments are two layouts.
TEST(ScriptImportTranslation, ImportWithAnotherVectorClassIsAnError)
{
    TempDir dir;
    write_file(dir.path() / "v.h",
        "namespace my { template <class T> struct Vec { T* p; }; template <class T> struct Other { T* p; }; }\n");
    hotc::TranslateOptions o = options(dir,
        std::string("[lib(StdTypes.Vector, type=\"my::Other<{T}>\")];\nusing \"v.h\";\n") + kParent
            + "struct Data { public int[] items; }\n");
    o.script_text = "[lib(StdTypes.Vector, type=\"my::Vec<{T}>\")];\nusing \"v.h\";\n" + o.script_text;
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("has the entry StdTypes.Vector 'my::Other<{T}>' but the program uses 'my::Vec<{T}>'"),
        std::string::npos)
        << r.diagnostics;
}

// Another Array entry in an imported script is an error.
TEST(ScriptImportTranslation, ImportWithAnotherArrayTemplateIsAnError)
{
    TempDir dir;
    hotc::TranslateOptions o =
        options(dir, std::string("[lib(StdTypes.Array, type=\"other::Arr<{T}, {N}>\")];\n") + kParent);
    o.preludes.emplace_back("host.prelude", "[lib(StdTypes.Array, type=\"my::Fixed<{T}, {N}>\")];\n");
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("has the entry StdTypes.Array 'other::Arr<{T}, {N}>' but the program uses "
                                 "'my::Fixed<{T}, {N}>': the struct layouts differ"),
        std::string::npos)
        << r.diagnostics;
}

// The main script sets the Array entry and the import does not: "int[2]" has two layouts. That is an error.
TEST(ScriptImportTranslation, ArrayEntryOnlyInTheMainScriptIsAnError)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir,
        "using \"w.h\";\nclass Base : Widget {\n    public int[2] hp;\n    public virtual int Power() { return 1; }\n}\n");
    o.script_text = "[lib(StdTypes.Array, type=\"my::Fixed<{T}, {N}>\")];\n" + o.script_text;
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("has the entry StdTypes.Array"), std::string::npos) << r.diagnostics;
}

// An import that sets the same template as the main script is valid.
TEST(ScriptImportTranslation, ImportWithTheSameArrayTemplateIsValid)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir,
        "[lib(StdTypes.Array, type=\"my::Fixed<{T}, {N}>\")];\nusing \"w.h\";\nclass Base : Widget {\n    public int[2] hp;\n"
        "    public virtual int Power() { return 1; }\n}\n");
    o.script_text = "[lib(StdTypes.Array, type=\"my::Fixed<{T}, {N}>\")];\n" + o.script_text;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("my::Fixed<int32_t, 2> hp;"), std::string::npos) << r.cpp;
}

// A prelude does not accept a removed placeholder form in an entry.
TEST(ScriptImportTranslation, PreludeEntryWithARemovedPlaceholderIsAnError)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, kParent);
    o.preludes.emplace_back("host.prelude", "[lib(StdTypes.Array, type=\"std::array<$T, $N>\")];\n");
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("removed placeholder form"), std::string::npos) << r.diagnostics;
}

// Errors: a missing script, module variables in an import, and a class in two modules.
TEST(ScriptImportTranslation, ImportErrors)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, kParent);
    o.modules.clear();
    EXPECT_NE(hotc::translate(o).diagnostics.find("the script 'base.hot' is not found"), std::string::npos);
    const hotc::TranslateResult twice =
        hotc::translate(options(dir, std::string(kParent) + "class Kid : Widget { }\n"));
    EXPECT_NE(twice.diagnostics.find("class 'Kid' is declared in 'base.hot' and in 't.hot'"), std::string::npos)
        << twice.diagnostics;
}

// An import of an import comes first. A script that two modules import is parsed one time.
TEST(ScriptImportTranslation, NestedImports)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, "using \"root.hot\";\nclass Base : Root { }\n");
    o.modules.emplace_back("root.hot",
        "using \"w.h\";\nusing \"base.hot\";\nclass Root : Widget {\n    public virtual int Power() { return 0; }\n}\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_LT(r.cpp.find("struct Root_Shell"), r.cpp.find("struct Base_Shell"));
    EXPECT_LT(r.cpp.find("struct Base_Shell"), r.cpp.find("struct Kid_Shell"));
}

// A script that an imported script also imports is a direct import too. The module variable and the
// function of it are visible in the importer, whatever the order of the imports.
TEST(ScriptImportTranslation, DirectImportOfAScriptThatAnImportAlsoImports)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    write_file(dir.path() / "layers.hot", "uint Layers_Mask = 2;\nuint Layers_Get() { return Layers_Mask; }\n");
    write_file(dir.path() / "mid.hot", "using \"layers.hot\";\nuint Mid_Get() { return Layers_Mask; }\n");
    hotc::TranslateOptions o = temp_options(dir,
        "using \"mid.hot\";\n"
        "using \"layers.hot\";\n"
        "uint Main_Get() { return Layers_Mask + Layers_Get(); }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot_mv_Layers_Mask()"), std::string::npos);
}

// A member call on the cast "(C)h" of a script class is a script call, as a call on a local is.
TEST(ScriptImportTranslation, MemberCallOnAHandleCastIsAScriptCall)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    write_file(dir.path() / "holder.hot", "class Holder {\n    public bool Has(int n) { return n > 0; }\n}\n");
    hotc::TranslateOptions o = temp_options(dir,
        "using \"holder.hot\";\n"
        "bool Main_Get() { Holder h = new Holder(); return ((Holder)h).Has(1); }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("Holder__Has(hot::shell_of<Holder_Shell>("), std::string::npos);
}

// An alias is at file scope in the output. Its name must not be the name of a class of another script.
TEST(ScriptImportTranslation, AliasOfAnImportWithTheNameOfAClassOfTheMainScript)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir, "using \"lib.hot\";\nclass Unit : Widget { }\n");
    o.modules.emplace_back("lib.hot", "using \"w.h\";\nusing Unit = int;\nclass Lib : Widget { }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("the type alias 'Unit' has the name of a class"), std::string::npos) << r.diagnostics;
    EXPECT_NE(r.diagnostics.find("lib.hot:2:"), std::string::npos) << r.diagnostics;
}

TEST(ScriptImportTranslation, AliasOfTheMainScriptWithTheNameOfAClassOfAnImport)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir, "using \"lib.hot\";\nusing Lib = int;\nclass Main : Widget { }\n");
    o.modules.emplace_back("lib.hot", "using \"w.h\";\nclass Lib : Widget { }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("the type alias 'Lib' has the name of a class"), std::string::npos) << r.diagnostics;
    EXPECT_NE(r.diagnostics.find("t.hot:2:"), std::string::npos) << r.diagnostics;
}

// The same alias with the same type in two scripts is written one time. Two types are an error.
TEST(ScriptImportTranslation, SameAliasInTwoScripts)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o =
        temp_options(dir, "using \"lib.hot\";\nusing Num = int;\nclass Main : Widget { public Num n; }\n");
    o.modules.emplace_back("lib.hot", "using \"w.h\";\nusing Num = int;\nclass Lib : Widget { public Num n; }\n");
    hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const size_t first = r.cpp.find("using Num = int32_t;");
    ASSERT_NE(first, std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("using Num = int32_t;", first + 1), std::string::npos) << r.cpp;

    o = temp_options(dir, "using \"lib.hot\";\nusing Num = float;\nclass Main : Widget { public Num n; }\n");
    o.modules.emplace_back("lib.hot", "using \"w.h\";\nusing Num = int;\nclass Lib : Widget { public Num n; }\n");
    r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("the type alias 'Num' is declared in two scripts with other types"), std::string::npos)
        << r.diagnostics;
}


// A module constant: "const T Name = value;" at file level. An imported script can have it.
// The output has one C++ "static const" before the classes. A case label can use an integral constant.
TEST(ScriptImportTranslation, ImportedConstantIsUsableInTheChild)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, std::string(kParent) + "const int MaxHp = 3;\nconst float Scale = 0.5f * 2.0f;\n");
    o.script_text = "using \"base.hot\";\nconst int Twice = MaxHp * 2;\nclass Kid : Base {\n"
                    "    public override int Power() {\n        switch (hp) {\n            case MaxHp: return Twice;\n"
                    "            default: return (int)Scale;\n        }\n    }\n}\n";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const size_t max_hp = r.cpp.find("static const int32_t MaxHp = 3;");
    ASSERT_NE(max_hp, std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("MaxHp = 3;", max_hp + 30), std::string::npos) << "the constant is in the output one time";
    EXPECT_NE(r.cpp.find("static const float Scale = 1.0f;"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("static const int32_t Twice = MaxHp * 2;"), std::string::npos) << r.cpp;
    EXPECT_LT(max_hp, r.cpp.find("static const int32_t Twice")) << "the imported constants come first";
    EXPECT_LT(max_hp, r.cpp.find("case MaxHp:")) << "the constants come before the method bodies";
    EXPECT_NE(r.cpp.find("case MaxHp:"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("hot_mod()->MaxHp"), std::string::npos) << "a constant is not a module variable";
}

// Errors: "const" on a class member, "const" with no value, and a constant that is declared twice.
TEST(ScriptImportTranslation, ConstantErrors)
{
    TempDir dir;
    hotc::TranslateOptions o = options(dir, kParent);
    o.script_text = "using \"base.hot\";\nclass Kid : Base {\n    public const int Max = 1;\n}\n";
    const hotc::TranslateResult member = hotc::translate(o);
    EXPECT_NE(member.diagnostics.find("a class member cannot be 'const'; for a class constant, write 'static const' before the type of 'Max'"),
        std::string::npos)
        << member.diagnostics;
    o.script_text = "using \"base.hot\";\nconst int Max;\n";
    const hotc::TranslateResult no_value = hotc::translate(o);
    EXPECT_NE(no_value.diagnostics.find("the constant 'Max' needs a value"), std::string::npos) << no_value.diagnostics;
    const hotc::TranslateResult twice = hotc::translate(options(dir, std::string(kParent) + "const int Max = 1;\n"));
    o = options(dir, std::string(kParent) + "const int Max = 1;\n");
    o.script_text = "using \"base.hot\";\nconst int Max = 2;\n";
    const hotc::TranslateResult dup = hotc::translate(o);
    EXPECT_NE(dup.diagnostics.find("constant 'Max' is declared twice"), std::string::npos) << dup.diagnostics;
    EXPECT_TRUE(twice.ok) << twice.diagnostics;
}

// Modules (step 1): each script is a module. An import gives the declarations of the module.

hotc::TranslateResult translate_alone(const TempDir& dir, const std::string& text)
{
    write_file(dir.path() / "w.h", kHeaderV1);
    return hotc::translate(temp_options(dir, text));
}

// A cycle A <-> B translates. The main script is in the set of the read scripts, so the import
// of the main script does not read it again.
TEST(ScriptImportTranslation, ImportCycleWithTheMainScript)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(options(dir, "using \"t.hot\";\n" + std::string(kParent)));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    ASSERT_EQ(r.imports.size(), 1u);
    EXPECT_EQ(r.imports.front().first, "base.hot") << "the main script is not an import";
    ASSERT_EQ(r.import_hashes.size(), 1u);
    EXPECT_EQ(r.import_hashes.front().first, "base");
}

// A child in another unit runs the field initializers and the "base(...)" arguments of its parent
// (modules step 5), so they are part of the interface hash.
TEST(ScriptImportTranslation, InterfaceHashCoversFieldInitializersAndBaseArguments)
{
    TempDir dir;
    const std::string text = "using \"w.h\";\nclass Unit : Widget {\n    public int hp = 3;\n    public Unit(int v) { this.hp = v; }\n}\n"
                             "class Elite : Unit {\n    public Elite() : base(1) { }\n}\n";
    const hotc::TranslateResult a = translate_alone(dir, text);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    std::string init = text;
    init.replace(init.find("hp = 3"), 6, "hp = 4");
    const hotc::TranslateResult b = translate_alone(dir, init);
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_NE(a.iface_hash, b.iface_hash) << b.iface;
    std::string sup = text;
    sup.replace(sup.find("base(1)"), 7, "base(2)");
    const hotc::TranslateResult c = translate_alone(dir, sup);
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_NE(a.iface_hash, c.iface_hash) << c.iface;
}

// The interface hash ignores a body change. A field change gives another hash.
TEST(ScriptImportTranslation, InterfaceHashIsStableForABodyChange)
{
    TempDir dir;
    const hotc::TranslateResult a = translate_alone(dir, kParent);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    std::string body(kParent);
    body.replace(body.find("return 1"), 8, "return 7");
    const hotc::TranslateResult b = translate_alone(dir, body);
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_NE(a.iface_hash, 0u);
    EXPECT_EQ(a.iface_hash, b.iface_hash) << a.iface << "\n" << b.iface;
    std::string field(kParent);
    field.replace(field.find("int hp"), 6, "float hp");
    const hotc::TranslateResult c = translate_alone(dir, field);
    ASSERT_TRUE(c.ok) << c.diagnostics;
    EXPECT_NE(a.iface_hash, c.iface_hash) << c.iface;
}

// Translate "a" and "b" alone. The two interface hashes must differ.
void expect_other_hash(const std::string& a, const std::string& b)
{
    TempDir dir;
    const hotc::TranslateResult ra = translate_alone(dir, a);
    ASSERT_TRUE(ra.ok) << ra.diagnostics << "\n" << a;
    const hotc::TranslateResult rb = translate_alone(dir, b);
    ASSERT_TRUE(rb.ok) << rb.diagnostics << "\n" << b;
    EXPECT_NE(ra.iface_hash, rb.iface_hash) << ra.iface << "\n" << rb.iface;
}

// An importer copies a free function and calls it with the default. A default change changes the hash.
TEST(ScriptImportTranslation, InterfaceHashChangesForAParameterDefault)
{
    expect_other_hash("int F(int a = 1) { return a; }\n", "int F(int a = 2) { return a; }\n");
    const std::string cls = "class K {\n    public int M(int a = 1) { return a; }\n    public static int S(int a = 1) { return a; }\n"
                            "    public K(int a = 1) { }\n}\n";
    for (const char* what : {"int M(int a = 1)", "static int S(int a = 1)", "K(int a = 1)"})
    {
        std::string other = cls;
        const size_t at = other.find(what);
        ASSERT_NE(at, std::string::npos);
        other.replace(other.find("= 1", at), 3, "= 2");
        expect_other_hash(cls, other);
    }
}

// A mode change of a parameter changes the hash. "ref" and "out" have the same C++ type.
TEST(ScriptImportTranslation, InterfaceHashChangesForAParameterMode)
{
    expect_other_hash("void F(ref int a) { a = 1; }\n", "void F(out int a) { a = 1; }\n");
    const std::string cls = "class K {\n    public void M(ref int a) { a = 1; }\n    public static void S(ref int a) { a = 1; }\n"
                            "    public K(ref int a) { a = 1; }\n}\n";
    for (const char* what : {"void M(ref", "static void S(ref", "K(ref"})
    {
        std::string other = cls;
        const size_t at = other.find(what);
        ASSERT_NE(at, std::string::npos);
        other.replace(other.find("ref", at), 3, "out");
        expect_other_hash(cls, other);
    }
}

// A script type change changes the hash. The parser keeps no other spelling of one C++ type in the
// interface text: the translator sets "script_type" after the interface text.
TEST(ScriptImportTranslation, InterfaceHashChangesForAParameterScriptType)
{
    expect_other_hash("int F(int a) { return 1; }\n", "int F(float a) { return 1; }\n");
    expect_other_hash("class K {\n    public int M(int a) { return 1; }\n}\n", "class K {\n    public int M(float a) { return 1; }\n}\n");
    expect_other_hash("class K {\n    public static int S(int a) { return 1; }\n}\n", "class K {\n    public static int S(float a) { return 1; }\n}\n");
    expect_other_hash("class K {\n    public K(int a) { }\n}\n", "class K {\n    public K(float a) { }\n}\n");
}

// The importer sees the same hash of an import as the owner of the import.
TEST(ScriptImportTranslation, ImportHashIsTheHashOfTheOwner)
{
    TempDir dir;
    const hotc::TranslateResult owner = translate_alone(dir, kParent);
    ASSERT_TRUE(owner.ok) << owner.diagnostics;
    const hotc::TranslateResult r = hotc::translate(options(dir, kParent));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    ASSERT_EQ(r.import_hashes.size(), 1u);
    EXPECT_EQ(r.import_hashes.front().second, owner.iface_hash);
    EXPECT_NE(r.iface_hash, owner.iface_hash);
}

// The interface of a class has its parent, its fields and its virtual slots. Class B in b.hot
// derives from class A in a.hot.
TEST(ScriptImportTranslation, InterfaceOfAClassHasItsParentFieldsAndSlots)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir,
        "using \"a.hot\";\nclass B : A {\n    public int armor = 2;\n    public override int Power() { return 3; }\n}\n");
    o.script_name = "b.hot";
    o.modules.emplace_back("a.hot",
        "using \"w.h\";\nclass A : Widget {\n    public int hp = 1;\n    public virtual int Power() { return 1; }\n}\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.iface.find("class B : A"), std::string::npos) << r.iface;
    EXPECT_NE(r.iface.find("field int32_t armor"), std::string::npos) << r.iface;
    EXPECT_NE(r.iface.find("override int32_t Power()"), std::string::npos) << r.iface;
    EXPECT_EQ(r.iface.find("class A"), std::string::npos) << "the interface has only the own names: " << r.iface;
    const hotc::TranslateResult a = translate_alone(dir,
        "using \"w.h\";\nclass A : Widget {\n    public int hp = 1;\n    public virtual int Power() { return 1; }\n}\n");
    ASSERT_TRUE(a.ok) << a.diagnostics;
    EXPECT_NE(a.iface.find("class A : Widget"), std::string::npos) << a.iface;
    EXPECT_NE(a.iface.find("field int32_t hp"), std::string::npos) << a.iface;
    EXPECT_NE(a.iface.find("virtual int32_t Power()"), std::string::npos) << a.iface;
    ASSERT_EQ(r.import_hashes.size(), 1u);
    EXPECT_EQ(r.import_hashes.front().second, a.iface_hash);
}

// The interface text writes the access word of each member: no member relies on a default.
TEST(ScriptImportTranslation, InterfaceTextHasAnExplicitAccessWord)
{
    TempDir dir;
    const hotc::TranslateResult r = translate_alone(dir,
        "class A {\n    public int a;\n    private int b;\n    protected int c;\n    public int P { get; set; }\n"
        "    public A() { }\n    public void F() { }\n    public static void G() { }\n}\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    for (const char* line : {"  public field int32_t a", "  private field int32_t b", "  protected field int32_t c", "  public prop ",
             "  public ctor(", "  public  F()", "  public static  G()"})
        EXPECT_NE(r.iface.find(line), std::string::npos) << line << "\n" << r.iface;
}

// An imported script can have module variables and free functions. The importer gets their
// declarations only: the body of the free function is not in the output of the importer.
TEST(ScriptImportTranslation, ImportWithModuleVariableAndFreeFunction)
{
    TempDir dir;
    const hotc::TranslateResult r = hotc::translate(
        options(dir, std::string(kParent) + "int count = 0;\nint Twice(int x) { return x * 2 + 12345; }\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.cpp.find("12345"), std::string::npos) << "the body stays in its own module";
    const hotc::TranslateResult own = translate_alone(dir, "int count = 0;\nint Twice(int x) { return x * 2; }\n");
    ASSERT_TRUE(own.ok) << own.diagnostics;
    EXPECT_NE(own.iface.find("var int32_t count"), std::string::npos) << own.iface;
    EXPECT_NE(own.iface.find("fn int32_t Twice(0 int32_t x)"), std::string::npos) << own.iface;
}

// A field initializer of the importer reads a module variable of the imported script.
TEST(ScriptImportTranslation, FieldInitializerReadsAnImportedModuleVariable)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir,
        "using \"w.h\";\n"
        "using \"base.hot\";\n"
        "class Kid : Widget {\n"
        "    public int port = DefaultPort;\n"
        "}\n");
    o.modules.emplace_back("base.hot", "int DefaultPort = 5;\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // The accessor is declared before the initializer uses it.
    const size_t declared = r.cpp.find("static int32_t& hot_mv_DefaultPort()");
    const size_t used = r.cpp.find("T(hot_mv_DefaultPort())");
    ASSERT_NE(declared, std::string::npos) << r.cpp;
    ASSERT_NE(used, std::string::npos) << r.cpp;
    EXPECT_LT(declared, used) << r.cpp;
}

// "private" at file level hides a name from the importers. The interface does not have a private
// enum, constant, variable or function.
TEST(ScriptImportTranslation, PrivateHidesANameFromImporters)
{
    TempDir dir;
    const std::string lib = "using \"w.h\";\nprivate class Base : Widget { }\nprivate struct P { public int x = 0; }\n"
                            "private enum E { A }\nprivate const int K = 1;\nprivate int count = 0;\n"
                            "private int F() { return 1; }\nint G() { return F() + count + K; }\n";
    const hotc::TranslateResult own = translate_alone(dir, lib);
    ASSERT_TRUE(own.ok) << own.diagnostics;
    EXPECT_NE(own.iface.find("fn int32_t G()"), std::string::npos) << own.iface;
    for (const char* hidden : {"E", "K", "count", "F("})
        EXPECT_EQ(own.iface.find(std::string(" ") + hidden), std::string::npos) << hidden << ": " << own.iface;
    // An importer copies a private class and a private struct, so the interface has them.
    EXPECT_NE(own.iface.find("private class Base"), std::string::npos) << own.iface;
    EXPECT_NE(own.iface.find("private struct P"), std::string::npos) << own.iface;
    const hotc::TranslateResult r = hotc::translate(options(dir, lib));
    ASSERT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("class 'Base' is private in 'base.hot'"), std::string::npos) << r.diagnostics;
}

// The interface hash of "text" with "from" replaced by "to" is not the hash of "text".
void expect_new_hash(const TempDir& dir, const std::string& text, const std::string& from, const std::string& to)
{
    const hotc::TranslateResult a = translate_alone(dir, text);
    ASSERT_TRUE(a.ok) << a.diagnostics;
    std::string changed = text;
    ASSERT_NE(changed.find(from), std::string::npos) << from;
    changed.replace(changed.find(from), from.size(), to);
    const hotc::TranslateResult b = translate_alone(dir, changed);
    ASSERT_TRUE(b.ok) << b.diagnostics;
    EXPECT_NE(a.iface_hash, b.iface_hash) << from << " -> " << to << "\n" << a.iface;
}

// An importer copies the module aliases and the private classes and structs. A change of them
// changes the code of the importer, so it changes the interface hash.
TEST(ScriptImportTranslation, InterfaceHashCoversAliasesAndPrivateTypes)
{
    TempDir dir;
    const std::string alias = "using \"w.h\";\nusing Num = int;\nclass C : Widget { public Num a = 1; public Num b = 2; }\n"
                              "Num Twice(Num v) { return v * 2; }\n";
    expect_new_hash(dir, alias, "Num = int", "Num = double");
    const std::string hidden = "using \"w.h\";\nprivate class Hidden : Widget { public int a = 1; }\n"
                               "class Shown : Hidden { public int b = 2; }\nprivate struct P { public int x = 0; }\n";
    expect_new_hash(dir, hidden, "int a = 1;", "int a = 1; public int c = 3;");
    expect_new_hash(dir, hidden, "int x = 0;", "int x = 0; public int Get() { return this.x; }");
}

// An importer copies a struct with the bodies of its methods and constructors. A body change of a
// struct changes the interface hash. A body change of a class keeps it (InterfaceHashIsStableForABodyChange).
TEST(ScriptImportTranslation, InterfaceHashCoversStructBodies)
{
    TempDir dir;
    const std::string pt = "struct Pt {\n    public int v = 1;\n    public Pt() { this.v = 2; }\n"
                           "    public int Get() { return this.v + 1; }\n    public static int Make() { return 4; }\n}\n";
    expect_new_hash(dir, pt, "+ 1", "+ 5");
    expect_new_hash(dir, pt, "this.v = 2", "this.v = 3");
    expect_new_hash(dir, pt, "return 4", "return 6");
}

// Optimized AOT code names the forwarders of a unit with the unit name. Each unit name gives
// another C++ name: "a/b", "a_b" and "a.b" do not collide.
TEST(ScriptImportTranslation, UnitSymbolsOfOtherUnitNamesDiffer)
{
    TempDir dir;
    std::set<std::string> seen;
    for (const char* unit : {"a/b", "a_b", "a.b", "a__b"})
    {
        hotc::TranslateOptions o = temp_options(dir, "int Twice(int v) { return v * 2; }\n");
        o.unit_name = unit;
        o.aot = true;
        o.aot_optimized = true;
        const hotc::TranslateResult r = hotc::translate(o);
        ASSERT_TRUE(r.ok) << r.diagnostics;
        const size_t at = r.cpp.find("hot_fn_a");
        ASSERT_NE(at, std::string::npos) << r.cpp;
        const std::string sym = r.cpp.substr(at, r.cpp.find('(', at) - at);
        EXPECT_TRUE(seen.insert(sym).second) << unit << ": " << sym;
    }
}

// Optimized AOT code: the shell is in the header and runs in the TU of an importer. A field initializer
// reads a static of the class through the forwarder of the unit, not through "hot_mod()".
TEST(ScriptImportTranslation, OptimizedAotFieldInitializerReadsAStaticThroughTheForwarder)
{
    TempDir dir;
    hotc::TranslateOptions o = temp_options(dir, "class B {\n    public static int s_ = 3;\n    public int t_ = s_ + s_;\n}\n");
    o.aot = true;
    o.aot_optimized = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("t_ = hot::field_init<int32_t>(hot_mv_"), std::string::npos) << r.cpp;
    // Two uses in one initializer: no "hot_mod()" stays in the shell.
    EXPECT_EQ(r.cpp.find("hot_mod()->B__s_ +"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("+ hot_mod()->B__s_"), std::string::npos) << r.cpp;
    // One declaration of the forwarder, before the shell.
    const size_t decl = r.cpp.find("int32_t& hot_mv_t__B__s_();");
    ASSERT_NE(decl, std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("int32_t& hot_mv_t__B__s_();", decl + 1), std::string::npos) << r.cpp;
    EXPECT_LT(decl, r.cpp.find("struct B_Shell final")) << r.cpp;
}

// Optimized AOT code: the forwarder of a weak static has the storage type of the variable.
TEST(ScriptImportTranslation, OptimizedAotWeakStaticForwarderMapsTheStorageOnce)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const std::string stub =
        "[native, handle(\"Urho3D::SharedPtr<{T}>\"), weak_handle(\"Urho3D::WeakPtr<{T}>\"), raw_pointer(\"Get\")] class Widget;\n";
    hotc::TranslateOptions o = temp_options(
        dir, "using \"w.h\";\n" + stub
                 + "class D : Widget { public int z = 1; }\nclass B {\n    public static Weak<D> g_ = null;\n    public bool has_ = g_ != null;\n}\n");
    o.aot = true;
    o.aot_optimized = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot_mv_"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("WeakPtr<Urho3D::SharedPtr"), std::string::npos) << r.cpp;
}

// Optimized AOT code: the accessor of a weak field has the storage type of the member. The mapping
// of a native weak handle runs one time: no WeakPtr<SharedPtr<T>>.
TEST(ScriptImportTranslation, OptimizedAotWeakFieldAccessorMapsTheStorageOnce)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const std::string stub =
        "[native, handle(\"Urho3D::SharedPtr<{T}>\"), weak_handle(\"Urho3D::WeakPtr<{T}>\"), raw_pointer(\"Get\")] class Widget;\n";
    hotc::TranslateOptions o = temp_options(dir, "using \"w.h\";\n" + stub + "using \"lib.hot\";\nclass K { public int q = 1; }\n");
    o.modules.emplace_back("lib.hot", "using \"w.h\";\n" + stub + "class D : Widget { public int z = 1; }\nclass B {\n    public Weak<D> w_ = null;\n}\n");
    o.aot = true;
    o.aot_optimized = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("Urho3D::WeakPtr<D>& B__fld_w_("), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("WeakPtr<Urho3D::SharedPtr"), std::string::npos) << r.cpp;
}

} // namespace

// An import holds a class that derives from another class of the same import. The main script
// derives from a header class and does not use the chain.
TEST(ScriptImportTranslation, ImportHoldsAClassThatDerivesFromAnotherClassOfTheImport)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(
        dir, "using \"w.h\";\nusing \"lib.hot\";\nclass Kid : Widget {\n    public int q = 1;\n}\n");
    o.modules.emplace_back(
        "lib.hot",
        "using \"w.h\";\nclass Other : Widget {\n    public int z = 2;\n}\nclass Elite : Other {\n    public int rank = 1;\n}\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("struct Elite_Shell"), std::string::npos) << r.cpp;
}

// A chain of three classes in one import: A, B derives from A, C derives from B.
TEST(ScriptImportTranslation, ImportHoldsAChainOfThreeClasses)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(
        dir, "using \"w.h\";\nusing \"lib.hot\";\nclass Kid : Widget {\n    public int q = 1;\n}\n");
    o.modules.emplace_back(
        "lib.hot",
        "using \"w.h\";\nclass A : Widget {\n    public int a = 1;\n}\nclass B : A {\n    public int b = 2;\n}\n"
        "class C : B {\n    public int c = 3;\n}\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("struct C_Shell"), std::string::npos) << r.cpp;
}

namespace
{

// The classes in one script and the same classes in an import give the same result.
void expect_same_as_single_script(const std::string& classes)
{
    TempDir single_dir;
    write_file(single_dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult single =
        hotc::translate(temp_options(single_dir, "using \"w.h\";\n" + classes + "class Kid : Widget {\n    public int q = 1;\n}\n"));

    TempDir import_dir;
    write_file(import_dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(
        import_dir, "using \"w.h\";\nusing \"lib.hot\";\nclass Kid : Widget {\n    public int q = 1;\n}\n");
    o.modules.emplace_back("lib.hot", "using \"w.h\";\n" + classes);
    const hotc::TranslateResult imported = hotc::translate(o);

    EXPECT_EQ(single.ok, imported.ok) << single.diagnostics << "\n---\n" << imported.diagnostics;
    EXPECT_EQ(single.diagnostics.empty(), imported.diagnostics.empty())
        << single.diagnostics << "\n---\n" << imported.diagnostics;
}

} // namespace

TEST(ScriptImportTranslation, ImportedChainGivesTheResultOfASingleScript)
{
    // Two levels, parent without constructor.
    expect_same_as_single_script("class A : Widget {\n    public int a = 1;\n}\nclass B : A {\n    public int b = 2;\n}\n");
    // Three levels, no constructor.
    expect_same_as_single_script(
        "class A : Widget {\n    public int a = 1;\n}\nclass B : A {\n    public int b = 2;\n}\nclass C : B {\n    public int c = 3;\n}\n");
    // Parent with a constructor parameter, the child calls base.
    expect_same_as_single_script(
        "class A : Widget {\n    public A(int v) { }\n}\nclass B : A {\n    public B() : base(1) { }\n}\n"
        "class C : B {\n    public C() { }\n}\n");
    // Parent with a constructor parameter, the child does not call base: both give the same error.
    expect_same_as_single_script("class A : Widget {\n    public A(int v) { }\n}\nclass B : A {\n    public int b = 2;\n}\n");
}

// F1: the importer has a lean struct and a reloadable lambda that captures a handle.
// The "needed" part of "hot_lambda_layout" is equal in AOT and reload code. A field edit of the lean struct keeps it.
TEST(ScriptImportTranslation, LambdaLayoutIsEqualInAotAndReloadCodeWithALeanStruct)
{
    auto layout = [](const std::string& row, bool aot, bool lean)
    {
        TempDir dir;
        hotc::TranslateOptions o = temp_options(dir,
            "using \"own.hot\";\n"
            "class User {\n    public int k = 0;\n"
            "    public void Run(Owner o) {\n        var f = () => o.n + k;\n        k = f();\n    }\n}\n");
        o.modules.emplace_back("own.hot", "struct Row {\n    public int a = 1;\n" + row + "}\n"
            "class Owner {\n    public ea.vector<Row> rows_;\n    public int n = 0;\n}\n");
        o.aot = aot;
        o.lean_structs = lean;
        const hotc::TranslateResult r = hotc::translate(o);
        EXPECT_TRUE(r.ok) << r.diagnostics;
        EXPECT_EQ(aot && lean, r.cpp.find("struct Row; // hotc: lean copy.") != std::string::npos) << r.cpp;
        const size_t at = r.cpp.find("hot_lambda_layout = \"");
        EXPECT_NE(at, std::string::npos) << r.cpp;
        if (at == std::string::npos)
            return std::string();
        const size_t from = at + std::strlen("hot_lambda_layout = \"");
        return r.cpp.substr(from, r.cpp.find('"', from) - from);
    };
    // The lean AOT text gives "<needed>". A text with the complete copy of Row gives "<needed>:<all>".
    const std::string lean = layout("", true, true);
    const std::string reload = layout("", false, true);
    EXPECT_EQ(lean.size(), 16u) << lean;
    EXPECT_EQ(reload.size(), 33u) << reload;
    EXPECT_EQ(reload.substr(0, 17), lean + ":");
    EXPECT_EQ(layout("", true, false), reload);
    EXPECT_EQ(layout("", false, false), reload);
    // The field edit of the lean struct keeps "needed" and changes "all".
    EXPECT_EQ(layout("    public int b = 2;\n", true, true), lean);
    const std::string edited = layout("    public int b = 2;\n", false, true);
    EXPECT_EQ(edited.substr(0, 17), lean + ":");
    EXPECT_NE(edited.substr(17), reload.substr(17));
}
