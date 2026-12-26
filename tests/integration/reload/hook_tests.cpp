// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Reload tests of the hooks (design 4.7 and 6.6) with the backend that HOT_BACKEND selected:
// onReload(OldState), the convert hook, a type change without a hook and a rename without [alias].
#include "Util.h"
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/reload_assert.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#if defined(__has_feature)
    #if __has_feature(address_sanitizer)
        #include <sanitizer/lsan_interface.h>
        #define HOT_TEST_LSAN
    #endif
#endif

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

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

// The native owners of the script objects. The probe releases them from inside a hook. A script
// field is no good owner here: the old state block keeps a copy of each handle up to step 6.
std::shared_ptr<void> g_owned_item;
std::shared_ptr<void> g_owned_self;
int g_releases = 0;

// The hook of Keeper runs first and the hook of Loop second.
void release_owned(Actor*)
{
    (g_releases++ == 0 ? g_owned_item : g_owned_self).reset();
}

// A hook can destroy an object that waits for its own hook, and it can destroy its own object.
// The commit skips the dead objects. Run the test under ASan to find a use after free.
TEST_P(BackendTests, OnReloadHookCanDestroyObjects)
{
    const auto script = [](int v)
    {
        std::string s =
            "using \"Actor.h\";\n"
            "using \"Util.h\";\n"
            "using <stdexcept>;\n"
            "class Item {\n"
            "    public std.string tag = \"a long string that does not fit in small string storage\";\n";
        if (v == 2)
            s += "    public int extra = 5;\n";
        s += "    public void onReload(OldState old) { Util.Note(\"item\"); }\n"
             "    public ~Item() { Util.Note(\"dead\"); }\n"
             "}\n"
             "class Loop {\n"
             "    public void onReload(OldState old) {\n"
             "        Value<Keeper> spare = new Keeper();\n" // Probe uses its argument after the release
             "        Util.Probe(spare, 0.0f);\n"
             "        throw std.runtime_error(\"after the last handle\");\n"
             "    }\n"
             "}\n"
             "class Keeper : Actor {\n"
             "    public void give(ref std.shared_ptr<void> item, ref std.shared_ptr<void> self) {\n"
             "        var i = new Item();\n"
             "        var l = new Loop();\n"
             "        item = i;\n"
             "        self = l;\n"
             "    }\n"
             // The new Item can get the address of the old one.
             "    public void onReload(OldState old) { Util.Probe(this, 0.0f); var i = new Item(); }\n"
             "}\n";
        return s;
    };
    const std::string path = std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_destroy.hot";
    hot::LoadResult v1 = backend->load({path, script(1), {}}, 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load({path, script(2), {}}, 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    using Give = void (*)(Actor*, std::shared_ptr<void>&, std::shared_ptr<void>&);
    const auto give = reinterpret_cast<Give>(s.loader.thunk("Keeper::give"));
    ASSERT_NE(give, nullptr);
    give(s.actor, g_owned_item, g_owned_self);
    g_releases = 0;
    Util::SetProbe(&release_owned);
    Util::ClearNotes();

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string log = testing::internal::GetCapturedStderr();
    Util::SetProbe(nullptr);
    EXPECT_FALSE(s.commit_failed);
    EXPECT_EQ(g_owned_item, nullptr);
    EXPECT_EQ(g_owned_self, nullptr);
    EXPECT_NE(log.find("ERROR: onReload of Loop threw"), std::string::npos) << log;
    const std::string notes = Util::Notes();
    EXPECT_NE(notes.find("dead"), std::string::npos) << notes;
    EXPECT_EQ(notes.find("item"), std::string::npos) << notes; // no hook on the dead Item or on the new one
}

// HOT-235: a convert hook releases the last owner of the object that it converts. The owner is in a
// module variable or in a field of another object. The commit reads the old block after the hook, so
// the block must live until the move ends. The destructor runs one time. Run the test under ASan.
TEST_P(BackendTests, ConvertHookCanDestroyItsOwnObject)
{
    int run = 0;
    for (const bool module_owner : {true, false})
        for (const bool throws : {false, true})
        {
            SCOPED_TRACE(std::string(module_owner ? "module variable" : "field") + (throws ? ", throws" : ""));
            const auto script = [&](int v)
            {
                std::string s =
                    "using \"Actor.h\";\nusing \"Util.h\";\n"
                    "using <memory>;\nusing <vector>;\nusing <stdexcept>;\n"
                    "std.shared_ptr<std.vector<Pet>> hold;\n"
                    "class Pet {\n";
                const std::string end = throws ? "throw std.runtime_error(\"boom\"); " : "return 1; ";
                if (module_owner)
                    s += v == 1 ? "    public int key = 7;\n"
                                : "    public float key = 0;\n"
                                  "    private float convert_key(int old) { hold.clear(); "
                            + end + "}\n";
                else
                    s += v == 1 ? "    public std.shared_ptr<std.vector<Pet>> key;\n"
                                : "    public int key = 0;\n"
                                  "    private int convert_key(std.shared_ptr<std.vector<Pet>> old) { old.clear(); "
                            + end + "}\n";
                // The hook of "tail" runs after the hook of "key": it reads the old block.
                s += v == 1
                    ? "    public std.string tail = \"a long string that does not fit in small string storage\";\n"
                    : "    public int tail = 0;\n"
                      "    private int convert_tail(std.string old) { return old.empty() ? 0 : 1; }\n";
                s += "    ~Pet() { Util.Note(\"dead\"); }\n"
                     "}\n"
                     "class Keeper : Actor {\n"
                     "    public std.shared_ptr<std.vector<Pet>> box;\n";
                if (v == 2)
                    s += "    public void make() { }\n";
                else if (module_owner)
                    s += "    public void make() { hold = std.make_shared<std.vector<Pet>>(); hold.push_back(new "
                         "Pet()); }\n";
                else
                    s += "    public void make() {\n"
                         "        var b = std.make_shared<std.vector<Pet>>();\n"
                         "        var p = new Pet();\n"
                         "        p.key = b;\n"
                         "        b.push_back(p);\n"
                         "        box = b;\n"
                         "    }\n";
                return s + "}\n";
            };
            const std::string path =
                std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_convert_self_" + std::to_string(run++) + ".hot";
            backend = hot::make_default_backend();
            hot::LoadResult v1 = backend->load({path, script(1), {}}, 1);
            ASSERT_TRUE(v1) << v1.error;
            hot::LoadResult v2 = backend->load({path, script(2), {}}, 2);
            ASSERT_TRUE(v2) << v2.error;
            Session s;
            ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
            s.commit_at_frame_boundary();
#ifdef HOT_TEST_LSAN
            // A failed migration does not destroy the new blocks (design 6.6), so it leaks by design.
            std::optional<__lsan::ScopedDisabler> no_leak_check;
            if (throws)
                no_leak_check.emplace();
#endif
            reinterpret_cast<void (*)(Actor*)>(s.loader.thunk("Keeper::make"))(s.actor);
            Util::ClearNotes();

            ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
            hot::set_restart_handler([](const char*) {}); // without a handler the process aborts
            const hot::ReloadResult r = s.loader.commit_pending();
            hot::set_restart_handler(nullptr);
            if (throws)
                EXPECT_EQ(r.reason, hot::ReloadReason::MigrationFailed) << r.error;
            else
                EXPECT_TRUE(r) << r.error;
            const std::string notes = Util::Notes(); // the destructor runs one time
            EXPECT_NE(notes.find("dead"), std::string::npos) << notes;
            EXPECT_EQ(notes.find("dead"), notes.rfind("dead")) << notes;
        }
}

// HOT-235: two hooks of one object release the same object, and the destructor of that object destroys
// a second object of the list. Run the test under ASan.
TEST_P(BackendTests, ConvertHookCanReleaseItsOwnObjectTwice)
{
    const auto script = [](int v)
    {
        std::string s =
            "using \"Actor.h\";\nusing \"Util.h\";\nusing <memory>;\nusing <vector>;\n"
            "class Pet {\n";
        for (const std::string name : {"key", "again"})
            s += v == 1 ? "    public std.shared_ptr<std.vector<Pet>> " + name + ";\n"
                        : "    public int " + name + " = 0;\n"
                          "    private int convert_" + name + "(std.shared_ptr<std.vector<Pet>> old) "
                          "{ if (old != null) old.clear(); return 1; }\n";
        s += "    public std.shared_ptr<std.vector<Pet>> other;\n"
             "    public std.string tag = \"a long string that does not fit in small string storage\";\n"
             "    ~Pet() { Util.Note(\"dead\"); if (other != null) other.clear(); }\n"
             "}\n"
             "class Keeper : Actor {\n"
             "    public std.shared_ptr<std.vector<Pet>> box;\n";
        s += v == 2 ? "    public void make() { }\n"
                    : "    public void make() {\n"
                      "        var b = std.make_shared<std.vector<Pet>>();\n"
                      "        var o = std.make_shared<std.vector<Pet>>();\n"
                      "        o.push_back(new Pet());\n"
                      "        var p = new Pet();\n"
                      "        p.key = b;\n"
                      "        p.again = b;\n"
                      "        p.other = o;\n"
                      "        b.push_back(p);\n"
                      "        box = b;\n"
                      "    }\n";
        return s + "}\n";
    };
    const std::string path = std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_convert_twice.hot";
    hot::LoadResult v1 = backend->load({path, script(1), {}}, 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load({path, script(2), {}}, 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    reinterpret_cast<void (*)(Actor*)>(s.loader.thunk("Keeper::make"))(s.actor);
    Util::ClearNotes();

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt);
    EXPECT_FALSE(s.commit_failed);
    const std::string notes = Util::Notes(); // two objects, and each destructor runs one time
    size_t dead = 0;
    for (size_t p = notes.find("dead"); p != std::string::npos; p = notes.find("dead", p + 1))
        ++dead;
    EXPECT_EQ(dead, 2u) << notes;
}

// A convert hook gets a move-only owner of a script object, and the object dies with the parameter
// in the migration. The second Keeper owns a Pet that is older than it, so the commit migrated that
// Pet already. The first Keeper owns a younger Pet. Run the test under ASan.
TEST_P(BackendTests, ConvertHookCanDestroyObjectsOfTheBatch)
{
    const auto script = [](int v)
    {
        std::string s =
            "using \"Actor.h\";\n"
            "using \"Util.h\";\n"
            "using <memory>;\n"
            "class Pet : Actor {\n"
            "    public std.string tag = \"a long string that does not fit in small string storage\";\n";
        if (v == 2)
            s += "    public int extra = 5;\n";
        s += "    public void onReload(OldState old) { Util.Note(\"pet\"); }\n"
             "    public ~Pet() { Util.Note(\"dead\"); }\n"
             "}\n"
             "class Keeper : Actor {\n"
             "    public std.shared_ptr<void> other;\n";
        s += v == 1 ? "    public std.unique_ptr<std.shared_ptr<void>> pet;\n"
                      "    public void make() {\n"
                      "        var p = new Pet();\n" // older than "k"
                      "        var k = new Keeper();\n"
                      "        k.pet = std.make_unique<std.shared_ptr<void>>(p);\n"
                      "        this.other = k;\n"
                      "        this.pet = std.make_unique<std.shared_ptr<void>>(new Pet());\n"
                      "    }\n"
                    : "    public int pet = 0;\n"
                      "    public void make() { }\n"
                      "    private int convert_pet(std.unique_ptr<std.shared_ptr<void>> old) { return 2; }\n";
        s += "}\n";
        return s;
    };
    const std::string path = std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_convert_destroy.hot";
    hot::LoadResult v1 = backend->load({path, script(1), {}}, 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load({path, script(2), {}}, 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Keeper"));
    s.commit_at_frame_boundary();
    reinterpret_cast<void (*)(Actor*)>(s.loader.thunk("Keeper::make"))(s.actor);
    Util::ClearNotes();

    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    s.world.Tick(kDt);
    EXPECT_FALSE(s.commit_failed);
    EXPECT_EQ(*fld<int>(s, "pet"), 2);
    const std::string notes = Util::Notes();
    size_t dead = 0;
    for (size_t p = notes.find("dead"); p != std::string::npos; p = notes.find("dead", p + 1))
        ++dead;
    EXPECT_EQ(dead, 2u) << notes;
    EXPECT_EQ(notes.find("pet"), std::string::npos) << notes; // no hook on a dead object
}

// A field initializer makes an object during the commit. The next reload migrates that object.
TEST_P(BackendTests, ObjectOfAFieldInitializerMigratesAtTheNextReload)
{
    const auto script = [](int v)
    {
        std::string s =
            "using \"Actor.h\";\n"
            "using \"Util.h\";\n"
            "class Toy {\n"
            "    public int id = 7;\n";
        if (v == 3)
            s += "    public int extra = 5;\n";
        s += "    public void onReload(OldState old) { Util.Note(\"toy\"); }\n"
             "}\n"
             "class Keeper : Actor {\n";
        if (v >= 2)
            s += "    public Toy? toy = new Toy();\n";
        s += "}\n";
        return s;
    };
    const std::string path = std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_init_object.hot";
    Session s;
    for (int v = 1; v <= 3; ++v)
    {
        hot::LoadResult m = backend->load({path, script(v), {}}, static_cast<uint32_t>(v));
        ASSERT_TRUE(m) << m.error;
        if (v == 1)
        {
            ASSERT_NO_FATAL_FAILURE(s.start(std::move(*m.module), "Keeper"));
            s.commit_at_frame_boundary();
            continue;
        }
        Util::ClearNotes();
        ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*m.module)));
        s.world.Tick(kDt);
        ASSERT_FALSE(s.commit_failed);
    }
    EXPECT_NE(Util::Notes().find("toy"), std::string::npos) << Util::Notes();
}

// HOT-226: the initializers run after all objects have the new layout and after the switch to the new
// code. Loads "v1", makes a Keeper, runs one frame and reloads to "v2".
void reload_keeper(hot::Backend& backend, Session& s, const std::string& v1, const std::string& v2)
{
    const std::string path = std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_init_order.hot";
    hot::LoadResult m1 = backend.load({path, v1, {}}, 1);
    ASSERT_TRUE(m1) << m1.error;
    hot::LoadResult m2 = backend.load({path, v2, {}}, 2);
    ASSERT_TRUE(m2) << m2.error;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*m1.module), "Keeper"));
    s.world.Tick(kDt);
    s.commit_at_frame_boundary();
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*m2.module)));
    const hot::ReloadResult r = s.loader.commit_pending();
    ASSERT_EQ(r.status, hot::ReloadStatus::Applied) << r.error;
}

