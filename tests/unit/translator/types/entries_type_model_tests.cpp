// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the STL entries of the type model (HOT-157): the optional, the shared handle family and "T[]".
#include "support/type_model_test_support.h"
#include "surface_types.h"
#include "types.h"

#include <gtest/gtest.h>

using namespace hotc;
using namespace type_model_test;

namespace
{
StdEntries eastl_entries()
{
    using namespace std_entries_detail;
    StdEntries e = StdEntries::defaults();
    auto set = [&](StdTypes m, std::vector<std::string> path, std::string text)
    {
        StdEntry& x = e.entry[static_cast<size_t>(m)];
        x.type = name_ref(std::move(path), {}, m != StdTypes::Nullopt);
        x.text = std::move(text);
        x.from_user = true;
    };
    set(StdTypes::Optional, {"eastl", "optional"}, "eastl::optional<{T}>");
    set(StdTypes::Nullopt, {"eastl", "nullopt"}, "eastl::nullopt");
    set(StdTypes::SharedPtr, {"eastl", "shared_ptr"}, "eastl::shared_ptr<{T}>");
    set(StdTypes::WeakPtr, {"eastl", "weak_ptr"}, "eastl::weak_ptr<{T}>");
    set(StdTypes::MakeShared, {"eastl", "make_shared"}, "eastl::make_shared<{T}>");
    set(StdTypes::Vector, {"eastl", "vector"}, "eastl::vector<{T}>");
    return e;
}
} // namespace

TEST(TypeModelEntries, DefaultsKeepTheStdTexts)
{
    Fixture f;
    f.add({stub("Weapon", "\x01std::shared_ptr<$T>")});
    EXPECT_EQ(f.model.optional_head(), "\x01std::optional<");
    EXPECT_EQ(f.model.nullopt_text(), "\x01std::nullopt");
    EXPECT_EQ(f.model.optional_ns(), "\x01std");
    EXPECT_FALSE(f.model.optional_custom());
    EXPECT_EQ(f.model.make("Weapon", "1"), "\x01std::make_shared<Weapon>(1)");
    EXPECT_EQ(f.model.weak_storage("Weapon"), "\x01std::weak_ptr<Weapon>");
}

TEST(TypeModelEntries, OverrideChangesTheOptionalAndTheSharedHandle)
{
    Fixture f;
    f.model.set_entries(eastl_entries());
    f.add({stub("Weapon", "eastl::shared_ptr<$T>")});
    EXPECT_EQ(f.model.optional_head(), "eastl::optional<");
    EXPECT_EQ(f.model.nullopt_text(), "eastl::nullopt");
    EXPECT_EQ(f.model.optional_ns(), "eastl");
    EXPECT_TRUE(f.model.optional_custom());
    EXPECT_EQ(f.model.make("Weapon", "1"), "eastl::make_shared<Weapon>(1)");
    EXPECT_EQ(f.model.make_callee("Weapon").text, "eastl::make_shared<Weapon>");
    EXPECT_EQ(f.model.weak_storage("Weapon"), "eastl::weak_ptr<Weapon>");
}

TEST(TypeModelEntries, OldSettersChangeTheEntries)
{
    TypeModel m;
    m.set_optional_ns("a::b");
    EXPECT_EQ(m.entries().entry[static_cast<size_t>(StdTypes::Optional)].type.path,
        (std::vector<std::string>{"a", "b", "optional"}));
    EXPECT_EQ(m.optional_head(), "a::b::optional<");
    m.set_optional_ns("");
    EXPECT_EQ(m.optional_head(), "\x01std::optional<");
    m.set_libs({"mocklib"});
    EXPECT_EQ(m.entry_head(StdTypes::WeakPtr), "mocklib::weak_ptr");
}

TEST(TypeModelEntries, IsEntryComparesTheHeadPath)
{
    TypeModel m;
    using namespace std_entries_detail;
    EXPECT_TRUE(m.is_entry(StdTypes::Vector, name_ref({"std", "vector"}, {name_ref({"int"})})));
    EXPECT_FALSE(m.is_entry(StdTypes::Vector, name_ref({"eastl", "vector"}, {name_ref({"int"})})));
    EXPECT_FALSE(m.is_entry(StdTypes::Map, name_ref({"std", "vector"})));
    m.set_entries(eastl_entries());
    EXPECT_TRUE(m.is_entry(StdTypes::Vector, name_ref({"eastl", "vector"})));
    EXPECT_FALSE(m.is_entry(StdTypes::Vector, name_ref({"std", "vector"})));
}

TEST(TypeModelEntries, ArrayMarkUsesTheVectorEntry)
{
    auto array_of_int = []
    {
        ast::TypeRef t = std_entries_detail::name_ref({"int"});
        ast::TypeRef::Mark m;
        m.kind = ast::TypeRef::Mark::Kind::Array;
        t.marks.push_back(m);
        return t;
    };
    ast::TypeRef t = array_of_int();
    map_array_marks(t);
    EXPECT_EQ(t.path, (std::vector<std::string>{"std", "vector"}));
    const StdEntries e = eastl_entries();
    surface_entries() = &e;
    t = array_of_int();
    map_array_marks(t);
    surface_entries() = nullptr;
    EXPECT_EQ(t.path, (std::vector<std::string>{"eastl", "vector"}));
    ASSERT_EQ(t.args.size(), 1u);
    EXPECT_EQ(t.args[0].path, (std::vector<std::string>{"int"}));
}

TEST(TypeModelEntries, StdTypesMemberLookup)
{
    EXPECT_EQ(std_types_member("Map"), StdTypes::Map);
    EXPECT_EQ(std_types_member("Helpers"), StdTypes::Helpers);
    EXPECT_FALSE(std_types_member("map").has_value());
}
