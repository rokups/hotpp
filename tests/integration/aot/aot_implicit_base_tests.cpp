// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The module attribute [implicit_base("RefBase")] in an AOT library (HOT-159, script implicit_base_v1).
// The script class Pet has no C++ base: it derives from RefBase, and RefPtr holds it.
#include "Actor.h"
#include "RefPtr.h"
#include "hot/aot.h"
#include "hot/backend.h"
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <memory>

namespace
{

TEST(AotImplicitBase, ScriptClassHasTheIntrusiveHandle)
{
    std::unique_ptr<hot::Backend> backend = hot::make_default_backend();
    backend->seed_slots(hot::aot_table.slots);
    hot::Loader loader;
    ASSERT_TRUE(loader.load_aot(hot::aot_table));
    const hot::ClassEntry* e = loader.find("Keeper");
    ASSERT_NE(e, nullptr);
    hot::Instance inst = e->create();
    auto* actor = static_cast<Actor*>(inst.native);
    auto* shell = dynamic_cast<hot::ShellCore*>(actor);
    ASSERT_NE(shell, nullptr);
    auto field = [&](const char* name) { return *hot::field_ptr<int>(shell, name); };

    const int liveBefore = RefBase::live;
    actor->Tick(0.016f);
    EXPECT_EQ(RefBase::live, liveBefore + 1);
    EXPECT_EQ(field("petValue"), 10);
    EXPECT_EQ(field("twice"), 18);
    EXPECT_GE(field("refs"), 2); // "pet", "keep" and the locks of "seen"
    actor->Tick(0.016f);
    actor->Tick(0.016f); // the script drops the strong handles
    EXPECT_EQ(field("petValue"), -1);
    EXPECT_EQ(RefBase::live, liveBefore);
    delete actor;
}

} // namespace
