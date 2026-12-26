// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Reload test for "T?" of a class (an optional handle), with the backend that HOT_BACKEND selected.
// A "T?" field keeps its value. A field that changes from "T" to "T?" is a type change.
//
// CMake defines the macro HOT_SOURCE_DIR.
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <string>
#include <utility>

namespace
{

using test_support::kDt;
using test_support::Session;
using test_support::source;

TEST_P(BackendTests, NullableClassFieldReloads)
{
    hot::LoadResult v1 = backend->load(source("nullable_class_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("nullable_class_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    auto field = [&](const char* name)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        EXPECT_NE(p, nullptr) << name;
        return p ? *p : -100;
    };
    s.world.Tick(kDt);
    s.world.Tick(kDt);
    EXPECT_EQ(field("kept_count"), 2);
    EXPECT_EQ(field("changed_count"), 2);

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt); // generation 1 runs this frame; the reload commits after it
    EXPECT_EQ(field("kept_count"), 3);
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);
    // "kept" migrated: generation 2 adds 10 to the value of generation 1.
    EXPECT_EQ(field("kept_count"), 13);
    // "changed" changed its type: it starts again from null, and generation 2 makes a new item.
    EXPECT_EQ(field("changed_count"), 10);
}

// "n?.P = F()" on null does not call F. "n.P = 1" on null throws. A non-null handle gets the setter.
TEST_P(BackendTests, APropertyWriteThroughANullableHandle)
{
    hot::LoadResult v1 = backend->load(source("nullable_write_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Writer"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    auto field = [&](const char* name)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        EXPECT_NE(p, nullptr) << name;
        return p ? *p : -100;
    };
    EXPECT_EQ(field("calls"), 1); // only "some.V = Make()"
    EXPECT_EQ(field("thrown"), 1);
    EXPECT_EQ(field("written"), 9);
    EXPECT_EQ(field("overflows"), 2);
}

// A "T?" field can come before T. "P?.x" on a bare property name calls the getter.
TEST_P(BackendTests, APropertyReadThroughANullableProperty)
{
    hot::LoadResult v1 = backend->load(source("nullable_read_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Reader"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    auto field = [&](const char* name)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        EXPECT_NE(p, nullptr) << name;
        return p ? *p : -100;
    };
    EXPECT_EQ(field("none"), 6);
    EXPECT_EQ(field("bare"), 5);
    EXPECT_EQ(field("stat"), 5);
    EXPECT_EQ(field("lambda"), 5);
    EXPECT_EQ(field("chain"), 5);
}

// "T? x = this" shares the owner of the object. It does not make a second owner.
TEST_P(BackendTests, ThisInANullableHandleSharesTheOwner)
{
    hot::LoadResult v1 = backend->load(source("nullable_this_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Reader"));
    s.commit_at_frame_boundary();
    auto field = [&](const char* name)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        EXPECT_NE(p, nullptr) << name;
        return p ? *p : -100;
    };
    s.world.Tick(kDt);
    EXPECT_EQ(field("sum"), 6);
    EXPECT_EQ(field("kept"), 1); // the field keeps the object after the method ends
    EXPECT_EQ(field("freed"), 1); // no handle is left, so the object is gone
    // The host owns the "Reader": each use of its "this" as a handle is an error.
    for (int mode = 1; mode <= 4; ++mode)
    {
        *hot::field_ptr<int>(s.inst.shell, "mode") = mode;
        std::string error;
        try
        {
            s.world.Tick(kDt);
        }
        catch (const std::exception& e)
        {
            error = e.what();
        }
        EXPECT_EQ(error, "'this' is not owned by a handle") << "mode " << mode;
        EXPECT_EQ(field("mode"), mode); // the object is alive
    }
}

TEST_P(BackendTests, ThisInANullableIntrusiveHandleAddsAReference)
{
    hot::LoadResult v1 = backend->load(source("nullable_this_intrusive_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Smith"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "ticks"), 2);
}

// A native base with std::enable_shared_from_this gives shared_from_this to the shell.
TEST_P(BackendTests, ThisAsAHandleWithASharedFromThisNativeBase)
{
    hot::LoadResult v1 = backend->load(source("esft_base_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Reader"));
    s.commit_at_frame_boundary();
    auto field = [&](const char* name)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        EXPECT_NE(p, nullptr) << name;
        return p ? *p : -100;
    };
    s.world.Tick(kDt);
    EXPECT_EQ(field("sum"), 16);
    EXPECT_EQ(field("kept"), 1);
    EXPECT_EQ(field("freed"), 1);
    for (int mode = 1; mode <= 2; ++mode)
    {
        *hot::field_ptr<int>(s.inst.shell, "mode") = mode;
        std::string error;
        try
        {
            s.world.Tick(kDt);
        }
        catch (const std::exception& e)
        {
            error = e.what();
        }
        EXPECT_EQ(error, "'this' is not owned by a handle") << "mode " << mode;
    }
}

