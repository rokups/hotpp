// The fine interface data of a translation (hot::IfaceInfo, hot::UseInfo): the shape, the member
// entries, the names and the strong imports. See doc/module-level.md.

#include "hot/hotc_lib.h"
#include "hot/iface_compat.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace
{

using namespace translator_test;

hotc::TranslateResult run(const TempDir& dir, const std::string& script)
{
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateResult r = hotc::translate(temp_options(dir, script));
    EXPECT_TRUE(r.ok) << r.diagnostics;
    return r;
}

hot::IfaceInfo info(const TempDir& dir, const std::string& script)
{
    const hotc::TranslateResult r = run(dir, script);
    EXPECT_TRUE(r.iface_info.known);
    EXPECT_EQ(r.iface_info.hash, r.iface_hash);
    return r.iface_info;
}

bool has_name(const std::vector<uint64_t>& names, const char* name)
{
    return std::binary_search(names.begin(), names.end(), hot::iface_name_hash(name));
}

std::vector<uint64_t> changed(const hot::IfaceInfo& a, const hot::IfaceInfo& b)
{
    return hot::iface_changed_names(a, b);
}

const char* kClassV1 =
    "using \"w.h\";\n"
    "class Clock : Widget {\n"
    "    public int ticks = 0;\n"
    "    public int Get() { return ticks; }\n"
    "}\n";

} // namespace

TEST(IfaceInfoTranslation, NewMethodChangesOneMemberEntryAndKeepsTheShape)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, kClassV1);
    const hot::IfaceInfo b = info(dir,
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public int Get() { return ticks; }\n"
        "    public void Reset() { ticks = 0; }\n"
        "}\n");
    EXPECT_NE(a.hash, b.hash) << "the old hash stays as it was";
    EXPECT_EQ(a.shape, b.shape);
    const std::vector<uint64_t> d = changed(a, b);
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0], hot::iface_name_hash("Reset"));
    EXPECT_TRUE(has_name(b.names, "Reset"));
    EXPECT_FALSE(has_name(a.names, "Reset"));
}

TEST(IfaceInfoTranslation, ChangedMethodSignatureChangesItsEntryOnly)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, kClassV1);
    const hot::IfaceInfo b = info(dir,
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public int Get(int k) { return ticks + k; }\n"
        "}\n");
    EXPECT_EQ(a.shape, b.shape);
    const std::vector<uint64_t> d = changed(a, b);
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0], hot::iface_name_hash("Get"));
}

TEST(IfaceInfoTranslation, NewClassFieldChangesOneMemberEntry)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, kClassV1);
    const hot::IfaceInfo b = info(dir,
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public float rate = 1.0f;\n"
        "    public int Get() { return ticks; }\n"
        "}\n");
    EXPECT_EQ(a.shape, b.shape) << "a class field is late bound by name";
    const std::vector<uint64_t> d = changed(a, b);
    ASSERT_EQ(d.size(), 2u); // the field and the field set of the class
    EXPECT_NE(std::find(d.begin(), d.end(), hot::iface_name_hash("rate")), d.end());
    EXPECT_NE(std::find(d.begin(), d.end(), hot::iface_name_hash("Clock#fields")), d.end());
}

TEST(IfaceInfoTranslation, NewStructFieldChangesTheShape)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, "struct Pt {\n    public int x;\n}\n");
    const hot::IfaceInfo b = info(dir, "struct Pt {\n    public int x;\n    public int y;\n}\n");
    EXPECT_NE(a.shape, b.shape);
    EXPECT_TRUE(changed(a, b).empty()) << "a struct has no member entries";
}

TEST(IfaceInfoTranslation, ClassBodyEditChangesNothing)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, kClassV1);
    const hot::IfaceInfo b = info(dir,
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public int Get() { return ticks * 2 + 1; }\n"
        "}\n");
    EXPECT_TRUE(a == b);
}

TEST(IfaceInfoTranslation, BodyEditThatAddsAWriteChangesThatMemberOnly)
{
    TempDir dir;
    const char* v1 =
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public void Stop() { var n = ticks; }\n"
        "    public int Get() { return ticks; }\n"
        "}\n";
    const char* v2 =
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public void Stop() { ticks = 0; }\n"
        "    public int Get() { return ticks; }\n"
        "}\n";
    const hot::IfaceInfo a = info(dir, v1);
    const hot::IfaceInfo b = info(dir, v2);
    EXPECT_NE(a.hash, b.hash);
    EXPECT_EQ(a.shape, b.shape);
    ASSERT_EQ(a.members.size(), b.members.size());
    const std::vector<uint64_t> d = changed(a, b);
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0], hot::iface_name_hash("Stop"));
}

TEST(IfaceInfoTranslation, BodyEditWithTheSameFactsChangesNoHash)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, "class C {\n    private int n;\n    public void F() { n = 1; G(); }\n    private void G() { }\n}\n");
    const hot::IfaceInfo b = info(dir, "class C {\n    private int n;\n    public void F() { var x = 2; G(); n = x * 3; }\n    private void G() { }\n}\n");
    EXPECT_TRUE(a == b);
}

