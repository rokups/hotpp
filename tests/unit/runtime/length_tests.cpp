// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hot::length, the member "Length" of the array forms.
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <array>
#include <span>
#include <vector>

namespace
{

struct WithLength
{
    int Length = 7;
};

TEST(ArrayLength, AllKinds)
{
    int c[4] = {};
    std::array<int, 5> s5{};
    std::vector<int> v(6);
    EXPECT_EQ(hot::length(c), 4);
    EXPECT_EQ(hot::length(s5), 5);
    EXPECT_EQ(hot::length(v), 6);
    EXPECT_EQ(hot::length(hot::span<int>(c)), 4);
    EXPECT_EQ(hot::length(std::span<int>(c)), 4);
    EXPECT_EQ(hot::length(WithLength{}), 7);
}

} // namespace