// Effects a and e: the initializer reads a moved field of a live object, and it changes the object.
TEST_P(BackendTests, InitializerReadsAndChangesALiveObjectWithTheNewLayout)
{
    const auto script = [](bool two)
    {
        return std::string("using \"Actor.h\";\nusing <string>;\nclass Reg {\n")
            + (two ? "    public std.string pad = \"a long string that does not fit in small string storage\";\n" : "")
            + "    public int count = 41;\n    public int Bump() { this.count = this.count + 1; return this.count; }\n}\n"
              "Reg? g_reg;\nclass Fn {\n    public int Peek() { Reg? r = g_reg; return r.count; }\n"
              "    public int Bump() { Reg? r = g_reg; return r.Bump(); }\n}\n"
              "class Keeper : Actor {\n    public int total = 0;\n"
            + (two ? "    public int c = new Fn().Peek();\n    public int e = new Fn().Bump();\n" : "")
            + "    public override void Tick(float dt) { if (g_reg == null) g_reg = new Reg(); this.total = new Fn().Peek(); }\n}\n";
    };
    Session s;
    ASSERT_NO_FATAL_FAILURE(reload_keeper(*backend, s, script(false), script(true)));
    ASSERT_NE(fld<int>(s, "c"), nullptr);
    EXPECT_EQ(*fld<int>(s, "c"), 41);
    EXPECT_EQ(*fld<int>(s, "e"), 42);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 42);
}

