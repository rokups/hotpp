// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the reverse mapper (src/translator/cpp_form.h): one test for each row of the table
// "Result for each C++ type" in design 04. A probe file gives the clang types.
#include "cpp_form.h"
#include "hot/hotc_lib.h"
#include "support/type_model_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace hotc;
using namespace type_model_test;

namespace
{

// The C++ library of the probe: a counted class with its pointers, and the standard templates.
const char* const kProbe = R"(
namespace std {
template <class T> class shared_ptr {};
template <class T> class unique_ptr {};
template <class T> class enable_shared_from_this {};
template <class T> class optional {};
template <class T> class vector {};
}
namespace Urho3D {
class RefCounted {};
class Node : public RefCounted {};
class Plain {};
template <class T> class SharedPtr {};
template <class T> class WeakPtr {};
}
class Esft : public std::enable_shared_from_this<Esft> {};
class NotEsft {};
using namespace Urho3D;
struct StringImpl {};
using String = StringImpl;
using NodePtr = SharedPtr<Node>;
)";

struct Probe
{
    CXIndex index = clang_createIndex(0, 0);
    CXTranslationUnit tu = nullptr;
    CXCursor fn = clang_getNullCursor();

    explicit Probe(const std::string& decl)
    {
        const std::string text = std::string(kProbe) + decl + "\n";
        CXUnsavedFile file{"cpp_form_probe.cpp", text.c_str(), text.size()};
        const char* args[] = {"-x", "c++", "-std=c++17"};
        tu = clang_parseTranslationUnit(index, "cpp_form_probe.cpp", args, 3, &file, 1, CXTranslationUnit_None);
        clang_visitChildren(
            clang_getTranslationUnitCursor(tu),
            [](CXCursor c, CXCursor, CXClientData data)
            {
                CXString s = clang_getCursorSpelling(c);
                const bool hit = std::string(clang_getCString(s)) == "probe_fn";
                clang_disposeString(s);
                if (hit)
                    *static_cast<CXCursor*>(data) = c;
                return hit ? CXChildVisit_Break : CXChildVisit_Continue;
            },
            &fn);
    }
    ~Probe()
    {
        clang_disposeTranslationUnit(tu);
        clang_disposeIndex(index);
    }
    CXType param() const { return clang_getCursorType(clang_Cursor_getArgument(fn, 0)); }
    CXType result() const { return clang_getCursorResultType(fn); }
};

// The text of a form: the modifier word, then the type. The marker of the standard namespace goes.
std::string show(ast::TypeRef r)
{
    static const char* const modes[] = {"", "in ", "ref ", "out ", ""};
    const ast::ParamMode mode = r.mode;
    r.mode = ast::ParamMode::Plain; // render() writes the C++ reference of a mode
    std::string t = ast::render(r);
    if (!t.empty() && t[0] == '\x01')
        t.erase(0, 1);
    return modes[static_cast<int>(mode)] + t;
}

class CppForm : public ::testing::Test
{
protected:
    Fixture f;

    void SetUp() override
    {
        ast::Stub node = stub("Urho3D::Node", "Urho3D::SharedPtr<$T>");
        node.weak_handle = "Urho3D::WeakPtr<$T>";
        f.add({node});
        f.model.set_classes(
            [](const std::string& n)
            {
                TypeModel::ClassFacts c;
                c.known = true;
                c.shared_from_this = n == "Esft";
                return c;
            });
    }
    // The form of the parameter type "decl".
    std::string param(const std::string& decl, FormPos pos = FormPos::Param)
    {
        Probe p("void probe_fn(" + decl + ");");
        return show(hot_form(p.param(), pos, f.model));
    }
    std::string result(const std::string& decl)
    {
        Probe p(decl + " probe_fn();");
        return show(hot_form(p.result(), FormPos::Result, f.model));
    }
};

} // namespace

// "T" of a type without a count: T.
TEST_F(CppForm, PlainTypeKeepsItsName)
{
    EXPECT_EQ(param("int"), "int");
    EXPECT_EQ(param("unsigned long long"), "unsigned long long");
    EXPECT_EQ(param("Plain"), "Urho3D::Plain");
    EXPECT_EQ(param("String"), "String"); // an alias of a plain class keeps its name
    EXPECT_EQ(param("std::vector<int>"), "std::vector<int>");
    EXPECT_EQ(result("float"), "float");
}

// "T" of a counted type: Value<T>.
TEST_F(CppForm, CountedByValueIsValue)
{
    EXPECT_EQ(param("Node"), "Value<Urho3D::Node>");
    EXPECT_EQ(result("Node"), "Value<Urho3D::Node>");
    EXPECT_EQ(param("Node", FormPos::Field), "Value<Urho3D::Node>");
}

// "T&": ref T.
TEST_F(CppForm, ReferenceIsRef)
{
    EXPECT_EQ(param("Node&"), "ref Urho3D::Node");
    EXPECT_EQ(param("Plain&"), "ref Urho3D::Plain");
    EXPECT_EQ(result("Node&"), "ref Urho3D::Node");
}