TEST(IfaceInfoTranslation, ImporterRecordsTheOwnHashOfAnImport)
{
    TempDir dir;
    const char* lib =
        "int total = 0;\n"
        "void Bump() { total++; }\n"
        "void Add() { Bump(); }\n"
        "class Counter {\n"
        "    private int n;\n"
        "    public int N { get => n; set => total = value; }\n"
        "    public Counter() { n = 1; }\n"
        "    public void Step() { n++; Add(); }\n"
        "}\n";
    write_file(dir.path() / "lib.hot", lib);
    const hotc::TranslateResult own = run(dir, lib);
    const hotc::TranslateResult user =
        run(dir, "using \"lib.hot\";\nclass U {\n    public void F() { Add(); }\n}\n");
    ASSERT_EQ(user.import_hashes.size(), 1u);
    EXPECT_EQ(user.import_hashes[0].second, own.iface_hash);
}

// The own hash equals the recorded hash also for generics, a lambda, a ref parameter and a lenient import
// with a broken body (HOT-174).
TEST(IfaceInfoTranslation, ImporterRecordsTheOwnHashOfAnImportWithAllBodyForms)
{
    TempDir dir;
    const char* lib =
        "using <vector>;\n"
        "std.vector<int> all;\n"
        "void Inc(ref int v) { v = v + 1; all.clear(); }\n"
        "class Box<T> { public T v; public T Get() => v; public void Set(T x) { v = x; } }\n"
        "class Counter {\n"
        "    private int n;\n"
        "    public void Step() { var f = (int n) => n + 1; n = f(n); Inc(n); }\n"
        "}\n";
    // A lenient import skips a broken body: its hash is the hash of the repaired text.
    const char* broken = "std.vector<int> all;\nvoid Broken() { int x = ; }\nvoid Fine() { all.clear(); }\n";
    const char* fixed = "std.vector<int> all;\nvoid Broken() { int x = 0; }\nvoid Fine() { all.clear(); }\n";
    const std::string head = "using <vector>;\n";
    const char* user_text = "using \"lib.hot\";\nclass U {\n    public void F() { }\n}\n";
    write_file(dir.path() / "lib.hot", lib);
    const hotc::TranslateResult own = run(dir, lib);
    const hotc::TranslateResult user = run(dir, user_text);
    ASSERT_EQ(user.import_hashes.size(), 1u) << user.diagnostics;
    EXPECT_EQ(user.import_hashes[0].second, own.iface_hash);

    write_file(dir.path() / "lib.hot", head + broken);
    hotc::TranslateOptions o = temp_options(dir, user_text);
    o.lenient_imports = true;
    const hotc::TranslateResult lenient = hotc::translate(o);
    ASSERT_EQ(lenient.import_hashes.size(), 1u) << lenient.diagnostics;
    const hotc::TranslateResult repaired = run(dir, head + fixed);
    EXPECT_EQ(lenient.import_hashes[0].second, repaired.iface_hash);
}

TEST(IfaceInfoTranslation, VirtualAndOverrideMembersAreInTheShape)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, kClassV1);
    const hot::IfaceInfo virt = info(dir,
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public int Get() { return ticks; }\n"
        "    public virtual int Rate() { return 1; }\n"
        "}\n");
    const hot::IfaceInfo over = info(dir,
        "using \"w.h\";\n"
        "class Clock : Widget {\n"
        "    public int ticks = 0;\n"
        "    public int Get() { return ticks; }\n"
        "    public override void Update(float dt) { }\n"
        "}\n");
    EXPECT_NE(a.shape, virt.shape) << "a script virtual sets the slot family";
    EXPECT_NE(a.shape, over.shape) << "a native override sets the shell";
}

TEST(IfaceInfoTranslation, InterfaceDeclarationsAreInTheShape)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, "interface IShape {\n    int Area();\n}\n");
    const hot::IfaceInfo b = info(dir, "interface IShape {\n    int Area();\n    void Scale(int k);\n}\n");
    EXPECT_NE(a.shape, b.shape);
    EXPECT_TRUE(changed(a, b).empty());
}

TEST(IfaceInfoTranslation, FreeFunctionsAndVariablesAreMembers)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, "int Twice(int v) { return v * 2; }\nint counter = 0;\n");
    const hot::IfaceInfo b = info(dir, "int Twice(int v) { return v * 2; }\nint counter = 0;\nint Half(int v) { return v / 2; }\n");
    const hot::IfaceInfo c = info(dir, "int Twice(int v) { return v * 2; }\nfloat counter = 0.0f;\n");
    EXPECT_EQ(a.shape, b.shape);
    EXPECT_EQ(changed(a, b), std::vector<uint64_t>{hot::iface_name_hash("Half")});
    EXPECT_EQ(a.shape, c.shape);
    EXPECT_EQ(changed(a, c), std::vector<uint64_t>{hot::iface_name_hash("counter")});
}