// Loads a script and runs one tick of its "Reader". Then it reads the int fields of "Reader".
template <typename Backend>
void tick_reader(Backend& backend, const char* script, std::initializer_list<std::pair<const char*, int>> expected)
{
    hot::LoadResult v1 = backend.load(source(script), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Reader"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    for (const auto& [name, value] : expected)
    {
        int* p = hot::field_ptr<int>(s.inst.shell, name);
        ASSERT_NE(p, nullptr) << name;
        EXPECT_EQ(*p, value) << name;
    }
}

TEST_P(BackendTests, NewWithANullableTemplateArgument)
{
    tick_reader(*backend, "nullable_vector_v1.hot", {{"flat", 2}, {"nested", 2}, {"ternary", 1}});
}

TEST_P(BackendTests, ATypeTestOnANullableSource)
{
    tick_reader(*backend, "nullable_is_v1.hot", {{"none", 0}, {"prop", 5}, {"field", 5}, {"local", 5}, {"plain", 1}});
}

TEST_P(BackendTests, ASafeChainOverNullableMembers)
{
    tick_reader(*backend, "nullable_chain_v1.hot",
        {{"empty", 6}, {"shorter", 6}, {"field", 67}, {"prop", 67}, {"local", 67}});
}

TEST_P(BackendTests, AMemberOfANullableModuleVariable)
{
    tick_reader(*backend, "nullable_module_v1.hot",
        {{"thrown", 1}, {"read", 4}, {"written", 9}, {"called", 26}, {"plain", 18}});
}

TEST_P(BackendTests, ThisAsANullableInterface)
{
    tick_reader(*backend, "nullable_iface_v1.hot", {{"decl", 4}, {"arg", 4}, {"ret", 4}, {"alive", 4}});
}

TEST_P(BackendTests, AClassHandleAsANullableInterface)
{
    tick_reader(*backend, "nullable_iface_v2.hot",
        {{"local", 8}, {"field", 4}, {"arg", 8}, {"ret", 8}, {"fresh", 4}, {"none", 4}});
}

TEST_P(BackendTests, ANullableCoalescingAssignment)
{
    tick_reader(*backend, "nullable_coalesce_v1.hot", {{"handle", 4}, {"number", 7}});
}

TEST_P(BackendTests, ARefThroughANullableModuleVariablePinsTheObject)
{
    tick_reader(*backend, "nullable_pin_v1.hot", {{"direct", 3}, {"called", 4}, {"deep", 5}, {"statics", 6}});
}

TEST_P(BackendTests, ACoalescingOfANullableAndNull)
{
    tick_reader(*backend, "nullable_coalesce_v2.hot", {{"none", 6}, {"some", 3}});
}

TEST_P(BackendTests, ATypeTestOnANullableInterface)
{
    tick_reader(*backend, "nullable_is_v2.hot", {{"none", 0}, {"some", 1116}});
}

TEST_P(BackendTests, AStaticCallThroughAMemberWithTheNameOfItsNullableType)
{
    tick_reader(*backend, "static_member_v1.hot",
        {{"field", 112}, {"prop", 110}, {"lambda", 100}, {"other", 30}, {"local", 30}});
}

TEST_P(BackendTests, ACompoundAssignmentOnANullableValue)
{
    tick_reader(*backend, "nullable_compound_v1.hot",
        {{"thrown", 3}, {"field", 28}, {"prop", 21}, {"local", 30}, {"element", 8}, {"counted", 204}, {"value", 9}});
}

TEST_P(BackendTests, ANullableCompoundAssignmentRunsItsRightSideFirst)
{
    tick_reader(*backend, "nullable_compound_v2.hot", {{"element", 1}, {"thrown", 1}, {"value", 208}});
}

} // namespace
