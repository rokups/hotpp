// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests of the launcher library: load an entry script and run its "main".
// Each test runs for each backend that the build has.
#include "hot/launcher.h"

#include "TestHost.h"
#include "hot/backend.h"
#include "hot/runtime/threads.h"
#include "support/compiler_wrapper.h"
#include "support/test_env.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// The statics of TestHost. They live in the test executable. The script modules find them there.
std::function<void(int frame)> TestHost::on_frame;
bool TestHost::running = false;

namespace
{

namespace fs = std::filesystem;
namespace launcher = hot::launcher;

// A new empty directory for each call. The directory name has the test name.
fs::path make_temp_dir()
{
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    const fs::path dir = fs::path(HOT_SCRATCH_DIR) / (std::string(info->test_suite_name()) + "_" + info->name());
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

std::string write_file(const fs::path& dir, const std::string& name, const std::string& text)
{
    const fs::path path = dir / name;
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
    return path.string();
}

// The names of the backends that the build has.
std::vector<std::string> backends()
{
    std::vector<std::string> names;
    if (hot::backend_available(hot::BackendKind::ClangFiles))
        names.push_back("files");
    if (hot::backend_available(hot::BackendKind::Jit))
        names.push_back("jit");
    return names;
}

launcher::Options options_for(const std::string& backend, const fs::path& dir, std::vector<std::string>* logs)
{
    launcher::Options o;
    o.backend = backend;
    o.work_dir = (dir / "work").string();
    if (logs)
        o.log = [logs](const std::string& text) { logs->push_back(text); };
    return o;
}

TEST(Launcher, MainReturnsExitCode)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        const std::string script = write_file(dir, "entry.hot", "int main(Span<std.string> args) { return args.size() * 10; }\n");
        std::string error;
        auto program = launcher::load(options_for(backend, dir, nullptr), script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(launcher::run_main(*program, {"a", "b"}), 30);
        EXPECT_EQ(launcher::run_main(*program, {}), 10);
        EXPECT_EQ(program->script_path(), script);
    }
}

// The unit name of the launcher is an absolute path. The generated .cpp goes into the work
// directory, never next to the script.
TEST(Launcher, LoadWritesNoFileNextToTheScript)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        const std::string script = write_file(dir, "entry.hot", "int main() { return 3; }\n");
        std::string error;
        auto program = launcher::load(options_for(backend, dir, nullptr), script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(launcher::run_main(*program, {}), 3);
        EXPECT_FALSE(fs::exists(dir / "entry.cpp"));
    }
}

TEST(Launcher, ProgramMoves)
{
    const fs::path dir = make_temp_dir();
    const std::string script = write_file(dir, "entry.hot", "int main() { return 7; }\n");
    std::string error;
    auto program = launcher::load(options_for("", dir, nullptr), script, error);
    ASSERT_NE(program, nullptr) << error;
    launcher::Program moved = std::move(*program);
    program.reset();
    EXPECT_EQ(launcher::run_main(moved, {}), 7);
}

TEST(Launcher, ImportedScriptRuns)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        write_file(dir, "util.hot", "class Util { public static int Triple(int x) { return x * 3; } }\n");
        const std::string script = write_file(dir, "entry.hot",
                                              "using \"util.hot\";\nint main() { return Util.Triple(14); }\n");
        std::string error;
        auto program = launcher::load(options_for(backend, dir, nullptr), script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(launcher::run_main(*program, {}), 42);
        // The import is a dependency of the program.
        bool found = false;
        for (const std::string& d : program->dependencies())
            found = found || d.find("util.hot") != std::string::npos;
        EXPECT_TRUE(found);
    }
}

TEST(Launcher, CompileErrorGivesNoProgram)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        const std::string script = write_file(dir, "entry.hot", "int main() { return missing_name; }\n");
        std::string error;
        auto program = launcher::load(options_for(backend, dir, nullptr), script, error);
        EXPECT_EQ(program, nullptr);
        EXPECT_FALSE(error.empty());
    }
}

TEST(Launcher, MissingScriptGivesError)
{
    const fs::path dir = make_temp_dir();
    std::string error;
    auto program = launcher::load(options_for("", dir, nullptr), (dir / "none.hot").string(), error);
    EXPECT_EQ(program, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST(Launcher, UnknownBackendGivesError)
{
    const fs::path dir = make_temp_dir();
    const std::string script = write_file(dir, "entry.hot", "int main() { return 0; }\n");
    std::string error;
    auto program = launcher::load(options_for("nope", dir, nullptr), script, error);
    EXPECT_EQ(program, nullptr);
    EXPECT_NE(error.find("nope"), std::string::npos);
}

TEST(Launcher, NoMainGivesCode2)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        const std::string script = write_file(dir, "entry.hot", "int helper() { return 1; }\n");
        std::vector<std::string> logs;
        std::string error;
        auto program = launcher::load(options_for(backend, dir, &logs), script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(launcher::run_main(*program, {}), 2);
        ASSERT_EQ(logs.size(), 1u);
        EXPECT_EQ(logs[0], "the script has no 'main'");
    }
}

TEST(Launcher, ThrowingMainGivesCode1)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        const std::string script = write_file(dir, "entry.hot",
                                              "using <stdexcept>;\n"
                                              "int main() { throw std.runtime_error(\"boom\"); return 0; }\n");
        std::vector<std::string> logs;
        std::string error;
        auto program = launcher::load(options_for(backend, dir, &logs), script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(launcher::run_main(*program, {}), 1);
        ASSERT_EQ(logs.size(), 1u);
        EXPECT_NE(logs[0].find("boom"), std::string::npos) << logs[0];
    }
}

// A script class derives from the native class TestHost. The native loop Run calls its Step.
// on_frame runs before Step. The test stops the loop at frame 3 after Step runs for frame 3.
// The loop checks "running" at the start of the next iteration. Steps 1, 2 and 3 give 1 + 2 + 3 = 6.
TEST(Launcher, LoopRunsFrames)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        fs::copy_file(fs::path(HOT_LAUNCHER_TEST_DIR) / "TestHost.h", dir / "TestHost.h");
        const std::string script = write_file(dir, "entry.hot",
                                              "using \"TestHost.h\";\n"
                                              "class Game : TestHost {\n"
                                              "    public int count = 0;\n"
                                              "    public override int Step() { count = count + 1; return count; }\n"
                                              "}\n"
                                              "int main() { Game g = new Game(); return g.Run(); }\n");
        launcher::Options options = options_for(backend, dir, nullptr);
        options.include_dirs.push_back(dir.string());
        std::string error;
        auto program = launcher::load(options, script, error);
        ASSERT_NE(program, nullptr) << error;

        std::vector<int> frames;
        TestHost::running = true;
        TestHost::on_frame = [&frames](int frame)
        {
            frames.push_back(frame);
            if (frame == 3)
                TestHost::running = false;
        };
        const int result = launcher::run_main(*program, {});
        TestHost::on_frame = nullptr;
        TestHost::running = false;
        EXPECT_EQ(result, 6);
        EXPECT_EQ(frames, (std::vector<int>{1, 2, 3}));
    }
}

// Writes the new text of a file and moves its write time forward by two seconds. Then a poll sees
// the change, also on a file system with a coarse clock.
void edit_file(const fs::path& path, const std::string& text)
{
    const fs::file_time_type old_time = fs::last_write_time(path);
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    fs::last_write_time(path, old_time + std::chrono::seconds(2));
}

// The script of a reload test: a class Game derived from TestHost. "step_body" is the body of Step.
// "members" are more members of the class.
std::string game_script(const std::string& step_body, const std::string& imports = "", const std::string& members = "")
{
    return "using \"TestHost.h\";\n" + imports +
           "class Game : TestHost {\n"
           "    public int count = 0;\n"
           "    " + members + "\n"
           "    public override int Step() { " + step_body + " }\n"
           "}\n"
           "int main() { Game g = new Game(); return g.Run(); }\n";
}

// A program for a reload test. It has poll_interval_ms = 0 and debounce_ms = 0.
struct ReloadFixture
{
    fs::path dir;
    std::vector<std::string> logs;
    std::string script;
    std::unique_ptr<launcher::Program> program;
    // Include directories that open adds after the folder of the script. They are relative to it.
    std::vector<std::string> extra_include_dirs;
    unsigned debounce_ms = 0;
    // More members of the class Game, and the quit hook of the options.
    std::string members;
    std::function<void()> request_quit;
    // open calls it with the folder after it writes the files and before the load.
    std::function<void(const fs::path&)> before_load;

