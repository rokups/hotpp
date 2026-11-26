// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-143. The script lambda_nocap.hot has lambdas that capture nothing. The tests translate and
// run it with the default backend. The first test changes a constant and reloads.
//
// CMake defines HOT_SOURCE_DIR.
#include "hot/backend.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace
{

using test_support::kDt;
using test_support::Session;
using test_support::source;

class NoCapture : public ::testing::Test
{
public:
    void SetUp() override { backend = hot::make_default_backend(); }

    // The text of generation 2 has the constant 20 in place of 10.
    hot::Module build(uint32_t generation)
    {
        hot::ScriptSource src = source("lambda_nocap.hot");
        if (generation == 2)
            for (size_t p; (p = src.text.find("v + 10")) != std::string::npos;)
                src.text.replace(p, 6, "v + 20");
        hot::LoadResult r = backend->load(src, generation);
        if (!r)
            throw std::runtime_error(r.error);
        return std::move(*r.module);
    }

    void call(Session& s, const char* name)
    {
        using Fn = void (*)(Actor*);
        void* thunk = s.loader.thunk(name);
        ASSERT_NE(thunk, nullptr) << name;
        reinterpret_cast<Fn>(thunk)(s.actor);
    }

    int field(Session& s, const char* name)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        return p ? *p : -1;
    }

    std::unique_ptr<hot::Backend> backend;
};

TEST_F(NoCapture, LambdasWithoutCapturesRunAndUseTheNewBodyAfterReload)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(build(1), "Nocap"));
    s.commit_at_frame_boundary();
    ASSERT_NO_FATAL_FAILURE(call(s, "Nocap::run"));
    ASSERT_NO_FATAL_FAILURE(call(s, "Nocap::again"));
    EXPECT_EQ(field(s, "viaVar"), 11);
    EXPECT_EQ(field(s, "viaArg"), 12);
    EXPECT_EQ(field(s, "viaField"), 13);
    EXPECT_EQ(field(s, "viaModule"), 14);
    EXPECT_EQ(field(s, "viaMethod"), 10);

    ASSERT_RELOAD_OK(s.loader.request_reload(build(2)));
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    ASSERT_NO_FATAL_FAILURE(call(s, "Nocap::run"));
    EXPECT_EQ(field(s, "viaVar"), 21);
    EXPECT_EQ(field(s, "viaArg"), 22);
    EXPECT_EQ(field(s, "viaField"), 23);
    EXPECT_EQ(field(s, "viaModule"), 24);
}

} // namespace
