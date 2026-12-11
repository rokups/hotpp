// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Reload tests for handle fields with the backend that HOT_BACKEND selected.
// A shared_ptr handle and an intrusive handle keep their object across reloads.
//
// CMake defines the macro HOT_SOURCE_DIR.
#include "Equip.h"
#include "Object.h"
#include "RefPtr.h"
#include "Weapon.h"
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/handle_reload_scenario.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace
{

using test_support::kDt;
using test_support::Session;
using test_support::source;

TEST_P(BackendTests, HandleFieldSurvivesReload)
{
    hot::LoadResult v1 = backend->load(source("handle_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("handle_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    hot::LoadResult v1b = backend->load(source("handle_v1.hot"), 3);
    ASSERT_TRUE(v1b) << v1b.error;
    handlereload::run_handle_reload(std::move(*v1.module), std::move(*v2.module), std::move(*v1b.module));
}

// A change of the field type from a handle to int does not reject the reload (design 4.7).
// The field gets its default value and the runtime logs a warning. The other fields migrate.
// The Weapon object dies with the old block.
TEST_P(BackendTests, HandleTypeChangeUsesTheDefaultAndWarns)
{
    hot::LoadResult v1 = backend->load(source("handle_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v3 = backend->load(source("handle_v3.hot"), 2);
    ASSERT_TRUE(v3) << v3.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Knight"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    s.world.Tick(kDt);
    auto swings = hot::field_ptr<int>(s.inst.shell, "swings");
    ASSERT_NE(swings, nullptr);
    EXPECT_EQ(*swings, 2);
    std::string error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v3.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_FALSE(s.commit_failed);
    EXPECT_NE(log.find("WARNING: Knight"), std::string::npos) << log;
    EXPECT_NE(log.find("field weapon changed its type"), std::string::npos) << log;
    EXPECT_EQ(hot::active_generation, 2u);
    auto weapon = hot::field_ptr<int>(s.inst.shell, "weapon");
    ASSERT_NE(weapon, nullptr);
    EXPECT_EQ(*weapon, 0);
    swings = hot::field_ptr<int>(s.inst.shell, "swings");
    ASSERT_NE(swings, nullptr);
    EXPECT_EQ(*swings, 3); // the migrated value plus the Tick of generation 3
}

// A field changes from "$T w = null;" to "T w = new T();". Both are the same nullable handle. The
// migration keeps the old null: it does not run the new initializer. The reverse change keeps null.
TEST_P(BackendTests, NullHandleStaysNullWhenTheInitializerChangesOnReload)
{
    using H = std::shared_ptr<Charm>;
    hot::LoadResult v1 = backend->load(source("null_stays_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("null_stays_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    hot::LoadResult v1b = backend->load(source("null_stays_v1.hot"), 3);
    ASSERT_TRUE(v1b) << v1b.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Holder"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    auto w = [&] { return hot::field_ptr<H>(s.inst.shell, "w"); };
    ASSERT_NE(w(), nullptr);
    EXPECT_EQ(*w(), nullptr);
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string log = testing::internal::GetCapturedStderr();
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);
    EXPECT_EQ(log.find("never null"), std::string::npos) << log;
    ASSERT_NE(w(), nullptr);
    EXPECT_EQ(*w(), nullptr);
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v1b.module)));
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 3u);
    ASSERT_NE(w(), nullptr);
    EXPECT_EQ(*w(), nullptr);
}

// "Value<T>" of a native counted class: the object is in the field or the local, and no handle counts it.
TEST_P(BackendTests, NativeClassByValue)
{
    hot::LoadResult v1 = backend->load(source("native_value_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    ASSERT_EQ(Object::live, 0);
    {
        Session s;
        ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Smith"));
        s.commit_at_frame_boundary();
        s.world.Tick(kDt);
        EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "seen"), 12);
        EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "viaPtr"), 507);
        EXPECT_EQ(Object::live, 2); // the two fields: the locals are gone
    }
    EXPECT_EQ(Object::live, 0);
}