    // Returns false when the load failed. The caller uses ASSERT_TRUE.
    bool open(const std::string& backend, const std::string& step_body, const std::string& imports = "",
              const std::vector<std::pair<std::string, std::string>>& extra_files = {})
    {
        dir = make_temp_dir();
        for (const auto& [name, text] : extra_files)
            write_file(dir, name, text);
        fs::copy_file(fs::path(HOT_LAUNCHER_TEST_DIR) / "TestHost.h", dir / "TestHost.h");
        script = write_file(dir, "entry.hot", game_script(step_body, imports, members));
        launcher::Options options = options_for(backend, dir, &logs);
        options.include_dirs.push_back(dir.string());
        for (const std::string& d : extra_include_dirs)
            options.include_dirs.push_back((dir / d).string());
        options.poll_interval_ms = 0;
        options.debounce_ms = debounce_ms;
        options.request_quit = request_quit;
        if (before_load)
            before_load(dir);
        std::string error;
        program = launcher::load(options, script, error);
        if (!program)
            logs.push_back(error);
        return program != nullptr;
    }

    // Runs "main" with the hook. The loop stops after the frame "last_frame".
    int run(int last_frame, std::function<void(int)> hook)
    {
        TestHost::running = true;
        TestHost::on_frame = [&](int frame)
        {
            hook(frame);
            if (frame == last_frame)
                TestHost::running = false;
        };
        const int result = launcher::run_main(*program, {});
        TestHost::on_frame = nullptr;
        TestHost::running = false;
        return result;
    }
};

// Calls poll with a 10 ms sleep until the status is not Building. It gives the last status.
// The status Building stays when the build does not end in the time limit (60 s).
launcher::PollStatus poll_until_settled(launcher::Program& program)
{
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    launcher::PollStatus status = program.poll();
    while (status == launcher::PollStatus::Building && std::chrono::steady_clock::now() < limit)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        status = program.poll();
    }
    return status;
}

// Frames 1 and 2 run v1: count is 1 and 2. At frame 3 the poll applies v2 before Step. Frames 3 to 6
// run v2. The count continues from 2 (the state moves to the new generation): 3, 4, 5 and 6, and
// each frame adds 1000. Total = (1 + 2) + (3 + 4 + 5 + 6) + 4 * 1000 = 4021.
TEST(Launcher, ReloadKeepsState)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "count = count + 1; return count;")) << f.logs.back();
        EXPECT_EQ(f.program->generation(), 1u);
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(6, [&](int frame)
        {
            if (frame == 3)
                edit_file(f.script, game_script("count = count + 1; return count + 1000;"));
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 6u);
        for (size_t i = 0; i < statuses.size(); ++i)
            EXPECT_EQ(statuses[i], i == 2 ? launcher::PollStatus::Applied : launcher::PollStatus::Idle) << "frame " << i + 1;
        EXPECT_EQ(total, 4021);
        EXPECT_EQ(f.program->generation(), 2u);
    }
}

// The first poll after an edit starts the build and gives Building. A later poll gives Applied.
TEST(Launcher, PollReturnsBuildingThenApplied)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        edit_file(f.script, game_script("return 10;"));
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Building);
        // The new code is not live while the build runs or before the commit.
        EXPECT_EQ(f.program->generation(), 1u);
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied);
        EXPECT_EQ(f.program->generation(), 2u);
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Idle);
    }
}

// The destructor waits for a running build. The test has no loop: the program never runs.
TEST(Launcher, DestroyWhileBuilding)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        edit_file(f.script, game_script("return 10;"));
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Building);
        f.program.reset();
    }
}

// An edit during a build is not lost. The first build has the first text. The scan after the build
// sees the second edit, and a second build applies it.
// Frame 1: the first poll starts the build of v2, and the file changes to v3 at once. The build
// applies v2 before Step: 10. Frame 2: the hook waits for the build of v3: 100. Total = 110.
TEST(Launcher, EditDuringBuildIsNotLost)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(2, [&](int frame)
        {
            if (frame == 1)
            {
                edit_file(f.script, game_script("return 10;"));
                statuses.push_back(f.program->poll());
                edit_file(f.script, game_script("return 100;"));
                statuses.push_back(poll_until_settled(*f.program));
                return;
            }
            // The poll after the first reload starts the second build.
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            launcher::PollStatus status = launcher::PollStatus::Idle;
            while (status == launcher::PollStatus::Idle && std::chrono::steady_clock::now() < limit)
            {
                status = poll_until_settled(*f.program);
                if (status == launcher::PollStatus::Idle)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            statuses.push_back(status);
        });
        ASSERT_EQ(statuses.size(), 3u);
        EXPECT_EQ(statuses[0], launcher::PollStatus::Building);
        EXPECT_EQ(statuses[1], launcher::PollStatus::Applied);
        EXPECT_EQ(statuses[2], launcher::PollStatus::Applied);
        EXPECT_EQ(total, 110);
        EXPECT_EQ(f.program->generation(), 3u);
    }
}

// Polls until the status is not Idle. The scan after a build starts the next build.
launcher::PollStatus poll_next(launcher::Program& program)
{
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    launcher::PollStatus status = poll_until_settled(program);
    while (status == launcher::PollStatus::Idle && std::chrono::steady_clock::now() < limit)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        status = poll_until_settled(program);
    }
    return status;
}

// A write time after the start of a build is the sign of an edit during that build. A future time
// gives this sign without a race. The program builds one more time, and only one time.
TEST(Launcher, ImportWrittenDuringLoadBuildsAgain)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        const fs::path dir = make_temp_dir();
        const std::string util = write_file(dir, "util.hot", "class Util { public static int One() { return 1; } }\n");
        fs::last_write_time(util, fs::file_time_type::clock::now() + std::chrono::hours(1));
        const std::string script =
            write_file(dir, "entry.hot", "using \"util.hot\";\nint main() { return Util.One(); }\n");
        launcher::Options options = options_for(backend, dir, nullptr);
        options.poll_interval_ms = 0;
        options.debounce_ms = 0;
        std::string error;
        auto program = launcher::load(options, script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(poll_next(*program), launcher::PollStatus::Applied);
        for (int i = 0; i < 3; ++i)
            EXPECT_EQ(poll_until_settled(*program), launcher::PollStatus::Idle);
        EXPECT_EQ(program->generation(), 2u);
    }
}

TEST(Launcher, NewImportWrittenDuringReloadBuildsAgain)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        const std::string util =
            write_file(f.dir, "util.hot", "class Util { public static int One() { return 1; } }\n");
        fs::last_write_time(util, fs::file_time_type::clock::now() + std::chrono::hours(1));
        edit_file(f.script, game_script("return Util.One();", "using \"util.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied);
        EXPECT_EQ(poll_next(*f.program), launcher::PollStatus::Applied);
        for (int i = 0; i < 3; ++i)
            EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Idle);
        EXPECT_EQ(f.program->generation(), 3u);
    }
}

const char* const kUtilOne = "class Util { public static int Bonus() { return 1; } }\n";
const char* const kUtilTen = "class Util2 { public static int Bonus() { return 10; } }\n";

// A rename of an import with the new "using" line reloads. The old file leaves the table.
// A later change of the new file reloads too.
TEST(Launcher, RenamedImportReloads)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(3, [&](int frame)
        {
            if (frame == 2)
            {
                fs::remove(f.dir / "util.hot");
                write_file(f.dir, "util2.hot", kUtilTen);
                edit_file(f.script, game_script("return Util2.Bonus();", "using \"util2.hot\";\n"));
            }
            else if (frame == 3)
                edit_file(f.dir / "util2.hot", "class Util2 { public static int Bonus() { return 100; } }\n");
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 3u);
        EXPECT_EQ(statuses[1], launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(statuses[2], launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(total, 111);
    }
}

// A deleted import that a "using" line still names is a translator error. Without the line, the
// reload works. The removed unit imports "base.hot": a later change of "base.hot" reloads too.
TEST(Launcher, DeletedImportReloadsWithoutUsing)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        const std::string both = "using \"base.hot\";\nusing \"util.hot\";\n";
        ASSERT_TRUE(f.open(backend, "return Util.Bonus() + Base.Value();", both,
            {{"base.hot", "class Base { public static int Value() { return 0; } }\n"},
                {"util.hot",
                    "using \"base.hot\";\nclass Util { public static int Bonus() { return 1 + Base.Value(); } }\n"}}))
            << f.logs.back();
        fs::remove(f.dir / "util.hot");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        EXPECT_NE(f.logs.back().find("the script 'util.hot' is not found"), std::string::npos) << f.logs.back();
        edit_file(f.script, game_script("return Base.Value();", "using \"base.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        edit_file(f.dir / "base.hot",
            "class Base { public static int Value() { return 5; } public static int More() { return 1; } }\n");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
    }
}

