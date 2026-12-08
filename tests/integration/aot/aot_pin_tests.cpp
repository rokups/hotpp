// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The pin of a borrow in an AOT library (design 06, "Pin", script borrow_ref_v1). The script holds
// a "ref" local through a counted pointer and sets the owner to null. The object dies at the end
// of the scope, not before.
#include "Actor.h"
#include "hot/aot.h"
#include "hot/backend.h"
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <memory>

namespace
{

class AotPin : public ::testing::Test
{
protected:
    void SetUp() override
    {
        backend = hot::make_default_backend();
        backend->seed_slots(hot::aot_table.slots);
        ASSERT_TRUE(loader.load_aot(hot::aot_table));
        const hot::ClassEntry* e = loader.find("Holder");
        ASSERT_NE(e, nullptr);
        inst = e->create();
        actor = static_cast<Actor*>(inst.native);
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
        call<void>("Holder::SetPhase", phase);
        actor->Tick(0.016f);
    }
    hot::Loader loader;
    std::unique_ptr<hot::Backend> backend;
    hot::Instance inst;
    Actor* actor = nullptr;
};

TEST_F(AotPin, PinKeepsTheObjectOfARefLocalAlive)
{
    const int before = field("Holder::Dead");
    run(1);
    EXPECT_EQ(field("Holder::Seen"), before);
    EXPECT_EQ(field("Holder::Dead"), before + 1);
    EXPECT_EQ(field("Holder::Result"), 16);
}

} // namespace
