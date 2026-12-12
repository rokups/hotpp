// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-159: value objects in plain and optimized AOT code (script aot_value.hot). The optimized
// shell has no ShellBase, so it needs its own by-value mark for the owner gates and the tasks.
#include "Actor.h"
#include "Object.h"
#include "RefPtr.h"
#include "hot/aot.h"
#include "hot/runtime.h"

#include <gtest/gtest.h>

namespace
{

TEST(AotValue, ValueObjectsHaveNoOwnerAndTheirTasksEnd)
{
#ifdef AOT_EXPECT_OPTIMIZED
    EXPECT_TRUE(hot::aot_table.optimized);
#endif
    hot::AotRegistry reg(hot::aot_table);
    World world;
    Actor* runner = reg.create_as<Actor>("ValueRunner");
    world.Add(runner);
    const int live = RefBase::live;
    RefBase::refs_at_death = -1;
    world.Tick(0.5f);
    // "this" as a handle is a ScriptError in a local and in a field.
    EXPECT_FLOAT_EQ(runner->Position.x, -1.0f);
    EXPECT_FLOAT_EQ(runner->Position.y, -1.0f);
    // The constructor of "bad" starts a task and throws. The task ends with the object.
    EXPECT_FLOAT_EQ(runner->Position.z, -2.0f);
    // The two Gem objects died with the scope and the Case object. No task kept a count.
    EXPECT_EQ(RefBase::live, live);
    EXPECT_EQ(RefBase::refs_at_death, 0);
    // The tasks of the dead objects end at the next tick. They do not resume.
    hot::scheduler().tick();
    EXPECT_EQ(hot::scheduler().size(), 0u);
}

TEST(AotValue, NewObjectInAValueObjectStorage)
{
    hot::AotRegistry reg(hot::aot_table);
    World world;
    Actor* runner = reg.create_as<Actor>("RenewRunner");
    world.Add(runner);
    const int live = RefBase::live;
    world.Tick(0.5f);
    EXPECT_FLOAT_EQ(runner->Position.x, 5.0f + 7.0f + 9.0f); // each argument reads the old object
    EXPECT_FLOAT_EQ(runner->Position.y, -2.0f); // the constructor threw
    EXPECT_FLOAT_EQ(runner->Position.z, -3.0f); // the empty storage throws at a use
    EXPECT_EQ(RefBase::live, live); // each old object died, and the empty storage destroys nothing
    hot::scheduler().tick();
    EXPECT_EQ(hot::scheduler().size(), 0u);
}

TEST(AotValue, NativeCountedClassByValue)
{
    hot::AotRegistry reg(hot::aot_table);
    World world;
    Actor* runner = reg.create_as<Actor>("NativeRunner");
    world.Add(runner);
    const int live = Object::live;
    world.Tick(0.5f);
    EXPECT_FLOAT_EQ(runner->Position.x, 7.0f + 6.0f);
    // Elements by "ref"; no handle counts a value object: 1127. HOT-172 adds "&p.second" (10000),
    // "p.second.refs" (100000), "&kv.second" (1000000) and the key 3 (6000000). The sum stays below 2^24,
    // HOT-184 adds "&std.get<1>(t)" (5000) and its "refs" (50000). The sum stays below 2^24,
    // so the float of Position.y is exact.
    EXPECT_FLOAT_EQ(runner->Position.y, 7166127.0f);
    EXPECT_FLOAT_EQ(runner->Position.z, 7606.0f); // "&x" gives the object
    EXPECT_EQ(Object::live, live);
}

} // namespace