// An editor can replace a file: the file is missing for a moment.
TEST(Launcher, ReplacedImportRecovers)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        fs::remove(f.dir / "util.hot");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        write_file(f.dir, "util.hot", "class Util { public static int Bonus() { return 100; } }\n");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(f.run(1, [](int) {}), 100);
    }
}

// The failed build has the new unit "util2.hot". Then no "using" line names it: it does not block.
TEST(Launcher, FailedNewImportThatIsRemovedDoesNotBlock)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        write_file(f.dir, "util2.hot", "class Util { public static int Bonus() { return x; } }\n");
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util2.hot\";\n"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        write_file(f.dir, "util3.hot", "class Util { public static int Bonus() { return 100; } }\n");
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util3.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(f.run(1, [](int) {}), 100);
    }
}

// The same for a live unit. A later import of it builds its file again, also without a new edit.
TEST(Launcher, FailedImportThatIsRemovedBuildsWhenImportedAgain)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        const std::string uses = "using \"util.hot\";\n";
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", uses, {{"util.hot", kUtilOne}})) << f.logs.back();
        write_file(f.dir, "util.hot", "class Util { public static int Bonus() { return x; } }\n");
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        edit_file(f.script, game_script("return 7;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        edit_file(f.script, game_script("return Util.Bonus();", uses));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        write_file(f.dir, "util.hot", "class Util { public static int Bonus() { return 100; } }\n");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(f.run(1, [](int) {}), 100);
    }
}

// One save edits "util.hot", removes its import and breaks the script. The good build skips the unit,
// so a log line tells that its edit is not live.
TEST(Launcher, SkippedEditOfAnUnreachedUnitIsLogged)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        write_file(f.dir, "util.hot", "class Util { public static int Bonus() { return 100; } }\n");
        edit_file(f.script, game_script("return x;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        const auto lines = [&]
        {
            return std::count_if(f.logs.begin(), f.logs.end(), [](const std::string& line)
                { return line.find("util.hot was in a failed build") != std::string::npos; });
        };
        edit_file(f.script, game_script("return 8;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(lines(), 1);
        edit_file(f.script, game_script("return 9;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(lines(), 1);
    }
}

// The failed save removes "using b" from "a.hot" and breaks "b.hot". The next build does not follow
// the old "using" line of "a.hot" to "b.hot".
TEST(Launcher, OldUsingOfARetryUnitIsNotFollowed)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return A.V();", "using \"a.hot\";\n",
            {{"a.hot", "using \"b.hot\";\nclass A { public static int V() { return B.V(); } }\n"},
                {"b.hot", "class B { public static int V() { return 1; } }\n"}}))
            << f.logs.back();
        write_file(f.dir, "a.hot", "class A { public static int V() { return 100; } }\n");
        write_file(f.dir, "b.hot", "class B { public static int V() { return x; } }\n");
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        edit_file(f.script, game_script("return A.V() + 1;", "using \"a.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(f.run(1, [](int) {}), 101);
    }
}

// A change of a new unit maps to no live unit. A broken unreached unit does not block that build.
TEST(Launcher, UnmappedChangeSkipsABrokenUnreachedUnit)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        // "util.hot" stays broken, live and unreached.
        write_file(f.dir, "util.hot", "class Util { public static int Bonus() { return x; } }\n");
        edit_file(f.script, game_script("return 6;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        edit_file(f.script, game_script("return 7;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        write_file(f.dir, "new.hot", "class N { public static int V() { return x; } }\n");
        edit_file(f.script, game_script("return N.V();", "using \"new.hot\";\n"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        write_file(f.dir, "new.hot", "class N { public static int V() { return 100; } }\n");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(f.run(1, [](int) {}), 100);
    }
}

// A reload before run_main: run_main calls the "main" of the new module and pins its generation.
TEST(Launcher, RunMainAfterReloadCallsTheLiveMain)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        const std::string uses = "using \"util.hot\";\n";
        ASSERT_TRUE(f.open(backend, "return 1;", uses, {{"util.hot", kUtilOne}})) << f.logs.back();
        const auto script = [&](int base)
        {
            return game_script("return count;", uses) + "int Value() { return " + std::to_string(base) +
                   " + Util.Bonus(); }\n";
        };
        const auto with_main = [&](int base)
        {
            std::string text = script(base);
            const std::string old_main = "return g.Run(); }";
            text.replace(text.find(old_main), old_main.size(), "g.Run(); return Value(); }");
            return text;
        };
        // The pin keeps the first module loaded, so an old "main" gives a wrong value and no crash.
        const uint32_t first = f.program->generation();
        hot::pin(first);
        edit_file(f.script, with_main(10));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        const uint32_t entry = f.program->generation();
        // This reload does not build the entry script. "main" stays and calls the new "util".
        write_file(f.dir, "util.hot", "class Util { public static int Bonus() { return 5; } }\n");
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        uint32_t pins = 0;
        EXPECT_EQ(f.run(1, [&](int) { pins = hot::pin_count(entry); }), 15);
        EXPECT_GT(pins, 0u);
        hot::unpin(first);
    }
}

TEST(Launcher, CompileErrorKeepsOldCode)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "count = count + 1; return count;")) << f.logs.back();
        launcher::PollStatus first = launcher::PollStatus::Idle;
        launcher::PollStatus second = launcher::PollStatus::Applied;
        // The old code runs for all 6 frames: 1 + 2 + 3 + 4 + 5 + 6 = 21.
        const int total = f.run(6, [&](int frame)
        {
            if (frame == 3)
            {
                edit_file(f.script, game_script("count = count + 1; return count +;"));
                first = poll_until_settled(*f.program);
            }
            else if (frame == 4)
                second = poll_until_settled(*f.program);
            else
                poll_until_settled(*f.program);
        });
        EXPECT_EQ(first, launcher::PollStatus::Failed);
        EXPECT_EQ(second, launcher::PollStatus::Idle);
        EXPECT_EQ(total, 21);
        EXPECT_EQ(f.program->generation(), 1u);
        bool reported = false;
        for (const std::string& line : f.logs)
            reported = reported || line.find("[hot] reload failed after ") == 0;
        EXPECT_TRUE(reported);
    }
}

// Frames 1 and 2 give 1 each. At frame 3 the poll applies the new util.hot. Frames 3 and 4 give 100 each.
// Total = 2 + 200 = 202.
TEST(Launcher, ImportChangeReloads)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n",
                           {{"util.hot", "class Util { public static int Bonus() { return 1; } }\n"}}))
            << f.logs.back();
        bool found = false;
        for (const std::string& d : f.program->dependencies())
            found = found || d.find("util.hot") != std::string::npos;
        ASSERT_TRUE(found);
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(4, [&](int frame)
        {
            if (frame == 3)
                edit_file(f.dir / "util.hot", "class Util { public static int Bonus() { return 100; } }\n");
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 4u);
        for (size_t i = 0; i < statuses.size(); ++i)
            EXPECT_EQ(statuses[i], i == 2 ? launcher::PollStatus::Applied : launcher::PollStatus::Idle) << "frame " << i + 1;
        EXPECT_EQ(total, 202);
        EXPECT_EQ(f.program->generation(), 2u);
    }
}

TEST(Launcher, NoChangeIsIdle)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "count = count + 1; return count;")) << f.logs.back();
        int not_idle = 0;
        const int total = f.run(5, [&](int)
        {
            if (f.program->poll() != launcher::PollStatus::Idle)
                ++not_idle;
        });
        EXPECT_EQ(not_idle, 0);
        EXPECT_EQ(total, 15);
        EXPECT_EQ(f.program->generation(), 1u);
    }
}