// "const T&": in T for a parameter, out T for a result.
TEST_F(CppForm, ConstReferenceIsInOrOut)
{
    EXPECT_EQ(param("const Node&"), "in Urho3D::Node");
    EXPECT_EQ(param("const int&"), "in int");
    EXPECT_EQ(result("const Node&"), "out Urho3D::Node");
    EXPECT_EQ(result("const Plain&"), "out Urho3D::Plain");
}

// "T*": T*.
TEST_F(CppForm, PointerStaysPointer)
{
    EXPECT_EQ(param("Node*"), "Urho3D::Node*");
    EXPECT_EQ(param("int*"), "int*");
    EXPECT_EQ(result("Plain*"), "Urho3D::Plain*");
}

// "const T*": readonly T*.
TEST_F(CppForm, ConstPointerIsReadonly)
{
    EXPECT_EQ(param("const Node*"), "readonly Urho3D::Node*");
    EXPECT_EQ(param("const unsigned*"), "readonly unsigned int*");
    EXPECT_EQ(result("const Plain*"), "readonly Urho3D::Plain*");
}

// "T&&": the by-value form.
TEST_F(CppForm, RvalueReferenceIsByValue)
{
    EXPECT_EQ(param("Plain&&"), "Urho3D::Plain");
    EXPECT_EQ(param("Node&&"), "Value<Urho3D::Node>");
    EXPECT_EQ(param("int&&"), "int");
}

// "T*&": ref T*.
TEST_F(CppForm, PointerReferenceIsRefPointer)
{
    EXPECT_EQ(param("Node*&"), "ref Urho3D::Node*");
}

// "T**": T**.
TEST_F(CppForm, PointerToPointerStays)
{
    EXPECT_EQ(param("Node**"), "Urho3D::Node**");
    EXPECT_EQ(param("const Node**"), "readonly Urho3D::Node**");
}

// A counted pointer such as "SharedPtr<T>": T. An alias of it too.
TEST_F(CppForm, CountedPointerIsPlainClass)
{
    EXPECT_EQ(param("SharedPtr<Node>"), "Urho3D::Node");
    EXPECT_EQ(result("SharedPtr<Node>"), "Urho3D::Node");
    EXPECT_EQ(param("NodePtr"), "Urho3D::Node");
    EXPECT_EQ(param("SharedPtr<Node>", FormPos::Field), "Urho3D::Node");
}

// "const SharedPtr<T>&": in SharedPtr<T>.
TEST_F(CppForm, ConstReferenceToCountedPointerIsIn)
{
    EXPECT_EQ(param("const SharedPtr<Node>&"), "in Urho3D::SharedPtr<Urho3D::Node>");
}

// "SharedPtr<T>&": ref SharedPtr<T>.
TEST_F(CppForm, ReferenceToCountedPointerIsRef)
{
    EXPECT_EQ(param("SharedPtr<Node>&"), "ref Urho3D::SharedPtr<Urho3D::Node>");
}

// A weak pointer such as "WeakPtr<T>": Weak<T>.
TEST_F(CppForm, WeakPointerIsWeak)
{
    EXPECT_EQ(param("WeakPtr<Node>"), "Weak<Urho3D::Node>");
    EXPECT_EQ(result("WeakPtr<Node>"), "Weak<Urho3D::Node>");
}

// "std::shared_ptr<T>": T if T derives from enable_shared_from_this, else std.shared_ptr<T>.
TEST_F(CppForm, StdSharedPtrNeedsSharedFromThis)
{
    EXPECT_EQ(param("std::shared_ptr<Esft>"), "Esft");
    EXPECT_EQ(param("std::shared_ptr<NotEsft>"), "std::shared_ptr<NotEsft>");
}

// "std::unique_ptr<T>": std.unique_ptr<T>.
TEST_F(CppForm, UniquePtrKeepsItsName)
{
    EXPECT_EQ(param("std::unique_ptr<Node>"), "std::unique_ptr<Urho3D::Node>");
    EXPECT_EQ(result("std::unique_ptr<int>"), "std::unique_ptr<int>");
}

// "optional<X>" of the selected optional template: X?.
TEST_F(CppForm, OptionalIsNullable)
{
    EXPECT_EQ(param("std::optional<int>"), "int?");
    EXPECT_EQ(param("std::optional<Node>"), "Value<Urho3D::Node>?");
    EXPECT_EQ(param("const std::optional<int>&"), "in int?");
}

// "const char*": readonly char*.
TEST_F(CppForm, ConstCharPointerIsReadonlyChar)
{
    EXPECT_EQ(param("const char*"), "readonly char*");
    EXPECT_EQ(result("const char*"), "readonly char*");
}