TEST(IfaceInfoTranslation, UseNamesHaveEachIdentifierOfTheScript)
{
    TempDir dir;
    const hotc::TranslateResult r = run(dir,
        "using \"w.h\";\n"
        "// Reset in a comment\n"
        "class Clock : Widget {\n"
        "    public string Note() { return \"Stop\"; }\n"
        "}\n");
    EXPECT_TRUE(r.use_info.known);
    EXPECT_TRUE(has_name(r.use_info.names, "Reset"));
    EXPECT_TRUE(has_name(r.use_info.names, "Stop"));
    EXPECT_TRUE(has_name(r.use_info.names, "Widget"));
    EXPECT_FALSE(has_name(r.use_info.names, "Start"));
    EXPECT_TRUE(r.use_info.strong.empty());
}

// A class with a parent in an import needs the import in full. The walk goes through the parent
// of a middle import to the unit of the root.
TEST(IfaceInfoTranslation, ParentChainUnitsAreStrong)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir,
        "using \"mid.hot\";\n"
        "class Kid : Mid {\n"
        "    public override int Power() { return 3; }\n"
        "}\n");
    o.modules.emplace_back("base.hot",
        "using \"w.h\";\nclass Base : Widget {\n    public virtual int Power() { return 1; }\n}\n");
    o.modules.emplace_back("mid.hot", "using \"base.hot\";\nclass Mid : Base { }\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.use_info.strong, (std::vector<std::string>{"base", "mid"}));
}

// Open question 1 (doc/module-level.md): a value of a script class is a hot::Value<T>, a box with
// a pointer to the shell. The importer does not embed the fields: the import is not strong.
TEST(IfaceInfoTranslation, ValueUseOfAForeignClassIsNotStrong)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    hotc::TranslateOptions o = temp_options(dir,
        "using \"w.h\";\n"
        "using \"plain.hot\";\n"
        "class User : Widget {\n"
        "    public Value<Plain> p;\n"
        "    public int Read() { return p.Get(); }\n"
        "}\n");
    o.modules.emplace_back("plain.hot", "class Plain {\n    public int v = 1;\n    public int Get() { return v; }\n}\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_TRUE(r.use_info.strong.empty());
    EXPECT_NE(r.cpp.find("hot::CellValue<Plain_Shell>"), std::string::npos) << "the field is a cell, not the state";
    EXPECT_TRUE(has_name(r.use_info.names, "Get"));
}

// Scenario A: a struct body calls a free function of the unit. The importer copies the struct,
// so the name of the function is a copied name. A new overload of it makes each importer stale.
TEST(IfaceInfoTranslation, StructBodyNamesAreCopiedNames)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, "int g() { return 1; }\nstruct S {\n    public int f() { return g(); }\n}\n");
    const hot::IfaceInfo b = info(dir,
        "int g() { return 1; }\nint g(int k) { return k; }\nstruct S {\n    public int f() { return g(); }\n}\n");
    EXPECT_TRUE(has_name(a.copied_names, "g"));
    EXPECT_EQ(changed(a, b), std::vector<uint64_t>{hot::iface_name_hash("g")});
    hot::UseInfo importer;
    importer.known = true;
    importer.names = hot::iface_name_set("S s; s.f();");
    EXPECT_TRUE(hot::importer_is_stale(a, b, importer, "u", {}));
}

// Scenario B: a parameter default. A default cannot call a script function (the translator
// refuses it, see lower.cpp static_call) and cannot read a variable. So today a default names only
// a constant, an enum, a struct or a native name, which are in the shape. The default text is a
// copied text all the same: a later language change cannot make the rule miss it.
TEST(IfaceInfoTranslation, ParameterDefaultNamesAreCopiedNames)
{
    TempDir dir;
    const hot::IfaceInfo a = info(dir, "const int Limit = 4;\nvoid foo(int x = Limit) { }\n");
    EXPECT_TRUE(has_name(a.copied_names, "Limit"));
    EXPECT_FALSE(has_name(a.copied_names, "foo")) << "a signature is not a copied text";
    EXPECT_FALSE(has_name(a.copied_names, "x"));
    hot::IfaceInfo live = a, next = a;
    live.members.push_back({hot::iface_name_hash("Limit"), 1});
    next.hash = a.hash + 1;
    next.members.push_back({hot::iface_name_hash("Limit"), 2});
    hot::UseInfo importer;
    importer.known = true;
    importer.names = hot::iface_name_set("foo();");
    std::sort(live.members.begin(), live.members.end(), [](auto& p, auto& q) { return p.name < q.name; });
    std::sort(next.members.begin(), next.members.end(), [](auto& p, auto& q) { return p.name < q.name; });
    EXPECT_TRUE(hot::importer_is_stale(live, next, importer, "u", {})) << "a change of a name in a default";
}
