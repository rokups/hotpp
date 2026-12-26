// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of a "T&" parameter, and a "T&" local.
#include "emit.h"
#include "lower.h"
#include "parser/expression.h"
#include "parser/parser.h"
#include "parser/statement.h"
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace hotc;
using namespace lowering_test;

TEST(RefOutLowering, ReferenceArgumentAndReferenceLocal)
{
    Fixture f;
    f.param("v");
    EXPECT_EQ(f.body("Fill(v);"), "Fill(v);");
    EXPECT_EQ(f.body("ref Vec3 r = this.health;"), "Vec3& r = __st->health;");
    EXPECT_EQ(f.diag.items.size(), 0u);
}

TEST(RefOutLowering, ReferenceLambdaParameterKeepsItsReferenceType)
{
    Fixture f;
    EXPECT_NE(f.expr("(ref Vec3 a, ref int b) => { }").find("[=](Vec3& a, int32_t& b)"), std::string::npos);
}

// HOT-234: a "ref" local of a container element has the guard hot::Elem (foreach.h).
TEST(RefOutLowering, ElementLocalHasAGuard)
{
    const std::string el = "HOT_NODEBUG_LOCAL auto __el0 = hot::elem<hot::Step::";
    const std::string path = "HOT_NODEBUG_LOCAL auto __el0 = hot::elem_path<hot::Step::";
    const std::pair<const char*, std::string> cases[] = {
        {"ref var r = xs[i]; r = 1;", el + "Index>(xs, i); auto& r = __el0.ref(); __el0(r) = 1;"},
        {"out var r = xs[i]; Use(r);", el + "Index>(xs, i); const auto& r = __el0.ref(); Use(__el0(r));"},
        {"ref int r = xs.front(); r++;", path + "Front>([&]() -> decltype(auto) { return (hot::deref(xs)); }); int32_t& r = __el0.ref(); __el0(r)++;"},
        {"ref var r = xs.at(i); r = 1;", path + "At>([&]() -> decltype(auto) { return (hot::deref(xs)); }, i); auto& r = __el0.ref(); __el0(r) = 1;"},
        {"ref var r = xs[i].pos; r = 1;", el + "Index>(xs, i); auto& r = hot::deref(__el0.ref()).pos; __el0(r) = 1;"},
        {"ref var r = xs[i][2]; r = 1;",
            el + "Index>(xs, i); HOT_NODEBUG_LOCAL auto __el1 = hot::elem_path<hot::Step::Index>([&]() -> decltype(auto) "
                 "{ return (__el0.ref()); }, 2); auto& r = __el1.ref(); __el1(r) = 1;"},
        {"foreach (ref var x in xs) { ref var r = x.pos; r = 1; }",
            "for (auto __it0 = hot::iter(xs); __it0.next();) { { HOT_NODEBUG_LOCAL auto __el1 = "
            "hot::elem_path<hot::Step::Same>([&]() -> decltype(auto) { return (__it0.ref()); }); "
            "auto& r = hot::deref(__el1.ref()).pos; __el1(r) = 1; } }"},
        {"if (b) ref var r = xs[i];", "if (b) { " + el + "Index>(xs, i); auto& r = __el0.ref(); }"},
        // No element, or a container that is a call: a plain reference.
        {"ref var r = xs.pos; r = 1;", "auto& r = hot::deref(xs).pos; r = 1;"},
        {"ref var r = Make()[i]; r = 1;", "auto& r = hot::index(Make(), i); r = 1;"},
        {"ref var r = b ? xs[i] : xs[1]; r = 1;", "auto& r = b ? hot::index(xs, i) : hot::index(xs, 1); r = 1;"},
    };
    for (const auto& [script, cpp] : cases)
    {
        Fixture f;
        for (const char* p : {"xs", "i", "b"})
            f.param(p);
        EXPECT_EQ(f.body(script), cpp) << script;
        EXPECT_EQ(f.diag.items.size(), 0u) << script;
    }
}
