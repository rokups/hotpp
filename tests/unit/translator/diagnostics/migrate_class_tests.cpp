// MIGRATION-TEMP: remove after migration (tests of the rules "class_value", "handle_value_init", "weak_attr", "box_struct" and "handle_mark")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rules of the surface type names: Value<C>, a handle value with an initializer,
// Weak<T> and Box<S>. Each test checks three things: the new text, a second run that changes nothing,
// and the same C++ before and after.
#include "migrate.h"
#include "parser/migrate_marks.h"
#include "support/stub_translate_test_support.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <cctype>
#include <sstream>
#include <string>

using namespace translator_test;
using namespace stub_translate_test;

namespace
{

// "Pt" is a script class with no base. "Boss" has the native base Widget. "Stats" is a struct.
// "Weapon" is a native handle class.
const char* kClasses =
    "class Pt { public int x = 1; }\n"
    "class Boss : Widget { public int hp; }\n"
    "struct Stats { public int a; }\n";

hotc::TranslateOptions options(const std::string& body)
{
    static TempDir* dir = nullptr;
    if (!dir)
        dir = new TempDir();
    write_file(dir->path() / "w.h", kWeaponHeader);
    return temp_options(*dir, "using \"w.h\";\n" + std::string("[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n") + kClasses + body);
}

// The C++ without the "#line" lines: a rule can remove a line of the script.
std::string cpp_of(const hotc::TranslateOptions& o, const std::string& text)
{
    hotc::TranslateOptions c = o;
    c.script_text = text;
    const hotc::TranslateResult r = hotc::translate(c);
    EXPECT_TRUE(r.ok) << r.diagnostics << "\n" << text;
    std::istringstream in(r.cpp);
    std::string out, line;
    while (std::getline(in, line))
        if (line.rfind("#line", 0) != 0)
            out += line + "\n";
    return out;
}

// The known differences of "T a;" and "T a = new T();" that change no behavior: "const" on a local that the
// body never writes, the default constructor check of a native class, and the hash of the field signature.
// The flag kNeverNull: the old meaning reads a handle value as never null, the new meaning as a nullable handle.
std::string normalized(std::string cpp)
{
    static const std::string kNeverNull = " | hot::kNeverNull";
    for (size_t p = cpp.find(kNeverNull); p != std::string::npos; p = cpp.find(kNeverNull, p))
        cpp.erase(p, kNeverNull.size());
    for (size_t p = cpp.find("const "); p != std::string::npos; p = cpp.find("const ", p))
        cpp.erase(p, 6);
    static const std::string kOpen = "([] { static_assert(std::is_default_constructible_v<";
    for (size_t p = cpp.find(kOpen); p != std::string::npos; p = cpp.find(kOpen, p))
    {
        const size_t tail = cpp.find("}() , ", p);
        size_t q = tail + 6;
        for (int depth = 1; depth > 0 && q < cpp.size(); ++q)
            depth += cpp[q] == '(' ? 1 : cpp[q] == ')' ? -1 : 0;
        cpp.erase(q - 1, 1);
        cpp.erase(p, tail + 6 - p);
    }
    for (size_t p = cpp.find("ull}"); p != std::string::npos; p = cpp.find("ull}", p + 1))
    {
        size_t b = p;
        while (b > 0 && std::isdigit(static_cast<unsigned char>(cpp[b - 1])))
            --b;
        cpp.replace(b, p - b, "N");
    }
    return cpp;
}

enum class Cpp { Same, SameButInit, Skip };

struct Migrated
{
    std::string text;
    std::vector<hotc::MigrateFinding> findings;
};

// MIGRATION-TEMP: remove after migration (the old meaning of a plain class name)
// Sets the old meaning for the life of the object.
struct OldMeaning
{
    explicit OldMeaning(bool on) { hotc::g_old_class_meaning = on; }
    ~OldMeaning() { hotc::g_old_class_meaning = false; }
};

// Migrates the body. The old text and the new text must give the same C++. A second run must change nothing.
// "old": the body has the old meaning of a plain class name (the rules "class_value" and "handle_value_init").
// The new text and the second run have the new meaning: a plain class name is the handle.
Migrated migrated(const std::string& body, Cpp cpp = Cpp::Same, bool old = false)
{
    const hotc::TranslateOptions o = options(body);
    const hotc::MigrateResult r = [&] { const OldMeaning m(old); return hotc::migrate(o); }();
    EXPECT_TRUE(r.ok) << r.diagnostics;
    hotc::TranslateOptions again = o;
    again.script_text = r.text;
    const hotc::MigrateResult second = hotc::migrate(again);
    EXPECT_EQ(second.text, r.text);
    EXPECT_TRUE(second.findings.empty() || !r.findings.empty());
    if (cpp != Cpp::Skip)
    {
        const std::string before = [&] { const OldMeaning m(old); const hotc::OldHandleFormsAllowedScope f; return cpp_of(o, o.script_text); }();
        const std::string after = cpp_of(o, r.text);
        EXPECT_EQ(cpp == Cpp::SameButInit ? normalized(before) : before, cpp == Cpp::SameButInit ? normalized(after) : after);
    }
    return {r.text.substr(options("").script_text.size()), r.findings};
}

// The old meaning: the tests of the rules "class_value" and "handle_value_init".
Migrated migrated_old(const std::string& body, Cpp cpp = Cpp::Same)
{
    return migrated(body, cpp, true);
}

} // namespace

