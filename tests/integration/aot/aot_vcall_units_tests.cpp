// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-225: AOT code calls a virtual method on a class of an imported unit that it does not derive.
#include "Actor.h"
#include "hot/aot.h"
#include "hot/runtime.h"

#include <gtest/gtest.h>

TEST(AotVirtualCallUnits, ImporterCallsTheMostDerivedMethod)
{
    hot::AotRegistry reg(hot::aot_table);
    World world;
    Actor* keeper = reg.create_as<Actor>("VKeeper");
    world.Add(keeper);
    world.Tick(0.5f);
    auto* shell = dynamic_cast<hot::ShellCore*>(keeper);
    ASSERT_NE(shell, nullptr);
    EXPECT_EQ(*hot::field_ptr<int>(shell, "a"), 28);
    EXPECT_EQ(*hot::field_ptr<int>(shell, "b"), 22);
}
