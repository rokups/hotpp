// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests of "Value<C>" of a class with no native base with a loaded script (HOT-159). The object is
// stored by value: a field is a hot::CellValue (one pointer to its own allocation). The first Tick of
// the holder runs each use once and writes the results to int fields. The tests use the backend that
// HOT_BACKEND selected.
#include "hot/backend.h"
#include "support/backend_fixture.h"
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

// The shell of a script class without a native base and without members has this layout.
struct PlainView
    : hot::PlainObject
    , hot::ShellBase
{
};

int field_int(Session& s, const char* name)
{
    const int* p = hot::field_ptr<int>(s.inst.shell, name);
    return p ? *p : -1000;
}

// The object of the value field "name" of the holder. A hot::CellValue holds one pointer to it.
PlainView* value_object(Session& s, const char* name)
{
    const hot::FieldInfo* f = hot::find_field(s.inst.shell->cls, name);
    if (!f)
        return nullptr;
    return *reinterpret_cast<PlainView**>(static_cast<char*>(static_cast<hot::ShellBase*>(s.inst.shell)->state) + f->offset);
}

void start(hot::Backend& backend, Session& s, const char* file)
{
    hot::LoadResult v1 = backend.load(source(file), 1);
    ASSERT_TRUE(v1) << v1.error;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Holder"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
}

// Each field holds its own object. The object is a value object: it has the mark and no owner.
TEST_P(BackendTests, ValueFieldsHoldOwnObjects)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s, "value_use_v1.hot"));
    EXPECT_EQ(field_int(s, "r_a"), 10);
    EXPECT_EQ(field_int(s, "r_b"), 20);
    PlainView* a = value_object(s, "a");
    ASSERT_NE(a, nullptr);
    EXPECT_NE(a, value_object(s, "b"));
    EXPECT_TRUE(a->by_value);
    EXPECT_TRUE(a->weak_from_this().expired()); // no owner
    PlainView* sub = value_object(s, "sub");
    ASSERT_NE(sub, nullptr);
    EXPECT_STREQ(sub->cls->name, "Sub");
    EXPECT_EQ(field_int(s, "r_sub"), 8);
}

// "in Value<C>" borrows the object: the function changes the object of the caller.
TEST_P(BackendTests, ValueParameterBorrowsTheObject)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s, "value_use_v1.hot"));
    EXPECT_EQ(field_int(s, "r_param"), 11);
    EXPECT_EQ(field_int(s, "r_param_a"), 11);
    EXPECT_EQ(field_int(s, "r_z"), 3); // a local with no initializer: x = 1, and Bump gives 2
}

// "x = new C()" builds a new object in the storage. A written Clone() gives a new counted object.
TEST_P(BackendTests, ValueNewObjectAndWrittenClone)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(*backend, s, "value_use_v1.hot"));
    EXPECT_EQ(field_int(s, "r_new"), 1);
    EXPECT_EQ(field_int(s, "r_clone"), 99);
    EXPECT_EQ(field_int(s, "r_clone_a"), 10); // the clone is another object
}

// A reload keeps the object of a field at its address: the loader moves the pointer of the cell.
// A field before it does not move it. The new field gets its initializer.
TEST_P(BackendTests, ValueFieldMigratesOnReload)
{
    hot::LoadResult v1 = backend->load(source("value_use_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("value_use_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Holder"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    PlainView* before = value_object(s, "a");
    ASSERT_NE(before, nullptr);
    ASSERT_EQ(*hot::field_ptr<int>(before, "x"), 10);

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    testing::internal::CaptureStdout();
    s.world.Tick(kDt); // the commit happens at the end of this frame
    testing::internal::GetCapturedStdout();
    ASSERT_FALSE(s.commit_failed);
    ASSERT_EQ(hot::active_generation, 2u);

    PlainView* after = value_object(s, "a");
    EXPECT_EQ(after, before);
    EXPECT_EQ(*hot::field_ptr<int>(after, "x"), 10);
    PlainView* added = value_object(s, "added");
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(*hot::field_ptr<int>(added, "x"), 1);
    EXPECT_EQ(value_object(s, "b"), nullptr); // the field went away
}

} // namespace