TEST(MigrateClassValue, FieldParameterLocalAndReturn)
{
    EXPECT_EQ(migrated_old("class H {\n    public Pt a;\n    public void F(Pt p) { Pt l; }\n    public Pt G() { return new $Pt(); }\n}\n").text,
        "class H {\n    public Value<Pt> a;\n    public void F(Value<Pt> p) { Value<Pt> l; }\n"
        "    public Value<Pt> G() { return new Pt(); }\n}\n");
}

TEST(MigrateClassValue, ContainerArgumentAndClone)
{
    EXPECT_EQ(migrated_old("class H {\n    public std.vector<Pt> v;\n    public void F(Pt p) { Pt q = p.Clone(); }\n}\n").text,
        "class H {\n    public std.vector<Value<Pt>> v;\n    public void F(Value<Pt> p) { Value<Pt> q = p.Clone(); }\n}\n");
}

TEST(MigrateClassValue, NewAndVarWithNew)
{
    // "new C(" stays. A "var" local with "new C(...)" gets the type: the C++ has the type for "auto".
    EXPECT_EQ(migrated_old("class H {\n    public void F() { Pt a = new Pt(); var b = new Pt(); var c = new Pt().x; Pt d = new $Pt(); }\n}\n", Cpp::Skip).text,
        "class H {\n    public void F() { Value<Pt> a = new Pt(); Value<Pt> b = new Pt(); var c = new Pt().x; Value<Pt> d = new Pt(); }\n}\n");
}

TEST(MigrateClassValue, InParameter)
{
    EXPECT_EQ(migrated_old("class H {\n    public void F(in Pt p) { }\n    public void G() { }\n}\n").text,
        "class H {\n    public void F(in Value<Pt> p) { }\n    public void G() { }\n}\n");
}

TEST(MigrateClassValue, StaticAccessHandleAndTypeTestStay)
{
    const std::string s = "class K {\n    public static int n = 3;\n    public int x = 0;\n    public K() { }\n    public static K Make() { return new K(); }\n}\n"
                          "class H {\n    public $Pt h;\n    public void F($Pt p) { int a = K.n; K k = K.Make(); bool t = p is $Pt; }\n}\n";
    EXPECT_EQ(migrated_old(s).text,
        "class K {\n    public static int n = 3;\n    public int x = 0;\n    public K() { }\n    public static Value<K> Make() { return new K(); }\n}\n"
        "class H {\n    public Pt h;\n    public void F(Pt p) { int a = K.n; Value<K> k = K.Make(); bool t = p is Pt; }\n}\n");
}

