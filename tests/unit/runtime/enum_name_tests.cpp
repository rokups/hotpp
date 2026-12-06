// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the enum name lookup. The static_assert lines prove that it works at compile time.
#include "hot/runtime/enum_name.h"

#include <gtest/gtest.h>

namespace
{

enum class E : int32_t { A = 1, B = 2 };
constexpr hot::EnumName kNames[] = {{static_cast<int64_t>(E::A), "A"}, {static_cast<int64_t>(E::B), "B"}, {0, nullptr}};
constexpr std::string_view enum_name(E v) { return hot::enum_name(static_cast<int64_t>(v), kNames); }

static_assert(enum_name(E::A) == "A");
static_assert(enum_name(E::B) == "B");
static_assert(enum_name(static_cast<E>(9)).empty());
static_assert(hot::has_flag(E::B, E::B));

TEST(EnumName, RuntimeLookup)
{
    EXPECT_EQ(enum_name(E::B), "B");
    EXPECT_EQ(hot::enum_string(9, kNames, false), "9");
}

} // namespace
