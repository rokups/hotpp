// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests of step 1 in doc/plan-single-aot-mode.md (items 2, 3 and 4). The program has one ".cpp"
// script as AOT code, a backend, and the same file as a run-time override.
//  - The tests of the compile flags and of the class size print the values and record them as
//    test properties. They check that the host, the AOT code and the override agree.
//  - The test of the unit name checks that the AOT name keeps ".cpp" (step 2).
#include "Actor.h"
#include "ConfigProbe.h"
#include "hot/aot.h"
#include "hot/backend.h"
#include "hot/paths.h"
#include "hot/runtime.h"
#include "support/script_files.h"

#include <gtest/gtest.h>

#include <iostream>
#include <memory>
#include <string>

namespace
{

constexpr const char* kClass = "ConfigProbeActor";

// The values that Tick of the script wrote into Position.
ConfigFacts facts_of(const hot::Loader& loader)
{
    const hot::ClassEntry* e = loader.find(kClass);
    EXPECT_NE(e, nullptr);
    if (!e)
        return {};
    hot::Instance inst = e->create();
    auto* actor = static_cast<Actor*>(inst.native);
    actor->Tick(0.0f);
    const ConfigFacts f{static_cast<int>(actor->Position.x), static_cast<int>(actor->Position.y),
                        static_cast<int>(actor->Position.z)};
    delete actor;
    return f;
}

void report(const char* what, const ConfigFacts& f)
{
    std::cout << "FACT " << what << ": NDEBUG=" << f.ndebug << " __OPTIMIZE__=" << f.optimize
              << " sizeof(ConfigProbe)=" << f.probe_size << "\n";
    ::testing::Test::RecordProperty(std::string(what) + "_ndebug", f.ndebug);
    ::testing::Test::RecordProperty(std::string(what) + "_optimize", f.optimize);
    ::testing::Test::RecordProperty(std::string(what) + "_sizeof", f.probe_size);
}

// The loader is the first member: it is destroyed last.
class Step1Facts : public ::testing::Test
{
protected:
    void SetUp() override
    {
        backend = hot::make_default_backend();
        backend->seed_slots(hot::aot_table.slots);
        ASSERT_TRUE(loader.load_aot(hot::aot_table));
    }

    // Loads the script file again as an override of the AOT unit.
    void override_unit()
    {
        ASSERT_EQ(hot::aot_table.count, 1u);
        hot::LoadResult built = backend->load(test_support::source("config_probe.cpp"), 2);
        ASSERT_TRUE(built) << built.error;
        built.module->unit = hot::aot_table.scripts[0].name;
        ASSERT_TRUE(loader.request_reload(std::move(*built.module)));
        const hot::ReloadResult done = loader.commit_pending();
        ASSERT_TRUE(done) << done.error;
        loader.frame_boundary();
    }

    hot::Loader loader;
    World world;
    std::unique_ptr<hot::Backend> backend;
};

// Item 2. The AOT unit name of "config_probe.cpp" is "config_probe". A run-time unit name of the
// file is "config_probe.cpp" (ScriptSourceFileSystem::ToUnitName keeps ".cpp"). The two names
// must be equal. Step 2 makes them equal.
TEST(Step1UnitName, CppScriptKeepsTheExtensionInTheAotUnitName)
{
    ASSERT_EQ(hot::aot_table.count, 1u);
    EXPECT_STREQ(hot::aot_table.scripts[0].name, "config_probe.cpp");
}

// Item 3. The AOT compile gets NDEBUG and the optimization flag from the CMake configuration
// flags. The run-time compile gets only the -D and -U items of these flags (HOT_CXXFLAGS_CONFIG_JOINED).
// So NDEBUG must agree. __OPTIMIZE__ can differ: an optimization flag does not change a class layout.
TEST_F(Step1Facts, RuntimeCompileFlagsAgainstAotCompileFlags)
{
    const ConfigFacts aot = facts_of(loader);
    report("host", config_facts());
    report("aot", aot);
    ASSERT_NO_FATAL_FAILURE(override_unit());
    const ConfigFacts rt = facts_of(loader);
    report("override", rt);

    const hot::DefaultPaths paths = hot::default_paths();
    std::string flags;
    for (const std::string& f : paths.cxxflags)
        flags += f + " ";
    std::cout << "FACT runtime cxxflags: [" << flags << "] target: [" << paths.target_triple << "]\n";
    RecordProperty("runtime_cxxflags", flags);
    RecordProperty("runtime_target", paths.target_triple);
    EXPECT_EQ(aot.ndebug, config_facts().ndebug); // the AOT code and the host use one target configuration
    EXPECT_EQ(rt.ndebug, aot.ndebug);
}

// Item 4. The size of a native class with a member that depends on NDEBUG: the host, the AOT
// code and the override. The values must be equal in Debug and in RelWithDebInfo.
TEST_F(Step1Facts, NativeClassSizeInAotCodeAndInOverride)
{
    const int host = config_facts().probe_size;
    const int aot = facts_of(loader).probe_size;
    ASSERT_NO_FATAL_FAILURE(override_unit());
    const int rt = facts_of(loader).probe_size;
    std::cout << "FACT sizeof(ConfigProbe): host=" << host << " aot=" << aot << " override=" << rt << "\n";
    RecordProperty("sizeof_host", host);
    RecordProperty("sizeof_aot", aot);
    RecordProperty("sizeof_override", rt);
    EXPECT_EQ(aot, host);
    EXPECT_EQ(rt, aot);
}

} // namespace
