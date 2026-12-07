// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Reload tests of the hooks (design 4.7 and 6.6) with the backend that HOT_BACKEND selected:
// onReload(OldState), the convert hook, a type change without a hook and a rename without [alias].
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <set>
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

// Generation 1 to 2: alias, onReload with OldState, convert hook, default value, rename warning.
TEST_P(BackendTests, HooksMigrateConvertAndWarn)
{
    hot::LoadResult v1 = backend->load(source("hooks_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("hooks_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Hero"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    s.world.Tick(kDt);
    ASSERT_NE(fld<float>(s, "hp"), nullptr);
    EXPECT_EQ(*fld<float>(s, "hp"), 120.0f);
    Actor* before = s.actor;

    std::string error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string log = testing::internal::GetCapturedStderr();
    ASSERT_FALSE(s.commit_failed);

    EXPECT_EQ(s.actor, before);
    EXPECT_EQ(hot::active_generation, 2u);
    EXPECT_EQ(*fld<int>(s, "ticks"), 3); // migrated 2, plus the Tick of generation 2
    EXPECT_EQ(*fld<float>(s, "health"), 100.0f); // alias moved 120, the hook clamped it
    EXPECT_EQ(*fld<float>(s, "old_hp"), 120.0f); // the hook read the old field
    EXPECT_EQ(*fld<int>(s, "reloads"), 1); // the hook ran once
    EXPECT_EQ(*fld<float>(s, "level"), 30.0f); // convert_level(3)
    EXPECT_EQ(*fld<float>(s, "energy"), 5.0f); // rename without alias: default
    EXPECT_EQ(*fld<int>(s, "title"), 0); // std::string to int: default

    EXPECT_NE(log.find("field mana is removed and field energy is added"), std::string::npos) << log;
    EXPECT_NE(log.find("field title changed its type"), std::string::npos) << log;
    EXPECT_EQ(log.find("field level changed its type"), std::string::npos) << log;
}

// A hook that throws is logged. The reload completes and the object stays valid.
TEST_P(BackendTests, ThrowingOnReloadHookIsCaught)
{
    hot::LoadResult v1 = backend->load(source("hooks_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("hooks_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    hot::LoadResult v3 = backend->load(source("hooks_v3.hot"), 3);
    ASSERT_TRUE(v3) << v3.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Hero"));
    s.commit_at_frame_boundary();
    std::string error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt);
    ASSERT_EQ(hot::active_generation, 2u);
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v3.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_FALSE(s.commit_failed);
    EXPECT_NE(log.find("ERROR: onReload of Hero threw: hook failed"), std::string::npos) << log;
    EXPECT_EQ(hot::active_generation, 3u);
    EXPECT_EQ(*fld<int>(s, "reloads"), 101); // 1 from generation 2, then 100 before the throw
    EXPECT_EQ(*fld<float>(s, "hp"), 100.0f); // the field health moved by [alias]
    s.world.Tick(kDt); // the object still runs
    EXPECT_EQ(*fld<int>(s, "ticks"), 3);
}

// Loader::each_object visits each live object after a commit. A host uses it to call a hook of
// each object again, for example to subscribe again after a reload (rbfx-script OnSubscribe).
TEST_P(BackendTests, EachObjectVisitsLiveObjectsAfterCommit)
{
    hot::LoadResult v1 = backend->load(source("hooks_v1.hot"), 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load(source("hooks_v2.hot"), 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Hero"));
    s.commit_at_frame_boundary();
    const hot::ClassEntry* entry = s.loader.find("Hero");
    ASSERT_NE(entry, nullptr);
    Actor* second = static_cast<Actor*>(entry->create().native);
    s.world.Add(second);
    s.world.Tick(kDt);

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    testing::internal::GetCapturedStderr();
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, 2u);

    // The thunk "Cls::__native" gives the native base of an object from its shell.
    using NativeOf = void* (*)(hot::ShellCore*);
    const auto native_of = reinterpret_cast<NativeOf>(s.loader.thunk("Hero::__native"));
    ASSERT_NE(native_of, nullptr);
    std::set<void*> natives;
    int heroes = 0;
    int others = 0;
    std::set<hot::ShellBase*> seen;
    s.loader.each_object([&](hot::ShellBase* self)
    {
        const hot::ClassRecord* rec = self->cls->canonical ? self->cls->canonical : self->cls;
        (rec->name == std::string("Hero") ? heroes : others)++;
        seen.insert(self);
        natives.insert(native_of(self));
    });
    EXPECT_EQ(natives, (std::set<void*>{s.actor, second}));
    EXPECT_EQ(heroes, 2);
    EXPECT_EQ(others, 0);
    EXPECT_EQ(seen.size(), 2u);
    EXPECT_TRUE(seen.count(static_cast<hot::ShellBase*>(s.inst.shell)));
}

// HOT-122: the commit logs a changed initializer, a changed constructor and a removed field.
std::string init_source(const char* speed, const char* ctor_value, bool with_gone, const char* total, const char* count)
{
    return std::string("using \"Actor.h\";\n") + "int total = " + total + ";\n" + "class Boss : Actor {\n"
        + "    public float speed = " + speed + ";\n" + (with_gone ? "    public float gone = 1.0;\n" : "") + "    public static int Count = " + count
        + ";\n    public Boss() { this.speed = " + ctor_value + "; }\n"
        + "    public override void TakeDamage(float amount) {}\n    public override void TakeDamage(ref Actor source, float amount) {}\n}\n";
}

// Loads generation 1, reloads to generation 2 and returns the log of the commit.
std::string reload_log(hot::Backend& backend, const std::string& v1, const std::string& v2)
{
    hot::LoadResult r1 = backend.load({"init_chg.hot", v1}, 1);
    hot::LoadResult r2 = backend.load({"init_chg.hot", v2}, 2);
    EXPECT_TRUE(r1) << r1.error;
    EXPECT_TRUE(r2) << r2.error;
    if (!r1 || !r2)
        return {};
    Session s;
    EXPECT_NO_FATAL_FAILURE(s.start(std::move(*r1.module), "Boss"));
    s.commit_at_frame_boundary();
    EXPECT_RELOAD_OK(s.loader.request_reload(std::move(*r2.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    return testing::internal::GetCapturedStderr();
}

TEST_P(BackendTests, ReloadLogsAChangedFieldInitializer)
{
    const std::string log = reload_log(*backend, init_source("5.0", "5.0", true, "3", "3"), init_source("8.0", "5.0", true, "3", "3"));
    EXPECT_NE(log.find("Boss.speed: the initializer changed; 1 live object(s) keep the old value"), std::string::npos) << log;
    EXPECT_EQ(log.find("constructor changed"), std::string::npos) << log;
    EXPECT_EQ(log.find("module variable"), std::string::npos) << log;
    EXPECT_EQ(log.find("static field"), std::string::npos) << log;
}

TEST_P(BackendTests, ReloadLogsAnUnchangedInitializerWithOtherSpacingNot)
{
    const std::string log = reload_log(*backend, init_source("5.0", "5.0", true, "3", "3"), init_source("5.0 ", "5.0", true, "3", "3"));
    EXPECT_EQ(log.find("initializer changed"), std::string::npos) << log;
}

TEST_P(BackendTests, ReloadLogsAChangedConstructor)
{
    const std::string log = reload_log(*backend, init_source("5.0", "5.0", true, "3", "3"), init_source("5.0", "6.0", true, "3", "3"));
    EXPECT_NE(log.find("class Boss: the constructor changed"), std::string::npos) << log;
    EXPECT_EQ(log.find("initializer changed"), std::string::npos) << log;
}

// A class that gets or loses its constructor has a hash on one side only: no line.
TEST_P(BackendTests, ReloadLogsNoConstructorLineWhenOneSideHasNoConstructor)
{
    std::string no_ctor = init_source("5.0", "5.0", true, "3", "3");
    no_ctor.erase(no_ctor.find("    public Boss() {"), std::string("    public Boss() { this.speed = 5.0; }\n").size());
    const std::string with_ctor = init_source("5.0", "5.0", true, "3", "3");
    EXPECT_EQ(reload_log(*backend, no_ctor, with_ctor).find("constructor changed"), std::string::npos);
    EXPECT_EQ(reload_log(*backend, with_ctor, no_ctor).find("constructor changed"), std::string::npos);
}

TEST_P(BackendTests, ReloadLogsARemovedFieldWithNoPartner)
{
    const std::string log = reload_log(*backend, init_source("5.0", "5.0", true, "3", "3"), init_source("5.0", "5.0", false, "3", "3"));
    EXPECT_NE(log.find("field gone is removed and no new field takes its place"), std::string::npos) << log;
}

TEST_P(BackendTests, ReloadLogsAChangedModuleVariableAndStaticField)
{
    const std::string log = reload_log(*backend, init_source("5.0", "5.0", true, "3", "3"), init_source("5.0", "5.0", true, "9", "9"));
    EXPECT_NE(log.find("module variable total: the initializer changed"), std::string::npos) << log;
    EXPECT_NE(log.find("static field Boss.Count: the initializer changed"), std::string::npos) << log;
    EXPECT_NE(log.find("'static const'"), std::string::npos) << log;
}

} // namespace
