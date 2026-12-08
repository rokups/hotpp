// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the parser of the user attributes (design 15): "struct A : Attribute", the use
// "[Tag(1, "x")]" on a type and "typeof(T)". PHASE8-TEMP: the check reports each one as not supported yet.
#include "parser/parser.h"
#include "support/script_parse_test_support.h"

#include <gtest/gtest.h>

using namespace hotc;
using namespace script_test;

TEST(AttributeParse, AttributeStruct)
{
    ModParsed p("struct Info : Attribute\n{\n    public string Category = \"General\";\n    public int Order;\n}\n");
    EXPECT_TRUE(p.errors().empty());
    ASSERT_EQ(p.script.classes.size(), 1u);
    EXPECT_TRUE(p.script.classes[0].is_attribute_struct);
    EXPECT_TRUE(p.script.classes[0].base.empty());
    EXPECT_EQ(p.script.classes[0].fields.size(), 2u);
}

TEST(AttributeParse, OtherBaseIsNotAttributeStruct)
{
    ModParsed p("class Attribute { }\nclass B : Attribute { }\n");
    EXPECT_TRUE(p.errors().empty());
    EXPECT_FALSE(p.script.classes[1].is_attribute_struct);
    EXPECT_EQ(p.script.classes[1].base, "Attribute");
}

TEST(AttributeParse, UseWithPositionalArguments)
{
    ModParsed p("[Tag(1, \"x\")]\nclass C { }\n");
    EXPECT_TRUE(p.errors().empty());
    const ast::ClassDef& c = p.script.classes.at(0);
    EXPECT_TRUE(c.attributes.empty());
    ASSERT_EQ(c.uses.size(), 1u);
    EXPECT_EQ(c.uses[0].name, "Tag");
    ASSERT_EQ(c.uses[0].args.size(), 2u);
    EXPECT_TRUE(std::holds_alternative<ast::NumberExpr>(c.uses[0].args[0]->v));
    EXPECT_TRUE(std::holds_alternative<ast::StringExpr>(c.uses[0].args[1]->v));
}

TEST(AttributeParse, UseWithNamedArguments)
{
    ModParsed p("[Info(Category = \"AI\", Order = 2)]\nstruct S { }\n");
    EXPECT_TRUE(p.errors().empty());
    const ast::ClassDef& c = p.script.classes.at(0);
    ASSERT_EQ(c.uses.size(), 1u);
    EXPECT_EQ(c.uses[0].args.size(), 2u);
    EXPECT_EQ(c.uses[0].args[0]->v.index(), c.uses[0].args[1]->v.index());
}

TEST(AttributeParse, UseOnEnum)
{
    ModParsed p("[Tag(3), Other]\nenum E { A, B }\n");
    EXPECT_TRUE(p.errors().empty());
    ASSERT_EQ(p.script.enums.size(), 1u);
    const ast::EnumDef& e = p.script.enums[0];
    ASSERT_EQ(e.uses.size(), 2u);
    EXPECT_EQ(e.uses[0].name, "Tag");
    EXPECT_EQ(e.uses[0].args.size(), 1u);
    EXPECT_EQ(e.uses[1].name, "Other");
    EXPECT_TRUE(e.uses[1].args.empty());
    EXPECT_EQ(e.items.size(), 2u);
}

TEST(AttributeParse, TagFormsStay)
{
    ModParsed p("[Tag]\nclass C\n{\n    [Attribute(\"x\")] public int n;\n}\n");
    EXPECT_TRUE(p.errors().empty());
    const ast::ClassDef& c = p.script.classes.at(0);
    EXPECT_EQ(c.attributes, std::vector<std::string>{"Tag"});
    EXPECT_TRUE(c.uses.empty());
    ASSERT_EQ(c.fields.size(), 1u);
    ASSERT_EQ(c.fields[0].attributes.size(), 1u);
    EXPECT_EQ(c.fields[0].attributes[0].name, "Attribute");
}

TEST(AttributeParse, KnownAttributeStillNeedsStrings)
{
    ModParsed p("[handle(1)]\nclass C;\n");
    EXPECT_FALSE(p.errors().empty());
}

TEST(AttributeParse, TypeofAndGenericCalls)
{
    ModParsed p("class C\n{\n    public void F()\n    {\n        var t = typeof(Foo);\n"
                "        var u = typeof(List<int>);\n        var w = Types.With<Info>();\n"
                "        var h = t.Has<Info>();\n        var g = t.Get<Info>();\n"
                "        var n = t.New<Base>(1, 2);\n    }\n}\n");
    EXPECT_TRUE(p.errors().empty());
    const ast::Method& m = p.method();
    ASSERT_EQ(m.body.stmts.size(), 6u);
    const auto* d = std::get_if<ast::VarDeclStmt>(&m.body.stmts[0]->v);
    ASSERT_NE(d, nullptr);
    const auto* t = std::get_if<ast::TypeofExpr>(&d->init->v);
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(t->type, "Foo");
    const auto* d2 = std::get_if<ast::VarDeclStmt>(&m.body.stmts[1]->v);
    ASSERT_NE(d2, nullptr);
    EXPECT_EQ(std::get<ast::TypeofExpr>(d2->init->v).type, "List<int32_t>");
}
