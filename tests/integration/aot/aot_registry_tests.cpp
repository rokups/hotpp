// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// AOT compilation (S12, design M7), part 2. This program links hot_aot and the AOT scripts.
// It does not link the loader. The tests use the AotRegistry API.
#include "Actor.h"
#include "demo_run.h"
#include "hot/aot.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace
{

// The same tests run with the plain library and with the optimized library (AOT_EXPECT_OPTIMIZED).
TEST(AotRegistry, TableFlagMatchesTheBuild)
{
#ifdef AOT_EXPECT_OPTIMIZED
    EXPECT_TRUE(hot::aot_table.optimized);
#else
    EXPECT_FALSE(hot::aot_table.optimized);
#endif
}

TEST(AotRegistry, RegistersTheClassesOfAllScripts)
{
    hot::AotRegistry reg(hot::aot_table);
    EXPECT_EQ(reg.script_count(), 2u);
    EXPECT_TRUE(reg.has("Fighter"));
    EXPECT_TRUE(reg.has("Hero")); // from the second script
    EXPECT_FALSE(reg.has("Nobody"));
    const std::vector<std::string> names = reg.class_names();
    EXPECT_EQ(names, (std::vector<std::string>{"Fighter", "Helper", "Hero", "Spawner", "Veteran"}));
    EXPECT_EQ(reg.class_count(), 5u);
}

// The type records of design 15: the AOT code adds them when the registry starts.
TEST(AotRegistry, TypeRecordsListTheTypesWithAnAttribute)
{
    hot::AotRegistry reg(hot::aot_table);
    std::vector<std::string> names;
    for (const hot::Type t : hot::types_with("Tagged"))
        names.push_back(hot::type_name(t));
    std::sort(names.begin(), names.end());
    EXPECT_EQ(names, (std::vector<std::string>{"Fighter", "Spawner"}));
    const hot::Type veteran = hot::type_of("Veteran");
    ASSERT_TRUE(veteran);
    EXPECT_EQ(hot::type_base(veteran), hot::type_of("Fighter"));
    EXPECT_FALSE(hot::type_has(veteran, "Tagged")); // a derived type does not get the attribute
    EXPECT_EQ(static_cast<const int*>(hot::type_get(hot::type_of("Spawner"), "Tagged"))[0], 2);
}

TEST(AotRegistry, RecordsHaveTheGenerationAndTheParent)
{
    hot::AotRegistry reg(hot::aot_table);
    const hot::ClassRecord* veteran = reg.record("Veteran");
    ASSERT_NE(veteran, nullptr);
    EXPECT_EQ(veteran->generation, 1u);
    ASSERT_NE(veteran->super, nullptr);
    EXPECT_STREQ(veteran->super->name, "Fighter");
    EXPECT_EQ(reg.record("Nobody"), nullptr);
    EXPECT_EQ(hot::active_generation, 1u);
}

TEST(AotRegistry, CreateGivesAnObjectThatTheWorldTicks)
{
    hot::AotRegistry reg(hot::aot_table);
    World world;
    Actor* fighter = reg.create_as<Actor>("Fighter");
    world.Add(fighter);
    world.Tick(0.5f);
    world.Tick(0.5f);
    EXPECT_FLOAT_EQ(fighter->Position.x, 1.0f);
    auto* shell = dynamic_cast<hot::ShellCore*>(fighter);
    ASSERT_NE(shell, nullptr);
#ifndef AOT_EXPECT_OPTIMIZED // an optimized object has no field table
    ASSERT_NE(hot::field_ptr<int>(shell, "ticks"), nullptr);
    EXPECT_EQ(*hot::field_ptr<int>(shell, "ticks"), 2);
#endif
}

TEST(AotRegistry, CreateOfAnUnknownClassThrows)
{
    hot::AotRegistry reg(hot::aot_table);
    EXPECT_THROW(reg.create("Nobody"), std::runtime_error);
}

// The module variable "total" lives in a block that the registry made. Hero and Helper share it.
TEST(AotRegistry, ModuleVariablesAreSharedByTheClassesOfAScript)
{
    hot::AotRegistry reg(hot::aot_table);
    World world;
    Actor* hero = reg.create_as<Actor>("Hero");
    Actor* helper = reg.create_as<Actor>("Helper");
    world.Add(hero);
    world.Add(helper);
    world.Tick(0.1f);
    auto* shell = dynamic_cast<hot::ShellCore*>(helper);
    ASSERT_NE(shell, nullptr);
#ifndef AOT_EXPECT_OPTIMIZED // an optimized object has no field table
    EXPECT_EQ(*hot::field_ptr<int>(shell, "seen"), 101); // Hero adds 1 (Walk), Helper adds 100
#endif
}

TEST(AotRegistry, TwoScriptsWithTheSameClassAreRejected)
{
    const hot::AotScript scripts[] = {hot::aot_table.scripts[0], hot::aot_table.scripts[0]};
    const hot::AotTable table = {scripts, 2};
    EXPECT_THROW(hot::AotRegistry reg(table), std::runtime_error);
}

TEST(AotRegistry, RegistryCanBeMadeAgainAfterItEnds)
{
    for (int i = 0; i < 2; ++i)
    {
        hot::AotRegistry reg(hot::aot_table);
        const std::string log = aot_demo::run([&](const char* name) { return reg.create(name); });
        EXPECT_NE(log.find("done"), std::string::npos);
    }
}

} // namespace
