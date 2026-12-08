// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The clause "where T : A, B" of a generic (doc/generics.md). The translator checks each
// instantiation: each named type is the type argument, or a base or an interface of it.
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const std::string kShapes = "interface IDraw { int Draw(); }\n"
                            "class Shape { public int id; }\n"
                            "class Circle : Shape, IDraw { public sealed override int Draw() => 1; }\n"
                            "class Square : Shape { }\n";

size_t error_count(const std::string& diagnostics)
{
    size_t n = 0;
    for (size_t at = diagnostics.find(": error: "); at != std::string::npos; at = diagnostics.find(": error: ", at + 1))
        ++n;
    return n;
}

TEST(GenericsWhere, BaseAndInterfaceArgumentsPass)
{
    const hotc::TranslateResult r = translate_text(kShapes
        + "class Box<T> where T : Shape { public T v; }\n"
          "T Pick<T>(T x) where T : Shape, IDraw => x;\n"
          "class Pair<A, B> where A : Shape where B : IDraw { public A a; public B b; }\n"
          "int F() { var b = new Box<Circle>(); var s = new Box<Shape>(); var p = new Pair<Square, Circle>();\n"
          "    var c = Pick<Circle>(new Circle()); return 0; }\n");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    // An instance stays a plain declaration.
    EXPECT_NE(r.cpp.find("Box_G_Circle"), std::string::npos);
}

TEST(GenericsWhere, WrongArgumentIsAnErrorAtTheInstantiation)
{
    const hotc::TranslateResult r = translate_text(kShapes
        + "struct Box<T> where T : Shape { public T v; }\n"
          "int F() { Box<int> b; return 0; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("t.hot:6:11: error: 'Box<int>': 'int' does not derive from 'Shape'"), std::string::npos)
        << r.diagnostics;
    EXPECT_EQ(error_count(r.diagnostics), 1u) << r.diagnostics;
}

TEST(GenericsWhere, EachNamedTypeAndEachClauseIsChecked)
{
    const hotc::TranslateResult r = translate_text(kShapes
        + "T Pick<T>(T x) where T : Shape, IDraw => x;\n"
          "class Pair<A, B> where A : Shape where B : IDraw { public A a; public B b; }\n"
          "int F() { var c = Pick<Square>(new Square()); var p = new Pair<Circle, Square>(); return 0; }\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("'Pick<Square>': 'Square' does not derive from 'IDraw'"), std::string::npos) << r.diagnostics;
    EXPECT_NE(r.diagnostics.find("'Pair<Circle, Square>': 'Square' does not derive from 'IDraw'"), std::string::npos)
        << r.diagnostics;
    EXPECT_EQ(error_count(r.diagnostics), 2u) << r.diagnostics;
}

TEST(GenericsWhere, ConstraintCanNameAGenericInstanceAndAParameter)
{
    const std::string head = "class Base<T> { public T v; }\n"
                             "class Derived : Base<int> { }\n"
                             "class Other { }\n"
                             "class Holder<T, U> where T : Base<U> { public T t; }\n";
    const hotc::TranslateResult ok = translate_text(head + "int F() { var h = new Holder<Derived, int>(); return 0; }\n");
    ASSERT_TRUE(ok.ok) << ok.diagnostics;
    const hotc::TranslateResult bad = translate_text(head + "int F() { var h = new Holder<Other, int>(); return 0; }\n");
    EXPECT_FALSE(bad.ok);
    EXPECT_NE(bad.diagnostics.find("'Holder<Other, int>': 'Other' does not derive from 'Base<int>'"), std::string::npos)
        << bad.diagnostics;
}

TEST(GenericsWhere, UnsupportedFormsAreErrors)
{
    const struct
    {
        const char* script;
        const char* what;
    } cases[] = {
        {"class Bag<T : Shape> { public T v; }\nint F() => 1;\n",
            "t.hot:1:10: error: a constraint in the type parameter list is not supported"},
        {"T Pick<T : Shape>(T x) => x;\nint F() => 1;\n", "t.hot:1:7: error: a constraint in the type parameter list is not supported"},
        {"class Bag<T> where T : class { }\nint F() => 1;\n", "t.hot:1:24: error: the constraint kind 'class' is not supported"},
        {"struct Bag<T> where T : struct { }\nint F() => 1;\n", "t.hot:1:25: error: the constraint kind 'struct' is not supported"},
        {"class Bag<T> where T : new() { }\nint F() => 1;\n", "t.hot:1:24: error: the constraint kind 'new()' is not supported"},
        {"class Bag<T> where U : Shape { }\nint F() => 1;\n", "t.hot:1:20: error: 'U' in the 'where' clause is not a type parameter"},
        {"class Bag<T> where T Shape { }\nint F() => 1;\n", "t.hot:1:14: error: a constraint has the form 'where T : Shape, IDraw'"},
    };
    for (const auto& c : cases)
    {
        SCOPED_TRACE(c.script);
        const hotc::TranslateResult r = translate_text(c.script);
        EXPECT_FALSE(r.ok);
        EXPECT_NE(r.diagnostics.find(c.what), std::string::npos) << r.diagnostics;
        // The scan blanks the clause: the parse gives no second error.
        EXPECT_EQ(error_count(r.diagnostics), 1u) << r.diagnostics;
    }
}

} // namespace