// Two reloads happen while "main" is on the stack. The generation of "main" is retired, and the
// pin keeps it loaded. Frame 1 gives 1 (v1). At frame 2 the poll applies v2 (10). At frame 3 the
// poll applies v3 (100). Frames 4, 5 and 6 run frame_boundary again and give 100 each.
// Total = 1 + 10 + 4 * 100 = 411.
TEST(Launcher, MainGenerationStaysLoadedAfterReloads)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        std::vector<launcher::PollStatus> statuses;
        std::vector<uint32_t> pins;
        const int total = f.run(6, [&](int frame)
        {
            if (frame == 2)
                edit_file(f.script, game_script("return 10;"));
            if (frame == 3)
                edit_file(f.script, game_script("return 100;"));
            statuses.push_back(poll_until_settled(*f.program));
            // The pin of generation 1 (the generation of "main") guards its library.
            pins.push_back(hot::pin_count(1));
        });
        // The pin is gone when run_main returns.
        EXPECT_EQ(hot::pin_count(1), 0u);
        ASSERT_EQ(pins.size(), 6u);
        for (size_t i = 1; i < pins.size(); ++i)
            EXPECT_EQ(pins[i], 1u) << "frame " << i + 1;
        ASSERT_EQ(statuses.size(), 6u);
        EXPECT_EQ(statuses[1], launcher::PollStatus::Applied);
        EXPECT_EQ(statuses[2], launcher::PollStatus::Applied);
        EXPECT_EQ(total, 411);
        EXPECT_EQ(f.program->generation(), 3u);
    }
}

// The debounce time is longer than the poll interval (0). Each scan finds the same change. The
// debounce time must run from the first scan that sees the change, not restart on each scan.
TEST(Launcher, NonZeroDebounceStillBuilds)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.debounce_ms = 50;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        launcher::PollStatus result = launcher::PollStatus::Idle;
        const int total = f.run(2, [&](int frame)
        {
            if (frame != 1)
                return;
            edit_file(f.script, game_script("return 10;"));
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            while (std::chrono::steady_clock::now() < limit)
            {
                result = f.program->poll();
                if (result == launcher::PollStatus::Applied)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
        EXPECT_EQ(result, launcher::PollStatus::Applied);
        EXPECT_EQ(f.program->generation(), 2u);
        // The hook runs before Step. Frames 1 and 2 run v2 (10 each).
        EXPECT_EQ(total, 20);
    }
}

// A change that returns to the stamps of the build is no change. The poll does not build.
TEST(Launcher, RevertedChangeIsIdle)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.debounce_ms = 50;
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        const fs::file_time_type old_time = fs::last_write_time(f.script);
        const std::string old_text = game_script("return 1;");
        edit_file(f.script, game_script("return 2;"));
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Idle); // dirty, waits for the debounce
        // The same size and the old write time: the stamps equal the stamps of the build.
        std::ofstream(f.script, std::ios::binary | std::ios::trunc) << old_text;
        fs::last_write_time(f.script, old_time);
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Idle); // the scan clears the dirty flag
        // A dirty flag that stays set would build now and give Applied.
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Idle);
        EXPECT_EQ(f.program->generation(), 1u);
        EXPECT_TRUE(f.logs.empty());
    }
}

// The script imports "lib/helper.hot". The file is only in an include directory, not in the folder
// of the script. The program watches the file there. An edit of it applies a reload.
// Frame 1 gives 1. At frame 2 the poll applies the new file. Frames 2 and 3 give 100 each. Total = 201.
TEST(Launcher, IncludeDirImportChangeReloads)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.extra_include_dirs.push_back("inc");
        ASSERT_TRUE(f.open(backend, "return Helper.Bonus();", "using \"lib/helper.hot\";\n",
                           {{"inc/lib/helper.hot", "class Helper { public static int Bonus() { return 1; } }\n"}}))
            << f.logs.back();
        const fs::path inc = f.dir / "inc";
        // The translator gives the path where it found the import. For this import it is absolute.
        bool found = false;
        for (const std::string& d : f.program->dependencies())
            if (d.find("helper.hot") != std::string::npos)
            {
                found = true;
                EXPECT_TRUE(fs::path(d).is_absolute()) << d;
                EXPECT_TRUE(fs::exists(d)) << d;
            }
        ASSERT_TRUE(found);
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(3, [&](int frame)
        {
            if (frame == 2)
                edit_file(inc / "lib" / "helper.hot", "class Helper { public static int Bonus() { return 100; } }\n");
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 3u);
        EXPECT_EQ(statuses[0], launcher::PollStatus::Idle);
        EXPECT_EQ(statuses[1], launcher::PollStatus::Applied);
        EXPECT_EQ(total, 201);
        EXPECT_EQ(f.program->generation(), 2u);
    }
}

// The number of log lines that start with the text.
int count_logs(const std::vector<std::string>& logs, const std::string& prefix)
{
    int n = 0;
    for (const std::string& line : logs)
        n += line.rfind(prefix, 0) == 0 ? 1 : 0;
    return n;
}

// The quit hook of the restart tests: it ends the loop of the engine.
void stop_loop()
{
    TestHost::running = false;
}

// v1 of Game derives from the native class TestHost. v2 derives from the script class Base. A
// change of the script parent needs a full restart. A removed function does not: it reloads live.
std::string reparented_script(const std::string& step_body)
{
    return "using \"TestHost.h\";\n"
           "class Base : TestHost {\n"
           "}\n"
           "class Game : Base {\n"
           "    public int count = 0;\n"
           "    public override int Step() { " + step_body + " }\n"
           "}\n"
           "int main() { Game g = new Game(); return g.Run(); }\n";
}

const char* const kStepV1 = "count = count + 1; return count;";
const char* const kStepV2 = "count = count + 1; return count + 100;";

// The first run starts v1. At frame 1 the hook writes v2 (Game gets a script parent). The poll gives
// RestartPending and calls the quit hook, which ends the loop. Step of frame 1 runs: v1, the
// result 1 is lost with the first run. "main" returns and run_main restarts: a new Game
// object, and "count" starts at 0 again. The second run uses v2 and stops at frame 2 (the
// limit of f.run). Frame 1 gives 0 + 1 + 100 = 101, frame 2 gives 2 + 100 = 102.
// Total = 203. The hook sees two starts (frame 1 twice).
TEST(Launcher, ScriptParentChangeRestarts)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        int starts = 0;
        launcher::PollStatus status = launcher::PollStatus::Idle;
        bool pending_in_hook = false;
        const int total = f.run(2, [&](int frame)
        {
            if (frame != 1)
                return;
            if (++starts == 1)
            {
                edit_file(f.script, reparented_script(kStepV2));
                status = poll_until_settled(*f.program);
                pending_in_hook = f.program->restart_pending();
            }
        });
        EXPECT_EQ(status, launcher::PollStatus::RestartPending);
        EXPECT_TRUE(pending_in_hook);
        EXPECT_EQ(starts, 2);
        EXPECT_EQ(total, 203);
        EXPECT_FALSE(f.program->restart_pending());
        EXPECT_EQ(f.program->generation(), 1u);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart: "), 2); // "waiting" and the restart itself
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart needed: "), 1);
        // The program goes on after the restart: no change, no status.
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Idle);
    }
}

// A renamed file can keep its class names. The loader cannot move a class to another unit, so the
// launcher does a full restart. Frame 1 of v1 gives 1. The restarted "main" gives 10.
TEST(Launcher, RenamedImportWithSameClassRestarts)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        int starts = 0;
        launcher::PollStatus status = launcher::PollStatus::Idle;
        const int total = f.run(1, [&](int)
        {
            if (++starts != 1)
                return;
            fs::remove(f.dir / "util.hot");
            write_file(f.dir, "util2.hot", "class Util { public static int Bonus() { return 10; } }\n");
            edit_file(f.script, game_script("return Util.Bonus();", "using \"util2.hot\";\n"));
            status = poll_until_settled(*f.program);
        });
        EXPECT_EQ(status, launcher::PollStatus::RestartPending) << f.logs.back();
        EXPECT_EQ(total, 10);
        EXPECT_EQ(f.program->poll(), launcher::PollStatus::Idle);
    }
}

// The class "Util" moves to "util2.hot" and "util.hot" stays on disk. No "using" line reaches it,
// so a new process does not load it: the loader restarts and does not report two units. The way
// back is the same move.
TEST(Launcher, ClassMovedFromAnUnreachedImportRestarts)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(1, [&](int)
        {
            if (statuses.size() == 2)
                return;
            const bool back = !statuses.empty();
            if (!back)
                write_file(f.dir, "util2.hot", "class Util { public static int Bonus() { return 10; } }\n");
            edit_file(f.script,
                game_script("return Util.Bonus();", back ? "using \"util.hot\";\n" : "using \"util2.hot\";\n"));
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 2u);
        EXPECT_EQ(statuses[0], launcher::PollStatus::RestartPending) << f.logs.back();
        EXPECT_EQ(statuses[1], launcher::PollStatus::RestartPending) << f.logs.back();
        EXPECT_EQ(total, 1);
    }
}

