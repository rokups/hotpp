// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The program of the sample: a full reload with AOT code. The scripts wolf and den are AOT code in
// the binary. The program runs two phases:
//   1. AOT: Loader::load_aot starts the compiled-in scripts. A Wolf ticks.
//   2. full reload: the host saves the state, frees the objects and calls Loader::reset. It calls
//      load_aot with a copy of the table without the changed unit wolf. Then the backend compiles
//      the changed source (script/wolf_v2.hot) and the loader loads it as the unit wolf.
// The unit den keeps its AOT code. The full reload needs a C++ compiler at run time.
//   sample_hot_reload [script-dir]
// The folder defaults to the definition HOT_SCRIPT_DIR.
#include "Creature.h"
#include "hot/aot.h"
#include "hot/backend.h"
#include "hot/runtime.h"
#include "hot/runtime/loader.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
bool read_file(const std::string& path, std::string& text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::stringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}

// The folder of the scripts: argv[1], else the build definition HOT_SCRIPT_DIR. Empty if none.
std::string script_dir(int argc, char** argv)
{
    if (argc > 1)
        return argv[1];
#ifdef HOT_SCRIPT_DIR
    return HOT_SCRIPT_DIR;
#else
    return {};
#endif
}

int fail(const char* what, const std::string& detail = {})
{
    std::fprintf(stderr, "sample_hot_reload: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
    return 1;
}
} // namespace

int main(int argc, char** argv)
{
    const std::string dir = script_dir(argc, argv);
    if (dir.empty())
    {
        std::fprintf(stderr, "usage: sample_hot_reload <script-dir>\n");
        return 2;
    }
    // The unit name of an AOT script is the path below the script folder without .hot.
    const char* kUnit = "wolf";
    const std::string changed_path = dir + "/wolf_v2.hot";
    std::string changed_text;
    if (!read_file(changed_path, changed_text))
        return fail("cannot read the changed script", changed_path);

    // The backend runs the compiler. The folder of Creature.h is an include dir of the compile.
    hot::DefaultBackendOptions options;
    options.include_dirs = {std::filesystem::path(dir).parent_path().string()};
    std::unique_ptr<hot::Backend> backend = hot::make_default_backend(options);
    // The slot numbers of the AOT build. The changed unit keeps the numbers of its methods.
    backend->seed_slots(hot::aot_table.slots);

    // The loader is first, so it is destroyed last. The script objects die before it.
    hot::Loader loader;

    // Phase 1, AOT. hot::aot_table comes from the library sample_hot_reload_scripts.
    const hot::ReloadResult started = loader.load_aot(hot::aot_table);
    if (!started)
        return fail("load_aot failed", started.error);
    hot::Instance instance = loader.find("Wolf")->create();
    Creature* wolf = static_cast<Creature*>(instance.native);
    for (int frame = 0; frame < 2; ++frame)
        wolf->Tick(1.0f / 60.0f);

    // Phase 2, full reload. The host saves its state and frees all script objects. Then reset drops
    // all state of the loader.
    const int saved_bites = *hot::field_ptr<int>(instance.shell, "bites");
    delete wolf;
    std::string error;
    if (!loader.reset(error))
        return fail("reset failed", error);

    // The changed unit leaves a copy of the table. The other units load their AOT code again.
    // An importer of a changed unit must leave the copy too (AotScript::imports). load_aot rejects
    // an empty table.
    std::vector<hot::AotScript> kept;
    for (size_t i = 0; i < hot::aot_table.count; ++i)
        if (std::strcmp(hot::aot_table.scripts[i].name, kUnit) != 0)
            kept.push_back(hot::aot_table.scripts[i]);
    hot::AotTable filtered = hot::aot_table;
    filtered.scripts = kept.data();
    filtered.count = kept.size();
    const hot::ReloadResult reloaded = loader.load_aot(filtered);
    if (!reloaded)
        return fail("load_aot of the filtered table failed", reloaded.error);

    // The backend compiles the changed source. The module is the unit wolf.
    hot::LoadResult built = backend->load({changed_path, changed_text, {}}, hot::active_generation + 1);
    if (!built)
        return fail("compile failed", built.error);
    built.module->unit = kUnit;
    const hot::ReloadResult requested = loader.request_reload(std::move(*built.module));
    if (!requested)
        return fail("load of the changed unit failed", requested.error);
    const hot::ReloadResult committed = loader.commit_pending();
    if (!committed)
        return fail("commit of the changed unit failed", committed.error);
    loader.frame_boundary();
    if (!loader.find("Den"))
        return fail("the AOT class Den is not available after the full reload");

    // The host makes the objects again and restores its state.
    instance = loader.find("Wolf")->create();
    wolf = static_cast<Creature*>(instance.native);
    *hot::field_ptr<int>(instance.shell, "bites") = saved_bites;
    for (int frame = 0; frame < 2; ++frame)
        wolf->Tick(1.0f / 60.0f);
    const int* bites = hot::field_ptr<int>(instance.shell, "bites");
    const int* howls = hot::field_ptr<int>(instance.shell, "howls");
    if (!bites || *bites != 4 || !howls || *howls != 2)
        return fail("the changed code did not run with the restored state");

    std::printf("hot-reload: ok\n");
    std::fflush(stdout);
    delete wolf;
    return 0;
}
