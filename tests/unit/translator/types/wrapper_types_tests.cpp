// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The table of the wrapper types (HOT-158): each reader of a wrapper name reads kWrapperTypes.
#include "builtin_types.h"
#include "surface_types.h"

#include <gtest/gtest.h>

using namespace hotc;

namespace
{

ast::TypeRef wrapped(std::string_view name)
{
    ast::TypeRef arg;
    arg.kind = ast::TypeRef::Kind::Name;
    arg.path = {"C"};
    ast::TypeRef t;
    t.kind = ast::TypeRef::Kind::Name;
    t.path = {std::string(name)};
    t.has_args = true;
    t.args = {arg};
    return t;
}

} // namespace

TEST(WrapperTypes, TableHasTheSixNames)
{
    std::vector<std::string_view> names;
    for (const WrapperType& w : kWrapperTypes)
        names.push_back(w.name);
    EXPECT_EQ(names, (std::vector<std::string_view>{"Value", "Weak", "Box", "Ptr", "Span", "ReadOnlySpan"}));
    EXPECT_EQ(wrapper_kind("Vector"), WrapperKind::None);
    EXPECT_EQ(wrapper_type("Vector"), nullptr);
}

TEST(WrapperTypes, EachRowIsReadByNameAndKind)
{
    for (const WrapperType& w : kWrapperTypes)
    {
        EXPECT_EQ(wrapper_kind(w.name), w.kind) << w.name;
        EXPECT_EQ(wrapper_name(w.kind), w.name) << w.name;
        // The hover text exists for each wrapper that is not a view.
        EXPECT_EQ(w.hover.empty(), is_view_wrapper(w.kind)) << w.name;
    }
}

TEST(WrapperTypes, MapTreeMapsEachName)
{
    for (const WrapperType& w : kWrapperTypes)
    {
        ast::TypeRef t = wrapped(w.name);
        std::string error;
        map_surface_types(t, 0, &error);
        EXPECT_TRUE(error.empty()) << w.name << ": " << error;
        switch (w.kind)
        {
        case WrapperKind::Value: // stays for the flip
        case WrapperKind::Weak:  // stays for the weak pass
            EXPECT_TRUE(t.is(w.name)) << w.name;
            break;
        case WrapperKind::Box:
        case WrapperKind::Ptr:
            EXPECT_TRUE(t.handle) << w.name;
            EXPECT_EQ(t.path, std::vector<std::string>{"C"}) << w.name;
            break;
        case WrapperKind::Span:
        case WrapperKind::ReadOnlySpan:
            EXPECT_EQ(t.path, std::vector<std::string>{"C"}) << w.name;
            ASSERT_EQ(t.marks.size(), 1u) << w.name;
            EXPECT_TRUE(t.marks[0].span) << w.name;
            EXPECT_EQ(!t.words.empty() && t.words[0] == "const", w.kind == WrapperKind::ReadOnlySpan) << w.name;
            break;
        case WrapperKind::None:
            ADD_FAILURE() << w.name;
        }
    }
}