// An intrusive handle in a field of a subclass type survives reloads. The count is right:
// no leak, no early delete and no double release.
TEST_P(BackendTests, IntrusiveHandleSurvivesReload)
{
    using H = hot::Intrusive<Item, &Object::AddRef, &Object::Release>;
    hot::LoadResult v1 = backend->load(source("intrusive_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("intrusive_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    hot::LoadResult v1b = backend->load(source("intrusive_v1.hot"), 3);
    ASSERT_TRUE(v1b) << v1b.error;
    ASSERT_EQ(Object::live, 0);
    {
        Session s;
        ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Smith"));
        s.commit_at_frame_boundary();
        auto item = [&] { return hot::field_ptr<H>(s.inst.shell, "item"); };

        s.world.Tick(kDt);
        ASSERT_NE(item(), nullptr);
        Item* raw = item()->get();
        ASSERT_NE(raw, nullptr);
        EXPECT_EQ(raw->refs, 1);
        EXPECT_EQ(Object::live, 1);
        EXPECT_EQ(raw->value, 5);

        // The reload commits after the next Tick, which is still generation 1.
        std::string error;
        ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
        s.world.Tick(kDt);
        ASSERT_FALSE(s.commit_failed);
        EXPECT_EQ(hot::active_generation, 2u);
        ASSERT_NE(item(), nullptr);
        EXPECT_EQ(item()->get(), raw);
        EXPECT_EQ(raw->refs, 1);
        EXPECT_EQ(Object::live, 1);

        // Generation 2: the field "spare" shares the object.
        s.world.Tick(kDt);
        EXPECT_EQ(item()->get(), raw);
        EXPECT_EQ(raw->refs, 2);
        EXPECT_EQ(raw->value, 6);
        EXPECT_EQ(Object::live, 1);

        // Back to generation 1: the commit removes the field "spare" and releases it.
        ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v1b.module)));
        s.world.Tick(kDt);
        ASSERT_FALSE(s.commit_failed);
        EXPECT_EQ(hot::active_generation, 3u);
        ASSERT_NE(item(), nullptr);
        EXPECT_EQ(item()->get(), raw);
        EXPECT_EQ(raw->refs, 1);
        EXPECT_EQ(raw->value, 7);
        EXPECT_EQ(Object::live, 1);
    }
    EXPECT_EQ(Object::live, 0);
}