// The first step loads "files" and imports "using_before". Then "edit" changes the files. A class of
// a unit that no "using" line reaches is declared again: the program restarts.
void expect_restart_after(const std::string& step, const std::string& using_before,
    const std::vector<std::pair<std::string, std::string>>& files, const std::function<void(ReloadFixture&)>& edit)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, step, using_before, files)) << f.logs.back();
        edit(f);
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::RestartPending) << f.logs.back();
    }
}

const char* const kUsesBase = "using \"base.hot\";\nclass Util { public static int Bonus() { return Base.V(); } }\n";
const char* const kBase = "class Base { public static int V() { return 1; } }\n";
const char* const kUtilAgain = "class Util { public static int Bonus() { return 10; } }\n";

// Two units become unreached: "util.hot" and its import "base.hot".
TEST(Launcher, ClassMovedFromAnUnreachedImportChainRestarts)
{
    expect_restart_after("return Util.Bonus();", "using \"util.hot\";\n",
        {{"util.hot", kUsesBase}, {"base.hot", kBase}}, [](ReloadFixture& f)
    {
        write_file(f.dir, "util2.hot", kUtilAgain);
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util2.hot\";\n"));
    });
}

// An earlier edit removed the import of "x.hot". The unit stays loaded.
TEST(Launcher, ClassMovedAfterAnEarlierRemovedImportRestarts)
{
    expect_restart_after("return Util.Bonus();", "using \"util.hot\";\nusing \"x.hot\";\n",
        {{"util.hot", kUtilOne}, {"x.hot", "class X { }\n"}}, [](ReloadFixture& f)
    {
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util.hot\";\n"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        write_file(f.dir, "util2.hot", kUtilAgain);
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util2.hot\";\n"));
    });
}

// The same edit changes the text of the unreached importer "util.hot", so it is in the batch.
TEST(Launcher, ClassMovedWithAChangedUnreachedImporterRestarts)
{
    expect_restart_after("return Util.Bonus();", "using \"util.hot\";\n",
        {{"util.hot", kUsesBase}, {"base.hot", kBase}}, [](ReloadFixture& f)
    {
        write_file(f.dir, "new.hot", kBase);
        edit_file(f.dir / "util.hot",
            "using \"base.hot\";\nclass Util { public static int Bonus() { return Base.V() + 1; } }\n");
        edit_file(f.script, game_script("return Base.V();", "using \"new.hot\";\n"));
    });
}

const char* const kOneField = "class P { public int a = 1; }\n";
const char* const kTwoFields = "class P { public int a = 1; public int b = 2; }\n";

// The child "M" is outside the batch. Its parent moves and gets one more field.
TEST(Launcher, MovedParentWithANewLayoutRestarts)
{
    expect_restart_after("return 1;", "using \"mid.hot\";\n",
        {{"mid.hot", "using \"base.hot\";\nclass M : P { }\n"}, {"base.hot", kOneField}}, [](ReloadFixture& f)
    {
        write_file(f.dir, "base2.hot", kTwoFields);
        edit_file(f.script, game_script("return 1;", "using \"base2.hot\";\n"));
    });
}

// The batch has two parents "P": the old unit changed its text and is unreached.
TEST(Launcher, MovedParentWithAChangedOldUnitRestarts)
{
    expect_restart_after("return 1;", "using \"util.hot\";\nclass Boss : P { }\n", {{"util.hot", kOneField}},
        [](ReloadFixture& f)
    {
        write_file(f.dir, "new.hot", kTwoFields);
        edit_file(f.dir / "util.hot", std::string(kOneField) + "class Other { }\n");
        edit_file(f.script, game_script("return 1;", "using \"new.hot\";\nclass Boss : P { }\n"));
    });
}

// An edit that only removes an import does not remove the unit: it reloads live, and a live object
// of a class of the unit keeps its code.
TEST(Launcher, RemovedUsingReloadsWithoutRestart)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        f.members = "public std.function<int()> held = null;";
        ASSERT_TRUE(f.open(backend, "if (held == null) held = Util.Make(); return held();", "using \"util.hot\";\n",
            {{"util.hot",
                "class Util {\n"
                "    public int V() { return 7; }\n"
                "    public static std.function<int()> Make() { Util u = new Util(); return () => u.V(); }\n"
                "}\n"}}))
            << f.logs.back();
        launcher::PollStatus status = launcher::PollStatus::Idle;
        const int total = f.run(2, [&](int frame)
        {
            if (frame != 2)
                return;
            edit_file(f.script, game_script("return held() * 10;", "", f.members));
            status = poll_until_settled(*f.program);
        });
        EXPECT_EQ(status, launcher::PollStatus::Applied) << f.logs.back();
        EXPECT_EQ(total, 77);
        EXPECT_FALSE(f.program->restart_pending());
    }
}

// Two units with a private class of the same name are a wrong program, not a moved class. The
// reload fails and the program does not restart.
TEST(Launcher, SamePrivateClassInTwoImportsDoesNotRestart)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        fs::remove(f.dir / "util.hot");
        write_file(f.dir, "a.hot", "private class Helper { }\nclass A { public static int V() { return 1; } }\n");
        write_file(f.dir, "b.hot", "private class Helper { }\nclass B { public static int V() { return 2; } }\n");
        edit_file(f.script, game_script("return A.V() + B.V();", "using \"a.hot\";\nusing \"b.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        EXPECT_FALSE(f.program->restart_pending());
        EXPECT_NE(f.logs.back().find("two units"), std::string::npos) << f.logs.back();
    }
}

// "Alpha" moves to a renamed file, and a new file declares the private class of another import.
// The duplicate is the error: a restart does not fix it. The units load in name order, so the
// loader sees "Alpha" first.
TEST(Launcher, RenameWithDuplicateClassDoesNotRestart)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        const std::string alpha = "class Alpha { public static int V() { return 1; } }\n";
        ASSERT_TRUE(f.open(backend, "return Alpha.V();", "using \"util.hot\";\nusing \"other.hot\";\n",
                           {{"util.hot", alpha}, {"other.hot", "private class Helper { }\n"}}))
            << f.logs.back();
        fs::remove(f.dir / "util.hot");
        write_file(f.dir, "util2.hot", alpha);
        write_file(f.dir, "zeta.hot", "private class Helper { }\n");
        edit_file(f.script,
            game_script("return Alpha.V();", "using \"util2.hot\";\nusing \"other.hot\";\nusing \"zeta.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        EXPECT_FALSE(f.program->restart_pending());
        EXPECT_NE(f.logs.back().find("Helper"), std::string::npos) << f.logs.back();
    }
}

// "B" loses its script parent, and a new file declares the private class of another import. The
// duplicate is the error: the restart would fail to load it. The corrected file restarts.
TEST(Launcher, FullReloadWithDuplicateClassDoesNotRestart)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        const std::string base = "class A { public static int V() { return 1; } }\n";
        ASSERT_TRUE(f.open(backend, "return B.V();", "using \"util.hot\";\nusing \"other.hot\";\n",
            {{"util.hot", base + "class B : A { }\n"}, {"other.hot", "private class Helper { }\n"}}))
            << f.logs.back();
        edit_file(f.dir / "util.hot", base + "class B { public static int V() { return 2; } }\n");
        write_file(f.dir, "zeta.hot", "private class Helper { }\n");
        edit_file(
            f.script, game_script("return B.V();", "using \"util.hot\";\nusing \"other.hot\";\nusing \"zeta.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed);
        EXPECT_FALSE(f.program->restart_pending());
        EXPECT_NE(f.logs.back().find("Helper"), std::string::npos) << f.logs.back();

        edit_file(f.dir / "zeta.hot", "private class Unused { }\n");
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::RestartPending);
        EXPECT_TRUE(f.program->restart_pending());
    }
}

// A native header with a time after the start of the load (clock skew) does not pause the reload.
TEST(Launcher, FutureHeaderDoesNotPauseReload)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.before_load = [](const fs::path& dir)
        { fs::last_write_time(dir / "TestHost.h", fs::file_time_type::clock::now() + std::chrono::hours(1)); };
        ASSERT_TRUE(f.open(backend, "return 1;")) << f.logs.back();
        edit_file(f.script, game_script("return 10;"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
    }
}

