// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for collect_fn_facts (check.h): the writes and the calls of one function body.
#include "check.h"
#include "parser/parser.h"

#include <gtest/gtest.h>

#include <set>
#include <string>

using namespace hotc;

namespace
{
using Names = std::set<std::string>;

FnFacts facts(const std::string& body)
{
    const std::string text = "class W : B {\n    public void F(int p) {\n" + body + "\n    }\n}\n";
    Diagnostics sd;
    const LineMap map(text);
    const ast::Script s = parse_script(text, map, sd);
    EXPECT_EQ(sd.items.size(), 0u) << sd.format("t");
    const ast::Method& m = s.classes.at(0).methods.at(0);
    return collect_fn_facts(m.params, m.body);
}
} // namespace

TEST(FnFacts, WritesOfOwnNames)
{
    const FnFacts f = facts("a = 1; b++; --c.x; this.d += 2; e[0] = 1; var l = 0; l = 1; p = 2;");
    EXPECT_EQ(f.own, (Names{"a", "b", "c", "d", "e"}));
    EXPECT_EQ(f.foreign, (Names{"x"}));
    EXPECT_EQ(f.calls_own, (Names{"set_a", "set_b", "set_d"}));
    EXPECT_EQ(f.calls_any, (Names{"set_x"}));
}

TEST(FnFacts, WritesThroughOtherObjects)
{
    const FnFacts f = facts("var l = Get(); l.hp = 1; this.q.lead = null;");
    EXPECT_EQ(f.own, (Names{"q"}));
    EXPECT_EQ(f.foreign, (Names{"hp", "lead"}));
    EXPECT_EQ(f.calls_own, (Names{"Get"}));
    EXPECT_EQ(f.calls_any, (Names{"set_hp", "set_lead"}));
}

TEST(FnFacts, Calls)
{
    const FnFacts f = facts("G(); this.H(); f.M(); squad.units.Clear(); items[0].Reset(); var v = new Foo();");
    EXPECT_EQ(f.own, (Names{"squad", "items"}));
    EXPECT_EQ(f.own_calls, (std::set<std::pair<std::string, std::string>>{{"f", "M"}}));
    EXPECT_EQ(f.foreign, (Names{"units"}));
    EXPECT_EQ(f.calls_own, (Names{"G", "H"}));
    EXPECT_EQ(f.calls_any, (Names{"Clear", "Foo", "M", "Reset"}));
}

TEST(FnFacts, RefLocalAndRefLoopWrite)
{
    const FnFacts f = facts("ref var r = count; foreach (ref var x in list) { } foreach (var y in other) { }");
    EXPECT_EQ(f.own, (Names{"count", "list"}));
}

TEST(FnFacts, AddressDerefAndRefCallResult)
{
    const FnFacts f = facts("G(&a); *b = 1; All().clear(); ref var r = H(); K() = 2;");
    EXPECT_EQ(f.own, (Names{"a", "b"}));
    EXPECT_EQ(f.ref_calls, (Names{"All", "H", "K"}));
}

TEST(FnFacts, RefReturnNames)
{
    const std::string text = "class W : B {\n    public ref int F() { return items; }\n}\n";
    Diagnostics sd;
    const LineMap map(text);
    const ast::Script s = parse_script(text, map, sd);
    const ast::Method& m = s.classes.at(0).methods.at(0);
    EXPECT_EQ(collect_fn_facts(m.params, m.body, true).ref_ret, (Names{"items"}));
    EXPECT_TRUE(collect_fn_facts(m.params, m.body).ref_ret.empty());
}

TEST(FnFacts, RefReturnOfOtherObjectAndOfCall)
{
    auto of = [](const std::string& body)
    {
        const std::string text = "class W : B {\n    public ref int F(ref W other) {\n" + body + "\n    }\n}\n";
        Diagnostics sd;
        const LineMap map(text);
        const ast::Script s = parse_script(text, map, sd);
        const ast::Method& m = s.classes.at(0).methods.at(0);
        return collect_fn_facts(m.params, m.body, true);
    };
    const FnFacts a = of("return other.items;");
    EXPECT_EQ(a.ref_ret_members, (Names{"items"}));
    EXPECT_TRUE(a.ref_ret.empty());
    EXPECT_EQ(of("return Inner();").ref_calls, (Names{"Inner"}));
}

TEST(FnFacts, TextOfRefSetsDiffers)
{
    FnFacts r, c, m;
    r.ref_ret = {"a"};
    c.ref_calls = {"a"};
    m.ref_ret_members = {"a"};
    EXPECT_EQ(fn_facts_text(r), ";;;;;#ra,");
    EXPECT_NE(fn_facts_text(r), fn_facts_text(c));
    EXPECT_NE(fn_facts_text(r), fn_facts_text(m));
    EXPECT_NE(fn_facts_text(c), fn_facts_text(m));
}

TEST(FnFacts, TextIsCanonical)
{
    EXPECT_EQ(fn_facts_text(facts("b = 1; a = 2;")), "a,b,;;set_a,set_b,;;;");
}

TEST(FnFacts, RefArguments)
{
    const FnFacts f = facts("var l = 0; M(count, l); this.q.M(l, slot.lead); var v = new Foo(this.items);");
    using Arg = std::tuple<std::string, size_t, std::string, std::string>;
    EXPECT_EQ(f.ref_args,
        (std::set<Arg>{{"M", 0, "count", ""}, {"M", 1, "slot", "lead"}, {"Foo", 0, "items", ""}}));
}
