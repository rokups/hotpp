// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The default table of the STL entries and the brace placeholders (HOT-157).
#include "std_entries.h"
#include "std_ns.h"

#include <gtest/gtest.h>

using namespace hotc;

TEST(StdEntries, DefaultsGiveTheStdNames)
{
    StdEntries t = StdEntries::defaults();
    std::string out, err;
    ASSERT_TRUE(t.text(StdTypes::Vector, {{"T", "int"}}, out, err)) << err;
    EXPECT_EQ(out, "std::vector<int>");
    ASSERT_TRUE(t.text(StdTypes::Array, {{"T", "int"}, {"N", "4"}}, out, err));
    EXPECT_EQ(out, "std::array<int, 4>");
    ASSERT_TRUE(t.text(StdTypes::Span, {{"T", "int"}}, out, err));
    EXPECT_EQ(out, "hot::span<int>");
    ASSERT_TRUE(t.text(StdTypes::Function, {{"R", "int"}, {"Args", "float"}}, out, err));
    EXPECT_EQ(out, "std::function<int(float)>");
    ASSERT_TRUE(t.text(StdTypes::Map, {{"K", "int"}, {"V", "bool"}}, out, err));
    EXPECT_EQ(out, "std::map<int, bool>");
    ASSERT_TRUE(t.text(StdTypes::Format, {}, out, err));
    EXPECT_EQ(out, "std::format");
    // The helper members: each default is the std function, written with no placeholder.
    const std::pair<StdTypes, const char*> helpers[] = {{StdTypes::Get, "std::get"}, {StdTypes::MakeTuple, "std::make_tuple"},
        {StdTypes::MakePair, "std::make_pair"}, {StdTypes::Apply, "std::apply"}, {StdTypes::Move, "std::move"},
        {StdTypes::Forward, "std::forward"}, {StdTypes::Addressof, "std::addressof"}, {StdTypes::Data, "std::data"}};
    for (const auto& [m, name] : helpers)
    {
        ASSERT_TRUE(t.text(m, {}, out, err)) << err;
        EXPECT_EQ(out, name);
        EXPECT_TRUE(StdEntries::allowed_placeholders(m).empty());
    }
    EXPECT_EQ(t.head(StdTypes::Addressof), "<memory>");
    EXPECT_EQ(kStdTypesNames.size(), 27u);
    EXPECT_EQ(t.head(StdTypes::Vector), "<vector>");
}

TEST(StdEntries, FormatAndViewFollowTheOptions)
{
    StdEntries t = StdEntries::defaults("fmt", "std");
    std::string out, err;
    ASSERT_TRUE(t.text(StdTypes::Formatter, {{"T", "E"}}, out, err));
    EXPECT_EQ(out, "fmt::formatter<E>");
    ASSERT_TRUE(t.text(StdTypes::Span, {{"T", "int"}}, out, err));
    EXPECT_EQ(out, "std::span<int>");
}

TEST(StdEntries, TextSetsTheUsedBit)
{
    StdEntries t = StdEntries::defaults();
    std::string out, err;
    EXPECT_FALSE(t.used[static_cast<size_t>(StdTypes::List)]);
    ASSERT_TRUE(t.text(StdTypes::List, {{"T", "int"}}, out, err));
    EXPECT_TRUE(t.used[static_cast<size_t>(StdTypes::List)]);
}

TEST(StdEntries, UnknownPlaceholderIsAnError)
{
    StdEntries t = StdEntries::defaults();
    t.entry[static_cast<size_t>(StdTypes::Vector)].text = "ea::vector<{X}>";
    std::string out, err;
    EXPECT_FALSE(t.text(StdTypes::Vector, {{"T", "int"}}, out, err));
    EXPECT_NE(err.find("{X}"), std::string::npos) << err;
}

TEST(StdEntries, UserFormRoundTrip)
{
    const StdPlaceholders ph = StdEntries::allowed_placeholders(StdTypes::Array);
    bool old_form = false;
    const std::string in = "std::array<{T}, {N}> {Q}";
    const std::string internal = std_from_user(in, ph, &old_form);
    EXPECT_EQ(internal, "std::array<$T, $N> {Q}");
    EXPECT_FALSE(old_form);
    EXPECT_EQ(std_to_user(internal, ph), in);
}

TEST(StdEntries, OldFormIsFlagged)
{
    const StdPlaceholders ph = {"T"};
    bool old_form = false;
    EXPECT_EQ(std_from_user("$std::vector<$T>", ph, &old_form), "std::vector<$T>");
    EXPECT_TRUE(old_form);
    old_form = false; // the removed "{std}::" is a literal "std::" now
    EXPECT_EQ(std_from_user("{std}::vector<{T}>", ph, &old_form), "std::vector<$T>");
    EXPECT_TRUE(old_form);
    old_form = false;
    EXPECT_EQ(std_from_user("v<$Tag>", ph, &old_form), "v<$Tag>");
    EXPECT_FALSE(old_form);
}