TEST(MigrateClassValue, SubclassAndCommentsAndStrings)
{
    EXPECT_EQ(migrated_old("class D : Pt { public Pt a; /* Pt */ public void F() { string s = \"Pt x\"; } // Pt\n}\n").text,
        "class D : Pt { public Value<Pt> a; /* Pt */ public void F() { string s = \"Pt x\"; } // Pt\n}\n");
}

TEST(MigrateClassValue, NativeBaseAndStructStay)
{
    const std::string s = "class H {\n    public Boss b = new $Boss();\n    public Stats s;\n    public $Pt h;\n}\n";
    EXPECT_EQ(migrated_old(s, Cpp::SameButInit).text, "class H {\n    public Boss b = new Boss();\n    public Stats s;\n    public Pt h;\n}\n");
}

TEST(MigrateClassValue, MethodAndOperator)
{
    EXPECT_EQ(migrated_old("class H {\n    public Pt Dup(Pt o) { return o.Clone(); }\n    public Pt operator+(Pt b) { return b.Clone(); }\n}\n").text,
        "class H {\n    public Value<Pt> Dup(Value<Pt> o) { return o.Clone(); }\n"
        "    public Value<Pt> operator+(Value<Pt> b) { return b.Clone(); }\n}\n");
}

TEST(MigrateHandleValueInit, FieldAndLocal)
{
    EXPECT_EQ(migrated_old("class H {\n    public Boss b;\n    public Weapon w;\n    public void F() { Boss c; Weapon d; }\n}\n", Cpp::SameButInit).text,
        "class H {\n    public Boss b = new Boss();\n    public Weapon w = new Weapon();\n"
        "    public void F() { Boss c = new Boss(); Weapon d = new Weapon(); }\n}\n");
}

TEST(MigrateHandleValueInit, InitializerStays)
{
    const std::string s = "class H {\n    public Boss b = new $Boss();\n    public $Boss h;\n    public $Weapon w;\n"
                          "    public void F() { Boss c = new Boss(); $Boss d; Weapon e = new Weapon(); }\n}\n";
    EXPECT_EQ(migrated_old(s, Cpp::SameButInit).text, "class H {\n    public Boss b = new Boss();\n    public Boss h;\n    public Weapon w;\n"
                                                      "    public void F() { Boss c = new Boss(); Boss d; Weapon e = new Weapon(); }\n}\n");
}

TEST(MigrateHandleValueInit, ModifiersAndComments)
{
    EXPECT_EQ(migrated_old("class H {\n    protected Boss s;\n    private Boss /* x */ q; // Boss z;\n}\n", Cpp::SameButInit).text,
        "class H {\n    protected Boss s = new Boss();\n    private Boss /* x */ q = new Boss(); // Boss z;\n}\n");
}

TEST(MigrateWeakAttr, FieldParameterAndLocal)
{
    EXPECT_EQ(migrated("class H {\n    [weak] public $Pt w = null;\n    public void F([weak] $Pt p) { [weak] $Pt l = null; }\n}\n").text,
        "class H {\n    public Weak<Pt> w = null;\n    public void F(Weak<Pt> p) { Weak<Pt> l = null; }\n}\n");
}

TEST(MigrateWeakAttr, AttributeOnItsOwnLine)
{
    EXPECT_EQ(migrated("class H {\n    [weak]\n    public $Pt w = null;\n}\n").text,
        "class H {\n    public Weak<Pt> w = null;\n}\n");
}

TEST(MigrateWeakAttr, OtherAttributesStay)
{
    EXPECT_EQ(migrated("class H {\n    [weak, alias(\"w\")] public $Pt a = null;\n    [alias(\"b\"), weak] public $Pt b = null;\n"
                       "    [weak] public $Pt c = null;\n}\n").text,
        "class H {\n    [alias(\"w\")] public Weak<Pt> a = null;\n    [alias(\"b\")] public Weak<Pt> b = null;\n"
        "    public Weak<Pt> c = null;\n}\n");
}

