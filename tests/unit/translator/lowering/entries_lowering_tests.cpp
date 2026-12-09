// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests that the lowering follows the STL entries of the type model (HOT-157).
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

using namespace hotc;
using namespace lowering_test;

namespace
{
TypeModel ea_model()
{
    using namespace std_entries_detail;
    StdEntries e = StdEntries::defaults();
    auto set = [&](StdTypes m, std::vector<std::string> path)
    {
        StdEntry& x = e.entry[static_cast<size_t>(m)];
        x.type = name_ref(std::move(path), {}, m == StdTypes::Function);
        x.from_user = true;
    };
    set(StdTypes::Function, {"ea", "function"});
    set(StdTypes::Exception, {"ea", "exception"});
    set(StdTypes::Nullopt, {"ea", "nullopt"});
    set(StdTypes::Format, {"ea", "format"});
    TypeModel m;
    m.set_entries(e);
    return m;
}
} // namespace

TEST(EntriesLowering, NulloptFollowsTheEntry)
{
    const TypeModel types = ea_model();
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.body("int? x = null;"), "std::optional<int32_t> x = ea::nullopt;");
}

TEST(EntriesLowering, FormatFollowsTheEntry)
{
    const TypeModel types = ea_model();
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.expr("$\"x {this.n}\""), "ea::format(\"x {}\", __st->n)");
}

TEST(EntriesLowering, FunctionNullTestFollowsTheEntry)
{
    const TypeModel types = ea_model();
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.body("ea.function<void()> cb; bool b = cb == null;"),
        "ea::function<void()> cb = ea::function<void()>(); bool b = !cb;");
    Fixture g; // the entry is ea: "std.function" is not a function entry
    g.cx.types = &types;
    EXPECT_EQ(g.body("std.function<void()> cb; bool b = cb == null;"),
        "std::function<void()> cb = std::function<void()>(); bool b = cb == nullptr;");
}

TEST(EntriesLowering, ExceptionFollowsTheEntry)
{
    const TypeModel types = ea_model();
    Fixture f;
    f.cx.types = &types;
    EXPECT_EQ(f.body("try { } catch (Exception e) { var m = e.Message; }"),
        "try {} catch (const ::ea::exception& e) { auto m = hot::exception_message(e); }");
}

TEST(EntriesLowering, AddressofFollowsTheEntry)
{
    Fixture f;
    EXPECT_EQ(f.expr("foo(&this.n)"), "foo(std::addressof(__st->n))");
    TypeModel types = ea_model();
    StdEntries e = types.entries();
    e.entry[static_cast<size_t>(StdTypes::Addressof)].type = std_entries_detail::name_ref({"eastl", "addressof"});
    types.set_entries(e);
    Fixture g;
    g.cx.types = &types;
    EXPECT_EQ(g.expr("foo(&this.n)"), "foo(eastl::addressof(__st->n))");
    EXPECT_TRUE(types.entries().used[static_cast<size_t>(StdTypes::Addressof)]);
}

TEST(EntriesLowering, InferredFunctionLocalGetsTheNullTest)
{
    Fixture f;
    EXPECT_EQ(f.body("std.function<void()> g; var h = g; bool a = h == null; bool b = h != null;"),
        "std::function<void()> g = std::function<void()>(); auto h = g; bool a = !h; bool b = static_cast<bool>(h);");
    const TypeModel types = ea_model();
    Fixture e;
    e.cx.types = &types;
    EXPECT_EQ(e.body("ea.function<void()> g; var h = g; bool a = h == null;"),
        "ea::function<void()> g = ea::function<void()>(); auto h = g; bool a = !h;");
}