// ------------------------------------------------------------------ stable getter fact
namespace
{
bool stable_of(const char* method, bool skip_bodies = false)
{
    const std::string text = R"(
struct Inner { int v; };
struct Box {
    int a_ = 0; Inner in_; Inner* p_ = nullptr; int items_[4] = {};
    int Plain() const { return a_; }
    int Path() const { return in_.v; }
    int ThisArrow() const { return this->a_; }
    int Index(int i) const { return items_[i]; }
    int PtrStep() const { return p_->v; }
    int Call() const { return Fn(); }
    int Fn() const { return 0; }
    int Two() const { int x = a_; return x; }
    int Out() const;
    int Next() const { return a_; }
    static int S() { return 0; }
};
int Box::Out() const { return a_; }
)";
    CXIndex index = clang_createIndex(0, 0);
    CXUnsavedFile file{"stable_probe.cpp", text.c_str(), text.size()};
    const char* args[] = {"-x", "c++", "-std=c++17"};
    CXTranslationUnit tu = clang_parseTranslationUnit(index, "stable_probe.cpp", args, 3, &file, 1,
        skip_bodies ? CXTranslationUnit_SkipFunctionBodies : CXTranslationUnit_None);
    struct Hit
    {
        const char* name;
        bool found = false;
        bool res = false;
    } hit{method};
    clang_visitChildren(
        clang_getTranslationUnitCursor(tu),
        [](CXCursor c, CXCursor, CXClientData d)
        {
            auto& h = *static_cast<Hit*>(d);
            if (clang_getCursorKind(c) != CXCursor_CXXMethod)
                return clang_getCursorKind(c) == CXCursor_StructDecl ? CXChildVisit_Recurse : CXChildVisit_Continue;
            CXString s = clang_getCursorSpelling(c);
            if (!h.found && std::string(clang_getCString(s)) == h.name)
            {
                h.found = true;
                h.res = is_stable_getter(c);
            }
            clang_disposeString(s);
            return CXChildVisit_Continue;
        },
        &hit);
    clang_disposeTranslationUnit(tu);
    clang_disposeIndex(index);
    EXPECT_TRUE(hit.found) << method;
    return hit.res;
}
} // namespace

TEST(StableFact, GetterOfAFieldPathIsStable)
{
    EXPECT_TRUE(stable_of("Plain"));
    EXPECT_TRUE(stable_of("Path"));
    EXPECT_TRUE(stable_of("ThisArrow"));
}

// A parse without the bodies (the facts parse) has no stable getter.
TEST(StableFact, SkippedBodyGivesFalse)
{
    for (const char* m : {"Plain", "Path", "ThisArrow", "Index", "PtrStep", "Call", "Two", "Out", "S"})
        EXPECT_FALSE(stable_of(m, true)) << m;
}

// The facts probe parses the bodies again for a "stable:" request, and only then.
TEST(StableFact, BodyParseOfTheProbeAnswersStable)
{
    const std::string head = "struct Inner { int v = 0; };\nint Fn();\n"
                             "struct Box {\n    int a_ = 0; Inner in_; Inner* p_ = nullptr; int items_[4] = {};\n"
                             "    const int& Plain() const { return a_; }\n    const int& Path() const { return in_.v; }\n"
                             "    const int& ThisArrow() const { return this->a_; }\n"
                             "    const int& Index(int i) const { return items_[i]; }\n"
                             "    const int& PtrStep() const { return p_->v; }\n    int Call() const { return Fn(); }\n"
                             "    int Two() const { int x = a_; return x; }\n    int Out() const;\n"
                             "    static int S() { return 0; }\n};\n";
    std::vector<std::string> ms;
    for (const char* m : {"Plain", "Path", "ThisArrow", "Index", "PtrStep", "Call", "Two", "Out", "S"})
        ms.push_back(std::string("stable:") + m);
    const hotc::ProbeFactsResult r = hotc::probe_facts(head, {{"Box", ms}});
    EXPECT_EQ(r.body_parses, 1);
    for (const char* m : {"Plain", "Path", "ThisArrow"})
        EXPECT_TRUE(r.facts.at(std::string("Box|stable:") + m)) << m;
    for (const char* m : {"Index", "PtrStep", "Call", "Two", "Out", "S"})
        EXPECT_FALSE(r.facts.at(std::string("Box|stable:") + m)) << m;
    EXPECT_EQ(hotc::probe_facts(head, {{"Box", {"const:Plain"}}}).body_parses, 0);
}

TEST(StableFact, OtherBodiesAreNotStable)
{
    EXPECT_FALSE(stable_of("Index"));
    EXPECT_FALSE(stable_of("PtrStep"));
    EXPECT_FALSE(stable_of("Call"));
    EXPECT_FALSE(stable_of("Two"));
    EXPECT_FALSE(stable_of("Out"));
    EXPECT_FALSE(stable_of("S"));
}

// A type text that is not C++ is not known, and it does not hide the facts of a later type.
TEST(NativeFactsProbe, InvalidTypeTextIsNotKnown)
{
    const hotc::ProbeFactsResult r = hotc::probe_facts("#include <string>\n", {{"Foo?", {}}, {"std::string", {}}});
    EXPECT_FALSE(r.facts.at("Foo?"));
    EXPECT_TRUE(r.facts.at("std::string"));
}
