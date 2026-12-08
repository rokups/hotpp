// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the type grammar (parser/type_grammar.cpp): the tree of a type and its text. The
// text of each type field is render() of the tree.
#include "parser/statement.h"
#include "support/statement_parse_test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace hotc;
using ast::TypeRef;

namespace
{

// The local declaration of the first statement. The test fails when it is another statement.
const ast::VarDeclStmt& decl_of(const stmt_test::Parsed& p)
{
    static const ast::VarDeclStmt none;
    if (p.block.stmts.empty())
    {
        ADD_FAILURE() << "no statement in: " << p.text;
        return none;
    }
    const auto* d = std::get_if<ast::VarDeclStmt>(&p.block.stmts[0]->v);
    if (!d)
        ADD_FAILURE() << "not a declaration: " << p.text;
    return d ? *d : none;
}

// The tree of a local declaration that has no errors. The text of the field is render(tree).
TypeRef tree_of(const std::string& text)
{
    stmt_test::Parsed p(text);
    EXPECT_TRUE(p.diag.items.empty()) << text << "\n" << p.diag.format("t");
    const ast::VarDeclStmt& d = decl_of(p);
    EXPECT_EQ(d.type, ast::render(d.type_tree)) << text;
    return d.type_tree;
}

std::vector<std::string> path(std::initializer_list<const char*> parts)
{
    return std::vector<std::string>(parts.begin(), parts.end());
}

// The first error of a text: the position and the message.
struct FirstError
{
    uint32_t pos = 0;
    std::string msg;
};

FirstError first_error(const std::string& text)
{
    stmt_test::Parsed p(text);
    if (p.diag.items.empty())
    {
        ADD_FAILURE() << "no error in: " << text;
        return {};
    }
    return {p.diag.items[0].pos, p.diag.items[0].msg};
}

TEST(TypeTree, NestedTemplates)
{
    const TypeRef t = tree_of("std.map<int, std.vector<Foo>> m;");
    EXPECT_EQ(t.kind, TypeRef::Kind::Name);
    EXPECT_EQ(t.path, path({"std", "map"}));
    ASSERT_TRUE(t.has_args);
    ASSERT_EQ(t.args.size(), 2u);
    EXPECT_EQ(t.args[0].path, path({"int32_t"}));
    EXPECT_EQ(t.args[1].path, path({"std", "vector"}));
    ASSERT_EQ(t.args[1].args.size(), 1u);
    EXPECT_EQ(t.args[1].args[0].path, path({"Foo"}));
    EXPECT_EQ(ast::render(t), "\x01std::map<int32_t, \x01std::vector<Foo>>");
}

TEST(TypeTree, FunctionTypeArgument)
{
    const TypeRef t = tree_of("std.function<int(int, float)> f;");
    ASSERT_EQ(t.args.size(), 1u);
    const TypeRef& f = t.args[0];
    EXPECT_EQ(f.kind, TypeRef::Kind::Func);
    ASSERT_EQ(f.args.size(), 3u);
    EXPECT_EQ(f.args[0].path, path({"int32_t"}));
    EXPECT_EQ(f.args[2].path, path({"float"}));
    EXPECT_EQ(ast::render(t), "\x01std::function<int32_t(int32_t, float)>");
}

TEST(TypeTree, NumberArgument)
{
    const TypeRef t = tree_of("std.array<int, 4> a;");
    ASSERT_EQ(t.args.size(), 2u);
    EXPECT_EQ(t.args[1].kind, TypeRef::Kind::Number);
    EXPECT_EQ(ast::render(t.args[1]), "4");
}

TEST(TypeTree, HandleMark)
{
    const TypeRef t = tree_of("$Foo f = null;");
    EXPECT_TRUE(t.handle);
    EXPECT_EQ(t.path, path({"Foo"}));
    EXPECT_EQ(ast::render(t), "$Foo");
}

TEST(TypeTree, PointerAndOptionalMarks)
{
    const TypeRef t = tree_of("Foo** p = null;");
    ASSERT_EQ(t.marks.size(), 2u);
    EXPECT_EQ(t.marks[1].kind, TypeRef::Mark::Kind::Pointer);
    const TypeRef o = tree_of("int? o = null;");
    ASSERT_EQ(o.marks.size(), 1u);
    EXPECT_EQ(o.marks[0].kind, TypeRef::Mark::Kind::Optional);
    EXPECT_EQ(ast::render(o), "int32_t?");
}

TEST(TypeTree, OptionalAfterPointerIsAnError)
{
    const FirstError e = first_error("Foo*? p = null;");
    EXPECT_EQ(e.pos, 0u);
    EXPECT_EQ(e.msg, "\"?\" cannot follow a pointer or handle; T* and a class handle T are already nullable");
}

TEST(TypeTree, FixedSizeArrays)
{
    const TypeRef t = tree_of("int[3][4] a;");
    ASSERT_EQ(t.marks.size(), 2u);
    EXPECT_TRUE(t.marks[0].fixed());
    EXPECT_EQ(t.marks[0].size, 3u);
    EXPECT_EQ(t.marks[1].size, 4u);
    EXPECT_EQ(ast::render(t), "\x01std::array<\x01std::array<int32_t, 4>, 3>");
    EXPECT_EQ(ast::render(t, true), "int32_t[3][4]");
}

// "T[]" is the tree "std.vector<T>". The "?" after the "[]" stays on the vector.
TEST(TypeTree, ArrayIsAVector)
{
    const TypeRef t = tree_of("int[]? v = x;");
    EXPECT_EQ(t.path, path({"std", "vector"}));
    ASSERT_EQ(t.args.size(), 1u);
    EXPECT_TRUE(t.args[0].marks.empty());
    ASSERT_EQ(t.marks.size(), 1u);
    EXPECT_EQ(t.marks[0].kind, TypeRef::Mark::Kind::Optional);
    EXPECT_EQ(ast::render(t), "\x01std::vector<int32_t>?");
}

TEST(TypeTree, ArraySizeErrors)
{
    EXPECT_EQ(first_error("int[n] a;").msg, "the size of an array must be an integer literal");
    EXPECT_EQ(first_error("int[0] a;").msg, "the size of an array must be at least 1");
}

TEST(TypeTree, ValueStaysForTheFlip)
{
    const TypeRef t = tree_of("Value<C> v;");
    EXPECT_TRUE(t.is("Value"));
    ASSERT_EQ(t.args.size(), 1u);
    EXPECT_EQ(t.args[0].path, path({"C"}));
    EXPECT_EQ(ast::render(t), "Value<C>");
}

TEST(TypeTree, ValueInsideTemplate)
{
    const TypeRef t = tree_of("std.vector<Value<C>> list;");
    ASSERT_EQ(t.args.size(), 1u);
    EXPECT_TRUE(t.args[0].is("Value"));
    EXPECT_EQ(ast::render(t), "\x01std::vector<Value<C>>");
}

TEST(TypeTree, BoxIsTheHandleOfTheStruct)
{
    const TypeRef t = tree_of("Box<S> b = null;");
    EXPECT_TRUE(t.handle);
    EXPECT_EQ(t.path, path({"S"}));
    EXPECT_FALSE(t.has_args);
    EXPECT_EQ(ast::render(t), "$S");
}

TEST(TypeTree, WeakStaysForTheWeakPass)
{
    const TypeRef t = tree_of("Weak<T> w = null;");
    EXPECT_TRUE(t.is("Weak"));
    EXPECT_EQ(ast::render(t), "Weak<T>");
}

TEST(TypeTree, WeakInsideTemplateIsAnError)
{
    const FirstError e = first_error("std.vector<Weak<T>> w;");
    EXPECT_EQ(e.pos, 0u);
    EXPECT_EQ(e.msg, "Weak<T> is valid only as the full type of a field, a parameter or a local");
}

TEST(TypeTree, ParameterModes)
{
    stmt_test::Parsed p("var f = (in Foo a, ref int b, out int c) => 0;");
    ASSERT_TRUE(p.diag.items.empty()) << p.diag.format("t");
    const ast::VarDeclStmt& d = decl_of(p);
    ASSERT_TRUE(d.init);
    const auto* l = std::get_if<ast::LambdaExpr>(&d.init->v);
    ASSERT_NE(l, nullptr);
    ASSERT_EQ(l->params.size(), 3u);
    EXPECT_EQ(l->params[0].type_tree.mode, ast::ParamMode::In);
    EXPECT_EQ(l->params[0].type, "const Foo&");
    EXPECT_EQ(l->params[1].type_tree.mode, ast::ParamMode::Ref);
    EXPECT_EQ(l->params[1].type, "int32_t&");
    EXPECT_EQ(l->params[2].type, ast::render(l->params[2].type_tree));
}

TEST(TypeTree, OldCppSpellingIsAnError)
{
    const FirstError e = first_error("unsigned int x;");
    EXPECT_EQ(e.pos, 0u);
    EXPECT_EQ(e.msg, "'unsigned int' is not a script type; use 'uint'");
}

TEST(TypeTree, ErrorPositions)
{
    const FirstError colons = first_error("std::string s;");
    EXPECT_EQ(colons.pos, 3u);
    EXPECT_EQ(colons.msg, "use '.' instead of '::'");
    const FirstError amp = first_error("Foo& x = y;");
    EXPECT_EQ(amp.pos, 3u);
    EXPECT_EQ(amp.msg, "\"&\" is not a type suffix; write ref T x");
    const FirstError handle = first_error("$int x;");
    EXPECT_EQ(handle.pos, 0u);
    EXPECT_EQ(handle.msg, "\"$\" needs a class type");
    // A "." needs a name after it.
    const FirstError dot = first_error("Foo.<int> x;");
    EXPECT_EQ(dot.pos, 3u);
    EXPECT_EQ(dot.msg, "unexpected trailing separator, found '.'");
}

// "readonly T*" is the C++ "const T*": the tree has the readonly mark and the text of "const T*".
TEST(TypeTree, ReadonlyPtr)
{
    const TypeRef t = tree_of("readonly Foo* p = q;");
    EXPECT_TRUE(t.readonly);
    EXPECT_EQ(t.words, path({"const"}));
    EXPECT_EQ(t.path, path({"Foo"}));
    EXPECT_EQ(ast::render(t), "const Foo*");
    const TypeRef arg = tree_of("std.vector<readonly Foo*> v;");
    ASSERT_EQ(arg.args.size(), 1u);
    EXPECT_TRUE(arg.args[0].readonly);
    EXPECT_EQ(ast::render(arg.args[0]), "const Foo*");
}

// "unsafe { ... }" is a block with the unsafe mark.
TEST(TypeTree, UnsafeBlock)
{
    stmt_test::Parsed p("unsafe { var a = 1; }");
    EXPECT_TRUE(p.diag.items.empty()) << p.diag.format("t");
    ASSERT_EQ(p.block.stmts.size(), 1u);
    const auto* b = std::get_if<ast::BlockStmt>(&p.block.stmts[0]->v);
    ASSERT_NE(b, nullptr);
    EXPECT_TRUE(b->is_unsafe);
    EXPECT_EQ(b->stmts.size(), 1u);
}

} // namespace
