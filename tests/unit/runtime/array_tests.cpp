// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hot::Array, the counted heap array.
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <span>

namespace
{

static_assert(sizeof(hot::Array<int>) == sizeof(void*));
static_assert(hot::holds_no_code<hot::Array<int>>::value);
static_assert(!hot::holds_no_code<hot::Array<std::function<void()>>>::value);

struct Counted
{
    static inline int live = 0;
    Counted() { ++live; }
    Counted(const Counted&) { ++live; }
    ~Counted() { --live; }
};

struct WithLength
{
    int Length = 7;
};

TEST(Array, CreateAndIndex)
{
    auto a = hot::new_array<int>(3);
    EXPECT_EQ(a.size(), 3u);
    a[0] = 5;
    a[2] = 9;
    EXPECT_EQ(a[0] + a[2], 14);
    EXPECT_EQ(a.at(2), 9);
    EXPECT_TRUE(a);
    EXPECT_TRUE(a != nullptr);
}

TEST(Array, CopySharesAndLastReleaseFrees)
{
    {
        auto a = hot::new_array<Counted>(4);
        EXPECT_EQ(Counted::live, 4);
        {
            auto b = a;
            EXPECT_TRUE(a == b);
            EXPECT_EQ(b.data(), a.data());
        }
        EXPECT_EQ(Counted::live, 4);
        EXPECT_FALSE(a == hot::new_array<Counted>(0));
    }
    EXPECT_EQ(Counted::live, 0);
}

TEST(Array, NullFaults)
{
    hot::Array<int> a;
    EXPECT_TRUE(a == nullptr);
    EXPECT_FALSE(a);
    EXPECT_THROW(a.size(), hot::NullReferenceException);
    EXPECT_THROW(a.begin(), hot::NullReferenceException);
    EXPECT_THROW(a.end(), hot::NullReferenceException);
    EXPECT_THROW(a[0], hot::NullReferenceException);
    EXPECT_THROW(hot::length(a), hot::NullReferenceException);
    EXPECT_THROW(hot::span<int>{a}, hot::NullReferenceException);
}

TEST(Array, IndexAndLengthFaults)
{
    auto a = hot::new_array<int>(2);
    EXPECT_THROW(a[2], hot::IndexOutOfRangeException);
    EXPECT_THROW(a[static_cast<std::size_t>(-1)], hot::IndexOutOfRangeException);
    EXPECT_THROW(hot::new_array<int>(-1), hot::OverflowException);
    EXPECT_THROW(hot::at(a, 5), hot::IndexOutOfRangeException);
    EXPECT_EQ(hot::at(a, 1), a[1]);
}

TEST(Array, ConvertsToSpan)
{
    auto a = hot::new_array<int>(3);
    a[1] = 4;
    hot::span<int> s = a;
    hot::span<const int> c = a;
    EXPECT_EQ(s.size(), 3u);
    EXPECT_EQ(c[1], 4);
    s[1] = 6;
    EXPECT_EQ(a[1], 6);
}

TEST(Array, Foreach)
{
    auto a = hot::new_array<int>(3);
    for (int i = 0; i < 3; ++i)
        a[i] = i + 1;
    int sum = 0;
    for (auto i = hot::iter(a); i.next();)
        sum += i.ref();
    EXPECT_EQ(sum, 6);
}

TEST(Array, LengthOfAllKinds)
{
    int c[4] = {};
    std::array<int, 5> s5{};
    auto a = hot::new_array<int>(6);
    EXPECT_EQ(hot::length(c), 4);
    EXPECT_EQ(hot::length(s5), 5);
    EXPECT_EQ(hot::length(a), 6);
    EXPECT_EQ(hot::length(hot::span<int>(c)), 4);
    EXPECT_EQ(hot::length(std::span<int>(c)), 4);
    EXPECT_EQ(hot::length(WithLength{}), 7);
}

} // namespace