// Effect d: a constructor and a method of the own unit run. The constructor of a
// value struct runs one time for each value: the blank value does not run it.
TEST_P(BackendTests, InitializerRunsTheCodeOfItsOwnUnit)
{
    const auto script = [](bool two)
    {
        return std::string(
                   "using \"Actor.h\";\nusing \"Util.h\";\nusing <array>;\n"
                   "class Toy {\n    public int id = 1;\n    public Toy() { }\n"
                   "    public Toy(int v) { this.id = v; }\n    public int Twice() { return this.id * 2; }\n}\n"
                   "struct Slot {\n    public int n = 2;\n    public Slot() { this.n = 5; Util.Note(\"slot\"); }\n}\n")
            + (two ? "Slot g_slot = new Slot();\n" : "") + "class Keeper : Actor {\n    public int total = 0;\n"
            + (two ? "    public Toy t = new Toy(3);\n    public int m = new Toy(10).Twice();\n"
                     "    public Slot slot = new Slot();\n    public std.array<Slot, 2> slots;\n"
                     "    public Value<Toy> v = new Toy(6);\n"
                   : "")
            + "    public override void Tick(float dt) { this.total = "
            + (two ? "this.t.id + g_slot.n * 10 + this.slot.n * 100 + this.slots[1].n * 1000 + this.v.id * 10000" : "1")
            + "; }\n}\n";
    };
    Session s;
    const uint64_t stale = hot::stale_call_count();
    Util::ClearNotes();
    ASSERT_NO_FATAL_FAILURE(reload_keeper(*backend, s, script(false), script(true)));
    ASSERT_NE(fld<int>(s, "m"), nullptr);
    EXPECT_EQ(*fld<int>(s, "m"), 20);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 65553);
    EXPECT_EQ(hot::stale_call_count(), stale);
    const std::string notes = Util::Notes();
    size_t slots = 0;
    for (size_t p = notes.find("slot"); p != std::string::npos; p = notes.find("slot", p + 1))
        ++slots;
    EXPECT_EQ(slots, 4u) << notes;
}