// A delete in one reload and a new file with the same class in a later reload also moves the class.
TEST(Launcher, DeleteThenNewFileWithSameClassRestarts)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        fs::remove(f.dir / "util.hot");
        edit_file(f.script, game_script("return 2;"));
        ASSERT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
        write_file(f.dir, "util2.hot", kUtilOne);
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util2.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::RestartPending) << f.logs.back();
    }
}

// Without a quit hook the program cannot restart. The reload fails, and a later good edit works.
TEST(Launcher, MovedClassWithoutQuitHookKeepsReloading)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, "return Util.Bonus();", "using \"util.hot\";\n", {{"util.hot", kUtilOne}}))
            << f.logs.back();
        fs::remove(f.dir / "util.hot");
        write_file(f.dir, "util2.hot", kUtilOne);
        edit_file(f.script, game_script("return Util.Bonus();", "using \"util2.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Failed) << f.logs.back();
        EXPECT_FALSE(f.program->restart_pending());
        edit_file(f.dir / "util2.hot", kUtilTen);
        edit_file(f.script, game_script("return Util2.Bonus();", "using \"util2.hot\";\n"));
        EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::Applied) << f.logs.back();
    }
}

// The text of a file.
std::string read_text(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// A change of a native header is rejected. The test adds a comment line to the copy of TestHost.h.
// The poll starts no build and gives Failed once, with one log line. The later polls give Idle.
// The old code goes on: no restart. The loop stops at frame 4: 1 + 2 + 3 + 4 = 10.
TEST(Launcher, HeaderChangeIsRejected)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        const fs::path header = f.dir / "TestHost.h";
        int starts = 0;
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(4, [&](int frame)
        {
            if (frame == 1)
            {
                ++starts;
                edit_file(header, read_text(header) + "// a comment line\n");
            }
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 4u);
        EXPECT_EQ(statuses[0], launcher::PollStatus::Failed);
        for (size_t i = 1; i < statuses.size(); ++i)
            EXPECT_EQ(statuses[i], launcher::PollStatus::Idle) << "frame " << i + 1;
        EXPECT_EQ(starts, 1);
        EXPECT_EQ(total, 10);
        EXPECT_FALSE(f.program->restart_pending());
        EXPECT_EQ(f.program->generation(), 1u);
        EXPECT_EQ(count_logs(f.logs, "[hot] native dependency changed: "), 1);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart"), 0);
        EXPECT_EQ(count_logs(f.logs, "[hot] reload"), 0);
    }
}

// A header change and a script edit together: no build starts while the header differs from its
// build stamp. Then the test restores the header (the old text and the old write time): the stamps
// are equal again, the pause ends, and the script edit builds (Applied).
// Frame 1 runs v2 after the commit (count 1 + 100 = 101). Frame 2 gives 102. Total = 203.
TEST(Launcher, HeaderRestoredEndsThePause)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        const fs::path header = f.dir / "TestHost.h";
        const std::string old_text = read_text(header);
        const fs::file_time_type old_time = fs::last_write_time(header);
        std::vector<launcher::PollStatus> statuses;
        int logs_while_paused = 0;
        const int total = f.run(2, [&](int frame)
        {
            if (frame != 1)
                return;
            edit_file(header, old_text + "// a comment line\n");
            edit_file(f.script, game_script(kStepV2));
            statuses.push_back(poll_until_settled(*f.program));
            statuses.push_back(poll_until_settled(*f.program));
            statuses.push_back(poll_until_settled(*f.program));
            logs_while_paused = static_cast<int>(f.logs.size());
            EXPECT_EQ(f.program->generation(), 1u);
            std::ofstream(header, std::ios::binary | std::ios::trunc) << old_text;
            fs::last_write_time(header, old_time);
            statuses.push_back(poll_until_settled(*f.program));
        });
        ASSERT_EQ(statuses.size(), 4u);
        EXPECT_EQ(statuses[0], launcher::PollStatus::Failed);
        EXPECT_EQ(statuses[1], launcher::PollStatus::Idle);
        EXPECT_EQ(statuses[2], launcher::PollStatus::Idle);
        EXPECT_EQ(statuses[3], launcher::PollStatus::Applied);
        EXPECT_EQ(logs_while_paused, 1);
        EXPECT_EQ(count_logs(f.logs, "[hot] native dependency changed: "), 1);
        EXPECT_EQ(total, 203);
        EXPECT_EQ(f.program->generation(), 2u);
    }
}

// The engine has no quit hook. The poll gives RestartPending and logs one line. The old code
// goes on: the loop stops at frame 4 (the limit of f.run), and run_main returns the total of v1
// (1 + 2 + 3 + 4 = 10) with no restart. The later polls give RestartPending and ignore edits.
TEST(Launcher, NoQuitHookLogs)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        int starts = 0;
        std::vector<launcher::PollStatus> statuses;
        const int total = f.run(4, [&](int frame)
        {
            if (frame == 1)
            {
                ++starts;
                edit_file(f.script, reparented_script(kStepV2));
            }
            statuses.push_back(poll_until_settled(*f.program));
            if (frame == 2)
                edit_file(f.script, game_script("return 5;")); // ignored
        });
        EXPECT_EQ(starts, 1);
        EXPECT_EQ(total, 10);
        ASSERT_EQ(statuses.size(), 4u);
        for (const launcher::PollStatus s : statuses)
            EXPECT_EQ(s, launcher::PollStatus::RestartPending);
        EXPECT_TRUE(f.program->restart_pending());
        EXPECT_EQ(f.program->generation(), 1u);
        EXPECT_EQ(count_logs(f.logs, "[hot] restart needed, but the engine has no quit hook"), 1);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart: "), 0);
    }
}

// The first edit changes the script parent and has a syntax error: the build fails (Failed, no
// restart). The second edit fixes the syntax and keeps the new parent: RestartPending and a restart.
// The first run has frames 1 and 2 (the quit ends it after frame 2). The second run runs v2 and
// stops at frame 2: 101 + 102 = 203.
TEST(Launcher, RestartBuildFailureKeepsOldCode)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        int starts = 0;
        launcher::PollStatus first = launcher::PollStatus::Idle;
        launcher::PollStatus second = launcher::PollStatus::Idle;
        const int total = f.run(2, [&](int frame)
        {
            if (frame == 1)
                ++starts;
            if (starts != 1)
                return;
            if (frame == 1)
            {
                edit_file(f.script, game_script("count = count + 1; return count +;"));
                first = poll_until_settled(*f.program);
            }
            else if (frame == 2)
            {
                edit_file(f.script, reparented_script(kStepV2));
                second = poll_until_settled(*f.program);
            }
        });
        EXPECT_EQ(first, launcher::PollStatus::Failed);
        EXPECT_EQ(second, launcher::PollStatus::RestartPending);
        EXPECT_EQ(starts, 2);
        EXPECT_EQ(total, 203);
        EXPECT_GE(count_logs(f.logs, "[hot] reload failed after "), 1);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart: "), 2);
        EXPECT_EQ(f.program->generation(), 1u);
    }
}

// A failed Fresh build does not forget the full restart. The first edit changes the script parent:
// the build of v2 works, and the loader says that a full restart is needed. While that build runs,
// the script gets a syntax error. The Fresh build reads the new text and fails (Failed). The second
// edit is a valid script with the old parent, so a Reload build would apply it (Applied). Because
// the restart is still needed, the build must be Fresh: RestartPending, not Applied.
// The first run has frames 1 and 2 (the quit ends it after frame 2). The second run runs the
// text of the second edit and stops at frame 2: 101 + 102 = 203.
TEST(Launcher, FailedFreshBuildKeepsFreshNeeded)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        int starts = 0;
        launcher::PollStatus begin = launcher::PollStatus::Idle;
        launcher::PollStatus first = launcher::PollStatus::Idle;
        launcher::PollStatus second = launcher::PollStatus::Idle;
        const int total = f.run(2, [&](int frame)
        {
            if (frame == 1)
                ++starts;
            if (starts != 1)
                return;
            if (frame == 1)
            {
                edit_file(f.script, reparented_script(kStepV2));
                begin = f.program->poll(); // the Reload build of v2 starts and has the text of v2
                edit_file(f.script, game_script("count = count + 1; return count +;"));
                first = poll_until_settled(*f.program);
            }
            else if (frame == 2)
            {
                edit_file(f.script, game_script(kStepV2));
                second = poll_until_settled(*f.program);
            }
        });
        EXPECT_EQ(begin, launcher::PollStatus::Building);
        EXPECT_EQ(first, launcher::PollStatus::Failed);
        EXPECT_EQ(second, launcher::PollStatus::RestartPending);
        EXPECT_EQ(starts, 2);
        EXPECT_EQ(total, 203);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart build failed after "), 1);
        EXPECT_EQ(count_logs(f.logs, "[hot] reload applied: "), 0);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart: "), 2);
        EXPECT_FALSE(f.program->restart_pending());
        EXPECT_EQ(f.program->generation(), 1u);
    }
}