// A custom intrusive handle (RefPtr) and its weak handle (WeakRef, "weak_handle"). A native
// class and a script class with a native RefBase base use them. "[weak]" reads give null after
// the last strong handle goes.
TEST_P(BackendTests, CustomIntrusiveAndWeakHandle)
{
    hot::LoadResult v1 = backend->load(source("custom_handle_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    auto field = [&](const char* name) { return hot::field_ptr<int>(s.inst.shell, name); };

    const int liveBefore = RefBase::live;
    s.world.Tick(kDt);
    auto held = hot::field_ptr<RefPtr<Thing>>(s.inst.shell, "held");
    ASSERT_NE(held, nullptr);
    ASSERT_NE(held->Get(), nullptr);
    EXPECT_EQ(held->Get()->Refs(), 1);
    ASSERT_NE(field("alive"), nullptr);
    EXPECT_EQ(*field("alive"), 4);
    EXPECT_EQ(*field("petValue"), 10);
    EXPECT_EQ(*field("boomCaught"), 1);
    // The throwing constructor left no object: the new live objects are held, pet and spy.
    EXPECT_EQ(RefBase::live, liveBefore + 3);
    EXPECT_EQ(*field("spyOk"), 1); // a handle owns the object before the constructor body (HOT-115)

    s.world.Tick(kDt);
    EXPECT_EQ(*field("alive"), 4);
    s.world.Tick(kDt); // the script drops the strong handles
    EXPECT_EQ(*field("alive"), -1);
    EXPECT_EQ(*field("petValue"), -1);
}

// [implicit_base("RefBase")] (HOT-159): the script class Pet has no C++ base, so RefPtr holds it.
// "this" as a handle, a lambda with "this", a script interface and a weak field work.
TEST_P(BackendTests, ImplicitBaseGivesTheIntrusiveHandle)
{
    hot::LoadResult v1 = backend->load(source("implicit_base_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    auto field = [&](const char* name) { return hot::field_ptr<int>(s.inst.shell, name); };

    const int liveBefore = RefBase::live;
    s.world.Tick(kDt);
    EXPECT_EQ(RefBase::live, liveBefore + 1);
    ASSERT_NE(field("petValue"), nullptr);
    EXPECT_EQ(*field("petValue"), 10);
    EXPECT_EQ(*field("twice"), 18);
    EXPECT_GE(*field("refs"), 2); // "pet", "keep" and the locks of "seen"

    s.world.Tick(kDt);
    EXPECT_EQ(*field("petValue"), 10);
    s.world.Tick(kDt); // the script drops the strong handles
    EXPECT_EQ(*field("petValue"), -1);
    EXPECT_EQ(RefBase::live, liveBefore);
}

// HOT-159: a "Value<Item>" field of a native counted class keeps its object at a reload and at
// "item = new Item(...)". A field that gets a different native class destroys the old object one time.
TEST_P(BackendTests, ValueNativeFieldKeepsItsAddressAtReload)
{
    hot::LoadResult v1 = backend->load(source("value_native_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("value_native_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    const int liveBefore = Object::live;
    {
        Session s;
        ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Smith"));
        s.commit_at_frame_boundary();
        auto field = [&](const char* name) { return hot::field_ptr<int>(s.inst.shell, name); };
        // The cell holds one pointer to the object. Object is the first base of Item.
        auto object = [&](const char* name) -> Object*
        {
            auto* sb = static_cast<hot::ShellBase*>(s.inst.shell);
            const hot::FieldInfo* f = hot::find_field(sb->cls, name);
            return f ? *reinterpret_cast<Object**>(static_cast<char*>(sb->state) + f->offset) : nullptr;
        };

        s.world.Tick(kDt);
        ASSERT_NE(field("seen"), nullptr);
        EXPECT_EQ(*field("seen"), 5);
        EXPECT_EQ(Object::live, liveBefore + 2);
        Object* before = object("item");
        ASSERT_NE(before, nullptr);

        ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
        testing::internal::CaptureStderr();
        s.world.Tick(kDt);
        const std::string log = testing::internal::GetCapturedStderr();
        ASSERT_FALSE(s.commit_failed);
        EXPECT_EQ(hot::active_generation, 2u);
        EXPECT_NE(log.find("field other changed its type"), std::string::npos) << log;
        ASSERT_NE(field("extra"), nullptr);
        EXPECT_EQ(*field("extra"), 5);
        EXPECT_EQ(object("item"), before);
        EXPECT_EQ(before->refs, 0);
        EXPECT_EQ(*field("seen"), 5);
        EXPECT_EQ(Object::live, liveBefore + 2); // the old "other" died, the new one exists
        auto* other = static_cast<Item*>(object("other"));
        ASSERT_NE(other, nullptr);
        EXPECT_EQ(other->value, 9);

        *field("renew") = 1;
        s.world.Tick(kDt);
        EXPECT_EQ(*field("renew"), 2);
        EXPECT_EQ(object("item"), before);
        EXPECT_EQ(*field("seen"), 105);
        EXPECT_EQ(before->refs, 0);
        EXPECT_EQ(Object::live, liveBefore + 2); // the old object died one time
    }
    EXPECT_EQ(Object::live, liveBefore);
}

// HOT-159: a "Value<Pet>" field keeps its object at a reload that adds a field before it. The
// migration moves the pointer of the cell, so the address and a weak reference stay valid.
TEST_P(BackendTests, ValueObjectFieldKeepsItsAddressAtReload)
{
    hot::LoadResult v1 = backend->load(source("value_object_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("value_object_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    const int liveBefore = RefBase::live;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    auto field = [&](const char* name) { return hot::field_ptr<int>(s.inst.shell, name); };
    // The cell holds one pointer to the shell. RefBase is the first base of the shell, at offset 0.
    auto object = [&]() -> RefBase*
    {
        auto* sb = static_cast<hot::ShellBase*>(s.inst.shell);
        const hot::FieldInfo* f = hot::find_field(sb->cls, "pet");
        return f ? *reinterpret_cast<RefBase**>(static_cast<char*>(sb->state) + f->offset) : nullptr;
    };

    s.world.Tick(kDt);
    ASSERT_NE(field("petValue"), nullptr);
    EXPECT_EQ(*field("petValue"), 8);
    EXPECT_EQ(*field("toyValue"), 41);
    EXPECT_EQ(RefBase::live, liveBefore + 1); // the local is gone, the field stays
    RefBase* before = object();
    ASSERT_NE(before, nullptr);
    EXPECT_EQ(before->Refs(), 0);
    RefBase::Block* weak = before->WeakBlock();
    ++weak->weak;

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);
    ASSERT_NE(field("extra"), nullptr);
    EXPECT_EQ(*field("extra"), 5);
    EXPECT_EQ(object(), before);
    EXPECT_TRUE(weak->alive);
    EXPECT_EQ(*field("petValue"), 9);
    EXPECT_EQ(before->Refs(), 0);
    EXPECT_EQ(RefBase::live, liveBefore + 1);

    // "pet = new Pet(pet.v + 100)": the old object dies, and the new one has the same address.
    *field("renew") = 1;
    s.world.Tick(kDt);
    EXPECT_EQ(*field("renew"), 2);
    EXPECT_EQ(*field("petValue"), 110);
    EXPECT_EQ(object(), before);
    EXPECT_FALSE(weak->alive);
    EXPECT_EQ(RefBase::live, liveBefore + 1);
    ASSERT_EQ(weak->weak, 1); // the old object gave back its count of the block
    delete weak;
}

// ClassEntry::construct_owned: the host handle owns the object before the constructor body (HOT-115).
// "Spy" drops a strong handle of this in the body. "Boom" throws in the body: no object stays.
TEST_P(BackendTests, ConstructOwnedHandleOwnsObjectInConstructorBody)
{
    hot::LoadResult v1 = backend->load(source("custom_handle_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    const int liveBefore = RefBase::live;
    {
        const hot::ClassEntry* spy = s.loader.find("Spy");
        ASSERT_NE(spy, nullptr);
        RefPtr<Thing> owned = spy->construct_owned<RefPtr<Thing>, Thing>();
        ASSERT_NE(owned.Get(), nullptr);
        EXPECT_EQ(owned->Refs(), 1);
        EXPECT_EQ(RefBase::live, liveBefore + 1);
    }
    EXPECT_EQ(RefBase::live, liveBefore);
    const hot::ClassEntry* boom = s.loader.find("Boom");
    ASSERT_NE(boom, nullptr);
    EXPECT_THROW((boom->construct_owned<RefPtr<Thing>, Thing>()), hot::ScriptError);
    EXPECT_EQ(RefBase::live, liveBefore);
    // The "base(...)" argument builds a Spy first: the hook must stay with the outer object.
    {
        const hot::ClassEntry* nest = s.loader.find("Nest");
        ASSERT_NE(nest, nullptr);
        RefPtr<Thing> owned = nest->construct_owned<RefPtr<Thing>, Thing>();
        ASSERT_NE(owned.Get(), nullptr);
        EXPECT_EQ(owned->value, 41);
        EXPECT_EQ(owned->Refs(), 1);
        EXPECT_EQ(RefBase::live, liveBefore + 1);
    }
    EXPECT_EQ(RefBase::live, liveBefore);
    // A class with no constructor body: a nested plain build must not take the hook.
    {
        const hot::ClassEntry* quiet = s.loader.find("Quiet");
        ASSERT_NE(quiet, nullptr);
        auto owned = quiet->construct_owned<std::unique_ptr<Actor>, Actor>();
        ASSERT_NE(owned, nullptr);
        const Actor& object = *owned;
        EXPECT_NE(std::string(typeid(object).name()).find("Quiet"), std::string::npos);
    }
    EXPECT_EQ(RefBase::live, liveBefore);
    const hot::ClassEntry* nestBoom = s.loader.find("NestBoom");
    ASSERT_NE(nestBoom, nullptr);
    EXPECT_THROW((nestBoom->construct_owned<RefPtr<Thing>, Thing>()), hot::ScriptError);
    EXPECT_EQ(RefBase::live, liveBefore);
}

// Script attributes: the loader stats give the tags of each class. A reload changes them.
TEST_P(BackendTests, ScriptAttributesAreInTheStats)
{
    hot::LoadResult v1 = backend->load(source("attributes_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("attributes_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Player"));
    s.commit_at_frame_boundary();
    auto attributes = [&](const std::string& name)
    {
        for (const hot::ClassInfo& c : s.loader.stats().classes)
            if (c.name == name)
                return c.attributes;
        return std::vector<std::string>{"<no class>"};
    };
    EXPECT_EQ(attributes("Player"), (std::vector<std::string>{"Spawnable", "Editor"}));
    EXPECT_EQ(attributes("Plain"), std::vector<std::string>{});
    // The tags of a field are in its row: the name, then the arguments.
    auto fieldTags = [&](const char* className, const char* fieldName)
    {
        std::vector<std::string> result;
        const hot::ClassEntry* entry = s.loader.find(className);
        const hot::FieldInfo* f = entry ? hot::find_field(entry->record, fieldName) : nullptr;
        if (!f)
            return std::vector<std::string>{"<no field>"};
        for (const hot::AttributeTag* t = f->attributes; t && t->name; ++t)
        {
            result.push_back(t->name);
            for (const char* const* a = t->args; a && *a; ++a)
                result.push_back(std::string("=") + *a);
        }
        return result;
    };
    EXPECT_EQ(fieldTags("Player", "hp"), (std::vector<std::string>{"Editor", "=Hit points", "=net"}));

    std::string error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt);
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);
    EXPECT_EQ(attributes("Player"), std::vector<std::string>{"Editor"});
    EXPECT_EQ(attributes("Plain"), std::vector<std::string>{"Spawnable"});
    EXPECT_EQ(fieldTags("Player", "hp"), std::vector<std::string>{"Editor"});
}

// The stub names a method that the native class does not have. The load gives an error.
TEST_P(BackendTests, IntrusiveMissingMethodIsAnError)
{
    hot::LoadResult r = backend->load(source("intrusive_bad.hot"), 1);
    EXPECT_FALSE(r);
    EXPECT_NE(r.error.find("Grab"), std::string::npos) << r.error;
    EXPECT_NE(r.error.find("Object"), std::string::npos) << r.error;
}

} // namespace