// A new field has the default value of its type until its initializer runs. The Keeper is older than
// the Node, so its initializers run first. An empty value object throws at its use.
TEST_P(BackendTests, InitializerSeesTheDefaultValueOfANewFieldOfAnotherObject)
{
    const auto script = [](bool two)
    {
        return std::string("using \"Actor.h\";\nusing <string>;\nclass Extra { public int n = 3; }\n"
                           "class Node {\n    public int id = 1;\n")
            + (two ? "    public std.string text = \"abc\";\n    public Value<Extra> extra = new Extra();\n" : "")
            + "}\nclass Box { public Node node = new Node(); }\nBox? g_box;\n"
              "class Fn {\n    public int Peek() { Box? b = g_box; "
            + (two ? "return (int)b.node.text.size() + b.node.id * 10; }\n    public int PeekValue() {\n        Box? b = g_box;\n"
                     "        try { return b.node.extra.n; } catch (NullReferenceException e) { return 100; }\n    }\n"
                   : "return b.node.id; }\n")
            + "}\nclass Keeper : Actor {\n    public int total = 0;\n"
            + (two ? "    public int c = new Fn().Peek();\n    public int d = new Fn().PeekValue();\n" : "")
            + "    public override void Tick(float dt) {\n        "
            + "if (g_box == null) g_box = new Box();\n        "
            + (two ? "this.total = new Fn().Peek() * 10 + new Fn().PeekValue();" : "") + "\n    }\n}\n";
    };
    Session s;
    ASSERT_NO_FATAL_FAILURE(reload_keeper(*backend, s, script(false), script(true)));
    EXPECT_EQ(*fld<int>(s, "c"), 10);
    EXPECT_EQ(*fld<int>(s, "d"), 100);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 133);
}

