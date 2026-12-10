// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the parser of the module attribute [implicit_base("Class")] (HOT-159).
#include "parser/parser.h"
#include "support/script_parse_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace hotc;
using namespace script_test;

namespace
{

bool has_error(const StubParsed& p, const std::string& part)
{
    for (const Diag& d : p.diag.items)
        if (d.msg.find(part) != std::string::npos)
            return true;
    return false;
}

} // namespace

TEST(ImplicitBaseParse, ModuleAttributeKeepsTheName)
{
    const std::string text = "[implicit_base(\"Urho3D::RefCounted\")];\nclass A { }\n";
    StubParsed p(text);
    ASSERT_EQ(p.diag.items.size(), 0u) << p.diag.format("t");
    ASSERT_EQ(p.script.module_attrs.size(), 1u);
    const ast::ModuleAttrs& m = p.script.module_attrs[0];
    EXPECT_TRUE(m.has_implicit_base);
    EXPECT_EQ(m.implicit_base, "Urho3D::RefCounted");
    EXPECT_EQ(text.compare(m.implicit_base_pos, 13, "implicit_base"), 0);
    // The parser does not change the classes: the translator sets the base.
    ASSERT_EQ(p.script.classes.size(), 1u);
    EXPECT_TRUE(p.script.classes[0].base.empty());
    EXPECT_FALSE(p.script.classes[0].implicit_base);
}

TEST(ImplicitBaseParse, ClassAndStubRejectTheAttribute)
{
    StubParsed cls("[implicit_base(\"X\")] class A { }\n");
    EXPECT_TRUE(has_error(cls, "attribute 'implicit_base' is not allowed on a script class")) << cls.diag.format("t");
    StubParsed stub("[native, implicit_base(\"X\")] class X;\n");
    EXPECT_TRUE(has_error(stub, "attribute 'implicit_base' is valid only on a module attribute list"))
        << stub.diag.format("t");
}

TEST(ImplicitBaseParse, TakesOneArgument)
{
    StubParsed p("[implicit_base(\"A\", \"B\")];\n");
    EXPECT_TRUE(has_error(p, "attribute 'implicit_base' takes 1 arguments")) << p.diag.format("t");
}