// A pin on generation 1 makes Loader::reset fail. run_main logs the error and returns 1. The
// program is not restarted and stays pending.
TEST(Launcher, ResetFailureReturns1)
{
    for (const std::string& backend : backends())
    {
        SCOPED_TRACE(backend);
        ReloadFixture f;
        f.request_quit = stop_loop;
        ASSERT_TRUE(f.open(backend, kStepV1)) << f.logs.back();
        int starts = 0;
        const int result = f.run(2, [&](int frame)
        {
            if (frame != 1)
                return;
            ++starts;
            edit_file(f.script, reparented_script(kStepV2));
            EXPECT_EQ(poll_until_settled(*f.program), launcher::PollStatus::RestartPending);
            hot::pin(1); // a closure or a task would do the same
        });
        hot::unpin(1);
        EXPECT_EQ(result, 1);
        EXPECT_EQ(starts, 1);
        EXPECT_EQ(count_logs(f.logs, "[hot] full restart failed: "), 1);
        EXPECT_TRUE(f.program->restart_pending());
        EXPECT_EQ(f.program->generation(), 1u);
    }
}

// Restores an environment variable when the test ends, also after a failed ASSERT.
class EnvGuard
{
public:
    explicit EnvGuard(const char* name)
        : name_(name)
    {
        const char* old = std::getenv(name);
        had_value_ = old != nullptr;
        if (had_value_)
            old_value_ = old;
    }
    ~EnvGuard()
    {
        if (had_value_)
            test_support::set_env(name_.c_str(), old_value_.c_str());
        else
            test_support::unset_env(name_.c_str());
    }
    EnvGuard(const EnvGuard&) = delete;
    EnvGuard& operator=(const EnvGuard&) = delete;

private:
    std::string name_;
    bool had_value_ = false;
    std::string old_value_;
};

// The cache folder comes from XDG_CACHE_HOME on Linux and from LOCALAPPDATA on Windows.
#ifdef _WIN32
constexpr const char* kCacheHomeVar = "LOCALAPPDATA";
#else
constexpr const char* kCacheHomeVar = "XDG_CACHE_HOME";
#endif

TEST(Launcher, DefaultCacheDirUsesTheCacheHomeVariable)
{
    EnvGuard guard(kCacheHomeVar);
    const fs::path dir = make_temp_dir();
    test_support::set_env(kCacheHomeVar, dir.string().c_str());
    const std::string a = launcher::default_cache_dir((dir / "a.hot").string());
    const std::string b = launcher::default_cache_dir((dir / "b.hot").string());
    EXPECT_NE(a, b);
    EXPECT_EQ(a, launcher::default_cache_dir((dir / "a.hot").string()));
    EXPECT_EQ(fs::path(a).parent_path(), dir / "hot");
    EXPECT_TRUE(fs::is_directory(a));
}

// ---- The parallel build. The tests use a compiler wrapper (support/compiler_wrapper.h), a POSIX
// shell script. They run for the files backend only. Wait mode holds each "-c" call of an import
// until another compile runs, at most 5 seconds.

constexpr unsigned kWaitSeconds = 5;

#ifdef _WIN32
#define SKIP_PARALLEL_TESTS() GTEST_SKIP() << "the compiler wrapper is a POSIX shell script"
#else
#define SKIP_PARALLEL_TESTS() \
    if (!hot::backend_available(hot::BackendKind::ClangFiles)) \
        GTEST_SKIP() << "no files backend"; \
    else \
        (void)0
#endif

// The directory of the wrapper. It is not inside the directory of the test fixture, because the
// fixture clears its directory when it opens.
fs::path wrapper_dir()
{
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    return fs::path(HOT_SCRATCH_DIR) / (std::string(info->test_suite_name()) + "_" + info->name() + "_wrap");
}

// The environment of a parallel build test: the wrapper is the compiler, the object cache is off,
// and HOT_JOBS has the number of jobs.
struct ParallelEnv
{
    ParallelEnv(const char* jobs, const std::string& real_compiler)
        : wrapper(wrapper_dir(), real_compiler)
        , cxx("HOT_CXX", wrapper.path().c_str())
        , cache("HOT_CACHE", "0")
        , jobs("HOT_JOBS", jobs)
    {
    }
    test_support::CompilerWrapper wrapper;
    test_support::ScopedEnv cxx;
    test_support::ScopedEnv cache;
    test_support::ScopedEnv jobs;
};

// The text of an import: the class "name" with the static function V that returns "value".
std::string import_text(const std::string& name, int value, const std::string& uses = "")
{
    return uses + "class " + name + " { public static int V() { return " + std::to_string(value) + "; } }\n";
}

// The imports imp_a, imp_b and imp_c.
std::vector<std::pair<std::string, std::string>> three_imports()
{
    return {{"imp_a.hot", import_text("ImpA", 1)}, {"imp_b.hot", import_text("ImpB", 2)},
            {"imp_c.hot", import_text("ImpC", 3)}};
}

const char* const kThreeUsings = "using \"imp_a.hot\";\nusing \"imp_b.hot\";\nusing \"imp_c.hot\";\n";
const char* const kSumOfThree = "return ImpA.V() + ImpB.V() + ImpC.V();";

// A cold start: the entry script has three imports. With four jobs the three imports compile at the
// same time.
TEST(Launcher, ColdStartCompilesImportsInParallel)
{
    SKIP_PARALLEL_TESTS();
    ParallelEnv env("4", HOT_CXX);
    env.wrapper.set_wait(kWaitSeconds, "imp_");
    const fs::path dir = make_temp_dir();
    for (const auto& [name, text] : three_imports())
        write_file(dir, name, text);
    const std::string script = write_file(dir, "entry.hot",
        std::string(kThreeUsings) + "int main() { return ImpA.V() + ImpB.V() * 10 + ImpC.V() * 100; }\n");
    launcher::Options options = options_for("files", dir, nullptr);
    options.include_dirs.push_back(dir.string());
    std::string error;
    auto program = launcher::load(options, script, error);
    ASSERT_NE(program, nullptr) << error;
    EXPECT_TRUE(env.wrapper.overlap()) << "the imports must compile at the same time";
    EXPECT_GE(env.wrapper.compile_calls(), 4u);
    EXPECT_EQ(launcher::run_main(*program, {}), 321);
}