// An initializer destroys another object of the batch, and one destroys its own object. The new
// fields after it and the hooks of a dead object do not run. The holder has move-only fields: the old
// block of a copied handle keeps the object alive until the end of the commit. Run it under ASan.
TEST_P(BackendTests, InitializerCanDestroyObjectsOfTheBatch)
{
    const auto script = [](bool two)
    {
        const std::string text = "\"a long string that does not fit in small string storage\"";
        return std::string("using \"Actor.h\";\nusing \"Util.h\";\nusing <string>;\nusing <memory>;\n"
                           "class Holder {\n    public std.unique_ptr<std.shared_ptr<void>> own;\n"
                           "    public std.unique_ptr<std.shared_ptr<void>> killer;\n"
                           "    public std.unique_ptr<std.shared_ptr<void>> victim;\n}\nHolder? g_h;\n"
                           "class Fn {\n    public std.string KillOwn() { Holder? h = g_h; h.own = null; return ") + text + "; }\n"
              "    public std.string KillVictim() { Holder? h = g_h; h.victim = null; return " + text + "; }\n"
              "    public int Note() { Util.Note(\"after\"); return 1; }\n}\n"
              "class Own {\n    public std.string name = " + text + ";\n"
            + (two ? "    public std.string s = new Fn().KillOwn();\n    public int after = new Fn().Note();\n" : "")
            + "    public void onReload(OldState old) { Util.Note(\"own hook\"); }\n}\n"
              "class Killer {\n    public int id = 1;\n" + (two ? "    public std.string s = new Fn().KillVictim();\n" : "")
            + "}\nclass Victim {\n    public std.string name = " + text + ";\n"
            + (two ? "    public int after = new Fn().Note();\n    public std.string more = " + text + ";\n" : "")
            + "    public void onReload(OldState old) { Util.Note(\"victim hook\"); }\n}\n"
              "class Keeper : Actor {\n    public int total = 0;\n    public override void Tick(float dt) {\n        "
            + "if (g_h == null) {\n            Holder? n = new Holder();\n"
              "            n.own = std.make_unique<std.shared_ptr<void>>(new Own());\n"
              "            n.killer = std.make_unique<std.shared_ptr<void>>(new Killer());\n"
              "            n.victim = std.make_unique<std.shared_ptr<void>>(new Victim());\n            g_h = n;\n        }\n        "
            + (two ? "Holder? h = g_h; this.total = (h.own ? 0 : 1) + (h.victim ? 0 : 2);" : "") + "\n    }\n}\n";
    };
    Session s;
    Util::ClearNotes();
    ASSERT_NO_FATAL_FAILURE(reload_keeper(*backend, s, script(false), script(true)));
    EXPECT_EQ(Util::Notes(), "");
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 3);
}

