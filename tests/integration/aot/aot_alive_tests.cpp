// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The alive check of a raw pointer parameter in an AOT library (alive_flow.h, script weak_local_v1).
// A read after a call that frees the object throws NullReferenceException in the script. An
// object without an owner does not throw.
#include "Actor.h"
#include "Equip.h"
#include "hot/aot.h"
#include "hot/backend.h"
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <memory>

namespace
{

class AotAlive : public ::testing::Test
{
protected:
    void SetUp() override
    {
        backend = hot::make_default_backend();
        backend->seed_slots(hot::aot_table.slots);
        ASSERT_TRUE(loader.load_aot(hot::aot_table));
        const hot::ClassEntry* e = loader.find("Keeper");
        ASSERT_NE(e, nullptr);
        inst = e->create();
        actor = static_cast<Actor*>(inst.native);
        vault = dynamic_cast<Vault*>(actor);
        ASSERT_NE(vault, nullptr);
    }
    void TearDown() override { delete actor; }
    // The thunks work in plain and optimized AOT code. An optimized class has no field layout.
    template <class R, class... A> R call(const char* name, A... args)
    {
        void* fn = loader.thunk(name);
        EXPECT_NE(fn, nullptr) << name;
        return reinterpret_cast<R (*)(Actor*, A...)>(fn)(actor, args...);
    }
    int field(const char* getter) { return call<int32_t>(getter); }
    void run(int32_t phase)
    {
        call<void>("Keeper::SetPhase", phase);
        actor->Tick(0.016f);
    }
    hot::Loader loader;
    std::unique_ptr<hot::Backend> backend;
    hot::Instance inst;
    Actor* actor = nullptr;
    Vault* vault = nullptr;
};

TEST_F(AotAlive, ReadOfAFreedObjectThrowsInTheScript)
{
    vault->held = std::make_shared<Charm>();
    vault->held->power = 5;
    run(1);
    EXPECT_EQ(vault->held, nullptr);
    EXPECT_EQ(field("Keeper::Caught"), 1);
}

TEST_F(AotAlive, ObjectWithoutAnOwnerDoesNotThrow)
{
    Charm stack;
    stack.power = 3;
    vault->loose = &stack;
    run(2);
    vault->loose = nullptr;
    EXPECT_EQ(field("Keeper::Caught"), 0);
    EXPECT_EQ(field("Keeper::Result"), 6);
}

} // namespace