TEST(MigrateWeakAttr, NativeAndStructHandles)
{
    EXPECT_EQ(migrated("class H {\n    [weak] public $Weapon a = null;\n    [weak] public $Boss b = null;\n}\n").text,
        "class H {\n    public Weak<Weapon> a = null;\n    public Weak<Boss> b = null;\n}\n");
}

TEST(MigrateWeakAttr, NoWeakNoEdit)
{
    EXPECT_EQ(migrated("class H {\n    [alias(\"x\")] public $Pt a = null;\n    public Weak<Pt> b = null;\n}\n").text,
        "class H {\n    [alias(\"x\")] public Pt a = null;\n    public Weak<Pt> b = null;\n}\n");
}

TEST(MigrateBoxStruct, FieldParameterLocalReturnAndCast)
{
    EXPECT_EQ(migrated("class H {\n    public $Stats s = null;\n    public void F($Stats p) { $Stats l = new $Stats(); $Stats m = ($Stats)p; }\n"
                       "    public $Stats G() { return new $Stats(); }\n}\n").text,
        "class H {\n    public Box<Stats> s = null;\n    public void F(Box<Stats> p) { Box<Stats> l = new Box<Stats>(); Box<Stats> m = (Box<Stats>)p; }\n"
        "    public Box<Stats> G() { return new Box<Stats>(); }\n}\n");
}

TEST(MigrateBoxStruct, ContainerArgumentAndValueStruct)
{
    EXPECT_EQ(migrated("class H {\n    public std.vector<$Stats> v;\n    public Stats s;\n    public void F() { foreach ($Stats q in v) { } }\n}\n").text,
        "class H {\n    public std.vector<Box<Stats>> v;\n    public Stats s;\n    public void F() { foreach (Box<Stats> q in v) { } }\n}\n");
}

TEST(MigrateBoxStruct, ClassHandleGoesToHandleMark)
{
    EXPECT_EQ(migrated("class H {\n    public $Pt h;\n    public $Boss b;\n}\n").text, "class H {\n    public Pt h;\n    public Boss b;\n}\n");
}