const hot::ClassEntry* g_factory_entry = nullptr;
std::vector<Actor*> g_made;

void make_one_more(Actor*)
{
    g_made.push_back(static_cast<Actor*>(g_factory_entry->create().native));
}

// A convert hook makes an object of its own class through a native factory. The records are old then,
// so the runtime refuses it, and the commit stops.
TEST_P(BackendTests, ConvertHookThatMakesItsOwnClassStopsTheCommit)
{
    const auto script = [](int v)
    {
        std::string s = "using \"Actor.h\";\nusing \"Util.h\";\nclass Spawner : Actor {\n";
        s += v == 1 ? "    public float x = 0.5f;\n"
                    : "    public int x = 0;\n"
                      "    private int convert_x(float old) { Value<Actor> spare = new Actor(); Util.Probe(spare, 0.0f); return 1; }\n";
        return s + "}\n";
    };
    const std::string path = std::string(HOT_SOURCE_DIR) + "/tests/scripts/hook_convert_spawn.hot";
    hot::LoadResult v1 = backend->load({path, script(1), {}}, 1);
    ASSERT_TRUE(v1) << v1.error;
    hot::LoadResult v2 = backend->load({path, script(2), {}}, 2);
    ASSERT_TRUE(v2) << v2.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module), "Spawner"));
    s.commit_at_frame_boundary();
    g_factory_entry = s.loader.find("Spawner");
    ASSERT_NE(g_factory_entry, nullptr);
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*v2.module)));
    Util::SetProbe(&make_one_more);
    hot::set_restart_handler([](const char*) {}); // without a handler the process aborts
    const hot::ReloadResult r = s.loader.commit_pending();
    hot::set_restart_handler(nullptr);
    Util::SetProbe(nullptr);
    EXPECT_EQ(r.reason, hot::ReloadReason::MigrationFailed) << r.error;
    EXPECT_NE(r.error.find("a convert_ hook or a native constructor cannot make a script object while a reload"),
        std::string::npos)
        << r.error;
    EXPECT_EQ(g_made.size(), 0u);
    EXPECT_EQ(hot::active_generation, 1u);
    // The refusal ends with the commit: the old generation can make objects again.
    const hot::Instance next = g_factory_entry->create();
    EXPECT_NE(next.native, nullptr);
    delete static_cast<Actor*>(next.native);
    for (Actor* a : g_made)
        delete a;
    g_made.clear();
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