// A file system of the disk. A read of a "gate_" header holds 0.3 seconds, and the system counts
// the reads that run at the same time. A serial translate gives the peak 1.
class GateFileSystem final : public hot::FileSystem
{
public:
    bool read(const std::string& path, std::string& out) override
    {
        const bool gate = path.find("gate_") != std::string::npos;
        if (gate)
        {
            const size_t now = ++active_;
            size_t peak = peak_.load();
            while (now > peak && !peak_.compare_exchange_weak(peak, now))
            {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        const bool ok = hot::disk_file_system()->read(path, out);
        if (gate)
            --active_;
        return ok;
    }
    hot::VfsStat stat(const std::string& path) override { return hot::disk_file_system()->stat(path); }
    size_t peak() const { return peak_.load(); }

private:
    std::atomic<size_t> active_{0};
    std::atomic<size_t> peak_{0};
};

// Each import has an own native header, so the translate of an import reads a header of its own.
struct GateResult
{
    int result = 0;
    size_t peak = 0;
    std::vector<std::string> units;
};

GateResult cold_start_with_gates(const char* jobs)
{
    ParallelEnv env(jobs, HOT_CXX);
    const fs::path dir = make_temp_dir();
    std::string uses;
    for (const char* n : {"a", "b", "c"})
    {
        write_file(dir, std::string("gate_") + n + ".h", "inline int gate_" + std::string(n) + "() { return 1; }\n");
        write_file(dir, std::string("imp_") + n + ".hot",
                   std::string("using \"gate_") + n + ".h\";\n" +
                       import_text(std::string("Imp") + char(n[0] - 32), n[0] - 'a' + 1));
    }
    const std::string script = write_file(dir, "entry.hot",
        std::string(kThreeUsings) + "int main() { return ImpA.V() + ImpB.V() * 10 + ImpC.V() * 100; }\n");
    auto gate = std::make_shared<GateFileSystem>();
    launcher::Options options = options_for("files", dir, nullptr);
    options.include_dirs.push_back(dir.string());
    options.fs = gate;
    std::string error;
    auto program = launcher::load(options, script, error);
    GateResult r;
    EXPECT_NE(program, nullptr) << error;
    if (program)
        r.result = launcher::run_main(*program, {});
    r.peak = gate->peak();
    return r;
}

// The translate of the units of one wave runs at the same time. The result equals HOT_JOBS=1.
TEST(Launcher, ColdStartTranslatesImportsInParallel)
{
    SKIP_PARALLEL_TESTS();
    const GateResult serial = cold_start_with_gates("1");
    EXPECT_EQ(serial.peak, 1u) << "HOT_JOBS=1 translates one unit at a time";
    EXPECT_EQ(serial.result, 321);
    const GateResult parallel = cold_start_with_gates("4");
    EXPECT_GE(parallel.peak, 2u) << "the imports must translate at the same time";
    EXPECT_EQ(parallel.result, serial.result);
}

// HOT_JOBS limits the compiles that run at the same time. The caller thread counts as one job.
TEST(Launcher, JobsLimitIsRespected)
{
    SKIP_PARALLEL_TESTS();
    for (const auto& [jobs, expected] : {std::pair<const char*, size_t>{"2", 2}, {"3", 3}})
    {
        ParallelEnv env(jobs, HOT_CXX);
        env.wrapper.set_hold("0.3", "imp_");
        const fs::path dir = make_temp_dir();
        std::string uses;
        std::string sum;
        int want = 0;
        for (int i = 0; i < 5; ++i)
        {
            const std::string n = std::to_string(i);
            write_file(dir, "imp_" + n + ".hot", import_text("Imp" + n, i + 1));
            uses += "using \"imp_" + n + ".hot\";\n";
            sum += std::string(i ? " + " : "") + "Imp" + n + ".V()";
            want += i + 1;
        }
        const std::string script = write_file(dir, "entry.hot", uses + "int main() { return " + sum + "; }\n");
        launcher::Options options = options_for("files", dir, nullptr);
        options.include_dirs.push_back(dir.string());
        std::string error;
        auto program = launcher::load(options, script, error);
        ASSERT_NE(program, nullptr) << error;
        EXPECT_EQ(env.wrapper.peak(), expected) << "HOT_JOBS=" << jobs;
        EXPECT_EQ(launcher::run_main(*program, {}), want);
    }
}

// HOT_JOBS=1 starts no thread. The compiles run one after the other.
TEST(Launcher, JobsOneCompilesSerial)
{
    SKIP_PARALLEL_TESTS();
    ParallelEnv env("1", HOT_CXX);
    const fs::path dir = make_temp_dir();
    for (const auto& [name, text] : three_imports())
        write_file(dir, name, text);
    const std::string script = write_file(dir, "entry.hot",
        std::string(kThreeUsings) + "int main() { return ImpA.V() + ImpB.V() * 10 + ImpC.V() * 100; }\n");
    launcher::Options options = options_for("files", dir, nullptr);
    options.include_dirs.push_back(dir.string());
    std::string error;
    auto program = launcher::load(options, script, error);
    ASSERT_NE(program, nullptr) << error;
    EXPECT_GE(env.wrapper.compile_calls(), 4u) << "the wrapper must be the compiler";
    EXPECT_FALSE(env.wrapper.overlap());
    EXPECT_EQ(launcher::run_main(*program, {}), 321);
}

// After a warm start, an edit of the body of one import builds one unit. It starts no second compile.
TEST(Launcher, SingleUnitEditStaysSerial)
{
    SKIP_PARALLEL_TESTS();
    ParallelEnv env("4", HOT_CXX);
    ReloadFixture f;
    ASSERT_TRUE(f.open("files", kSumOfThree, kThreeUsings, three_imports())) << f.logs.back();
    ASSERT_GE(env.wrapper.compile_calls(), 4u) << "the wrapper must be the compiler";
    env.wrapper.reset();
    std::vector<launcher::PollStatus> statuses;
    // Frames 1 and 2 give 6. Frames 3 and 4 give 16: 10 + 2 + 3 + 1.
    const int total = f.run(4, [&](int frame)
    {
        if (frame == 3)
            edit_file(f.dir / "imp_a.hot", import_text("ImpA", 11));
        statuses.push_back(poll_until_settled(*f.program));
    });
    ASSERT_EQ(statuses.size(), 4u);
    EXPECT_EQ(statuses[2], launcher::PollStatus::Applied);
    EXPECT_EQ(total, 2 * 6 + 2 * 16);
    EXPECT_EQ(env.wrapper.compile_calls(), 1u);
    EXPECT_FALSE(env.wrapper.overlap());
}

// Two imports have a compiler error that only clang finds. The error names the first unit in name
// order, each time. The old code stays live.
TEST(Launcher, ParallelCompileErrorIsStable)
{
    SKIP_PARALLEL_TESTS();
    ParallelEnv env("4", HOT_CXX);
    for (int run = 0; run < 5; ++run)
    {
        SCOPED_TRACE("run " + std::to_string(run));
        ReloadFixture f;
        ASSERT_TRUE(f.open("files", kSumOfThree, kThreeUsings, three_imports())) << f.logs.back();
        launcher::PollStatus status = launcher::PollStatus::Idle;
        // The old code runs for all 4 frames: 4 * 6.
        const int total = f.run(4, [&](int frame)
        {
            if (frame == 2)
            {
                env.wrapper.reset();
                env.wrapper.set_wait(kWaitSeconds, "imp_");
                edit_file(f.dir / "imp_a.hot", "class ImpA { public static int V() { return missing_a; } }\n");
                edit_file(f.dir / "imp_b.hot", "class ImpB { public static int V() { return missing_b; } }\n");
                status = poll_until_settled(*f.program);
                env.wrapper.set_wait(0);
            }
            else
                poll_until_settled(*f.program);
        });
        EXPECT_EQ(status, launcher::PollStatus::Failed);
        EXPECT_EQ(total, 4 * 6);
        EXPECT_EQ(f.program->generation(), 1u);
        EXPECT_TRUE(env.wrapper.overlap()) << "the two broken imports must compile at the same time";
        std::string failure;
        for (const std::string& line : f.logs)
            if (line.find("[hot] reload failed after ") == 0)
                failure = line;
        ASSERT_FALSE(failure.empty());
        EXPECT_NE(failure.find("imp_a"), std::string::npos) << failure;
        EXPECT_EQ(failure.find("imp_b"), std::string::npos) << failure;
    }
}

// A changed interface of one import rebuilds its three importers. All four units build, and the
// program gives the new result.
TEST(Launcher, InterfaceChangeRebuildsImporters)
{
    SKIP_PARALLEL_TESTS();
    ParallelEnv env("4", HOT_CXX);
    const std::string util = "class Util { public static int Bonus() { return 1; } }\n";
    const std::string uses = "using \"util.hot\";\n";
    ReloadFixture f;
    ASSERT_TRUE(f.open("files", kSumOfThree, kThreeUsings,
                       {{"util.hot", util},
                        {"imp_a.hot", uses + "class ImpA { public static int V() { return Util.Bonus(); } }\n"},
                        {"imp_b.hot", uses + "class ImpB { public static int V() { return Util.Bonus(); } }\n"},
                        {"imp_c.hot", uses + "class ImpC { public static int V() { return Util.Bonus(); } }\n"}}))
        << f.logs.back();
    env.wrapper.reset();
    std::vector<launcher::PollStatus> statuses;
    // Frames 1 and 2 give 3. Frames 3 and 4 give 15. The new Util has one more function.
    const int total = f.run(4, [&](int frame)
    {
        if (frame == 3)
            edit_file(f.dir / "util.hot",
                      "class Util { public static int Bonus() { return 5; } public static int Extra() { return 9; } }\n");
        statuses.push_back(poll_until_settled(*f.program));
    });
    ASSERT_EQ(statuses.size(), 4u);
    EXPECT_EQ(statuses[2], launcher::PollStatus::Applied);
    EXPECT_EQ(total, 2 * 3 + 2 * 15);
    EXPECT_GE(env.wrapper.compile_calls(), 4u) << "util and its three importers";
}

} // namespace