TEST(MigrateClassValue, MemberWithoutAccessWord)
{
    // The rule "access_default" inserts at the start of the type: both edits stay.
    const OldMeaning old(true);
    const hotc::MigrateResult r = hotc::migrate(options("class H {\n    Pt a;\n    Pt F(Pt p) { return p.Clone(); }\n}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.text.find("class H {\n    public Value<Pt> a;\n    public Value<Pt> F(Value<Pt> p)"), std::string::npos) << r.text;
}

TEST(MigrateHandleMark, EachTypePosition)
{
    const Migrated r = migrated("using P = $Pt;\nclass H {\n    public $Pt a;\n    public std.vector<std.vector<$Pt>> v;\n"
                       "    public $Pt F($Pt p, ref $Pt r) { $Pt l = p; foreach ($Pt q in v[0]) { } bool t = p is $Pt; $Pt c = p as $Pt;"
                       " $Pt d = ($Pt)p; P e = l; return new $Pt(); }\n}\n");
    EXPECT_EQ(r.text, "using P = Pt;\nclass H {\n    public Pt a;\n    public std.vector<std.vector<Pt>> v;\n"
        "    public Pt F(Pt p, ref Pt r) { Pt l = p; foreach (Pt q in v[0]) { } bool t = p is Pt; Pt c = p as Pt;"
        " Pt d = (Pt)p; P e = l; return new Pt(); }\n}\n");
    EXPECT_TRUE(r.findings.empty());
}

TEST(MigrateHandleMark, CastForms)
{
    const Migrated r = migrated("class H {\n    public int F(Pt p, $Weapon w) { Pt a = ($Pt)p; Pt b = ( $Pt )(p);"
                                " Weapon c = ($Weapon)w; return (($Pt)p).x; }\n}\n");
    EXPECT_EQ(r.text, "class H {\n    public int F(Pt p, Weapon w) { Pt a = (Pt)p; Pt b = ( Pt )(p);"
                      " Weapon c = (Weapon)w; return ((Pt)p).x; }\n}\n");
    EXPECT_TRUE(r.findings.empty());
}

// A local of a lambda, a parameter of a lambda and a captured variable keep the handle meaning.
TEST(MigrateHandleMark, LambdaLocalParameterAndCapture)
{
    const auto body = [](const std::string& m)
    {
        return "class H {\n    public " + m + "Weapon w = null;\n    public void F(" + m + "Weapon c, " + m + "Pt cp) {\n"
            "        var f = (" + m + "Weapon a, " + m + "Pt ap) => { " + m + "Weapon l = a; " + m + "Weapon d = c; " + m
            + "Pt lp = cp; return l != null && d != null && lp != null && ap != null; };\n        f(c, cp);\n    }\n}\n"
            "void G(" + m + "Weapon c) {\n    var g = () => { " + m + "Weapon l = c; if (l != null) { } };\n    g();\n}\n";
    };
    EXPECT_EQ(migrated(body("$")).text, body(""));
}

// A native handle class in a template argument and in a function type keeps the handle meaning.
TEST(MigrateHandleMark, NativeClassInTemplateArgument)
{
    const auto body = [](const std::string& m)
    {
        return "class H {\n    public std.vector<" + m + "Weapon> v;\n    public std.function<" + m + "Weapon(int)> f;\n"
            "    public std.shared_ptr<Weapon> s;\n    public void F() { " + m + "Weapon a = f(1); v.push_back(a); "
            + m + "Weapon b = v[0]; if (a != null && b != null) { } }\n}\n";
    };
    EXPECT_EQ(migrated(body("$")).text, body(""));
}

TEST(MigrateHandleMark, NativeClassAndCommentsAndStrings)
{
    EXPECT_EQ(migrated("class H {\n    public $Weapon w = new $Weapon(); // $Weapon\n    public $Boss b; /* $Boss */\n"
                       "    public string s = \"$Weapon x\";\n}\n").text,
        "class H {\n    public Weapon w = new Weapon(); // $Weapon\n    public Boss b; /* $Boss */\n"
        "    public string s = \"$Weapon x\";\n}\n");
}

TEST(MigrateHandleMark, PointerToAHandle)
{
    EXPECT_EQ(migrated("class H {\n    public void F($Weapon* p) { }\n}\n").text, "class H {\n    public void F(Weapon* p) { }\n}\n");
}

TEST(MigrateHandleMark, WithWeakAttr)
{
    EXPECT_EQ(migrated("class H {\n    [weak] public $Pt w = null;\n    public std.vector<$Pt> v;\n"
                       "    public void F() { [weak] $Weapon l = null; }\n}\n").text,
        "class H {\n    public Weak<Pt> w = null;\n    public std.vector<Pt> v;\n    public void F() { Weak<Weapon> l = null; }\n}\n");
}

TEST(MigrateHandleMark, WithBoxStruct)
{
    // "box_struct" and "handle_mark" give the same edit for "$S": the text gets one Box<S>. Only
    // "handle_mark" edits "new $S(".
    EXPECT_EQ(migrated("class H {\n    public $Stats s = new $Stats();\n    public std.vector<$Stats> v;\n    public $Pt h;\n"
                       "    public void F($Stats p) { }\n}\n").text,
        "class H {\n    public Box<Stats> s = new Box<Stats>();\n    public std.vector<Box<Stats>> v;\n    public Pt h;\n"
        "    public void F(Box<Stats> p) { }\n}\n");
}

TEST(MigrateHandleMark, WithClassValue)
{
    // The old meaning: a plain class name is the box. The second run reads the new meaning.
    EXPECT_EQ(migrated_old("class H {\n    public Pt a;\n    public $Pt h = new $Pt();\n    public void F(Pt p, $Pt q) { }\n}\n").text,
        "class H {\n    public Value<Pt> a;\n    public Pt h = new Pt();\n    public void F(Value<Pt> p, Pt q) { }\n}\n");
}

// MIGRATION-TEMP: remove after migration (one test for each old form: the error names the new form)
namespace
{
std::string old_form_error(const std::string& body)
{
    const hotc::TranslateResult r = hotc::translate(options(body));
    EXPECT_FALSE(r.ok) << body;
    return r.diagnostics;
}
} // namespace

TEST(MigrateHandleMark, OldHandleMarkNamesTheNewForm)
{
    EXPECT_NE(old_form_error("class F1 {\n    public $Pt h;\n}\n").find("error: write 'Pt' for '$Pt': "), std::string::npos);
}

TEST(MigrateHandleMark, OldNewHandleNamesTheNewForm)
{
    EXPECT_NE(old_form_error("class F2 {\n    public Pt h = new $Pt();\n}\n").find("error: write 'new Pt(' for 'new $Pt(': "),
        std::string::npos);
}

TEST(MigrateHandleMark, OldWeakAttributeNamesTheNewForm)
{
    EXPECT_NE(old_form_error("class F3 {\n    [weak] public Pt w = null;\n}\n").find("error: write 'Weak<T>' for '[weak] $T' (rule 'weak_attr')"),
        std::string::npos);
}

TEST(MigrateHandleMark, OldStructBoxNamesTheNewForm)
{
    EXPECT_NE(old_form_error("class F4 {\n    public $Stats s;\n}\n").find("error: write 'Box<Stats>' for '$Stats': "),
        std::string::npos);
}

// MIGRATION-TEMP: remove after migration (the old forms are errors)
TEST(MigrateHandleMark, OldFormsAreErrors)
{
    const auto diagnostics = [](const std::string& body)
    {
        const hotc::TranslateResult r = hotc::translate(options(body));
        EXPECT_FALSE(r.ok) << body;
        return r.diagnostics;
    };
    const auto expect_has = [](const std::string& text, const std::string& part)
    { EXPECT_NE(text.find(part), std::string::npos) << text; };
    expect_has(diagnostics("class E1 {\n    public $Pt h;\n}\n"),
        "write 'Pt' for '$Pt': a class name is the handle (rule 'handle_mark'): run hotc --migrate");
    expect_has(diagnostics("class E2 {\n    public Pt h = new $Pt();\n}\n"),
        "write 'new Pt(' for 'new $Pt(': a class name is the handle (rule 'handle_mark'): run hotc --migrate");
    expect_has(diagnostics("class E3 {\n    public std.vector<$Weapon> v;\n}\n"), "write 'Weapon' for '$Weapon'");
    expect_has(diagnostics("class E4 {\n    [weak] public Pt w = null;\n}\n"),
        "write 'Weak<T>' for '[weak] $T' (rule 'weak_attr'): run hotc --migrate");
    expect_has(diagnostics("class E5 {\n    public void F() { [weak] Pt l = null; }\n}\n"), "(rule 'weak_attr')");
    expect_has(diagnostics("class E6 {\n    public $Stats s = null;\n}\n"),
        "write 'Box<Stats>' for '$Stats': a box of a struct is Box<S> (rule 'box_struct'): run hotc --migrate");
    expect_has(diagnostics("class E10 {\n    public Pt F(Pt p) { return ($Pt)p; }\n}\n"), "write 'Pt' for '$Pt'");
    expect_has(diagnostics("class E7 {\n    public Box<Stats> s = new $Stats();\n}\n"), "write 'new Box<Stats>(' for 'new $Stats('");
    // The migrate run reads the old forms.
    const hotc::MigrateResult m =
        hotc::migrate(options("class E8 {\n    [weak] public $Pt w = null;\n    public $Stats s = new $Stats();\n}\n"));
    ASSERT_TRUE(m.ok) << m.diagnostics;
    EXPECT_NE(m.text.find("class E8 {\n    public Weak<Pt> w = null;\n    public Box<Stats> s = new Box<Stats>();\n}\n"),
        std::string::npos) << m.text;
    // The new forms are no error.
    const hotc::TranslateResult ok = hotc::translate(
        options("class E9 {\n    public Pt h = new Pt();\n    public Weak<Pt> w = null;\n    public Box<Stats> s = new Box<Stats>();\n}\n"));
    EXPECT_TRUE(ok.ok) << ok.diagnostics;
}
