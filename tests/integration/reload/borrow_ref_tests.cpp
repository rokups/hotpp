// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the pin of a borrow (design 06, "Pin"). The script holds a "ref" local through a
// counted pointer and sets the owner field to null. The pin keeps the object alive until the
// scope ends. The tests use the backend that HOT_BACKEND selected.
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

struct Holder
{
    Session& s;
    int& get(const char* name) { return *hot::field_ptr<int>(s.inst.shell, name); }
    void run(int phase)
    {
        get("phase") = phase;
        s.world.Tick(kDt);
    }
};

void start(hot::Backend& backend, Session& s)
{
    hot::LoadResult v1 = backend.load(source("borrow_ref_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Holder"));
    s.commit_at_frame_boundary();
}

// "shelf.box = null" while "ref var hp = s.box.hp" lives: the Box dies at the end of "Use", not before.
TEST_P(BackendTests, PinKeepsTheObjectOfARefLocalAlive)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Holder h{s};
    h.run(1);
    EXPECT_EQ(h.get("seen"), 0);
    EXPECT_EQ(h.get("result"), 16);
}

TEST_P(BackendTests, PinRefLocalReloadsWithAShapeChange)
{
    hot::LoadResult v2 = backend->load(source("borrow_ref_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s));
    Holder h{s};
    h.run(1);
    EXPECT_EQ(h.get("result"), 16);

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt); // generation 1 runs this frame; the reload commits after it
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);
    h.run(1);
    EXPECT_EQ(h.get("result"), 116);
}

} // namespace
