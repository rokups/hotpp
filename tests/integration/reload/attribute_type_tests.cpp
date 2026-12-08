// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// User attributes and type records across a reload (design 15): Types.With<A>() follows the
// loaded types, and a kept Type stays valid.
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

using test_support::kDt;
using test_support::Session;
using test_support::source;

template <class T> T* fld(Session& s, const char* name)
{
    return hot::field_ptr<T>(s.inst.shell, name);
}

TEST_P(BackendTests, AttributeTypeRecordsFollowTheReload)
{
    hot::LoadResult v1 = backend->load(source("attr_types_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("attr_types_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    hot::LoadResult v3 = backend->load(source("attr_types_v3.hot"), 3);
    ASSERT_TRUE(v3) << v3.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Probe"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "count"), 3); // Follower, Spawner and Mode
    EXPECT_EQ(*fld<std::string>(s, "kept_name"), "Follower");
    EXPECT_EQ(*fld<int>(s, "order"), 2);
    EXPECT_EQ(*fld<std::string>(s, "category"), "AI");
    EXPECT_TRUE(*fld<bool>(s, "high"));
    EXPECT_TRUE(*fld<bool>(s, "made"));

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "count"), 4); // and Extra
    EXPECT_EQ(*fld<std::string>(s, "kept_name"), "Follower"); // the Type of generation 1
    EXPECT_EQ(*fld<int>(s, "order"), 2);

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v3.module)));
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "count"), 3); // Spawner is gone
    EXPECT_EQ(*fld<std::string>(s, "kept_name"), "Follower");
    EXPECT_TRUE(*fld<bool>(s, "made"));
}

} // namespace
