// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the alive check of a raw pointer parameter (alive_flow.h). The script reads the
// pointer after a call that can free the object. A freed object throws NullReferenceException in
// the script. An object without an owner does not throw. The tests use the backend that
// HOT_BACKEND selected.
#include "Equip.h"
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <memory>

namespace
{

using test_support::kDt;
using test_support::Session;
using test_support::source;

struct Keeper
{
    Session& s;
    int& get(const char* name) { return *hot::field_ptr<int>(s.inst.shell, name); }
    Vault& vault() { return *dynamic_cast<Vault*>(s.actor); }
    // Runs "Use" once with the pointer of "phase" (1: Best(), 2: Loose()).
    void run(int phase)
    {
        get("phase") = phase;
        s.world.Tick(kDt);
    }
};

void start(hot::Backend& backend, Session& s)
{
    hot::LoadResult v1 = backend.load(source("weak_local_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
}

// A member read through a null std.unique_ptr throws NullReferenceException in the script.
TEST_P(BackendTests, NullUniquePtrMemberThrows)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Keeper k{s};
    k.get("result") = 7;
    k.run(3);
    EXPECT_EQ(k.get("caught"), 1);
    EXPECT_EQ(k.get("result"), 7);
}

TEST_P(BackendTests, AliveLocalReadOfAFreedObjectThrows)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Keeper k{s};
    k.vault().held = std::make_shared<Charm>();
    k.vault().held->power = 5;
    k.run(1); // "Drop()" frees the Charm, then "c.power" reads it
    EXPECT_EQ(k.vault().held, nullptr);
    EXPECT_EQ(k.get("caught"), 1);
    EXPECT_EQ(k.get("result"), 0);
}

TEST_P(BackendTests, AliveLocalReadOfALiveObjectRuns)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Keeper k{s};
    auto keep = std::make_shared<Charm>();
    keep->power = 5;
    k.vault().held = keep; // a second owner: "Drop()" does not free it
    k.run(1);
    EXPECT_EQ(k.get("caught"), 0);
    EXPECT_EQ(k.get("result"), 10);
}

TEST_P(BackendTests, AliveLocalObjectWithoutAnOwnerDoesNotThrow)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Keeper k{s};
    Charm stack;
    stack.power = 3;
    k.vault().loose = &stack;
    k.run(2);
    k.vault().loose = nullptr;
    EXPECT_EQ(k.get("caught"), 0);
    EXPECT_EQ(k.get("result"), 6);
}

TEST_P(BackendTests, AliveLocalFunctionWithAGuardReloads)
{
    hot::LoadResult v2 = backend->load(source("weak_local_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Keeper k{s};
    auto keep = std::make_shared<Charm>();
    keep->power = 4;
    k.vault().held = keep;
    k.run(1);
    EXPECT_EQ(k.get("result"), 8);

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt); // generation 1 runs this frame; the reload commits after it
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);
    k.vault().held = keep;
    k.run(1);
    EXPECT_EQ(k.get("caught"), 0);
    EXPECT_EQ(k.get("result"), 108);
    k.vault().held = std::make_shared<Charm>();
    k.run(1);
    EXPECT_EQ(k.get("caught"), 1);
}

} // namespace
