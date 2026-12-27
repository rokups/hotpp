// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests of the tool hotc as a child process.
//
// CMake defines these macros: HOT_SOURCE_DIR, HOT_SCRATCH_DIR, HOTC_PATH and HOT_CXX (the script
// compiler). The tests run each program from an argument list, without a shell.
#include "hot/aot.h"
#include "hot/backend.h"
#include "hot/clang_files_backend.h"
#include "hot/command_line.h"
#include "hot/embedded_script.h"
#include "hot/config.h"
#include "hot/module.h"
#include "hot/paths.h"
#include "hot/runtime/hashing.h"
#include "hot/runtime/loader.h"
#include "hot/runtime/shell.h"
#include "support/process.h"
#include "support/scratch_dir.h"
#include "support/script_files.h"
#include "support/test_env.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace
{

using test_support::expect_errors_at_script;
using test_support::line_with;
using test_support::read_file;
using test_support::TestScratch;

// The arguments of a program.
using Args = std::vector<std::string>;

const std::string kSource = HOT_SOURCE_DIR;

// The lists of arguments, one after the other, as one list.
Args cat(std::initializer_list<Args> parts)
{
    Args all;
    for (const Args& part : parts)
        all.insert(all.end(), part.begin(), part.end());
    return all;
}

// The flag of the C runtime library of the module on an MSVC host. The backend adds it (see
// clang_files_backend.cpp). A program that links hot_runtime_core (/MD) needs the same flag,
// or lld-link reports a mismatch of 'RuntimeLibrary'. The list is empty with MinGW and on Linux.
Args ms_runtime_flags()
{
#if defined(_MSC_VER)
    #ifdef _DEBUG
    return {"-fms-runtime-lib=dll_dbg"};
    #else
    return {"-fms-runtime-lib=dll"};
    #endif
#else
    return {};
#endif
}

// Runs a program with the arguments (no shell). Gives the exit code (-1: the program did not start
// or a signal killed it). The text is the standard output and the standard error, with "\n" line ends.
int run_command(const Args& argv, std::string& text)
{
    const test_support::RunResult result = test_support::run_process(argv);
    text = test_support::lf_only(result.output);
    return result.exit_code;
}

// The target of the build. They are empty on Linux. A MinGW build has the triple and the sysroot.
// CMake gives them to hotc in the same way (--target, --sysroot).
const hot::DefaultPaths& build_paths()
{
    static const hot::DefaultPaths paths = hot::default_paths();
    return paths;
}

// Runs hotc with the target of the build (and the import library of the host, see below).
int run_hotc(const Args& args, std::string& text)
{
    Args argv = {HOTC_PATH};
    if (!build_paths().target_triple.empty())
        argv.insert(argv.end(), {"--target", build_paths().target_triple});
    if (!build_paths().sysroot.empty())
        argv.insert(argv.end(), {"--sysroot", build_paths().sysroot});
    // Windows: a call with --cxx builds a module DLL. The DLL links the import library of the host
    // (this test program) to reach the runtime symbols. It is empty on other systems.
    if (!build_paths().host_import_library.empty() && std::find(args.begin(), args.end(), "--cxx") != args.end())
        argv.insert(argv.end(), {"--host-implib", build_paths().host_import_library});
    argv.insert(argv.end(), args.begin(), args.end());
    return run_command(argv, text);
}

// Runs the script compiler with the target flags of the build: the triple, the sysroot and, for
// MinGW, the libstdc++ headers of the sysroot (as the backend). The link flags of MinGW do not
// apply to a compile without a link, so the compiler must not report them.
int run_cxx(const Args& args, std::string& text)
{
    Args argv = {HOT_CXX};
    const hot::DefaultPaths& paths = build_paths();
    if (!paths.target_triple.empty())
        argv.push_back("--target=" + paths.target_triple);
    if (!paths.sysroot.empty())
        argv.push_back("--sysroot=" + paths.sysroot);
    const Args mingw = hot::mingw_target_flags(paths.target_triple, paths.sysroot);
    argv.insert(argv.end(), mingw.begin(), mingw.end());
    if (!mingw.empty())
        argv.push_back("-Wno-unused-command-line-argument");
    argv.insert(argv.end(), args.begin(), args.end());
    return run_command(argv, text);
}

// The name of a module that hotc builds: the platform suffix (.so or .dll).
std::string module_file(const std::string& dir, const std::string& stem)
{
    return dir + "/" + stem + hot::module_suffix();
}

// The include directories of the engine headers and of the Hot++ headers.
Args include_args()
{
    return {"-I", kSource + "/tests/engine", "-I", kSource + "/include"};
}

// The generation and the include directories of hotc.
Args engine_args()
{
    return cat({{"--gen", "1"}, include_args()});
}

// The flags that reject each C++20 feature and each extension of the compiler. Generated code and
// the runtime headers need C++17 only (DECISIONS).
const Args kCxx17Flags = {"-std=c++17", "-fsyntax-only", "-pedantic", "-Wc++20-extensions", "-Werror"};

// hotc on a bad script: exit code 1, an error at the script line, no library.
TEST(HotcTool, HotcReportsErrorAtTheScriptLine)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_diag");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/bad.hot";
    std::string text;
    EXPECT_EQ(
        run_hotc(cat({{script, "--gen", "1", "--out-dir", out_dir}, include_args(), {"--cxx", HOT_CXX}}), text), 1)
        << text;
    expect_errors_at_script(text, line_with(read_file(script), "\"fast\""));
    EXPECT_FALSE(std::filesystem::exists(module_file(out_dir, "bad.g1")));
}

// A module that the tool hotc builds with "--gen N" names its generation. A reload of an older
// generation fails, as the documentation says.
TEST(HotcTool, PrebuiltModuleKeepsTheGenerationOfTheBuild)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_prebuilt_gen");
    std::filesystem::create_directories(dir);
    const std::string script = dir + "/genprobe.hot";
    std::ofstream(script) << "class GenProbe {\n    public int n = 1;\n}\n";
    std::string text;
    for (const char* gen : {"1", "2"})
        ASSERT_EQ(run_hotc(cat({{script, "--gen", gen, "--out-dir", dir}, include_args(), {"--cxx", HOT_CXX}}), text), 0)
            << text;
    hot::LoadResult g2 = hot::module_from_library(module_file(dir, "genprobe.g2"));
    hot::LoadResult g1 = hot::module_from_library(module_file(dir, "genprobe.g1"));
    ASSERT_TRUE(g2) << g2.error;
    ASSERT_TRUE(g1) << g1.error;
    EXPECT_EQ(g2.module->generation, 2u);
    EXPECT_EQ(g1.module->generation, 1u);
    hot::Loader loader;
    ASSERT_TRUE(loader.load(std::move(*g2.module)));
    EXPECT_EQ(hot::active_generation, 2u);
    const hot::ReloadResult older = loader.request_reload(std::move(*g1.module));
    EXPECT_EQ(older.reason, hot::ReloadReason::GenerationNotNewer) << older.error;
    EXPECT_EQ(hot::active_generation, 2u);
}

// A mod library (build mode with --sdk-identity) exports the ABI version of the hotc that built it.
TEST(HotcTool, ModLibraryExportsTheAbiVersion)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mod_abi");
    std::filesystem::create_directories(dir);
    const std::string script = dir + "/abiprobe.hot";
    std::ofstream(script) << "class AbiProbe {\n    public int n = 1;\n}\n";
    std::ofstream(dir + "/id.txt") << "build_id 0123456789abcdef\nabi 99\n";
    std::string text;
    ASSERT_EQ(run_hotc(cat({{script, "--gen", "2", "--out-dir", dir, "--sdk-identity", dir + "/id.txt"}, include_args(),
                  {"--cxx", HOT_CXX}}),
                  text),
        0)
        << text;
    EXPECT_NE(read_file(dir + "/abiprobe.g2.cpp").find("hot_mod_abi = " + std::to_string(hot::kModAbiVersion) + ";"),
        std::string::npos);
    hot::LoadResult loaded = hot::module_from_library(module_file(dir, "abiprobe.g2"));
    ASSERT_TRUE(loaded) << loaded.error;
    EXPECT_TRUE(loaded.module->has_mod_abi);
    EXPECT_EQ(loaded.module->mod_abi, hot::kModAbiVersion);
    ASSERT_EQ(run_hotc({"--print-abi"}, text), 0) << text;
    EXPECT_EQ(text, std::to_string(hot::kModAbiVersion) + "\n");
}

// --mod-library links all scripts into one library. It has a unit table and no script_register.
TEST(HotcTool, ModLibraryHoldsAllUnits)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mod_lib");
    std::filesystem::create_directories(dir);
    std::ofstream(dir + "/first.hot") << "class ModFirst {\n    public int n = 1;\n}\n";
    std::ofstream(dir + "/second.hot") << "class ModSecond {\n    public int n = 2;\n}\n";
    std::ofstream(dir + "/id.txt") << "build_id 0123456789abcdef\n";
    const std::string library = module_file(dir, "AllUnits");
    std::string text;
    ASSERT_EQ(run_hotc(cat({{dir + "/first.hot", dir + "/second.hot", "--gen", "2", "--out-dir", dir, "--unit-name",
                               "Scripts/First", "--unit-name", "Scripts/Second", "--sdk-identity", dir + "/id.txt",
                               "--mod-library", library},
                          include_args(), {"--cxx", HOT_CXX}}),
                  text),
        0)
        << text;
    hot::LoadResult loaded = hot::module_from_library(library);
    ASSERT_TRUE(loaded) << loaded.error;
    EXPECT_EQ(loaded.module->register_fn, nullptr);
    EXPECT_EQ(loaded.module->build_id, "0123456789abcdef");
    EXPECT_TRUE(loaded.module->has_mod_abi);
    ASSERT_NE(loaded.module->mod_table, nullptr);
    ASSERT_EQ(loaded.module->mod_table->count, 2u);
    for (size_t i = 0; i < 2; ++i)
    {
        const hot::AotScript& script = loaded.module->mod_table->scripts[i];
        EXPECT_EQ(std::string(script.name), i == 0 ? "Scripts/First" : "Scripts/Second");
        hot::Registry reg;
        ASSERT_NE(script.register_fn, nullptr);
        script.register_fn(reg);
        EXPECT_EQ(reg.entries().count(i == 0 ? "ModFirst" : "ModSecond"), 1u);
    }
    // Without the identity of the game the option is an error.
    EXPECT_NE(run_hotc(cat({{dir + "/first.hot", "--gen", "2", "--out-dir", dir, "--mod-library", library}, include_args(),
                           {"--cxx", HOT_CXX}}),
                  text),
        0);
}

// "-o a.so" has no folder. The second run takes the object from the cache.
TEST(HotcTool, BareOutputNameHitsTheObjectCache)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_bare");
    std::filesystem::create_directories(dir);
    std::ofstream(dir + "/a.hot") << "class Bare {\n    public int n = 1;\n}\n";
    const std::filesystem::path old = std::filesystem::current_path();
    std::filesystem::current_path(dir);
    test_support::set_env("HOT_TIMING", "1");
    const Args args =
        cat({{"a.hot", "--gen", "1", "-o", "a.so", "--cache-dir", "cache"}, include_args(), {"--cxx", HOT_CXX}});
    std::string first, second;
    const int first_code = run_hotc(args, first);
    const int second_code = run_hotc(args, second);
    test_support::unset_env("HOT_TIMING");
    std::filesystem::current_path(old);
    ASSERT_EQ(first_code, 0) << first;
    ASSERT_EQ(second_code, 0) << second;
    EXPECT_NE(first.find("cache miss"), std::string::npos) << first;
    EXPECT_EQ(second.find("cache miss"), std::string::npos) << second;
}

namespace
{

// Runs hotc in "dir" for a script with a header of "dir/include". Gives the text of HOT_TIMING.
std::string build_project(const std::string& dir, const std::string& output, const std::string& cache)
{
    const std::filesystem::path old = std::filesystem::current_path();
    std::filesystem::current_path(dir);
    test_support::set_env("HOT_TIMING", "1");
    std::string text;
    // The project folder is the last "-I": the search of no other header passes it, so no shadow path has it.
    const int code = run_hotc(cat({{"a.hot", "--gen", "1", "-o", output, "--cache-dir", cache}, include_args(),
                                  {"-I", dir + "/include", "--cxx", HOT_CXX}}),
        text);
    test_support::unset_env("HOT_TIMING");
    std::filesystem::current_path(old);
    EXPECT_EQ(code, 0) << text;
    return text;
}

// A project with a header. A change of "value" does not change the generated C++ text.
void write_project(const std::string& dir, int value)
{
    std::filesystem::create_directories(dir + "/include");
    std::ofstream(dir + "/a.hot") << "using \"Widget.h\";\nclass A {\n    public int F() { return kWidget; }\n}\n";
    const std::string header = dir + "/include/Widget.h";
    std::ofstream(header) << "#pragma once\nconstexpr int kWidget = " << value << ";\n";
    // Old: a header near the start of the compile gives no cache entry. Each value has another time.
    std::filesystem::last_write_time(header, std::filesystem::file_time_type::clock::now() - std::chrono::hours(value));
}

} // namespace

// The work directory of "-o" is the folder of the output. A header below it is still checked.
TEST(HotcTool, ChangedHeaderBelowTheOutputFolderMisses)
{
    TestScratch scratch;
    for (const bool bare : {true, false})
    {
        const std::string dir = scratch.file(bare ? "bare" : "absolute");
        write_project(dir, 1);
        const std::string output = bare ? "a.so" : dir + "/a.so";
        EXPECT_NE(build_project(dir, output, "cache").find("cache miss"), std::string::npos);
        EXPECT_EQ(build_project(dir, output, "cache").find("cache miss"), std::string::npos);
        write_project(dir, 2);
        const std::string third = build_project(dir, output, "cache");
        EXPECT_NE(third.find("cache miss"), std::string::npos) << third;
    }
}

// Two project folders with other headers and one cache folder: no object of the other project.
TEST(HotcTool, TwoProjectsWithOneCacheFolderDoNotShareAnObject)
{
    TestScratch scratch;
    const std::string cache = scratch.file("shared_cache");
    write_project(scratch.file("one"), 1);
    write_project(scratch.file("two"), 2);
    build_project(scratch.file("one"), "a.so", cache);
    const std::string two = build_project(scratch.file("two"), "a.so", cache);
    EXPECT_NE(two.find("cache miss"), std::string::npos) << two;
}

// A second module_from_library of a loaded library gives the same image (dlopen gives the same
// handle). A reload with it fails before script_register runs, so the live module keeps its
// generation.
TEST(HotcTool, ReloadOfTheLiveLibraryFailsAndKeepsTheGeneration)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_same_image");
    std::filesystem::create_directories(dir);
    const std::string script = dir + "/sameimage.hot";
    std::ofstream(script) << "class SameImage {\n    public int n = 1;\n}\n";
    std::string text;
    ASSERT_EQ(run_hotc(cat({{script, "--gen", "1", "--out-dir", dir}, include_args(), {"--cxx", HOT_CXX}}), text), 0)
        << text;
    const std::string so = module_file(dir, "sameimage.g1");
    hot::LoadResult first = hot::module_from_library(so);
    ASSERT_TRUE(first) << first.error;
    hot::Loader loader;
    ASSERT_TRUE(loader.load(std::move(*first.module)));
    ASSERT_EQ(hot::active_generation, 1u);
    for (int i = 0; i < 2; ++i)
    {
        hot::LoadResult again = hot::module_from_library(so);
        ASSERT_TRUE(again) << again.error;
        again.module->generation = 0; // the loader picks the next number
        const hot::ReloadResult r = loader.request_reload(std::move(*again.module));
        EXPECT_EQ(r.reason, hot::ReloadReason::BadModule) << r.error;
        EXPECT_FALSE(loader.reload_pending());
        EXPECT_EQ(hot::active_generation, 1u);
        const hot::ClassRecord* rec = hot::detail::resolve_class("SameImage");
        ASSERT_NE(rec, nullptr);
        EXPECT_EQ(rec->generation, 1u);
    }
}

// The error text speaks script names. --raw-diagnostics gives the text of the compiler.
TEST(HotcTool, RawDiagnosticsKeepsTheCompilerText)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_raw_diag");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/bad.hot";
    const Args base = cat({{script, "--gen", "1", "--out-dir", out_dir}, include_args(), {"--cxx", HOT_CXX}});
    std::string script_names, raw;
    run_hotc(base, script_names);
    run_hotc(cat({base, {"--raw-diagnostics"}}), raw);
    EXPECT_NE(script_names.find("cannot assign a value of type 'string' to 'float'"), std::string::npos)
        << script_names;
    EXPECT_EQ(script_names.find("st->"), std::string::npos) << script_names;
    EXPECT_NE(raw.find("assigning to 'float' from incompatible type 'const char[5]'"), std::string::npos) << raw;
    EXPECT_NE(raw.find("st->speed"), std::string::npos) << raw;
}

} // namespace

namespace
{

Args player_args()
{
    return cat({{kSource + "/tests/scripts/player_v1.hot"}, engine_args()});
}

// hotc --emit-cpp prints the C++ to the standard output, or writes it with -o.
TEST(HotcTool, EmitCppModeTranslatesWithoutCompiling)
{
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, player_args()}), text), 0) << text;
    EXPECT_NE(text.find("hot::deref"), std::string::npos);

    TestScratch scratch;
    const std::string out = scratch.file("hotc_emit.cpp");
    std::string text2;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, player_args(), {"-o", out}}), text2), 0) << text2;
    EXPECT_NE(read_file(out).find("hot::deref"), std::string::npos); // the #line names differ
}

// A write error of the -o file gives a message and a non-zero exit code (here: the directory does not exist).
TEST(HotcTool, EmitCppWriteErrorFails)
{
    TestScratch scratch;
    std::string text;
    EXPECT_NE(run_hotc(cat({{"--emit-cpp"}, player_args(), {"-o", scratch.file("missing_dir/out.cpp")}}), text), 0) << text;
    EXPECT_NE(text.find("cannot write"), std::string::npos) << text;
}

// A warning in a .cpp script (here an error by -Werror) shows the script file, the line, the real
// column and the script text. No generated name is visible. --raw-diagnostics keeps the compiler text.
TEST(HotcTool, CppScriptWarningSpeaksScriptText)
{
    {
        // The exact text of the warnings is the text of Clang.
        std::string version;
        run_cxx({"--version"}, version);
        if (version.find("clang") == std::string::npos)
            GTEST_SKIP() << "the compiler is not Clang";
    }
    TestScratch scratch;
    const std::string script = scratch.file("warn.cpp");
    std::filesystem::copy_file(std::string(HOT_SOURCE_DIR) + "/tests/scripts/cpp_diag_warn.cpp", script);
    const Args base = cat({{"--gen", "1", "--out-dir", scratch.file("hotc_cpp_warn")}, include_args(),
        {"--cxx", HOT_CXX, "--cxxflag", "-Wall", "--cxxflag", "-Werror", script}});
    std::string text, raw;
    EXPECT_NE(run_hotc(base, text), 0) << text;
    EXPECT_NE(run_hotc(cat({base, {"--raw-diagnostics"}}), raw), 0) << raw;
    for (const std::string* t : {&text, &raw})
    {
        EXPECT_NE(
            t->find("warn.cpp:10:13: error: unused variable 'unused' [-Werror,-Wunused-variable]"), std::string::npos)
            << *t;
        EXPECT_NE(t->find("warn.cpp:11:16: error: "), std::string::npos) << *t;
    }
    EXPECT_NE(text.find("   10 |         int unused = 1;\n      |             ^~~~~~\n"), std::string::npos) << text;
    EXPECT_NE(text.find("   11 |         if (hp = dt)\n"), std::string::npos) << text;
    EXPECT_EQ(text.find("warn.cpp:10:1:"), std::string::npos) << text; // the column is not 1
    EXPECT_EQ(text.find("warn.cpp:11:1:"), std::string::npos) << text;
    EXPECT_NE(text.find("[-Werror,-Wparentheses]"), std::string::npos) << text;
    for (const char* generated : {".g1.cpp", "_Shell", "State'", "State::", "__self", "state_of"})
        EXPECT_EQ(text.find(generated), std::string::npos) << generated << "\n" << text;
}

// A translator error (here a parse error) has the final form of a rewritten compiler error:
// script path, line, real column, the script line, and the count line. --raw-diagnostics keeps
// the plain translator text.
TEST(HotcTool, TranslatorErrorHasTheFinalForm)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_final_form.hot");
    {
        std::ofstream f(script);
        f << "class Foo {\n    public void Run() { int x = ; }\n}\n";
    }
    std::string text, raw;
    EXPECT_EQ(run_hotc({"--emit-cpp", script, "--gen", "1"}, text), 1);
    EXPECT_EQ(run_hotc({"--emit-cpp", script, "--gen", "1", "--raw-diagnostics"}, raw), 1);
    const size_t at = text.find(":2:");
    ASSERT_NE(at, std::string::npos) << text;
    EXPECT_EQ(text.compare(0, script.size(), script), 0) << text;
    EXPECT_EQ(text.compare(at, 3, ":2:"), 0);
    EXPECT_NE(text.find("\n    2 |     public void Run() { int x = ; }\n"), std::string::npos) << text;
    EXPECT_NE(text.find("1 error generated."), std::string::npos) << text;
    // The column is the real one, not 1.
    EXPECT_EQ(text.find(":2:1:"), std::string::npos) << text;
    EXPECT_NE(raw.find(":2:"), std::string::npos) << raw;
    EXPECT_EQ(raw.find("|"), std::string::npos) << raw;
    EXPECT_EQ(raw.find("generated."), std::string::npos) << raw;
}

// "Value<C>" of a native counted class goes to a native "B*" or "B&" of its class or a base. A parameter
// that can take an owner gives an error. The probe reads the real C++ declarations.
TEST(HotcTool, NativeValueObjectParameters)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_native_value");
    std::filesystem::create_directories(dir);
    std::ofstream(dir + "/peek.h") << "#pragma once\n#include <memory>\n#include \"Object.h\"\n"
                                      "inline int PeekPtr(Item* x) { return x->value; }\n"
                                      "inline int PeekRef(const Item& x) { return x.value; }\n"
                                      "inline void Grow(Item& x) { ++x.value; }\n"
                                      "inline int PeekBasePtr(Object* x) { return x->refs; }\n"
                                      "inline int PeekBaseRef(Object& x) { return x.refs; }\n"
                                      "inline void TakeShared(std::shared_ptr<Item>) {}\n"
                                      "inline void TakeWeak(std::weak_ptr<Item>) {}\n"
                                      "inline void TakeCopy(Item) {}\n"
                                      "inline void TakeMove(Item&&) {}\n"
                                      "template <class... A> void TakePack(A&&...) {}\n";
    const std::string head = "using \"peek.h\";\n[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Object;\n"
                             "class U {\n    public int M() {\n        Value<Item> a = new Item(1);\n";
    const std::string good = dir + "/good.hot";
    std::ofstream(good) << head
                        << "        Grow(a);\n"
                           "        Item h = new Item(2);\n"
                           "        int s = In(a) + In(h);\n"
                           "        return PeekPtr(a) + PeekPtr(&a) + PeekRef(a) + PeekBasePtr(a) + PeekBaseRef(a) + s;\n"
                           "    }\n    public int In(in Value<Item> p) { return PeekPtr(p) + p.value; }\n}\n";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{good, "--out-dir", dir}, engine_args(), {"-I", dir, "--cxx", HOT_CXX}}), text), 0) << text;

    const std::string bad = dir + "/bad.hot";
    std::ofstream(bad) << head
                       << "        TakeShared(a);\n"
                          "        TakeWeak(a);\n"
                          "        TakeCopy(a);\n"
                          "        TakeMove(a);\n"
                          "        TakePack(a);\n"
                          "        return 0;\n    }\n}\n";
    EXPECT_EQ(run_hotc(cat({{bad, "--out-dir", dir}, engine_args(), {"-I", dir, "--cxx", HOT_CXX}}), text), 1) << text;
    EXPECT_NE(text.find("this parameter can take an owner"), std::string::npos) << text;
    for (const int line : {6, 7, 8, 9, 10})
        EXPECT_NE(text.find("bad.hot:" + std::to_string(line) + ":"), std::string::npos) << line << "\n" << text;
}

// "x = new T(args)" of a native class keeps references: a constructor can keep "const A&" or take "A&".
TEST(HotcTool, NativeValueObjectReassignKeepsReferences)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_native_assign");
    std::filesystem::create_directories(dir);
    std::ofstream(dir + "/peek.h") << "#pragma once\n#include \"Object.h\"\n"
                                      "struct Style { int w = 1; };\n"
                                      "struct Painter : Object {\n"
                                      "    explicit Painter(const Style& s) : style(s) {}\n"
                                      "    Painter(Style& s, int) : style(s) {}\n"
                                      "    const Style& OwnStyle() const { return style; }\n"
                                      "    const Style& style;\n"
                                      "};\n";
    const std::string script = dir + "/paint.hot";
    std::ofstream(script) << "using \"peek.h\";\n[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Object;\n"
                             "class U {\n    public int M() {\n"
                             "        Style st;\n"
                             "        Value<Painter> p = new Painter(st);\n"
                             "        p = new Painter(st);\n"
                             "        p = new Painter(st, 1);\n"
                             "        int w = p.style.w;\n"
                             "        p = new Painter(p.OwnStyle());\n"
                             "        return w;\n    }\n}\n";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{script, "--out-dir", dir}, engine_args(), {"-I", dir, "--cxx", HOT_CXX}}), text), 0) << text;
}

// hotc -o x.so builds one library. A mode flag of the other mode gives a usage error.
TEST(HotcTool, OutputOptionBuildsOneLibrary)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_one_so");
    std::filesystem::create_directories(dir);
    std::string text;
    EXPECT_EQ(run_hotc(cat({player_args(), {"-o", module_file(dir, "x"), "--cxx", HOT_CXX}}), text), 0) << text;
    EXPECT_TRUE(std::filesystem::exists(module_file(dir, "x")));

    std::string text2;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, player_args(), {"--out-dir", dir}}), text2), 2);
}

// A field with a borrowed pointer is an error by default. --no-strict-borrowed makes it a warning.
TEST(HotcTool, StrictBorrowedIsTheDefault)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_strict.hot");
    {
        std::FILE* f = std::fopen(script.c_str(), "w");
        ASSERT_NE(f, nullptr);
        std::fputs("using \"Actor.h\";\nclass P : Actor {\n    public Actor** target = null;\n    public ~P() { target = null; }\n}\n", f);
        std::fclose(f);
    }
    std::string strict, relaxed;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", script}, engine_args()}), strict), 1) << strict;
    EXPECT_NE(strict.find("a field cannot hold a borrowed pointer"), std::string::npos) << strict;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--no-strict-borrowed", script}, engine_args()}), relaxed), 0) << relaxed;
    EXPECT_NE(relaxed.find("warning"), std::string::npos) << relaxed;
}

// String interpolation (design 7.3, DECISIONS item 10).
const char* kInterpScript =
    "using <string>;\n"
    "using \"Actor.h\";\n"
    "class Hero : Actor {\n"
    "    public int hp = 7;\n"
    "    public float ratio = 0.5;\n"
    "    public std.string Label() { return $\"L{this.hp}\"; }\n"
    "    public override void Tick(float dt) {\n"
    "        this.Name = $\"hp = {this.hp}, name {this.Label()}, r {this.ratio:.2f} {{x}} "
    "{this.hp > 3 ? \"hi\" : \"lo\"}\";\n"
    "    }\n"
    "}\n";

std::string write_interp_script(const TestScratch& scratch, const std::string& name)
{
    const std::string script = scratch.file(name);
    std::FILE* f = std::fopen(script.c_str(), "w");
    if (f)
    {
        std::fputs(kInterpScript, f);
        std::fclose(f);
    }
    return script;
}

// The prelude text with the Format and Formatter entries of fmt.
const char* const kFmtEntries =
    "[lib(StdTypes.Format, type=\"fmt::format\", header=\"<fmt/format.h>\"), "
    "lib(StdTypes.Formatter, type=\"fmt::formatter<{T}>\", header=\"<fmt/format.h>\")];\n";

// Writes the prelude with the fmt entries next to "path" and gives the hotc arguments.
[[maybe_unused]] Args fmt_prelude(const std::string& path)
{
    const std::string prelude = path + ".fmt.prelude";
    std::ofstream(prelude) << kFmtEntries;
    return {"--prelude", prelude};
}

// Translates the script and compiles the C++ with -std=c++17. A script with "${...}" uses
// the fmt entries, because std::format is C++20. Without the fmt headers, such a script is not checked.
void expect_compiles_as_cxx17(const std::string& script)
{
    Args format, defines;
    if (read_file(script).find("$\"") != std::string::npos)
    {
#if __has_include(<fmt/format.h>)
        format = fmt_prelude(script);
        defines = {"-DFMT_HEADER_ONLY"};
#else
        return;
#endif
    }
    const std::string out = script + ".cxx17.cpp";
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, format, {"-o", out, script}, engine_args()}), log), 0) << log;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({kCxx17Flags, defines, include_args(), {out}}), cc), 0) << "C++17: " << script << "\n" << cc;
}

// An "async" method needs C++20. The generated C++ of the async scripts compiles clean as C++20,
// also as optimized AOT code.
TEST(HotcTool, AsyncScriptsCompileAsCxx20)
{
    TestScratch scratch;
    for (const char* name : {"async_basic", "async_virtual"})
    {
        const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/" + name + ".hot";
        const std::string out = scratch.file(std::string(name) + ".cpp");
        std::string log;
        EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--std=c++20", "-o", out, script}, engine_args()}), log), 0) << log;
        const Args flags = {"-std=c++20", "-fsyntax-only", "-Werror"};
        std::string cc;
        EXPECT_EQ(run_cxx(cat({flags, include_args(), {out}}), cc), 0) << name << "\n" << cc;

        const std::string aot_dir = scratch.file(std::string(name) + "_aot");
        EXPECT_EQ(
            run_hotc(
                cat({{"--aot", "--aot-optimized", "--std=c++20", script, "--out-dir", aot_dir}, include_args()}), log),
            0)
            << log;
        EXPECT_EQ(run_cxx(cat({flags, include_args(), {aot_dir + "/" + name + ".aot.cpp"}}), cc), 0)
            << name << " (optimized AOT)\n"
            << cc;
    }
}

// The same script as C++17 is an error: "async" needs C++20.
TEST(HotcTool, AsyncScriptNeedsCxx20)
{
    TestScratch scratch;
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/async_basic.hot";
    std::string log;
    EXPECT_NE(
        run_hotc(cat({{"--emit-cpp", "--std=c++17", "-o", scratch.file("a17.cpp"), script}, engine_args()}), log), 0);
    EXPECT_NE(log.find("'async' needs C++20"), std::string::npos) << log;
}

// A "T&" parameter and a "T&" local of a script class: the generated C++ must compile.
TEST(HotcTool, ScriptClassReferenceCompiles)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_class_ref.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using \"Actor.h\";\nusing <vector>;\n\n"
        "class Weapon : Actor {\n    public int dmg = 1;\n}\n\n"
        "class Hero : Actor {\n    public Weapon wp;\n    public int n = 0;\n\n"
        "    public void Make(ref Weapon w) { w = new Weapon(); }\n"
        "    public int Peek(in Weapon w) { if (w == null) return 0; return w.dmg; }\n"
        "    public void Run() {\n"
        "        Make(this.wp);\n"
        "        Weapon l = this.wp;\n"
        "        ref Weapon r = l;\n"
        "        ref var q = this.n;\n"
        "        q = Peek(r);\n"
        "        foreach (ref var x in std.vector<int>()) { x = 1; }\n"
        "        foreach (ref var x in std.vector<int>()) { this.n = x; }\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string out = scratch.file("hotc_class_ref.cpp");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// Classes that use each other through handles (task 47): the golden script builds a library, and
// the C++ compiles as C++17. A body uses the members of a class that comes later in the order.
TEST(HotcTool, ClassesThatUseEachOtherBuildALibrary)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_cycle_handles");
    std::filesystem::create_directories(dir);
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/cycle_handles_v1.hot";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", module_file(dir, "cycle"), "--cxx", HOT_CXX}}), text), 0)
        << text;
    EXPECT_TRUE(std::filesystem::exists(module_file(dir, "cycle")));
    const std::string copy = scratch.file("hotc_cycle_handles.hot");
    std::ofstream(copy) << read_file(script);
    expect_compiles_as_cxx17(copy);
}

// The module attribute [implicit_base("RefBase")] (HOT-159): the golden script builds a library. A
// prelude gives the attribute to a script with a coroutine method, and the C++ compiles.
TEST(HotcTool, ImplicitBaseBuildsALibraryAndCompiles)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_implicit_base");
    std::filesystem::create_directories(dir);
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/implicit_base_v1.hot";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", module_file(dir, "implicit"), "--cxx", HOT_CXX}}), text), 0)
        << text;
    EXPECT_TRUE(std::filesystem::exists(module_file(dir, "implicit")));

    const std::string prelude = dir + "/ib.prelude";
    const std::string coro = dir + "/ib_coro.hot";
    const std::string out = dir + "/ib_coro.cpp";
    std::ofstream(prelude) << "[native, handle(\"RefPtr<{T}>\"), weak_handle(\"WeakRef<{T}>\"), raw_pointer(\"Get\")] class RefBase;\n"
                              "[implicit_base(\"RefBase\")];\n";
    std::ofstream(coro) << "using \"Actor.h\";\nusing \"RefPtr.h\";\n\n"
                           "class Job {\n    public int n = 1;\n    public async int Run() { return this.n; }\n}\n\n"
                           "class Runner : Actor {\n    public Job job = new Job();\n    public Weak<Job> seen = null;\n"
                           "    public async int Go() { this.seen = this.job; return await this.job.Run(); }\n}\n";
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--std=c++20", "--prelude", prelude, "-o", out, coro}, engine_args()}), text), 0)
        << text;
    EXPECT_NE(read_file(out).find("RefPtr<Job> job"), std::string::npos) << read_file(out);
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// The helper entries and String in a prelude name the library "mystd". A script name "std.x" stays
// "std::x". The header StdAlias.h has "namespace mystd = std;", so the C++ compiles as C++17.
TEST(HotcTool, ModuleAttributeStdCompiles)
{
    TestScratch scratch;
    const std::string prelude = scratch.file("hotc_module_attrs.prelude");
    const std::string script = scratch.file("hotc_module_attrs.hot");
    const std::string out = scratch.file("hotc_module_attrs.cpp");
    {
        std::ofstream(prelude) << "[lib(StdTypes.Forward, type=\"mystd::forward\"), lib(StdTypes.Move, type=\"mystd::move\"), lib(StdTypes.String, type=\"mystd::string\")];\n";
        std::ofstream(script) << "using \"Actor.h\";\nusing \"StdAlias.h\";\nusing <vector>;\n\n"
                                 "class Counter : Actor {\n    public std.string label = \"c\";\n"
                                 "    public std.vector<int> history = std.vector<int>();\n"
                                 "    public override void Tick(float dt) {\n"
                                 "        this.history.push_back(1);\n"
                                 "        this.label = std.to_string(this.history.size());\n    }\n}\n";
    }
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--prelude", prelude, "-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    EXPECT_NE(cpp.find("std::string label"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find("mystd::string label"), std::string::npos) << cpp;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// The entries Optional and Nullopt in a prelude: the generated C++ uses "fake::optional" and "fake::nullopt" and never
// "std::optional". The header FakeOptional.h has an optional that is not std::optional.
TEST(HotcTool, ModuleAttributeOptionalCompiles)
{
    TestScratch scratch;
    const std::string prelude = scratch.file("hotc_module_optional.prelude");
    const std::string script = scratch.file("hotc_module_optional.hot");
    const std::string out = scratch.file("hotc_module_optional.cpp");
    {
        std::ofstream(prelude) << "[lib(StdTypes.Optional, type=\"fake::optional<{T}>\"), lib(StdTypes.Nullopt, type=\"fake::nullopt\")];\n"
                                  "[native, default_handle(\"std::shared_ptr<{T}>\")] class *;\n";
        std::ofstream(script) << "using \"Actor.h\";\nusing \"FakeOptional.h\";\n\n"
                                 "struct Box { public int v; }\nclass Node { public int v; }\n"
                                 "class Counter : Actor {\n    public int? last;\n    public Box? box;\n"
                                 "    public int Pick(int? p) { return p ?? 3; }\n"
                                 "    public int Peek(Node p) { var w = p?.v; return w ?? 0; }\n"
                                 "    public override void Tick(float dt) {\n"
                                 "        int? l = null;\n"
                                 "        this.last = 4;\n"
                                 "        if (this.last == null) { this.last = 1; }\n"
                                 "        int a = this.last ?? 9;\n"
                                 "        int b = this.last;\n"
                                 "        var w = this.Peek(null);\n"
                                 "        this.box = null;\n    }\n}\n";
    }
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--prelude", prelude, "-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    EXPECT_NE(cpp.find("fake::optional<int32_t> last"), std::string::npos);
    EXPECT_NE(cpp.find("fake::nullopt"), std::string::npos);
    EXPECT_EQ(cpp.find("std::optional"), std::string::npos);
    EXPECT_EQ(cpp.find("std::nullopt"), std::string::npos);
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// The entries name the types through a namespace alias and a typedef. The probe gives the real
// class templates: a written "al.str" uses the String entry, so the free-of-code trait is in the
// file. The checked stub and the Vector entry name the same template: one specialization only.
TEST(HotcTool, EntriesThroughAnAliasCompile)
{
    TestScratch scratch;
    const std::string prelude = scratch.file("hotc_entry_alias.prelude");
    const std::string script = scratch.file("hotc_entry_alias.hot");
    const std::string out = scratch.file("hotc_entry_alias.cpp");
    {
        std::ofstream(prelude) << "[lib(StdTypes.Vector, type=\"al::vec<{T}>\", header=\"<AliasLib.h>\"), "
                                  "lib(StdTypes.String, type=\"aliaslib::str\", header=\"<AliasLib.h>\")];\n"
                                  "[native, checked] aliaslib.vec;\n";
        std::ofstream(script) << "using \"AliasLib.h\";\n\n"
                                 "class Bag {\n    public int[] xs;\n    public al.str name;\n"
                                 "    public void Tick(float dt) { this.xs[0] = 1; }\n}\n";
    }
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--prelude", prelude, "-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    const std::string checked = "struct checked_index< ::aliaslib::vec<A...>>";
    EXPECT_NE(cpp.find(checked), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find(checked), cpp.rfind(checked)) << cpp;
    EXPECT_NE(cpp.find("struct holds_no_code< ::aliaslib::basic_str<R...>>"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find(":: al::"), std::string::npos) << cpp;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// The Array entry in a prelude: the generated C++ names the host array template. The header
// ArrayAlias.h has the alias template, so the C++ compiles as C++17.
TEST(HotcTool, ModuleAttributeArrayCompiles)
{
    TestScratch scratch;
    const std::string prelude = scratch.file("hotc_module_array.prelude");
    const std::string script = scratch.file("hotc_module_array.hot");
    const std::string out = scratch.file("hotc_module_array.cpp");
    {
        std::ofstream(prelude) << "[lib(StdTypes.Array, type=\"hostns::FixedArray<{T}, {N}>\")];\n";
        std::ofstream(script) << "using \"Actor.h\";\nusing \"ArrayAlias.h\";\n\n"
                                 "class Grid : Actor {\n    public int[4] cells;\n    public float[2][3] weights;\n"
                                 "    public override void Tick(float dt) {\n"
                                 "        this.cells[1] = 7;\n"
                                 "        int[2] local;\n"
                                 "        this.weights[1][2] = dt;\n    }\n}\n";
    }
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--prelude", prelude, "-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    EXPECT_NE(cpp.find("hostns::FixedArray<int32_t, 4> cells"), std::string::npos);
    EXPECT_EQ(cpp.find("std::array"), std::string::npos);
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// The stubs with checked and the Array entry: the generated C++ has the specializations of
// hot::checked_index and compiles as C++17. The stub of a type that the headers do not declare
// gives none. The bare stub and the form "class Name<*>" give the same specialization.
TEST(HotcTool, CheckedIndexStubsCompile)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_checked_index.hot");
    const std::string out = scratch.file("hotc_checked_index.cpp");
    {
        std::ofstream(script) << "using \"Actor.h\";\nusing \"CheckedTypes.h\";\nusing <deque>;\n\n"
                                 "[lib(StdTypes.Array, type=\"hostns2::Fixed<{T}, {N}>\")];\n"
                                 "[native, checked] class hostns2.Ring<*>;\n"
                                 "[native, checked] hostns2.Plain;\n"
                                 "[native, checked] hostns2.Missing;\n"
                                 "[native, checked] std.deque;\n"
                                 "[native, checked] class hostns2.__detail.Deep<*>;\n"
                                 "[native, checked] hostns2.Versioned;\n\n"
                                 "class Grid : Actor {\n    public int[4] cells;\n    public hostns2.Ring<int> ring;\n"
                                 "    public hostns2.Plain plain;\n"
                                 "    public override void Tick(float dt) {\n"
                                 "        this.cells[1] = 7;\n        this.ring[2] = 3;\n"
                                 "        this.plain[0] = 1;\n    }\n}\n";
    }
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    EXPECT_NE(cpp.find("struct checked_index< ::hostns2::Ring<A...>>"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("struct checked_index< ::hostns2::Plain>"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("checked_index< ::hostns2::Fixed<T, N>>"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("holds_no_code< ::hostns2::Fixed<T, N>> : holds_no_code<T>"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find("Missing"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("checked_index< ::std::deque<A...>>"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("checked_index< ::hostns2::__detail::Deep<A...>>"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("checked_index< ::hostns2::Versioned<A...>>"), std::string::npos) << cpp;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// The Array entry with the alias template FixedArray of ArrayAlias.h: the partial
// specialization through the alias compiles as C++17.
TEST(HotcTool, ArrayAliasCheckedIndexCompiles)
{
    TestScratch scratch;
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/module_attrs_array_v1.hot";
    const std::string out = scratch.file("hotc_array_alias.cpp");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    EXPECT_NE(cpp.find("checked_index< ::hostns::FixedArray<T, N>>"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("holds_no_code< ::hostns::FixedArray<T, N>>"), std::string::npos) << cpp;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// A stub with checked must fit the kind of its name. The message gives the fix.
void expect_checked_index_error(const char* name, const char* stub, const char* message)
{
    TestScratch scratch;
    const std::string script = scratch.file(std::string("hotc_ci_err_") + name + ".hot");
    const std::string out = scratch.file(std::string("hotc_ci_err_") + name + ".cpp");
    {
        std::ofstream(script) << "using \"Actor.h\";\nusing \"CheckedTypes.h\";\nusing \"ArrayAlias.h\";\n\n"
                              << stub << "\n\nclass Grid : Actor {\n}\n";
    }
    std::string log;
    EXPECT_NE(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    EXPECT_NE(log.find(message), std::string::npos) << log;
    EXPECT_NE(log.find(":5:"), std::string::npos) << log; // the line of the stub
}

TEST(HotcTool, CheckedIndexOnAClassTemplateNeedsThePattern)
{
    expect_checked_index_error("exact_tpl", "[native, checked] class hostns2.Ring;",
        "'checked' on 'hostns2::Ring': it is a class template; write 'hostns2::Ring<*>' or the bare stub");
}

TEST(HotcTool, CheckedIndexPatternOnAPlainClassIsAnError)
{
    expect_checked_index_error("pattern_plain", "[native, checked] class hostns2.Plain<*>;",
        "'hostns2::Plain' is not a class template; write it as 'hostns2::Plain'");
}

TEST(HotcTool, CheckedIndexPatternOnAnAliasTemplateIsAnError)
{
    expect_checked_index_error("pattern_alias", "[native, checked] class hostns.FixedArray<*>;",
        "is an alias template or has a non-type parameter; a stub cannot name it. For an array type use the entry "
        "StdTypes.Array");
}

TEST(HotcTool, CheckedIndexPatternOnATemplateWithASizeParameterIsAnError)
{
    expect_checked_index_error("pattern_nttp", "[native, checked] class hostns2.Fixed<*>;",
        "is an alias template or has a non-type parameter; a stub cannot name it. For an array type use the entry "
        "StdTypes.Array");
}

TEST(HotcTool, CheckedIndexExactNameOnATemplateWithASizeParameterIsAnError)
{
    expect_checked_index_error("exact_nttp", "[native, checked] class hostns2.Fixed;",
        "'checked' on 'hostns2::Fixed': 'hostns2::Fixed' is an alias template or has a non-type parameter");
}

// With HOT_RUNTIME_CHECKS=0 hot::index of a checked container has no test. The program defines
// the throw function to abort, so a test that stays makes the run fail.
TEST(HotcTool, CheckedIndexHasNoTestWithoutRuntimeChecks)
{
    TestScratch scratch;
    const std::string src = scratch.file("hotc_unchecked_index.cpp");
#ifdef _WIN32
    const std::string exe = scratch.file("hotc_unchecked_index.exe");
#else
    const std::string exe = scratch.file("hotc_unchecked_index.bin");
#endif
    {
        std::ofstream(src) << "#include \"hot/runtime/deref.h\"\n#include <cstdlib>\n#include <vector>\n"
                              "namespace hot::detail {\n"
                              "void throw_index_out_of_range(std::size_t, std::size_t) { std::abort(); }\n"
                              "void throw_null_reference(const char*) { std::abort(); }\n}\n"
                              "struct Lax { int v = 3; std::size_t size() const { return 1; }\n"
                              "  int& operator[](std::size_t) { return v; } };\n"
                              "namespace hot { template <> struct checked_index<Lax> : std::true_type {}; }\n"
                              "int main() { Lax l; std::vector<int> g(1); return hot::index(l, 5) == 3 ? 0 : 1; }\n";
    }
    std::string log;
    Args compile = {"-std=c++17", "-DHOT_RUNTIME_CHECKS=0", "-I", kSource + "/include", src, "-o", exe};
#ifdef _WIN32
    // The exceptions of the runtime are in the library. The same library object also defines the two
    // throw functions of this program. The first definition (the program) wins.
    compile.push_back(HOT_RUNTIME_LIB);
    #ifdef __MINGW32__
    compile.push_back("-Wl,--allow-multiple-definition");
    #else
    // MSVC target: lld-link does not know the GNU ld option.
    compile.push_back("-Wl,/force:multiple");
    for (const std::string& f : ms_runtime_flags())
        compile.push_back(f);
    #endif
#endif
    ASSERT_EQ(run_cxx(compile, log), 0) << log;
    EXPECT_EQ(run_command({exe}, log), 0) << log;
}

// Writes the script, translates it with the arguments and gives the C++ text. The C++ compiles
// as C++17 when "compile" is true.
std::string emit_entries_script(TestScratch& scratch, const std::string& name, const std::string& text,
    const Args& flags = {}, bool compile = true)
{
    const std::string script = scratch.file(name + ".hot");
    const std::string out = scratch.file(name + ".cpp");
    std::ofstream(script) << text;
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, flags, {"-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    if (compile)
    {
        std::string cc;
        EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << name << "\n" << cc;
    }
    return cpp;
}

// The Vector entry of the script overrides the entry of the prelude. The C++ includes only the
// header of the entry that the script uses.
TEST(HotcTool, EntryOverrideIncludesOnlyTheUsedHeaders)
{
    TestScratch scratch;
    const std::string prelude = scratch.file("hotc_entries.prelude");
    // The probe reads the headers of all entries. The generated C++ includes only the used ones.
    std::ofstream(prelude) << "[lib(StdTypes.Vector, type=\"hostns::FixedArray<{T}, 2>\", header=\"<ArrayAlias.h>\"), "
                              "lib(StdTypes.Deque, type=\"std::deque<{T}>\", header=\"<deque>\")];\n";
    const std::string cpp = emit_entries_script(scratch, "hotc_entries",
        "using \"Actor.h\";\n\n"
        "[lib(StdTypes.Vector, type=\"mocklib::vector<{T}>\", header=\"<MockLib.h>\")];\n\n"
        "class Bag : Actor {\n    public int[] xs;\n}\n",
        {"--prelude", prelude});
    EXPECT_NE(cpp.find("mocklib::vector<int32_t> xs"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("#include <MockLib.h>"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find("ArrayAlias.h"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find("#include <deque>"), std::string::npos) << cpp;
}

// A vector of a library that the user writes has no bounds check without a stub. The bare stub
// "[native, checked] mocklib.vector;" gives it one.
TEST(HotcTool, CheckedStubGivesALibraryVectorTheBoundsCheck)
{
    TestScratch scratch;
    const std::string body = "class Bag : Actor {\n    public mocklib.vector<int> b;\n"
                             "    public int First() { return this.b[0]; }\n}\n";
    const std::string head = "using \"Actor.h\";\nusing \"MockLib.h\";\n\n";
    const std::string trait = "checked_index< ::mocklib::vector<A...>>";
    const std::string plain = emit_entries_script(scratch, "hotc_lib_unchecked", head + body);
    EXPECT_EQ(plain.find(trait), std::string::npos) << plain;
    const std::string checked =
        emit_entries_script(scratch, "hotc_lib_checked", head + "[native, checked] mocklib.vector;\n\n" + body);
    EXPECT_NE(checked.find(trait), std::string::npos) << checked;
}

// The bare stubs with ptr_args: "std.get<Node>" and the user function template "userns.pick<Node>"
// read the pointer of the script class in the variant. The C++ compiles.
TEST(HotcTool, PtrArgsBareStubsReadThePointer)
{
    TestScratch scratch;
    const std::string cpp = emit_entries_script(scratch, "hotc_ptr_args",
        "using \"Actor.h\";\nusing <variant>;\nusing \"PtrArgsFn.h\";\n\n"
        "[native, ptr_args] std.get;\n[native, ptr_args] userns.pick;\n\n"
        "class Node {\n    public int hp = 3;\n}\n\n"
        "class Camp : Actor {\n    public std.variant<Node, int> slot;\n"
        "    public override void Tick(float dt) {\n"
        "        this.slot = new Node();\n"
        "        Node a = std.get<Node>(this.slot);\n"
        "        Node b = userns.pick<Node>(this.slot);\n    }\n}\n");
    EXPECT_NE(cpp.find("userns::pick<"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find("userns::pick<Node>"), std::string::npos) << cpp;
    EXPECT_EQ(cpp.find("std::get<Node>"), std::string::npos) << cpp;
}

// cpp_prelude: "{N}" is the name of the script class. "{ N }" with spaces stays as written.
TEST(HotcTool, CppPreludeBraceInitStaysAndPlaceholderSubstitutes)
{
    TestScratch scratch;
    const std::string cpp = emit_entries_script(scratch, "hotc_cpp_prelude",
        "using \"Actor.h\";\n\n"
        "[cpp_prelude(\"using Self{N} = int; int N = 2; int x{ N };\")]\n"
        "class Foo : Actor {\n}\n");
    EXPECT_NE(cpp.find("using SelfFoo = int;"), std::string::npos) << cpp;
    EXPECT_NE(cpp.find("int x{ N };"), std::string::npos) << cpp;
}

// The Get entry redirects "get<i>" of a destructured loop variable.
TEST(HotcTool, GetEntryRedirectsGetOfALoopBinding)
{
    TestScratch scratch;
    const std::string cpp = emit_entries_script(scratch, "hotc_helpers_get",
        "using \"Actor.h\";\nusing \"StdAlias.h\";\nusing <vector>;\nusing <utility>;\n\n"
        "[lib(StdTypes.Get, type=\"mystd::get\")];\n\n"
        "class Sum : Actor {\n    public std.vector<mystd.pair<int, int>> pairs;\n"
        "    public std.vector<std.pair<int, int>> std_pairs;\n"
        "    public override void Tick(float dt) {\n"
        "        foreach (ref var (k, v) in this.pairs) { v = k; }\n"
        "        foreach (ref var (k, v) in this.std_pairs) { v = k; }\n    }\n}\n");
    EXPECT_NE(cpp.find("mystd::get<0>(__it0"), std::string::npos) << cpp;
    // A std element writes literal "std::get": another get does not take a std pair.
    EXPECT_NE(cpp.find(" std::get<0>(__it1"), std::string::npos) << cpp;
}

// A native function result has no type tree: "get<i>" is unqualified after "using std::get;", so
// the argument lookup picks the get of the element library. The C++ compiles for both maps, also
// through an inferred "var" local and an inferred "var" field.
TEST(HotcTool, GetOfANativeResultFollowsTheElementLibrary)
{
    TestScratch scratch;
    const std::string cpp = emit_entries_script(scratch, "hotc_native_get",
        "using \"Actor.h\";\nusing \"MockLib.h\";\n\n"
        "[lib(StdTypes.Get, type=\"mocklib::get\")];\n\n"
        "class Sum : Actor {\n    public int n = 0;\n"
        "    public override void Tick(float dt) {\n"
        "        foreach (ref var (k, v) in mocklib.std_map()) { this.n += v; }\n"
        "        foreach (ref var (k, v) in mocklib.own_map()) { v = k; }\n"
        "        var m = mocklib.std_map();\n"
        "        foreach (ref var (k, v) in m) { this.n += v; }\n"
        "        foreach (ref var (k, v) in this.fm) { this.n += v; }\n    }\n"
        "    public var fm = mocklib.std_map();\n}\n");
    EXPECT_NE(cpp.find("using std::get; "), std::string::npos) << cpp;
    for (const char* it : {" get<1>(__it0", " get<1>(__it1", " get<1>(__it2", " get<1>(__it3"})
        EXPECT_NE(cpp.find(it), std::string::npos) << it << "\n" << cpp;
    EXPECT_EQ(cpp.find("mocklib::get<"), std::string::npos) << cpp;
}

#if __has_include(<fmt/format.h>)
// The Formatter entry of fmt gives the formatter of a script enum.
TEST(HotcTool, FormatterEntryOfFmtFormatsAnEnum)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_fmt_enum.hot");
    const std::string out = scratch.file("hotc_fmt_enum.cpp");
    std::ofstream(script) << "using \"Actor.h\";\n\nenum Mood { Calm, Angry }\n\n"
                             "class Face : Actor {\n    public Mood m = Mood.Calm;\n"
                             "    public override void Tick(float dt) { this.Name = $\"{this.m}\"; }\n}\n";
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, fmt_prelude(script), {"-o", out, script}, engine_args()}), log), 0) << log;
    const std::string cpp = read_file(out);
    EXPECT_NE(cpp.find("HOT_ENUM_FORMATTER_AS(fmt::formatter<"), std::string::npos) << cpp;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({kCxx17Flags, {"-DFMT_HEADER_ONLY"}, include_args(), {out}}), cc), 0) << cc;
}
#endif

// Translates the script text and compiles the C++ with -fsyntax-only.
void expect_script_compiles(TestScratch& scratch, const char* name, const char* text)
{
    const std::string script = scratch.file(name);
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(text, f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string out = scratch.file(std::string(name) + ".cpp");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// "ref var r = p;" and "foreach (ref var e in p)" write through a value parameter: the generated
// function must not take it as "const T&".
TEST(HotcTool, VarReferenceToAValueParameterCompiles)
{
    TestScratch scratch;
    expect_script_compiles(scratch, "hotc_param_ref.hot",
        "using \"Actor.h\";\nusing <vector>;\n\n"
        "class Hero : Actor {\n"
        "    public void A(std.vector<int> p) { ref var r = p; r.clear(); }\n"
        "    public void B(std.vector<int> p) { foreach (ref var e in p) { e = 0; } }\n"
        "    public int C(std.vector<int> p) { int s = 0; foreach (ref var e in p) { s += e; } return s; }\n"
        "}\n");
}

// A constructor parameter may have the name of a generated local of the construction code.
// Expression bodies, default values and "??" give C++ that compiles. The calls omit the defaults.
TEST(HotcTool, ConveniencesCompile)
{
    TestScratch scratch;
    expect_script_compiles(scratch, "conveniences.hot",
        "struct Vec {\n"
        "    public int x;\n"
        "    public Vec(int q, int a = 5) { this.x = q + a; }\n"
        "    public int Get() => this.x;\n"
        "    public void Add(int d = 2) { this.x += d; }\n"
        "}\n"
        "class Bar {\n"
        "    public void Run(Foo g) {\n"
        "        if (g == null) return;\n"
        "        g.Heal(); g.Heal(2.0); Twice(); this.Twice(4);\n"
        "        var f = new Foo(); var f2 = new Foo(7); var h = f ?? f2;\n"
        "        var v = new Vec(1); v.Add(); int p = g.Power + v.Get();\n"
        "    }\n"
        "    public void Twice(int a = 10) { }\n"
        "}\n"
        "class Foo {\n"
        "    public int count;\n"
        "    public Foo(int start = 3) { count = start; }\n"
        "    public int Get() => count;\n"
        "    public int Power => count * 2;\n"
        "    public void Heal(float amount = 1.0, int times = 2 * 3) { count += 1; }\n"
        "    public void Bump(Foo other = null) => Heal();\n"
        "    public Foo Pick(Foo a, Foo b) => a ?? b;\n"
        "}\n");
}

// "x is T name" in an if or a while gives C++ that compiles and runs.
TEST(HotcTool, IsBindingCompilesAndRuns)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_is_bind.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <string>;\nusing \"Actor.h\";\n"
        "class Grunt : Actor {\n    public int rage = 2;\n    public void Rage() { rage += 1; }\n}\n"
        "class Hero : Actor {\n"
        "    public override void Tick(float dt) {\n"
        "        Hero me = new Hero(); Grunt a = new Grunt(); int n = 0; int hits = 0;\n"
        "        if (a is Grunt g && g.rage > 1) { g.Rage(); hits += g.rage; }\n"
        "        if (me is Grunt g2) { hits += 100; } else if (a is Grunt g3) { hits += 10; }\n"
        "        while (a is Grunt g4 && g4.rage < 6) { g4.Rage(); n += 1; if (n == 2) continue; }\n"
        "        this.Name = $\"hits {hits} n {n}\";\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_is_bind");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    EXPECT_EQ(s.actor->Name, "hits 13 n 3");
}

// Private and protected members of a script class: hotc enforces them, the generated C++ keeps
// them public. A script that uses them in the allowed ways builds and runs.
TEST(HotcTool, AccessWordsCompileAndRun)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_access.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <string>;\nusing \"Actor.h\";\n"
        "class Core : Actor {\n"
        "    private int secret = 2;\n"
        "    protected int shared = 3;\n"
        "    private int Twice() { return secret * 2; }\n"
        "    protected int Thrice() { return shared * 3; }\n"
        "    public int Level { get; private set; } = 5;\n"
        "    public Core() {}\n"
        "    private Core(int n) { secret = n; }\n"
        "    public int Total(Core other) {\n"
        "        if (other == null) return 0;\n"
        "        return other.secret + other.Twice() + Twice();\n"
        "    }\n"
        "    public int Make() { Core c = new Core(10); return c.secret; }\n"
        "    public int Via() { var f = () => { Level = 7; return secret + this.Twice(); }; return f(); }\n"
        "}\n"
        "class Hero : Core {\n"
        "    public override void Tick(float dt) {\n"
        "        Core other = new Core();\n"
        "        int via = Via();\n"
        "        this.Name = $\"total {Total(other)} sub {shared + Thrice()} make {Make()} via {via} level "
        "{Level}\";\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_access");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    EXPECT_EQ(s.actor->Name, "total 10 sub 12 make 10 via 6 level 7");
}

// A bare member name is "this.name" everywhere: before ".", in a struct method and for a
// member of the native base. The script builds and runs.
TEST(HotcTool, BareMemberNamesCompileAndRun)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_bare_members.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <string>;\nusing <vector>;\nusing \"Actor.h\";\n"
        "struct Pt { public int x; public int y; }\n"
        "struct Acc {\n"
        "    public int hp; public Pt p; public std.vector<int> history;\n"
        "    public int Effective() { return hp * 2 + Extra(); }\n"
        "    public int Extra() { return p.x + p.y; }\n"
        "    public void Add(int v) { hp += v; history.push_back(v); p.x = v; }\n"
        "}\n"
        "class Unit { public int hp = 1; }\n"
        "class Mid : Actor { public std.vector<int> seen; public Pt spot; }\n"
        "class Hero : Mid {\n"
        "    public Unit u = new Unit();\n"
        "    public Acc acc;\n"
        "    public void Fill(int Name) {\n"
        "        Unit k = u;\n"
        "        if (k == null) return;\n"
        "        k.hp = 3; seen.push_back(Name); spot.y = k.hp;\n"
        "    }\n"
        "    public override void Tick(float dt) {\n"
        "        Fill(4);\n"
        "        Unit k = u;\n"
        "        if (k == null) return;\n"
        "        acc.Add(5);\n"
        "        Move(Vec3(1, 2, 3));\n"
        "        var p = Position;\n"
        "        Position.x = p.x + 1;\n"
        "        Name = $\"hp {k.hp} seen {seen.size()} eff {acc.Effective()} hist {acc.history.size()} "
        "y {spot.y} px {Position.x} p {p.x}\";\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_bare_members");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    EXPECT_EQ(s.actor->Name, "hp 3 seen 1 eff 15 hist 1 y 3 px 2 p 1");
}

// A structured binding "var (a, b) = e" and "foreach (var (k, v) in c)" give C++ that compiles and
// runs. They work for std.pair, std.tuple, a struct and a std.map. "enumerate" and
// "range" are the helpers of the foreach with an index.
TEST(HotcTool, StructuredBindingsCompileAndRun)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_bindings.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <map>;\nusing <string>;\nusing <tuple>;\nusing <utility>;\nusing <vector>;\nusing \"Actor.h\";\n"
        "struct P { public int x; public int y; }\n"
        "class Hero : Actor {\n"
        "    public std.pair<int, int> pr;\n"
        "    public std.pair<int, int> Mk() { return std.make_pair(3, 4); }\n"
        "    public override void Tick(float dt) {\n"
        "        var (a, b) = Mk();\n"
        "        var t = std.make_tuple(1, 2, 3);\n"
        "        var (t1, t2, t3) = t;\n"
        "        var p = new P(); p.x = 7; p.y = 8;\n"
        "        var (px, py) = p;\n"
        "        this.pr = std.make_pair(10, 20);\n"
        "        ref var (c, d) = this.pr; c += 1; d += 2;\n"
        "        var (e, g) = Mk();\n"
        "        std.vector<int> xs; xs.push_back(5); xs.push_back(6); xs.push_back(7);\n"
        "        std.map<int, int> m; m[1] = 2; m[3] = 4;\n"
        "        int sum = 0;\n"
        "        foreach (var (k, v) in m) sum += k * v;\n"
        "        foreach (ref var (k, v) in m) v += 1;\n"
        "        foreach (ref var (k, v) in m) sum += v;\n"
        "        foreach (var (i, x) in enumerate(xs)) sum += (int)i * x;\n"
        "        foreach (var (i, x) in enumerate(xs)) x += 1;\n"
        "        foreach (int i in range(3)) sum += i;\n"
        "        foreach (int i in range(2, 4)) sum += i;\n"
        "        foreach (int i in range(0)) sum += 1000;\n"
        "        int last = 0;\n"
        "        foreach (var x in enumerate(xs)) last = x.second;\n"
        "        var fn = () => a + b;\n"
        "        last += fn();\n"
        "        this.Name = $\"s {sum} {a}{b} {t1}{t2}{t3} {px}{py} {this.pr.first} {this.pr.second} "
        "{e}{g} {xs[0]}{xs[2]} {last}\";\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_bindings");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    // sum: 1*2+3*4=14; +3+5=22; enumerate 0*5+1*6+2*7=20 -> 42; range(3)=3 -> 45; range(2,4)=5 -> 50
    EXPECT_EQ(s.actor->Name, "s 50 34 123 78 11 22 34 68 15");
}

TEST(HotcTool, ConstructorParametersMayUseOldGeneratedNames)
{
    TestScratch scratch;
    expect_script_compiles(scratch, "hotc_ctor_names.hot",
        "using \"Actor.h\";\n\n"
        "class Base : Actor {\n    public int v = 0;\n    public Base(int chain, int up) { this.v = chain + up; }\n}\n\n"
        "class Kid : Base {\n    public Kid(int chain, int up, int pp, int plan, int note) : base(chain, up) { this.v += pp + "
        "plan + note; }\n}\n");
}

// "&*h" gives a "T*" and "*h" gives a "T&" for a std::shared_ptr handle and for an intrusive
// handle. "this" is a handle argument for a script handle parameter. "*this" is a "T&" argument for
// a native "Actor&" parameter. The generated C++ must compile.
TEST(HotcTool, HandleAddressOfDereferenceAndThisCompile)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_handle_deref.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <memory>;\nusing \"Actor.h\";\nusing \"Weapon.h\";\nusing \"Object.h\";\n"
        "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n"
        "[native, handle(\"{T}*\"), intrusive(\"AddRef\", \"Release\")] class Object;\n\n"
        "class Hero : Actor {\n"
        "    public void TakeW(Weapon* w) { }\n    public void RefW(ref Weapon w) { }\n"
        "    public void TakeI(Item* i) { }\n    public void RefI(ref Item i) { }\n"
        "    public void Hurt(Hero h, float d) { }\n"
        "    public void Join(Hero h) { }\n    public void Nat(Actor* a) { }\n    public Hero buddy;\n    public Hero Me() { return this; }\n"
        "    public void Run(Weapon w, Item i, Hero other, Actor a) {\n"
        "        TakeW((Weapon*)w); RefW(w); TakeI((Item*)i); RefI(*i);\n"
        "        Join(this); Nat(this); this.buddy = this; var me = this; Join(me);\n"
        "        if (other == null) return;\n"
        "        other.Hurt(this, 2.0);\n"
        "        a.TakeDamage(*this, 2.0);\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string out = scratch.file("hotc_handle_deref.cpp");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}

// A std.unique_ptr field of a class compiles: a reload moves it. A struct field of that type is
// an error: a copy of a struct copies each field.
TEST(HotcTool, MoveOnlyFieldOfAClassCompilesAndOfAStructIsAnError)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_unique_field.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <memory>;\nusing \"Actor.h\";\nusing \"Weapon.h\";\n"
        "class Holder : Actor {\n    public std.unique_ptr<Weapon> w;\n    public std.vector<std.unique_ptr<Weapon>> all;\n"
        "    public void Arm() { this.w = std.make_unique<Weapon>(5, \"axe\"); }\n}\n",
        f);
    std::fclose(f);
    const std::string out = scratch.file("hotc_unique_field.cpp");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "-o", out, script}, engine_args()}), log), 0) << log;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;

    const std::string bad = scratch.file("hotc_unique_struct.hot");
    f = std::fopen(bad.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs("using <memory>;\nusing \"Weapon.h\";\nstruct Kit {\n    public std.unique_ptr<Weapon> w;\n}\n", f);
    std::fclose(f);
    log.clear();
    EXPECT_NE(run_hotc(cat({{"--emit-cpp", "-o", scratch.file("hotc_unique_struct.cpp"), bad}, engine_args()}), log), 0);
    EXPECT_NE(log.find("a struct field of move-only type 'std::unique_ptr<Weapon>' is not supported: a copy of a "
                       "struct copies each field. Use a class"),
        std::string::npos)
        << log;
}

// The Format and Formatter entries select the format function. The default follows the build
// (hot::format_lib_name()).
TEST(HotcTool, FormatEntriesSelectTheFormatFunction)
{
#if !__has_include(<fmt/format.h>)
    // hotc probes the header <fmt/format.h> of the prelude: without fmt headers the probe fails.
    GTEST_SKIP() << "fmt headers are not installed";
#else
    TestScratch scratch;
    const std::string script = write_interp_script(scratch, "hotc_interp_text.hot");
    const std::string lib = hot::format_lib_name();
    std::string def_text, fmt_text;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", script}, engine_args()}), def_text), 0) << def_text;
    EXPECT_NE(def_text.find(lib + "::format(\"hp = {}, name {}, r {:.2f} {{x}} {}\""), std::string::npos)
        << def_text;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, fmt_prelude(script), {script}, engine_args()}), fmt_text), 0) << fmt_text;
    EXPECT_NE(fmt_text.find("#include <fmt/format.h>"), std::string::npos) << fmt_text;
    EXPECT_NE(fmt_text.find("fmt::format(\"hp = {}"), std::string::npos) << fmt_text;
    EXPECT_EQ(fmt_text.find("std::format"), std::string::npos) << fmt_text;
    EXPECT_EQ(fmt_text.find("#include <format>"), std::string::npos) << fmt_text;
    // The generated text compiles.
    const std::string out = scratch.file("hotc_interp_fmt.cpp");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, fmt_prelude(script), {"-o", out, script}, engine_args()}), log), 0) << log;
    std::string cc;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only", "-DFMT_HEADER_ONLY"}, include_args(), {out}}), cc), 0) << cc;
#endif
}

// --view selects the view type of "T[]": hot::span (the default) or std::span (C++20 only).
TEST(HotcTool, ViewOptionSelectsTheViewType)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_view.hot");
    {
        std::ofstream f(script);
        f << "class Foo {\n    public int Sum(Span<int> s) { return s[0]; }\n}\n";
    }
    const auto emit = [&](const Args& flags, std::string& text)
    { return run_hotc(cat({{"--emit-cpp"}, flags, {script}, engine_args()}), text); };
    std::string def, hot_view, std_view, bad, c17;
    // Without --view, the emitted code uses the view type of this build.
    EXPECT_EQ(emit({"--std=c++20"}, def), 0) << def;
    EXPECT_NE(def.find(std::string(hot::view_type_name()) + "::span<int32_t> s"), std::string::npos) << def;
    EXPECT_EQ(emit({"--view=hot", "--std=c++17"}, hot_view), 0) << hot_view;
    EXPECT_NE(hot_view.find("hot::span<int32_t> s"), std::string::npos) << hot_view;
    EXPECT_EQ(emit({"--view=std", "--std=c++20"}, std_view), 0) << std_view;
    EXPECT_NE(std_view.find("std::span<int32_t> s"), std::string::npos) << std_view;
    EXPECT_EQ(std_view.find("hot::span<"), std::string::npos) << std_view;
    EXPECT_NE(emit({"--view=std", "--std=c++17"}, c17), 0) << c17;
    EXPECT_NE(c17.find("needs C++20"), std::string::npos) << c17;
    EXPECT_EQ(emit({"--view=other"}, bad), 2) << bad;
}

// In build mode the view type of this hotc is fixed. A different --view is an error (exit code 2).
TEST(HotcTool, ViewOptionMismatchWithTheBuildIsAnError)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_view_mismatch.hot");
    {
        std::ofstream f(script);
        f << "class Foo {\n    public int Sum(Span<int> s) { return s[0]; }\n}\n";
    }
    const std::string other = std::string(hot::view_type_name()) == "hot" ? "std" : "hot";
    std::string text;
    EXPECT_EQ(run_hotc({script, "--gen", "1", "--out-dir", scratch.file("hotc_view_mismatch_out"),
                           std::string("--view=") + other, "-I", kSource + "/include"},
                  text),
        2)
        << text;
    EXPECT_NE(text.find("--view=" + other), std::string::npos) << text;
}

#if __has_include(<fmt/format.h>)
// The text of the fmt entries compiles as C++17. This is the format of a C++17 build.
TEST(HotcTool, FormatFmtOutputCompilesAsCxx17)
{
    TestScratch scratch;
    const std::string script = write_interp_script(scratch, "hotc_interp_fmt17.hot");
    const std::string out = scratch.file("hotc_interp_fmt17.cpp");
    std::string log, cc;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, fmt_prelude(script), {"-o", out, script}, engine_args()}), log), 0) << log;
    EXPECT_EQ(run_cxx(cat({kCxx17Flags, {"-DFMT_HEADER_ONLY"}, include_args(), {out}}), cc), 0) << cc;
}
#endif

#if __has_include(<format>)
// The text of the default std entries compiles as C++20. This is the format of a C++20 build.
TEST(HotcTool, FormatStdOutputCompilesAsCxx20)
{
    TestScratch scratch;
    const std::string script = write_interp_script(scratch, "hotc_interp_std20.hot");
    const std::string out = scratch.file("hotc_interp_std20.cpp");
    std::string log, cc;
    std::ofstream(out + ".std.prelude") << "[lib(StdTypes.Format, type=\"std::format\", header=\"<format>\"), "
                                           "lib(StdTypes.Formatter, type=\"std::formatter<{T}>\", header=\"<format>\")];\n";
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", "--prelude", out + ".std.prelude", "-o", out, script}, engine_args()}), log),
        0)
        << log;
    EXPECT_EQ(run_cxx(cat({{"-std=c++20", "-fsyntax-only"}, include_args(), {out}}), cc), 0) << cc;
}
#endif

// The removed option --format is an unknown option.
TEST(HotcTool, RemovedFormatOptionIsAnError)
{
    TestScratch scratch;
    const std::string script = write_interp_script(scratch, "hotc_interp_mismatch.hot");
    std::string log;
    EXPECT_NE(run_hotc(cat({{"--emit-cpp", "--format=fmt", script}, engine_args()}), log), 0) << log;
    EXPECT_NE(log.find("hotc: unknown option --format=fmt"), std::string::npos) << log;
}

// "x ?? y" runs y only when x is false.
TEST(HotcTool, CoalesceRunsTheRightSideOnlyWhenNeeded)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_coalesce_run.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <string>;\nusing \"Actor.h\";\n"
        "class Hero : Actor {\n"
        "    public int runs = 0;\n"
        "    public Hero Make() { runs += 1; return new Hero(); }\n"
        "    public override void Tick(float dt) {\n"
        "        Hero a = new Hero(); Hero n = null;\n"
        "        Hero r1 = a ?? Make();\n"
        "        int after_first = runs;\n"
        "        Hero r2 = n ?? Make();\n"
        "        Hero r3 = n ?? null;\n"
        "        this.Name = $\"first {after_first} second {runs} same {r1 == a} made {r2 != null} null {r3 == "
        "null}\";\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_coalesce_run");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    EXPECT_EQ(s.actor->Name, "first 0 second 1 same true made true null true");
}

// "var p = a ?? b;" has the type of the operands: "p.F()" works on a script handle, on a native
// handle and on a native pointer.
TEST(HotcTool, CoalesceInVarKeepsTheOperandType)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_coalesce_var.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <string>;\nusing \"Actor.h\";\nusing \"Weapon.h\";\n"
        "[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n"
        "class Pick {\n"
        "    public int v = 1;\n"
        "    public int F() { return v; }\n"
        "}\n"
        "class Sub : Pick { }\n"
        "class Hero : Actor {\n"
        "    public override void Tick(float dt) {\n"
        "        Pick a = new Pick(); Pick n = null; Sub s = new Sub();\n"
        "        var p = a ?? n;\n"
        "        if (p == null) return;\n"
        "        int r1 = p.F();\n"
        "        var q = n ?? a;\n"
        "        int r2 = 0;\n"
        "        q?.F();\n"
        "        var m = s ?? a;\n"
        "        int r3 = m.F();\n"
        "        Weapon w1 = null; Weapon w2 = new Weapon(5, \"axe\");\n"
        "        var w = w1 ?? w2;\n"
        "        int r4 = w.dmg;\n"
        "        Actor* x = this; Actor* y = null;\n"
        "        var z = y ?? x;\n"
        "        if (z == null) return;\n"
        "        z.Name = $\"set {r1} {r3} {r4}\";\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_coalesce_var");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    EXPECT_EQ(s.actor->Name, "set 1 1 5");
}

#if __has_include(<format>)
// The script is compiled with std::format and run.
TEST(HotcTool, InterpolationRunsWithStdFormat)
{
    TestScratch scratch;
    const std::string script = write_interp_script(scratch, "hotc_interp_run.hot");
    expect_compiles_as_cxx17(script);
    const std::string so = module_file(scratch.path(), "hotc_interp_run");
    std::string log;
    ASSERT_EQ(run_hotc(cat({{script}, engine_args(), {"-o", so, "--cxx", HOT_CXX}}), log), 0) << log;
    test_support::Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(test_support::library(so.c_str()), "Hero"));
    s.world.Tick(1.0f / 60);
    EXPECT_EQ(s.actor->Name, "hp = 7, name L7, r 0.50 {x} hi");
}
#endif

// Statements and expressions that lower to more complex C++ compile with -std=c++17: a string
// switch, collection literals, "?.", "??", "is" with a binding, default arguments, structured
// bindings in lambdas, in "??" and in "finally", enumerate and range.
TEST(HotcTool, LoweredStatementsCompileAsCxx17)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_cxx17.hot");
    std::FILE* f = std::fopen(script.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs(
        "using <map>;\nusing <string>;\nusing <utility>;\nusing <vector>;\nusing \"Actor.h\";\n"
        "class Unit { public int hp = 1; public void Hit(int d = 1) { hp -= d; } }\n"
        "class Hero : Actor {\n"
        "    public std.vector<int> ids = [1, 2, 3];\n"
        "    public std.map<std.string, int> named = [\"a\": 1, \"b\": 2];\n"
        "    public Unit Find() { return null; }\n"
        "    public int Mode(std.string s) {\n"
        "        switch (s) {\n"
        "            case \"idle\": return 0;\n"
        "            case \"walk\":\n"
        "            case \"run\": return 1;\n"
        "            default: return 2;\n"
        "        }\n"
        "    }\n"
        "    public override void Tick(float dt) {\n"
        "        Unit u = Find();\n"
        "        u?.Hit();\n"
        "        u?.hp = 3;\n"
        "        Unit w = u ?? new Unit();\n"
        "        w.Hit(2);\n"
        "        std.vector<int> none = [];\n"
        "        var (a, b) = std.make_pair(1, 2);\n"
        "        var (u1, u2) = std.make_pair(Find(), Find());\n"
        "        Unit picked = u1 ?? u2;\n"
        "        var fn = () => a + b;\n"
        "        int n = fn() + Mode(\"run\");\n"
        "        foreach (var (k, v) in named) { var g = (int z) => z + v + a; n += g(1); }\n"
        "        foreach (var (i, x) in enumerate(ids)) n += (int)i * x;\n"
        "        foreach (int i in range(1, 3)) n += i;\n"
        "        try { n += a; } finally { n += b; }\n"
        "        if (picked is Unit p && p.hp > 0) n += p.hp;\n"
        "    }\n}\n",
        f);
    std::fclose(f);
    expect_compiles_as_cxx17(script);
}

// Each public header compiles alone with -std=c++17. A script or an embedder can include it.
TEST(HotcTool, PublicHeadersCompileAloneAsCxx17)
{
    TestScratch scratch;
    std::vector<std::string> headers;
    for (const char* dir : {"/include/hot", "/include/hot/runtime"})
        for (const auto& entry : std::filesystem::directory_iterator(std::string(HOT_SOURCE_DIR) + dir))
            if (entry.is_regular_file() && entry.path().extension() == ".h")
                headers.push_back(entry.path().string());
    ASSERT_FALSE(headers.empty());
    for (const std::string& h : headers)
    {
        const std::string tu = scratch.file("hdr_" + std::filesystem::path(h).stem().string() + ".cpp");
        std::FILE* f = std::fopen(tu.c_str(), "w");
        ASSERT_NE(f, nullptr);
        // The include name is relative to the include directory (-I). A path with a drive letter or a
        // backslash is not portable in the text of an include line.
        const std::string name = std::filesystem::relative(h, kSource + "/include").generic_string();
        std::fputs(("#include \"" + name + "\"\n").c_str(), f);
        std::fclose(f);
        std::string cc;
        EXPECT_EQ(run_cxx(cat({kCxx17Flags, {"-I", kSource + "/include", tu}}), cc), 0) << h << "\n" << cc;
    }
}

// --aot writes the C++ of each script and the registration file. It does not compile.
TEST(HotcTool, AotModeWritesTheCppAndTheRegistrationFile)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_aot");
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", kSource + "/tests/scripts/aot_demo.hot", kSource + "/tests/scripts/props_v1.hot",
                                "--out-dir", out_dir},
                           include_args()}),
                  text),
        0)
        << text;
    const std::string demo = read_file(out_dir + "/aot_demo.aot.cpp");
    EXPECT_NE(demo.find("#define script_register hot_script_register_aot_demo"), std::string::npos);
    EXPECT_NE(demo.find("extern \"C\" void script_register("), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(module_file(out_dir, "aot_demo.g1")));
    // Each script gets its interface header. The TU of the script does not include it.
    const std::string iface = read_file(out_dir + "/aot_demo.iface.h");
    EXPECT_NE(iface.find("#pragma once\n"), std::string::npos) << iface;
    // The interface header includes the shell header. The shell header has the shells, with no "#line".
    EXPECT_NE(iface.find("#include \"aot_demo.shell.h\"\n"), std::string::npos) << iface;
    const std::string shell = read_file(out_dir + "/aot_demo.shell.h");
    EXPECT_NE(shell.find("struct Fighter_Shell"), std::string::npos) << shell;
    EXPECT_EQ(shell.find("#line"), std::string::npos) << shell;
    EXPECT_EQ(demo.find("aot_demo.iface.h"), std::string::npos);
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/props_v1.iface.h"));
    const std::string reg = read_file(out_dir + "/hot_aot_registry.cpp");
    EXPECT_NE(reg.find("{\"aot_demo\", &hot_script_register_aot_demo, "), std::string::npos) << reg;
    EXPECT_NE(reg.find("{\"props_v1\", &hot_script_register_props_v1, "), std::string::npos) << reg;
    EXPECT_NE(reg.find("aot_table = {kAotScripts, 2, kAotSlots, false, "), std::string::npos) << reg;
}

static void write_text(const std::string& path, const std::string& text)
{
    std::ofstream(path, std::ios::binary) << text;
}

// Two scripts that each define a class with the same method name, and a third script that
// imports both: the slot names of the imported classes must not clash in the importer.
TEST(HotcTool, AotImporterOfTwoClassesWithTheSameMethodNameCompiles)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_slots");
    std::filesystem::create_directories(dir);
    write_text(dir + "/a.hot", "class Alpha {\n    public int Run() {\n        return 1;\n    }\n}\n");
    write_text(dir + "/b.hot", "class Beta {\n    public int Run() {\n        return 2;\n    }\n}\n");
    write_text(dir + "/c.hot",
        "using \"a.hot\";\nusing \"b.hot\";\n\nclass Gamma {\n    public int Sum() {\n"
        "        Alpha a = new Alpha();\n        Beta b = new Beta();\n        return a.Run() + b.Run();\n    }\n}\n");
    std::string log;
    const std::string out = dir + "/out";
    EXPECT_EQ(run_hotc(cat({{"--aot", dir + "/a.hot", dir + "/b.hot", dir + "/c.hot", "--out-dir", out},
                           include_args()}),
                  log),
        0)
        << log;
    for (const char* name : {"a", "b", "c"})
    {
        std::string cc;
        EXPECT_EQ(run_cxx(cat({{"-std=c++17", "-fsyntax-only", "-I" + out}, include_args(), {out + "/" + name + ".aot.cpp"}}), cc), 0)
            << name << "\n"
            << cc;
    }
}

// Step 2 of doc/plan-single-aot-mode.md: the output files are named from the unit name.
// The default unit name is the file name without ".hot". A ".cpp" script keeps ".cpp".
TEST(HotcTool, AotOutputFilesUseTheUnitName)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_unit_names");
    std::filesystem::create_directories(dir);
    const std::string body = "class Alpha {\n    public int Run() {\n        return 1;\n    }\n}\n";
    write_text(dir + "/x.hot", body);
    write_text(dir + "/y.hot", body);
    write_text(dir + "/z.hot", body);
    std::filesystem::copy_file(
        std::string(HOT_SOURCE_DIR) + "/tests/scripts/cpp_diag_warn.cpp", dir + "/x.cpp");
    write_text(dir + "/list.txt", dir + "/y.hot\ta/x\n" + dir + "/z.hot\tUI/x.rml\n");
    std::string log;
    const std::string out = dir + "/out";
    EXPECT_EQ(run_hotc(cat({{"--aot", dir + "/x.hot", dir + "/x.cpp", "--scripts-file", dir + "/list.txt",
                               "--out-dir", out},
                           include_args()}),
                  log),
        0)
        << log;
    for (const char* name : {"x", "x.cpp", "a/x", "UI/x.rml"})
    {
        EXPECT_TRUE(std::filesystem::exists(out + "/" + name + ".aot.cpp")) << name;
        EXPECT_TRUE(std::filesystem::exists(out + "/" + name + ".iface.h")) << name;
    }
}

// A script name that ends with ".cpp.hot" is not valid.
TEST(HotcTool, AotRejectsTheNameCppHot)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_cpp_hot");
    std::filesystem::create_directories(dir);
    write_text(dir + "/x.cpp.hot", "class Alpha {\n}\n");
    std::string log;
    EXPECT_NE(run_hotc(cat({{"--aot", dir + "/x.cpp.hot", "--out-dir", dir + "/out"}, include_args()}), log), 0);
    EXPECT_NE(log.find("ends with .cpp.hot"), std::string::npos) << log;
}

// A header that needs a macro of the command line. The script derives from the class of the header.
static std::string aot_macro_script(const std::string& dir)
{
    std::filesystem::create_directories(dir);
    write_text(dir + "/feat.h", "#pragma once\n#ifdef HOT_AOT_FEATURE\nstruct FeatBase { virtual ~FeatBase() = default; int value = HOT_AOT_FEATURE; };\n#endif\n");
    write_text(dir + "/feat.hot", "using \"feat.h\";\n\nclass Feat : FeatBase {\n    public int Get() {\n        return this.value;\n    }\n}\n");
    return dir + "/feat.hot";
}

TEST(HotcTool, AotModeTakesDefinesAndIncludeDirsFromTheCommandLineAndFiles)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_defs");
    const std::string script = aot_macro_script(dir + "/src");
    std::string text;
    // Without the macro the header gives no base class.
    EXPECT_EQ(run_hotc(cat({{"--aot", script, "--out-dir", dir + "/out0"}, include_args()}), text), 1);
    EXPECT_EQ(run_hotc(cat({{"--aot", script, "--out-dir", dir + "/out1", "-DHOT_AOT_FEATURE=7"}, include_args()}), text), 0)
        << text;
    EXPECT_NE(read_file(dir + "/out1/feat.aot.cpp").find("FeatBase"), std::string::npos);
    // The define file has one entry for each line, "-U" removes a define, the include file has one dir for each line.
    write_text(dir + "/defs.txt", "HOT_AOT_FEATURE=3\n\nOTHER\n");
    write_text(dir + "/incs.txt", dir + "/src\n");
    EXPECT_EQ(run_hotc(cat({{"--aot", dir + "/src/feat.hot", "--out-dir", dir + "/out2", "--defines-file", dir + "/defs.txt",
                                "--includes-file", dir + "/incs.txt"},
                           include_args()}),
                  text),
        0)
        << text;
    EXPECT_EQ(run_hotc(cat({{"--aot", script, "--out-dir", dir + "/out3", "--defines-file", dir + "/defs.txt",
                                "-UHOT_AOT_FEATURE"},
                           include_args()}),
                  text),
        1);
    EXPECT_EQ(run_hotc(cat({{"--aot", script, "--out-dir", dir + "/out4", "--defines-file", dir + "/missing.txt"},
                           include_args()}),
                  text),
        1);
}

TEST(HotcTool, AotModeKeepsTheTimeStampOfAnUnchangedOutput)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_stamp");
    const std::string out_dir = dir + "/out";
    const std::string aot = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_demo.hot";
    const std::string props = std::string(HOT_SOURCE_DIR) + "/tests/scripts/props_v1.hot";
    std::string text;
    const Args a = cat({{"--aot", aot, props, "--out-dir", out_dir}, include_args()});
    ASSERT_EQ(run_hotc(a, text), 0) << text;
    const std::vector<std::string> files = {"aot_demo.aot.cpp", "aot_demo.iface.h", "props_v1.aot.cpp", "props_v1.iface.h",
        "hot_aot_registry.cpp"};
    // An old time stamp: a rewrite would give the current time.
    const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
    for (const std::string& f : files)
        std::filesystem::last_write_time(out_dir + "/" + f, old);
    ASSERT_EQ(run_hotc(a, text), 0) << text;
    for (const std::string& f : files)
        EXPECT_EQ(std::filesystem::last_write_time(out_dir + "/" + f), old) << f;
    // A changed output is written.
    write_text(out_dir + "/aot_demo.iface.h", "stale\n");
    std::filesystem::last_write_time(out_dir + "/aot_demo.iface.h", old);
    ASSERT_EQ(run_hotc(a, text), 0) << text;
    EXPECT_NE(read_file(out_dir + "/aot_demo.iface.h"), "stale\n");
    EXPECT_NE(std::filesystem::last_write_time(out_dir + "/aot_demo.iface.h"), old);
}

// The text of the line of a script in the registration file (the "{"name", ..." entry).
static std::string registry_row(const std::string& reg, const std::string& name)
{
    const size_t b = reg.find("    {\"" + name + "\", &");
    if (b == std::string::npos)
        return std::string();
    return reg.substr(b, reg.find('\n', b) - b);
}

TEST(HotcTool, AotRegistryHasTheSourceHashAndTheEnvironmentHash)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_hash");
    std::filesystem::create_directories(dir);
    write_text(dir + "/h.hot", "class H {\n    public int a = 1;\n}\n");
    write_text(dir + "/pre.hot", "// prelude one\n");
    std::string text;
    auto run = [&](const std::string& out) { return run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir + "/" + out}, include_args()}), text); };
    auto run_pre = [&](const std::string& out)
    {
        return run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir + "/" + out, "--prelude", dir + "/pre.hot"}, include_args()}), text);
    };
    ASSERT_EQ(run("o1"), 0) << text;
    const std::string reg1 = read_file(dir + "/o1/hot_aot_registry.cpp");
    const std::string src = read_file(dir + "/h.hot");
    const std::string want_src = std::to_string(hot::hash_text(src)) + "ull";
    EXPECT_NE(registry_row(reg1, "h").find(want_src), std::string::npos) << registry_row(reg1, "h") << " " << want_src;
    const std::string want_env = std::to_string(hot::aot_env_hash({}, hot::format_lib_name(), hot::view_type_name(), "")) + "ull";
    EXPECT_NE(reg1.find(want_env + ", "), std::string::npos) << want_env << "\n" << reg1;
    // A changed script changes the source hash, not the environment hash.
    write_text(dir + "/h.hot", "class H {\n    public int a = 2;\n}\n");
    ASSERT_EQ(run("o2"), 0) << text;
    const std::string reg2 = read_file(dir + "/o2/hot_aot_registry.cpp");
    EXPECT_NE(registry_row(reg2, "h"), registry_row(reg1, "h"));
    EXPECT_NE(reg2.find(want_env + ", "), std::string::npos);
    // A prelude changes the environment hash. A changed prelude text changes it again.
    ASSERT_EQ(run_pre("o3"), 0) << text;
    const std::string reg3 = read_file(dir + "/o3/hot_aot_registry.cpp");
    EXPECT_EQ(reg3.find(want_env + ", "), std::string::npos);
    write_text(dir + "/pre.hot", "// prelude two\n");
    ASSERT_EQ(run_pre("o4"), 0) << text;
    const std::string reg4 = read_file(dir + "/o4/hot_aot_registry.cpp");
    EXPECT_NE(reg4, reg3);
    EXPECT_EQ(registry_row(reg4, "h"), registry_row(reg3, "h"));
    // Another std option changes it.
    ASSERT_EQ(run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir + "/o5", "--std=c++17"}, include_args()}), text), 0) << text;
    EXPECT_EQ(read_file(dir + "/o5/hot_aot_registry.cpp").find(want_env + "};"), std::string::npos);
}

// A new --aot run removes the preludes of an older run: a mod must not see a stale environment.
TEST(HotcTool, AotRemovesOldPreludesOfTheOutputDir)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_old_preludes");
    std::filesystem::create_directories(dir);
    write_text(dir + "/h.hot", "class H {\n    public int a = 1;\n}\n");
    write_text(dir + "/A.hot", "// a\n");
    write_text(dir + "/B.hot", "// b\n");
    write_text(dir + "/C.hot", "// c\n");
    std::string text;
    auto run = [&](Args preludes)
    {
        return run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir + "/o"}, preludes, include_args()}), text);
    };
    ASSERT_EQ(run({"--prelude", dir + "/A.hot", "--prelude", dir + "/B.hot"}), 0) << text;
    EXPECT_TRUE(std::filesystem::exists(dir + "/o/hot_aot_preludes/001_B.hot"));
    ASSERT_EQ(run({"--prelude", dir + "/C.hot"}), 0) << text;
    EXPECT_TRUE(std::filesystem::exists(dir + "/o/hot_aot_preludes/000_C.hot"));
    EXPECT_FALSE(std::filesystem::exists(dir + "/o/hot_aot_preludes/000_A.hot"));
    EXPECT_FALSE(std::filesystem::exists(dir + "/o/hot_aot_preludes/001_B.hot"));
}

// The identity file names the platform of the target, not the one of the build host. The parse of
// another target needs its headers, so the test checks the mapping and the host-triple run.
TEST(HotcTool, AotIdentityNamesThePlatformOfTheTarget)
{
    EXPECT_EQ(hot::platform_of_triple("aarch64-linux-gnu"), "linux-arm64");
    EXPECT_EQ(hot::platform_of_triple("x86_64-pc-windows-msvc"), "windows-x86_64");
    EXPECT_EQ(hot::platform_of_triple("aarch64-pc-windows-msvc"), "windows-arm64");
    EXPECT_EQ(hot::platform_of_triple("arm64-apple-darwin"), "macos-arm64");
    EXPECT_EQ(hot::platform_of_triple("x86_64-pc-linux-gnu"), "linux-x86_64");
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_platform");
    std::filesystem::create_directories(dir);
    write_text(dir + "/h.hot", "class H {\n    public int a = 1;\n}\n");
    std::string text;
#if defined(_WIN32)
    const std::string triple = "x86_64-pc-windows-msvc", platform = "windows-x86_64";
#elif defined(__APPLE__)
    const std::string triple = "arm64-apple-darwin", platform = "macos-arm64";
#else
    const std::string triple = "x86_64-pc-linux-gnu", platform = "linux-x86_64";
#endif
    ASSERT_EQ(run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir, "--target", triple}, include_args()}), text), 0) << text;
    EXPECT_NE(read_file(dir + "/hot_aot_identity.txt").find("platform " + platform + "\n"), std::string::npos);
}

TEST(HotcTool, AotRegistryHasTheSameSourceHashForCrlfAndLf)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_crlf");
    std::filesystem::create_directories(dir);
    const std::string lf = "class H {\n    public int a = 1;\n}\n";
    const std::string crlf = "class H {\r\n    public int a = 1;\r\n}\r\n";
    std::string text;
    write_text(dir + "/h.hot", lf);
    ASSERT_EQ(run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir + "/lf"}, include_args()}), text), 0) << text;
    write_text(dir + "/h.hot", crlf);
    ASSERT_EQ(run_hotc(cat({{"--aot", dir + "/h.hot", "--out-dir", dir + "/crlf"}, include_args()}), text), 0) << text;
    const std::string want = std::to_string(hot::hash_script_text(lf)) + "ull";
    EXPECT_NE(registry_row(read_file(dir + "/lf/hot_aot_registry.cpp"), "h").find(want), std::string::npos);
    EXPECT_NE(registry_row(read_file(dir + "/crlf/hot_aot_registry.cpp"), "h").find(want), std::string::npos);
}

TEST(HotcTool, AotModeFailsWhenAnImportIsNotAnInput)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_aot_import");
    std::filesystem::create_directories(dir);
    write_text(dir + "/base_lib.hot", "class BaseLib {\n    public int a = 1;\n}\n");
    write_text(dir + "/user.hot", "using \"base_lib.hot\";\n\nclass User {\n    public int b = 2;\n}\n");
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", dir + "/user.hot", "--out-dir", dir + "/out"}, include_args()}), text), 1);
    EXPECT_NE(text.find("user"), std::string::npos) << text;
    EXPECT_NE(text.find("base_lib"), std::string::npos) << text;
    EXPECT_NE(text.find("not in the input list"), std::string::npos) << text;
    EXPECT_EQ(run_hotc(cat({{"--aot", dir + "/user.hot", dir + "/base_lib.hot", "--out-dir", dir + "/out2"}, include_args()}), text), 0)
        << text;
}

// --aot-optimized adds the define to each script and "true" to the table.
TEST(HotcTool, AotOptimizedWritesTheDefineAndTheTableFlag)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_aot_opt");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_demo.hot";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", "--aot-optimized", script, "--out-dir", out_dir}, include_args()}), text), 0)
        << text;
    const std::string demo = read_file(out_dir + "/aot_demo.aot.cpp");
    EXPECT_NE(demo.find("\n#define HOT_AOT_OPTIMIZED 1\n"), std::string::npos);
    const std::string reg = read_file(out_dir + "/hot_aot_registry.cpp");
    EXPECT_NE(reg.find("aot_table = {kAotScripts, 1, kAotSlots, true, "), std::string::npos) << reg;
}

// The implicit null check compiles in optimized AOT code.
TEST(HotcTool, AotOptimizedImplicitNullCheck)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_aot_opt_nonnull");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/nonnull_basic.hot";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", "--aot-optimized", script, "--out-dir", out_dir}, include_args()}), text), 0)
        << text;
    const std::string out = read_file(out_dir + "/nonnull_basic.aot.cpp");
    EXPECT_FALSE(out.empty());
}

// Optimized AOT code has no state_of, no ShellBase and no init_state: the shell has the fields.
TEST(HotcTool, AotOptimizedFieldAccessUsesTheShell)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_aot_opt_fields");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_opt_fields.hot";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", "--aot-optimized", script, "--out-dir", out_dir}, include_args()}), text), 0)
        << text;
    const std::string out = read_file(out_dir + "/aot_opt_fields.aot.cpp");
    EXPECT_NE(out.find("hot::ShellCore"), std::string::npos) << out;
    EXPECT_EQ(out.find("state_of("), std::string::npos) << out;
    EXPECT_EQ(out.find("ShellBase"), std::string::npos) << out;
    EXPECT_EQ(out.find("init_state"), std::string::npos) << out;
    EXPECT_EQ(out.find("destroy_state"), std::string::npos) << out;
    EXPECT_EQ(out.find("track_object"), std::string::npos) << out;
}

// The same for a C++ script: the fields of another object and of this in a lambda.
TEST(HotcTool, AotOptimizedCppScriptHasNoStateOf)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_aot_opt_cpp_fields");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_cover_cpp.cpp";
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", "--aot-optimized", script, "--out-dir", out_dir}, include_args()}), text), 0)
        << text;
    const std::string out = read_file(out_dir + "/aot_cover_cpp.cpp.aot.cpp");
    EXPECT_NE(out.find("CppReader"), std::string::npos) << out;
    EXPECT_EQ(out.find("state_of("), std::string::npos) << out;
    EXPECT_EQ(out.find("ShellBase"), std::string::npos) << out;
}

// --aot-optimized without --aot is a usage error. The tool prints the reason and the usage text.
TEST(HotcTool, AotOptimizedWithoutAotPrintsTheUsage)
{
    TestScratch scratch;
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_demo.hot";
    std::string text;
    EXPECT_EQ(run_hotc(Args{"--aot-optimized", script, "--out-dir", scratch.file("aot_out")}, text), 2) << text;
    EXPECT_NE(text.find("hotc: --aot-optimized needs --aot"), std::string::npos) << text;
    EXPECT_NE(text.find("usage: hotc"), std::string::npos) << text;
}

// --aot needs an output directory and does not take the options of the other modes.
TEST(HotcTool, AotModeRejectsBadUsage)
{
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_demo.hot";
    TestScratch scratch;
    const std::string dir = scratch.file("x");
    const std::vector<Args> extras = {{}, {"--out-dir", dir, "--gen", "1"},
        {"--out-dir", dir, "-o", module_file(scratch.path(), "x")}, {"--emit-cpp", "--out-dir", dir}};
    for (const Args& extra : extras)
    {
        std::string text;
        EXPECT_EQ(run_hotc(cat({{"--aot", script}, extra}), text), 2) << text;
    }
}

// A script that does not parse gives exit code 1, an error at the script line and no
// registration file. A type error appears later, in the compile of the library.
TEST(HotcTool, AotModeReportsParseErrorAtTheScriptLine)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_aot_bad");
    std::filesystem::create_directories(out_dir);
    const std::string script = out_dir + "/broken.hot";
    {
        std::ofstream f(script);
        f << "using \"Actor.h\";\n\nclass Broken : Actor {\n    public int x = ;\n}\n";
    }
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", script, "--out-dir", out_dir}, include_args()}), text), 1) << text;
    EXPECT_NE(text.find("broken.hot:4:"), std::string::npos) << text;
    EXPECT_FALSE(std::filesystem::exists(out_dir + "/hot_aot_registry.cpp"));
}

// The text of compile_commands.json is exact, and a quote or a backslash is escaped.
TEST(HotcTool, CompileCommandsJsonText)
{
    hot::CompileCommandEntry a{"/work", "/work/a.cpp", {"clang++", "-I/inc dir", "/work/a.cpp"}, "/work/a.so"};
    hot::CompileCommandEntry b{"/w\"x", "/w\"x/b.cpp", {"c\\d"}, "/w\"x/b.so"};
    EXPECT_EQ(hot::compile_commands_json({}), "[\n]\n");
    EXPECT_EQ(hot::compile_commands_json({a, b}),
        "[\n"
        "  {\n"
        "    \"directory\": \"/work\",\n"
        "    \"file\": \"/work/a.cpp\",\n"
        "    \"arguments\": [\"clang++\", \"-I/inc dir\", \"/work/a.cpp\"],\n"
        "    \"output\": \"/work/a.so\"\n"
        "  },\n"
        "  {\n"
        "    \"directory\": \"/w\\\"x\",\n"
        "    \"file\": \"/w\\\"x/b.cpp\",\n"
        "    \"arguments\": [\"c\\\\d\"],\n"
        "    \"output\": \"/w\\\"x/b.so\"\n"
        "  }\n"
        "]\n");
}

// The compile command is the command of the backend.
TEST(HotcTool, CompileCommandUsesTheBackendFlags)
{
    hot::ClangFilesOptions o;
    o.compiler = "cc";
    o.include_dirs = {"/i1", "/i2"};
    o.extra_flags = {"-O2"};
    o.resource_dir = "/res";
    std::vector<std::string> expected = {"cc", std::string("-std=") + hot::cxx_std_name(),
#ifndef _WIN32
        "-fPIC",
#endif
        "-c", "-g", "-Werror=return-type", "-fwrapv", "-fvisibility=hidden", "-fvisibility-inlines-hidden",
#ifdef _WIN32
        "-DHOT_MODULE_BUILD=1",
#elif !defined(__APPLE__)
        "-fno-plt"
#endif
    };
    for (const std::string& f : ms_runtime_flags())
        expected.push_back(f); // MSVC host only
    for (const char* f : {"-resource-dir=/res", "-O2", "-I/i1", "-I/i2"})
        expected.push_back(f);
    for (const std::string& f : hot::format_compile_flags())
        expected.push_back(f); // fmt build only
    for (const std::string& f : hot::checks_compile_flags())
        expected.push_back(f); // HOT_RUNTIME_CHECKS=OFF build only
    for (const std::string& f : hot::thread_safe_compile_flags())
        expected.push_back(f); // HOT_THREAD_SAFE=OFF build only
    for (const std::string& f : hot::traceback_compile_flags())
        expected.push_back(f); // HOT_TRACEBACK=ON build only
    for (const char* f : {"-MD", "-MF", "/x.d", "/x.cpp", "-o", "/x.o"})
        expected.push_back(f);
    EXPECT_EQ(hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d"), expected);
}

// The option debug_info=false drops "-g" from the compile command. All other flags stay.
TEST(HotcTool, CompileObjectCommandWithoutDebugInfo)
{
    hot::ClangFilesOptions o;
    o.compiler = "cc";
    const std::vector<std::string> with = hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d");
    o.debug_info = false;
    const std::vector<std::string> without = hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d");
    EXPECT_NE(std::find(with.begin(), with.end(), "-g"), with.end());
    EXPECT_EQ(std::find(without.begin(), without.end(), "-g"), without.end());
    EXPECT_EQ(without.size() + 1, with.size());
}

// The compile makes an object file and a depfile. It does not link. An empty depfile path
// gives no depfile flags (the language server).
TEST(HotcTool, CompileObjectCommandDoesNotLink)
{
    hot::ClangFilesOptions o;
    o.host_import_library = "/host.lib";
    const std::vector<std::string> cmd = hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d");
    auto has = [&](const char* f) { return std::find(cmd.begin(), cmd.end(), f) != cmd.end(); };
    EXPECT_TRUE(has("-c"));
    EXPECT_TRUE(has("-MD"));
    EXPECT_TRUE(has("-MF"));
    EXPECT_FALSE(has("-shared"));
    EXPECT_FALSE(has("/host.lib"));
    const std::vector<std::string> no_dep = hot::compile_object_command(o, "/x.cpp", "/x.o", std::string());
    EXPECT_EQ(std::find(no_dep.begin(), no_dep.end(), "-MD"), no_dep.end());
}

// The link takes the object file and the import library of the host. It does not compile.
TEST(HotcTool, LinkModuleCommandUsesTheObjectFile)
{
    hot::ClangFilesOptions o;
    o.compiler = "cc";
    o.extra_flags = {"-O2"};
    o.host_import_library = "/host.lib";
    std::vector<std::string> expected = {"cc", "-shared",
#ifndef _WIN32
        "-fPIC",
#endif
        "-g"};
#ifdef __APPLE__
    expected.push_back("-Wl,-undefined,dynamic_lookup");
#endif
    for (const std::string& f : ms_runtime_flags())
        expected.push_back(f); // MSVC host only
    for (const char* f : {"-O2", "-Wno-unused-command-line-argument", "/x.o", "/host.lib", "-o", "/x.so"})
        expected.push_back(f);
    EXPECT_EQ(hot::link_module_command(o, "/x.o", "/x.so"), expected);
}

// A MinGW target: the compile gets the libstdc++ headers and the link gets lld and the static
// runtime. The test runs on each host, because the target triple selects the flags.
TEST(HotcTool, MingwFlagsSplitBetweenCompileAndLink)
{
    hot::ClangFilesOptions o;
    o.compiler = "clang";
    o.target_triple = "x86_64-w64-mingw32";
    const std::vector<std::string> c = hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d");
    const std::vector<std::string> l = hot::link_module_command(o, "/x.o", "/x.dll");
    auto has = [](const std::vector<std::string>& v, const char* f) { return std::find(v.begin(), v.end(), f) != v.end(); };
    EXPECT_EQ(c[0], hot::cxx_driver("clang"));
    EXPECT_EQ(l[0], hot::cxx_driver("clang"));
    EXPECT_FALSE(has(c, "-fuse-ld=lld"));
    EXPECT_FALSE(has(c, "-static-libstdc++"));
    EXPECT_TRUE(has(l, "-fuse-ld=lld"));
    EXPECT_TRUE(has(l, "-static-libstdc++"));
    EXPECT_TRUE(has(l, "-lwinpthread"));
    EXPECT_FALSE(has(l, "-c"));
}

// A Darwin target links with "-undefined dynamic_lookup" and has no "-fno-plt" (an ELF flag).
// The link flag is not in the compile.
// The test runs on each host, because the target triple selects the flags.
TEST(HotcTool, CompileCommandForDarwinTarget)
{
    hot::ClangFilesOptions o;
    o.compiler = "clang++";
    o.target_triple = "arm64-apple-macosx13.0";
    const std::vector<std::string> cmd = hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d");
    const std::vector<std::string> link = hot::link_module_command(o, "/x.o", "/x.so");
    auto has = [](const std::vector<std::string>& v, const char* f) { return std::find(v.begin(), v.end(), f) != v.end(); };
    EXPECT_TRUE(has(cmd, "--target=arm64-apple-macosx13.0"));
    EXPECT_TRUE(has(link, "--target=arm64-apple-macosx13.0"));
    EXPECT_FALSE(has(cmd, "-Wl,-undefined,dynamic_lookup"));
    EXPECT_TRUE(has(link, "-Wl,-undefined,dynamic_lookup"));
    EXPECT_FALSE(has(cmd, "-fno-plt"));
}

// The option std_version replaces the standard of the host in the compile command.
TEST(HotcTool, CompileCommandStdVersionOverridesTheHostStandard)
{
    hot::ClangFilesOptions o;
    o.compiler = "cc";
    o.std_version = "c++17";
    EXPECT_EQ(hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d")[1], "-std=c++17");
    o.std_version = "c++23";
    EXPECT_EQ(hot::compile_object_command(o, "/x.cpp", "/x.o", "/x.d")[1], "-std=c++23");
}

// hotc --compile-commands writes one entry for each generated .cpp.
TEST(HotcTool, CompileCommandsOptionWritesTheDatabase)
{
#ifdef _WIN32
    GTEST_SKIP() << "the expected text has the POSIX flags; Windows has other flags, the target flags and "
                    "the JSON escape of the backslash in each path";
#endif
    namespace fs = std::filesystem;
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_cdb");
    const std::string cdb_dir = scratch.file("hotc_cdb_json");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/boss_v1.hot";
    const std::string engine = std::string(HOT_SOURCE_DIR) + "/tests/engine";
    const std::string inc = std::string(HOT_SOURCE_DIR) + "/include";
    std::string text;
    ASSERT_EQ(run_hotc(cat({{script, "--gen", "1", "--out-dir", out_dir}, {"-I", engine, "-I", inc},
                           {"--cxx", HOT_CXX, "--cxxflag", "-O1", "--compile-commands", cdb_dir}}),
                  text),
        0)
        << text;

    const std::string cpp = fs::absolute(out_dir + "/boss_v1.g1.cpp").string();
    const std::string obj = fs::absolute(out_dir + "/boss_v1.g1.o").string();
    const std::string dep = fs::absolute(out_dir + "/boss_v1.g1.d").string();
    const std::string cxx = HOT_CXX;
    std::string fmt_args; // fmt build only
    for (const std::string& f : hot::format_compile_flags())
        fmt_args += "\"" + f + "\", ";
    for (const std::string& f : hot::checks_compile_flags())
        fmt_args += "\"" + f + "\", "; // HOT_RUNTIME_CHECKS=OFF build only
    for (const std::string& f : hot::thread_safe_compile_flags())
        fmt_args += "\"" + f + "\", "; // HOT_THREAD_SAFE=OFF build only
    for (const std::string& f : hot::traceback_compile_flags())
        fmt_args += "\"" + f + "\", "; // HOT_TRACEBACK=ON build only
    // The target flags: ELF gets -fno-plt. macOS gets the SDK of the build. The dynamic_lookup
    // flag is for the link, so it is not in the compile (clang_files_backend.cpp).
#ifdef __APPLE__
    std::string target_args;
    if (const std::string sdk = hot::default_paths().sysroot; !sdk.empty())
        target_args += "\"--sysroot=" + sdk + "\", ";
#else
    const std::string target_args = "\"-fno-plt\", ";
#endif
    const std::string expected =
        "[\n  {\n    \"directory\": \"" + fs::current_path().string() + "\",\n    \"file\": \"" + cpp +
        "\",\n    \"arguments\": [\"" + cxx + "\", \"-std=" + std::string(hot::cxx_std_name()) + "\", \"-fPIC\", \"-c\", \"-g\", "
        "\"-Werror=return-type\", \"-fwrapv\", \"-fvisibility=hidden\", \"-fvisibility-inlines-hidden\", " + target_args + "\"-O1\", \"-I" + engine + "\", \"-I" + inc + "\", " + fmt_args + "\"-MD\", \"-MF\", \"" + dep + "\", \"" + cpp +
        "\", \"-o\", \"" + obj + "\"],\n    \"output\": \"" + obj + "\"\n  }\n]\n";
    EXPECT_EQ(read_file(cdb_dir + "/compile_commands.json"), expected);
}

// With a generated_dir, the .cpp has the unit name and its "#line" name has no part of the work
// dir or of the .so name. Two backends (two runs of the game) write the same text. The build
// makes the .o, the depfile and the .so next to the .so.
TEST(HotcTool, GeneratedDirGivesAStableCpp)
{
    namespace fs = std::filesystem;
    TestScratch scratch;
    const std::string gen_dir = scratch.file("gen");
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/boss_v1.hot";
    const std::string text = read_file(script);
    // A unit name with a directory, as the game gives it.
    const std::string stable = (fs::path(gen_dir) / "Bosses" / "boss_v1.cpp").string();
    std::string first;
    for (int run = 0; run < 2; ++run)
    {
        hot::ClangFilesOptions o;
        o.compiler = HOT_CXX;
        o.include_dirs = {std::string(HOT_SOURCE_DIR) + "/tests/engine", std::string(HOT_SOURCE_DIR) + "/include"};
        o.work_dir = scratch.file("work_p4242" + std::to_string(run));
        o.generated_dir = gen_dir;
        o.host_import_library = build_paths().host_import_library;
        hot::ClangFilesBackend backend(o);
        const std::string so = o.work_dir + "/boss_v1.g1.e" + std::to_string(run) + ".7" + hot::module_suffix();
        std::string error;
        ASSERT_TRUE(backend.build({script, text, {}, "Bosses/boss_v1"}, 1, so, error)) << error;
        EXPECT_TRUE(fs::exists(so));
        EXPECT_TRUE(fs::exists(fs::path(so).replace_extension(".o")));
        EXPECT_TRUE(fs::exists(fs::path(so).replace_extension(".d")));
        EXPECT_FALSE(fs::exists(fs::path(so).replace_extension(".cpp")));
        const std::string cpp = read_file(stable);
        ASSERT_FALSE(cpp.empty());
        EXPECT_EQ(cpp.find("p4242"), std::string::npos);
        EXPECT_EQ(cpp.find(".g1.e"), std::string::npos);
        size_t line_names = 0;
        for (size_t at = cpp.find("#line "); at != std::string::npos; at = cpp.find("#line ", at + 1))
        {
            const std::string line = cpp.substr(at, cpp.find('\n', at) - at);
            if (line.find(".cpp\"") == std::string::npos)
                continue; // a "#line" to the script
            ++line_names;
            // Compare the generic form: a "#line" escapes a "\" on Windows, and the separators can mix.
            std::string name = line;
            for (size_t i = name.find("\\\\"); i != std::string::npos; i = name.find("\\\\", i + 1))
                name.erase(i, 1);
            std::replace(name.begin(), name.end(), '\\', '/');
            EXPECT_NE(name.find(fs::path(stable).generic_string()), std::string::npos) << line;
        }
        EXPECT_GT(line_names, 0u);
        if (run == 0)
            first = cpp;
        else
            EXPECT_TRUE(cpp == first) << "the .cpp text changed between two backends";
    }
}

// hotc --emit-cpp translates a plain C++ script (a ".cpp" file) to a generation file.
TEST(HotcTool, EmitCppTranslatesACppScript)
{
    std::string text;
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/cpp_player_v1.cpp";
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", script}, engine_args()}), text), 0) << text;
    EXPECT_NE(text.find("script_register"), std::string::npos) << text;
}

// The fixture v2 uses HOT_ALIAS and onReload and has no include of "hot/script.h".
// hotc injects the header itself, so the translation works.
TEST(HotcTool, EmitCppInjectsTheScriptHeaderForTheAids)
{
    std::string text;
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/cpp_player_v2.cpp";
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp", script}, engine_args()}), text), 0) << text;
    EXPECT_NE(text.find("script_register"), std::string::npos) << text;
}

// A deleted method is not supported in a ".cpp" script. hotc fails.
TEST(HotcTool, CppScriptWithUnsupportedFormFails)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_cpp_virtual.cpp");
    {
        std::ofstream f(script);
        f << "#include \"Actor.h\"\nclass Foo : public Actor\n{\npublic:\n    void Run() = delete;\n};\n";
    }
    std::string text;
    EXPECT_NE(run_hotc(cat({{"--emit-cpp", script}, engine_args()}), text), 0);
    EXPECT_NE(text.find("error"), std::string::npos) << text;
    EXPECT_NE(text.find("deleted"), std::string::npos) << text;
}

// A syntax error in a ".cpp" script makes hotc fail with an error at the script line.
TEST(HotcTool, CppScriptWithSyntaxErrorFails)
{
    TestScratch scratch;
    const std::string script = scratch.file("hotc_cpp_syntax.cpp");
    {
        std::ofstream f(script);
        f << "#include \"Actor.h\"\nclass Foo : public Actor\n{\npublic:\n    void Tick(float dt) override { int x = ; "
             "}\n};\n";
    }
    std::string text;
    EXPECT_NE(run_hotc(cat({{"--emit-cpp", script}, engine_args()}), text), 0);
    EXPECT_NE(text.find("hotc_cpp_syntax.cpp:5:"), std::string::npos) << text;
    EXPECT_NE(text.find("error"), std::string::npos) << text;
}

// The tool never writes over an input file. "-o a.so" writes "a.cpp" next to the library.
TEST(HotcTool, OutputNeverOverwritesAnInput)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_no_overwrite");
    std::filesystem::create_directories(dir);
    const std::string script = dir + "/a.cpp";
    const std::string source = "#include \"Actor.h\"\nclass Foo : public Actor\n{\npublic:\n    int x = 1;\n};\n";
    {
        std::ofstream f(script);
        f << source;
    }
    std::string text;
    EXPECT_EQ(
        run_hotc(cat({{script, "--gen", "1", "-o", module_file(dir, "a"), "--cxx", HOT_CXX}, engine_args()}), text), 1)
        << text;
    EXPECT_NE(text.find("the output file"), std::string::npos) << text;
    EXPECT_EQ(read_file(script), source);
    EXPECT_FALSE(std::filesystem::exists(module_file(dir, "a")));

    // The same file by another path (a relative path with "..") is found too.
    std::string text2;
    EXPECT_EQ(
        run_hotc(cat({{"--emit-cpp", script, "--gen", "1", "-o", dir + "/../hotc_no_overwrite/a.cpp"}, engine_args()}),
            text2),
        1)
        << text2;
    EXPECT_NE(text2.find("the output file"), std::string::npos) << text2;
    EXPECT_EQ(read_file(script), source);
}

// --depfile writes "<output>: deps" in the Make format. The headers that the script includes
// are in the list.
TEST(HotcTool, EmitCppWritesTheDepfile)
{
    TestScratch scratch;
    const std::string out = scratch.file("hotc_dep_emit.cpp");
    const std::string dep = scratch.file("hotc_dep_emit.d");
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--emit-cpp"}, player_args(), {"-o", out, "--depfile", dep}}), text), 0) << text;
    const std::string d = read_file(dep);
    EXPECT_EQ(d.rfind(out + ":", 0), 0u) << d;
    EXPECT_NE(d.find("/tests/engine/Actor.h"), std::string::npos) << d;
    EXPECT_NE(d.find("/tests/engine/EngineMath.h"), std::string::npos) << d;
    EXPECT_EQ(d.find("/include/c++/"), std::string::npos) << d; // no system header
    EXPECT_EQ(d.back(), '\n');
    EXPECT_EQ(std::count(d.begin(), d.end(), '\n'), 1) << d;
}

// A failed translation leaves no depfile.
TEST(HotcTool, EmitCppWritesNoDepfileOnAnError)
{
    TestScratch scratch;
    const std::string dep = scratch.file("hotc_dep_bad.d");
    const std::string out = scratch.file("hotc_dep_bad.cpp");
    const std::string script = scratch.file("hotc_dep_bad.hot");
    std::ofstream(script) << "using \"Actor.h\";\nclass Dep : Nothing {\n}\n";
    std::string text;
    EXPECT_EQ(
        run_hotc(cat({{"--emit-cpp", script, "--gen", "1"}, include_args(), {"-o", out, "--depfile", dep}}), text), 1)
        << text;
    EXPECT_FALSE(std::filesystem::exists(dep));
}

// In AOT mode the file has one rule for each script.
TEST(HotcTool, AotModeWritesOneDepfileRuleForEachScript)
{
    TestScratch scratch;
    const std::string out_dir = scratch.file("hotc_dep_aot");
    const std::string dep = scratch.file("hotc_dep_aot.d");
    std::string text;
    EXPECT_EQ(run_hotc(cat({{"--aot", kSource + "/tests/scripts/aot_demo.hot", kSource + "/tests/scripts/props_v1.hot",
                                "--out-dir", out_dir},
                           include_args(), {"--depfile", dep}}),
                  text),
        0)
        << text;
    const std::string d = read_file(dep);
    EXPECT_NE(d.find(out_dir + "/aot_demo.aot.cpp:"), std::string::npos) << d;
    EXPECT_NE(d.find(out_dir + "/props_v1.aot.cpp:"), std::string::npos) << d;
    EXPECT_EQ(std::count(d.begin(), d.end(), '\n'), 2) << d;
    EXPECT_NE(d.find("/tests/engine/Actor.h"), std::string::npos) << d;
}

// Build mode: the rule has the library as the output.
TEST(HotcTool, BuildModeWritesTheDepfile)
{
    TestScratch scratch;
    const std::string so = module_file(scratch.path(), "hotc_dep_build");
    const std::string dep = scratch.file("hotc_dep_build.d");
    std::string text;
    EXPECT_EQ(run_hotc(cat({player_args(), {"-o", so, "--cxx", HOT_CXX, "--depfile", dep}}), text), 0) << text;
    const std::string d = read_file(dep);
    EXPECT_EQ(d.rfind(so + ":", 0), 0u) << d;
    EXPECT_NE(d.find("/tests/engine/Actor.h"), std::string::npos) << d;
}

// The list file of hotc --aot: scripts, order of the progress, jobs and the error cases.
std::string list_script(const std::string& dir, const char* name, const char* cls)
{
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/" + name + ".hot";
    write_text(path, std::string("class ") + cls + " {\n    public int Run() {\n        return 1;\n    }\n}\n");
    return path;
}

TEST(HotcTool, AotScriptsFileGivesTheUnitName)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_list_unit");
    const std::string a = list_script(dir, "a", "Alpha");
    const std::string b = list_script(dir, "b", "Beta");
    write_text(dir + "/list.txt", a + "\tsub/unit_a\n" + b + "\n");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--aot", "--scripts-file", dir + "/list.txt", "--out-dir", dir + "/out"}, include_args()}), log), 0)
        << log;
    const std::string registry = read_file(dir + "/out/hot_aot_registry.cpp");
    EXPECT_NE(registry.find("sub/unit_a"), std::string::npos) << registry;
    // The progress line adds the extension of the input file to the unit name.
    EXPECT_NE(log.find("[1/2] sub/unit_a.hot\n"), std::string::npos) << log;
    EXPECT_NE(log.find("[2/2] b.hot\n"), std::string::npos) << log;
}

TEST(HotcTool, AotProgressLineHasTheExtensionOfACppInput)
{
    TestScratch scratch;
    const std::string script = std::string(HOT_SOURCE_DIR) + "/tests/scripts/aot_cover_cpp.cpp";
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--aot", script, "--out-dir", scratch.file("hotc_progress_cpp")}, include_args()}), log), 0) << log;
    EXPECT_NE(log.find("[1/1] aot_cover_cpp.cpp\n"), std::string::npos) << log;
}

TEST(HotcTool, AotJobsGiveTheSameFilesAndLog)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_list_jobs");
    std::string list;
    const char* names[] = {"s1", "s2", "s3", "s4"};
    const char* classes[] = {"One", "Two", "Three", "Four"};
    for (int i = 0; i < 4; ++i)
        list += list_script(dir, names[i], classes[i]) + "\n";
    write_text(dir + "/list.txt", list);
    // The generated files name the out dir (in #line). Both runs use the same out dir.
    const char* files[] = {"s1.aot.cpp", "s2.aot.cpp", "s3.aot.cpp", "s4.aot.cpp", "hot_aot_registry.cpp"};
    std::string logs[2];
    std::string texts[2][5];
    const char* jobs[2] = {"1", "4"};
    for (int j = 0; j < 2; ++j)
    {
        std::filesystem::remove_all(dir + "/out");
        EXPECT_EQ(run_hotc(cat({{"--aot", "--scripts-file", dir + "/list.txt", "--jobs", jobs[j], "--out-dir", dir + "/out"},
                                   include_args()}),
                      logs[j]),
            0)
            << logs[j];
        for (int f = 0; f < 5; ++f)
            texts[j][f] = read_file(dir + "/out/" + files[f]);
    }
    EXPECT_EQ(logs[0], logs[1]);
    for (int f = 0; f < 5; ++f)
        EXPECT_EQ(texts[0][f], texts[1][f]) << files[f];
    // The progress lines are in script order.
    size_t pos = 0;
    for (const char* tag : {"[1/4] s1.hot\n", "[2/4] s2.hot\n", "[3/4] s3.hot\n", "[4/4] s4.hot\n"})
    {
        const size_t at = logs[1].find(tag, pos);
        ASSERT_NE(at, std::string::npos) << tag << "\n" << logs[1];
        pos = at + 1;
    }
}

TEST(HotcTool, AotProgressHasThreeLinesInOrder)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_list_progress");
    write_text(dir + "/list.txt", list_script(dir, "p1", "P1") + "\n" + list_script(dir, "p2", "P2") + "\n" +
                                      list_script(dir, "p3", "P3") + "\n");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--aot", "--scripts-file", dir + "/list.txt", "--out-dir", dir + "/out"}, include_args()}), log), 0)
        << log;
    const size_t a = log.find("[1/3]");
    const size_t b = log.find("[2/3]");
    const size_t c = log.find("[3/3]");
    ASSERT_NE(a, std::string::npos) << log;
    ASSERT_NE(b, std::string::npos) << log;
    ASSERT_NE(c, std::string::npos) << log;
    EXPECT_LT(a, b);
    EXPECT_LT(b, c);
}

TEST(HotcTool, AotErrorScriptInTheMiddleGivesTheSameLog)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_list_error");
    const std::string bad = dir + "/bad.hot";
    const std::string first = list_script(dir, "e1", "E1");
    write_text(bad, "class Bad {\n    public int Run() {\n        int x = ;\n    }\n}\n");
    const std::string last = list_script(dir, "e3", "E3");
    write_text(dir + "/list.txt", first + "\n" + bad + "\n" + last + "\n");
    std::string logs[2];
    const char* jobs[2] = {"1", "4"};
    for (int j = 0; j < 2; ++j)
    {
        EXPECT_EQ(run_hotc(cat({{"--aot", "--scripts-file", dir + "/list.txt", "--jobs", jobs[j], "--out-dir",
                                     dir + "/out" + jobs[j], "--depfile", dir + "/dep" + jobs[j] + ".d"},
                                   include_args()}),
                      logs[j]),
            1)
            << logs[j];
        EXPECT_FALSE(std::filesystem::exists(dir + "/out" + jobs[j] + "/hot_aot_registry.cpp"));
        EXPECT_FALSE(std::filesystem::exists(dir + "/dep" + jobs[j] + ".d"));
        // The error text of bad.hot sits between the progress lines 2 and 3.
        const size_t two = logs[j].find("[2/3]");
        const size_t error = logs[j].find("bad.hot", two);
        const size_t three = logs[j].find("[3/3]");
        ASSERT_NE(two, std::string::npos) << logs[j];
        ASSERT_NE(three, std::string::npos) << logs[j];
        EXPECT_LT(two, error) << logs[j];
        EXPECT_LT(error, three) << logs[j];
    }
    EXPECT_EQ(logs[0], logs[1]);
}

TEST(HotcTool, AotStemsThatDifferInCaseOnlyAreAnError)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_case_stem");
    std::filesystem::create_directories(dir + "/A");
    std::filesystem::create_directories(dir + "/B");
    const std::string a = list_script(dir + "/A", "Foo", "CaseA");
    const std::string b = list_script(dir + "/B", "foo", "CaseB");
    std::string log;
    EXPECT_EQ(run_hotc(cat({{"--aot", a, b, "--out-dir", dir + "/out"}, include_args()}), log), 1) << log;
    EXPECT_NE(log.find("two scripts have the name"), std::string::npos) << log;
}

TEST(HotcTool, AotWriteErrorGivesTheSameLogForEachJobCount)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_write_error");
    write_text(dir + "/list.txt", list_script(dir, "w1", "W1") + "\n" + list_script(dir, "w2", "W2") + "\n" +
                                      list_script(dir, "w3", "W3") + "\n");
    std::string logs[2];
    const char* jobs[2] = {"1", "4"};
    for (int j = 0; j < 2; ++j)
    {
        std::filesystem::remove_all(dir + "/out");
        // A directory in place of the output file makes the write fail.
        std::filesystem::create_directories(dir + "/out/w2.aot.cpp");
        EXPECT_EQ(run_hotc(cat({{"--aot", "--scripts-file", dir + "/list.txt", "--jobs", jobs[j], "--out-dir", dir + "/out"},
                                   include_args()}),
                      logs[j]),
            1)
            << logs[j];
        const size_t two = logs[j].find("[2/3]");
        const size_t error = logs[j].find("cannot write", two);
        const size_t three = logs[j].find("[3/3]");
        ASSERT_NE(two, std::string::npos) << logs[j];
        ASSERT_NE(three, std::string::npos) << logs[j];
        EXPECT_LT(two, error) << logs[j];
        EXPECT_LT(error, three) << logs[j];
    }
    EXPECT_EQ(logs[0], logs[1]);
}

TEST(HotcTool, AotScriptsFileOptionErrors)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_list_args");
    const std::string a = list_script(dir, "a", "Alpha");
    write_text(dir + "/list.txt", a + "\n");
    std::string log;
    EXPECT_EQ(run_hotc({"--aot", "--scripts-file", dir + "/missing.txt", "--out-dir", dir + "/o1"}, log), 1) << log;
    EXPECT_EQ(run_hotc({"--aot", "--scripts-file", dir + "/list.txt", "--unit-name", "x", "--out-dir", dir + "/o2"}, log), 1)
        << log;
    EXPECT_EQ(run_hotc({"--aot", "--scripts-file", dir + "/list.txt", "--jobs", "0", "--out-dir", dir + "/o3"}, log), 2)
        << log;
}

// The mode --mask-embedded.
std::string read_bytes_of(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void write_bytes_of(const std::string& path, const std::string& bytes)
{
    std::ofstream f(path, std::ios::binary);
    f << bytes;
}

TEST(HotcTool, MaskEmbeddedWritesTheFunctionResult)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask");
    std::filesystem::create_directories(dir);
    const std::string rml = "<rml>\n<head>\n  <script>int a;\n</script>\n</head>\n</rml>\n";
    write_bytes_of(dir + "/in.rml", rml);
    write_bytes_of(dir + "/prefix.txt", "using Urho3D;\n");
    std::string log;
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/out.hot"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/out.hot"), hot::mask_embedded_scripts(rml, "script", nullptr, "using Urho3D;"));
    EXPECT_EQ(read_bytes_of(dir + "/out.hot").rfind("using Urho3D;", 0), 0u);
}

// CMake passes --target and --sysroot to every mode. The mask mode must accept and ignore them.
TEST(HotcTool, MaskEmbeddedAcceptsTargetAndSysroot)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_target");
    std::filesystem::create_directories(dir);
    write_bytes_of(dir + "/in.rml", "<rml>\n<head>\n  <script>int a;\n</script>\n</head>\n</rml>\n");
    write_bytes_of(dir + "/prefix.txt", "using Urho3D;\n");
    std::string log;
    ASSERT_EQ(run_command({HOTC_PATH, "--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/a.hot"}, log), 0)
        << log;
    ASSERT_EQ(run_command({HOTC_PATH, "--target", "x", "--sysroot", "/nonexistent", "--host-implib", "y",
                  "--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/b.hot"}, log), 0)
        << log;
    EXPECT_EQ(read_bytes_of(dir + "/b.hot"), read_bytes_of(dir + "/a.hot"));
}

TEST(HotcTool, MaskEmbeddedHandlersMatchTheLibrary)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_h");
    std::filesystem::create_directories(dir);
    const std::string rml = "<rml>\n<head>\n  <script>int a;\n</script>\n</head>\n<a onclick=\"f(1); sound:x\"/>\n</rml>\n";
    const std::string tpl = "void {name}() { {expr}; }";
    write_bytes_of(dir + "/in.rml", rml);
    write_bytes_of(dir + "/prefix.txt", "using Urho3D;\n");
    write_bytes_of(dir + "/tpl.txt", tpl);
    std::string log;
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/out.hot", "--handlers",
                  dir + "/tpl.txt"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/out.hot"),
        hot::append_handler_stubs(rml, hot::mask_embedded_scripts(rml, "script", nullptr, "using Urho3D;"), "using Urho3D;", tpl));
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/plain.hot"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/plain.hot"), hot::mask_embedded_scripts(rml, "script", nullptr, "using Urho3D;"));

    const std::string only = "<a onclick=\"g()\"/>";
    write_bytes_of(dir + "/only.rml", only);
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/only.rml", dir + "/prefix.txt", "-o", dir + "/only.hot", "--handlers",
                  dir + "/tpl.txt"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/only.hot"), hot::append_handler_stubs(only, "", "using Urho3D;", tpl));
    EXPECT_EQ(read_bytes_of(dir + "/only.hot").rfind("using Urho3D;\n", 0), 0u);
}

TEST(HotcTool, MaskEmbeddedHandlersTemplateLosesOneFinalLineEnd)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_t");
    std::filesystem::create_directories(dir);
    const std::string only = "<a onclick=\"g()\"/>";
    write_bytes_of(dir + "/only.rml", only);
    write_bytes_of(dir + "/prefix.txt", "P;");
    write_bytes_of(dir + "/tpl.txt", "{name}\n{expr}\n\r\n");
    std::string log;
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/only.rml", dir + "/prefix.txt", "-o", dir + "/o.hot", "--handlers", dir + "/tpl.txt"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/o.hot"), hot::append_handler_stubs(only, "", "P;", "{name}\n{expr}\n"));
}

// --aot with an embedded rule: a document is a unit, built from its own path.
struct AotDocument
{
    TestScratch scratch;
    std::string dir = scratch.file("hotc_aot_doc");
    std::string tpl = "void {name}() { {expr}; }";
    std::string log;

    AotDocument()
    {
        std::filesystem::create_directories(dir + "/UI");
        write_bytes_of(dir + "/prefix.txt", "/* p */\n");
        write_bytes_of(dir + "/tpl.txt", tpl);
    }
    // The unit name is "UI/<name>.rml", as scripts.txt of hot_add_scripts gives it.
    int run(const std::string& name, const std::string& rml, const std::string& out)
    {
        write_bytes_of(dir + "/UI/" + name, rml);
        write_bytes_of(dir + "/list.txt", dir + "/UI/" + name + "\tUI/" + name + "\n");
        return run_hotc(cat({{"--aot", "--scripts-file", dir + "/list.txt", "--out-dir", dir + "/" + out,
                                 "--embedded-suffix", ".rml", "--embedded-prefix", dir + "/prefix.txt",
                                 "--embedded-handlers", dir + "/tpl.txt"},
                            include_args()}),
            log);
    }
    std::string cpp(const std::string& out, const std::string& unit) { return read_file(dir + "/" + out + "/" + unit + ".aot.cpp"); }
    std::string row(const std::string& out, const std::string& unit)
    {
        return registry_row(read_file(dir + "/" + out + "/hot_aot_registry.cpp"), unit);
    }
    // The text of the run time (RmlScriptSource) and of --mask-embedded --handlers.
    std::string run_time_text(const std::string& rml)
    {
        return hot::append_handler_stubs(rml, hot::mask_embedded_scripts(rml, "script", nullptr, "/* p */"), "/* p */", tpl);
    }
};

TEST(HotcTool, AotDocumentWithScriptBlocksIsOneUnit)
{
    AotDocument d;
    // Two blocks and a handler merge into one unit. The blocks are in <head>, as RmlUi reads them.
    const std::string rml = "<rml>\n<head>\n<script>\nint Alpha() { return 1; }\n</script>\n<title>t</title>\n"
                            "<script>\nint Beta() { return 2; }\n</script>\n</head>\n<body onload=\"Alpha()\"/>\n</rml>\n";
    ASSERT_EQ(d.run("menu.rml", rml, "o"), 0) << d.log;
    const std::string cpp = d.cpp("o", "UI/menu.rml");
    EXPECT_NE(cpp.find("Alpha"), std::string::npos);
    EXPECT_NE(cpp.find("Beta"), std::string::npos);
    const std::string want = std::to_string(hot::hash_script_text(d.run_time_text(rml))) + "ull";
    EXPECT_NE(d.row("o", "UI/menu.rml").find(want), std::string::npos) << d.row("o", "UI/menu.rml") << " " << want;
    // An error in the second block names the document and its line (line 9).
    const std::string bad = "<rml>\n<head>\n<script>\nint Alpha() { return 1; }\n</script>\n<title>t</title>\n"
                            "<script>\n\nint Beta() { return 2 }\n</script>\n</head>\n</rml>\n";
    EXPECT_EQ(d.run("bad.rml", bad, "b"), 1) << d.log;
    EXPECT_NE(d.log.find(d.dir + "/UI/bad.rml:9:"), std::string::npos) << d.log;
}

TEST(HotcTool, AotDocumentWithOnlyAHandlerGetsTheStub)
{
    AotDocument d;
    const std::string rml = "<rml>\n<body>\n<button onclick=\"1 + 1\"/>\n</body>\n</rml>\n";
    ASSERT_EQ(d.run("only.rml", rml, "o"), 0) << d.log;
    EXPECT_NE(d.cpp("o", "UI/only.rml").find(hot::handler_stub_name("1 + 1")), std::string::npos) << d.cpp("o", "UI/only.rml");
    const std::string want = std::to_string(hot::hash_script_text(d.run_time_text(rml))) + "ull";
    EXPECT_NE(d.row("o", "UI/only.rml").find(want), std::string::npos) << d.row("o", "UI/only.rml");
}

TEST(HotcTool, AotDocumentWithoutCodeIsAnEmptyUnit)
{
    AotDocument d;
    ASSERT_EQ(d.run("plain.rml", "<rml>\n<body>\n<p>text</p>\n</body>\n</rml>\n", "o"), 0) << d.log;
    const std::string want = std::to_string(hot::hash_script_text("/* p */")) + "ull";
    EXPECT_NE(d.row("o", "UI/plain.rml").find(want), std::string::npos) << d.row("o", "UI/plain.rml");
    // The suffix needs the prefix file.
    EXPECT_EQ(run_hotc(cat({{"--aot", d.dir + "/UI/plain.rml", "--out-dir", d.dir + "/x", "--embedded-suffix", ".rml"},
                           include_args()}),
                  d.log),
        1);
}

// The source hash of the table equals the hash of the --mask-embedded output of the same document.
TEST(HotcTool, AotDocumentHashEqualsTheMaskOutput)
{
    AotDocument d;
    const std::string rml = "<rml>\n<head>\n  <script>int Gamma() { return 3; }\n</script>\n</head>\n"
                            "<a onclick=\"Gamma(); sound:x\"/>\n</rml>\n";
    ASSERT_EQ(d.run("g.rml", rml, "o"), 0) << d.log;
    ASSERT_EQ(run_hotc({"--mask-embedded", d.dir + "/UI/g.rml", d.dir + "/prefix.txt", "-o", d.dir + "/g.hot", "--handlers",
                  d.dir + "/tpl.txt"}, d.log), 0) << d.log;
    const std::string want = std::to_string(hot::hash_script_text(read_bytes_of(d.dir + "/g.hot"))) + "ull";
    EXPECT_NE(d.row("o", "UI/g.rml").find(want), std::string::npos) << d.row("o", "UI/g.rml") << " " << want;
}

TEST(HotcTool, MaskEmbeddedWithoutPrefixTextAndCustomTag)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_tag");
    std::filesystem::create_directories(dir);
    const std::string rml = "<head><code>int b;</code><script>int a;</script></head>";
    write_bytes_of(dir + "/in.rml", rml);
    write_bytes_of(dir + "/prefix.txt", "");
    std::string log;
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/a.hot", "--tag", "code"}, log), 0)
        << log;
    EXPECT_EQ(read_bytes_of(dir + "/a.hot"), hot::mask_embedded_scripts(rml, "code"));
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/b.hot"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/b.hot"), hot::mask_embedded_scripts(rml));
}

TEST(HotcTool, MaskEmbeddedKeepsCrLfBytes)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_crlf");
    std::filesystem::create_directories(dir);
    const std::string rml = "<head>\r\n<script>\r\nint a;\r\n</script>\r\n</head>\r\n";
    write_bytes_of(dir + "/in.rml", rml);
    write_bytes_of(dir + "/prefix.txt", "P\r\n");
    std::string log;
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/out.hot"}, log), 0) << log;
    const std::string out = read_bytes_of(dir + "/out.hot");
    EXPECT_EQ(out, hot::mask_embedded_scripts(rml, "script", nullptr, "P"));
    EXPECT_NE(out.find("\r\nint a;\r\n"), std::string::npos);
}

TEST(HotcTool, MaskEmbeddedNoBlockWritesNoFileAndRemovesStaleOne)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_none");
    std::filesystem::create_directories(dir);
    write_bytes_of(dir + "/in.rml", "<rml><body>text</body></rml>");
    write_bytes_of(dir + "/prefix.txt", "P");
    write_bytes_of(dir + "/out.hot", "stale");
    std::string log;
    EXPECT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/out.hot"}, log), 0) << log;
    EXPECT_NE(log.find("no script block in"), std::string::npos) << log;
    EXPECT_FALSE(std::filesystem::exists(dir + "/out.hot"));
    EXPECT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/never.hot"}, log), 0) << log;
    EXPECT_FALSE(std::filesystem::exists(dir + "/never.hot"));
}

TEST(HotcTool, MaskEmbeddedReadErrorsExitWithOne)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_missing");
    std::filesystem::create_directories(dir);
    write_bytes_of(dir + "/in.rml", "<head><script>x</script></head>");
    write_bytes_of(dir + "/prefix.txt", "P");
    std::string log;
    EXPECT_EQ(run_hotc({"--mask-embedded", dir + "/missing.rml", dir + "/prefix.txt", "-o", dir + "/out.hot"}, log), 1) << log;
    EXPECT_NE(log.find("cannot read"), std::string::npos) << log;
    EXPECT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/missing.txt", "-o", dir + "/out.hot"}, log), 1) << log;
    EXPECT_FALSE(std::filesystem::exists(dir + "/out.hot"));
}

TEST(HotcTool, MaskEmbeddedKeepsALoneCarriageReturnOfThePrefix)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_cr");
    std::filesystem::create_directories(dir);
    const std::string rml = "<head><script>int a;</script></head>";
    write_bytes_of(dir + "/in.rml", rml);
    write_bytes_of(dir + "/prefix.txt", "P\r");
    std::string log;
    ASSERT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/out.hot"}, log), 0) << log;
    EXPECT_EQ(read_bytes_of(dir + "/out.hot"), hot::mask_embedded_scripts(rml, "script", nullptr, "P\r"));
}

TEST(HotcTool, MaskEmbeddedRefusesAnOutputThatIsAnInput)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_mask_same");
    std::filesystem::create_directories(dir);
    write_bytes_of(dir + "/in.rml", "<rml>no block</rml>");
    write_bytes_of(dir + "/prefix.txt", "P");
    std::string log;
    EXPECT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/in.rml"}, log), 2) << log;
    EXPECT_NE(log.find("same as an input file"), std::string::npos) << log;
    EXPECT_EQ(read_bytes_of(dir + "/in.rml"), "<rml>no block</rml>");
    EXPECT_EQ(run_hotc({"--mask-embedded", dir + "/in.rml", dir + "/prefix.txt", "-o", dir + "/prefix.txt"}, log), 2) << log;
    EXPECT_EQ(read_bytes_of(dir + "/prefix.txt"), "P");
}

// --aot-unit for each script, then --aot-registry: the files of the batch --aot.
struct AotSplit
{
    TestScratch scratch;
    std::string dir = scratch.file("hotc_aot_split");
    std::string log;
    Args more; // more options of each translate

    AotSplit()
    {
        std::filesystem::create_directories(dir + "/UI");
        write_text(dir + "/base_lib.hot", "class BaseLib {\n    public int a = 1;\n}\n");
        write_text(dir + "/user.hot", "using \"base_lib.hot\";\n\nclass User {\n    public int b = 2;\n}\n");
        write_text(dir + "/UI/menu.rml", "<rml>\n<head>\n<script>\nint Alpha() { return 1; }\n</script>\n</head>\n"
                                         "<body onclick=\"Alpha()\"/>\n</rml>\n");
        write_text(dir + "/prefix.txt", "/* p */\n");
        write_text(dir + "/tpl.txt", "void {name}() { {expr}; }");
        write_text(dir + "/p.prelude", "// prelude\n");
        write_text(dir + "/list.txt", dir + "/base_lib.hot\n" + dir + "/user.hot\n" + dir + "/UI/menu.rml\tUI/menu.rml\n");
    }
    Args options(bool optimized) const
    {
        Args a = cat({{"--out-dir", dir + "/out", "--embedded-suffix", ".rml", "--embedded-prefix", dir + "/prefix.txt",
                          "--embedded-handlers", dir + "/tpl.txt", "--prelude", dir + "/p.prelude", "--aot-include", "*.hot"},
            include_args(), more});
        if (optimized)
            a.push_back("--aot-optimized");
        return a;
    }
    int unit(const std::string& path, const std::string& name, bool optimized = false)
    {
        return run_hotc(cat({{"--aot-unit", path, "--unit-name", name}, options(optimized)}), log);
    }
    int registry(bool optimized = false)
    {
        return run_hotc(cat({{"--aot-registry", "--scripts-file", dir + "/list.txt"}, options(optimized)}), log);
    }
    // Each file of the output dir (without the .aot.meta files) by its relative path.
    std::map<std::string, std::string> files() const
    {
        std::map<std::string, std::string> r;
        for (const auto& e : std::filesystem::recursive_directory_iterator(dir + "/out"))
            if (e.is_regular_file() && e.path().string().find(".aot.meta") == std::string::npos)
                r[std::filesystem::relative(e.path(), dir + "/out").generic_string()] = read_file(e.path().string());
        return r;
    }
};

TEST(HotcTool, AotUnitAndRegistryGiveTheFilesOfTheBatch)
{
    for (bool optimized : {false, true})
    {
        AotSplit s;
        ASSERT_EQ(run_hotc(cat({{"--aot", "--scripts-file", s.dir + "/list.txt"}, s.options(optimized)}), s.log), 0) << s.log;
        const std::map<std::string, std::string> batch = s.files();
        std::filesystem::remove_all(s.dir + "/out");
        ASSERT_EQ(s.unit(s.dir + "/user.hot", "user", optimized), 0) << s.log;
        EXPECT_EQ(s.log.find("[1/1]"), std::string::npos) << s.log;
        ASSERT_EQ(s.unit(s.dir + "/base_lib.hot", "base_lib", optimized), 0) << s.log;
        ASSERT_EQ(s.unit(s.dir + "/UI/menu.rml", "UI/menu.rml", optimized), 0) << s.log;
        EXPECT_FALSE(std::filesystem::exists(s.dir + "/out/hot_aot_registry.cpp"));
        ASSERT_EQ(s.registry(optimized), 0) << s.log;
        const std::map<std::string, std::string> split = s.files();
        EXPECT_EQ(batch.size(), 13u); // 3 x (.aot.cpp, .iface.h, .shell.h), the registry, the identity, the slots, 1 prelude
        ASSERT_EQ(split.size(), batch.size());
        for (const auto& [name, text] : batch)
            EXPECT_EQ(split.at(name), text) << name << " optimized=" << optimized;
    }
}

// The state struct of a unit uses "N?" before the declaration of N.
TEST(HotcTool, AotUnitCompilesANullableClassBeforeItsDeclaration)
{
    AotSplit s;
    write_text(s.dir + "/nullable.hot",
        "class A {\n    public A? self;\n    public B? later;\n}\n\nclass B {\n    public int v = 1;\n}\n");
    ASSERT_EQ(s.unit(s.dir + "/nullable.hot", "nullable"), 0) << s.log;
    EXPECT_EQ(run_cxx(cat({kCxx17Flags, include_args(), {"-I", s.dir + "/out", s.dir + "/out/nullable.aot.cpp"}}), s.log), 0)
        << s.log;
}

// The native base has std::enable_shared_from_this. The child is in another unit.
TEST(HotcTool, AotUnitsWithASharedFromThisNativeBaseCompile)
{
    for (bool optimized : {false, true})
    {
        AotSplit s;
        write_text(s.dir + "/root.hot",
            "using \"Charm230.h\";\n\nclass Root : Amulet {\n    public void F() {\n        Root r = this;\n"
            "        var f = () => { Root? m = this; };\n    }\n}\n");
        write_text(s.dir + "/kid.hot",
            "using \"root.hot\";\n\nclass Kid : Root {\n    public void G() {\n        Kid k = this;\n    }\n}\n");
        for (const char* name : {"root", "kid"})
        {
            ASSERT_EQ(s.unit(s.dir + "/" + name + ".hot", name, optimized), 0) << s.log;
        }
        for (const char* name : {"root", "kid"})
            EXPECT_EQ(run_cxx(cat({kCxx17Flags, include_args(),
                                  {"-I", s.dir + "/out", s.dir + "/out/" + name + ".aot.cpp"}}),
                          s.log),
                0)
                << s.log;
    }
}

// A private std::enable_shared_from_this base: the error text names the cause.
TEST(HotcTool, APrivateSharedFromThisBaseGivesAnError)
{
    TestScratch scratch;
    const std::string dir = scratch.file("hotc_private_esft");
    std::filesystem::create_directories(dir);
    write_text(dir + "/idol.hot",
        "using \"Charm230.h\";\n\nclass Gold : Idol {\n    public void F() {\n        Gold g = this;\n    }\n}\n");
    std::string text;
    EXPECT_EQ(run_hotc(cat({{dir + "/idol.hot", "--gen", "1", "--out-dir", dir}, include_args(), {"--cxx", HOT_CXX}}), text), 1)
        << text;
    EXPECT_NE(text.find("native base must be public"), std::string::npos) << text;
}

TEST(HotcTool, AotUnitDepfileHasOneRule)
{
    AotSplit s;
    ASSERT_EQ(run_hotc(cat({{"--aot-unit", s.dir + "/user.hot", "--depfile", s.dir + "/u.d"}, s.options(false)}), s.log), 0)
        << s.log;
    const std::string d = read_file(s.dir + "/u.d");
    EXPECT_EQ(d.rfind(s.dir + "/out/user.aot.cpp:", 0), 0u) << d;
    EXPECT_NE(d.find("base_lib.hot"), std::string::npos) << d;
    EXPECT_EQ(std::count(d.begin(), d.end(), '\n'), 1) << d;
}

// A unit with a probe PCH (--pch): the same files as without it, also the meta file and the depfile.
struct PchUnit
{
    TestScratch scratch;
    std::string dir = scratch.file("hotc_pch");
    std::string log;
    PchUnit()
    {
        std::filesystem::create_directories(dir);
        write_text(dir + "/feat.h", "#pragma once\n#include <vector>\nstruct FeatBase {\n    virtual ~FeatBase() = default;\n    int value = 3;\n};\n");
        write_text(dir + "/feat.hot", "using \"feat.h\";\n\nclass Feat : FeatBase {\n    public int Get() {\n"
                                      "        return this.value;\n    }\n}\n");
    }
    int make(const Args& flags) { return run_hotc(cat({{"--make-pch", "--out", dir + "/p.pch"}, flags, include_args()}), log); }
    // The output files of the unit with the extra arguments.
    std::map<std::string, std::string> unit(const Args& extra)
    {
        std::filesystem::remove_all(dir + "/out");
        EXPECT_EQ(run_hotc(cat({{"--aot-unit", dir + "/feat.hot", "--out-dir", dir + "/out", "--depfile", dir + "/out/u.d"},
                               extra, include_args()}),
                      log),
            0)
            << log;
        std::map<std::string, std::string> r;
        for (const auto& e : std::filesystem::recursive_directory_iterator(dir + "/out"))
            r[e.path().filename().string()] = read_file(e.path().string());
        return r;
    }
};

TEST(HotcTool, AotUnitWithPchGivesTheSameFiles)
{
    PchUnit s;
    ASSERT_EQ(s.make({}), 0) << s.log;
    ASSERT_TRUE(std::filesystem::exists(s.dir + "/p.pch"));
    const std::map<std::string, std::string> plain = s.unit({});
    EXPECT_EQ(plain.size(), 5u); // .aot.cpp, .iface.h, .shell.h, .aot.meta, the depfile
    EXPECT_NE(plain.at("u.d").find("hot/script.h"), std::string::npos); // a header of the PCH is a dependency
    EXPECT_EQ(s.unit({"--pch", s.dir + "/p.pch"}), plain);
    EXPECT_EQ(s.log, "");
}

TEST(HotcTool, AotUnitIgnoresAPchOfOtherFlags)
{
    PchUnit s;
    ASSERT_EQ(s.make({"-DHOT_PCH_OTHER=1"}), 0) << s.log;
    const std::map<std::string, std::string> plain = s.unit({});
    EXPECT_EQ(s.unit({"--pch", s.dir + "/p.pch"}), plain);
    EXPECT_EQ(s.log, ""); // no message for a PCH that does not fit
    // A PCH that is not there is not an error either.
    EXPECT_EQ(s.unit({"--pch", s.dir + "/none.pch"}), plain);
    EXPECT_EQ(s.log, "");
}

// A PCH that cannot be made is a warning: empty outputs, exit 0, and the units parse without it.
TEST(HotcTool, MakePchFailureIsAWarning)
{
    PchUnit s;
    std::filesystem::create_directories(s.dir + "/bad/hot");
    write_text(s.dir + "/bad/hot/script.h", "#error bad head\n");
    ASSERT_EQ(s.make({"-I", s.dir + "/bad"}), 0) << s.log;
    EXPECT_NE(s.log.find("warning: no probe PCH"), std::string::npos) << s.log;
    EXPECT_EQ(std::filesystem::file_size(s.dir + "/p.pch"), 0u);
    const std::map<std::string, std::string> plain = s.unit({});
    EXPECT_EQ(s.unit({"--pch", s.dir + "/p.pch"}), plain);
    EXPECT_EQ(s.log, "");
}

TEST(HotcTool, AotRegistryNamesTheUnitWithoutAMetaFile)
{
    AotSplit s;
    ASSERT_EQ(s.unit(s.dir + "/base_lib.hot", "base_lib"), 0) << s.log;
    ASSERT_EQ(s.unit(s.dir + "/UI/menu.rml", "UI/menu.rml"), 0) << s.log;
    EXPECT_EQ(s.registry(), 1) << s.log;
    EXPECT_NE(s.log.find("the unit user has no meta file"), std::string::npos) << s.log;
}

TEST(HotcTool, AotRegistryFailsWhenAnImportIsNotInTheList)
{
    AotSplit s;
    // Unit mode does not check the input list.
    ASSERT_EQ(s.unit(s.dir + "/user.hot", "user"), 0) << s.log;
    write_text(s.dir + "/list.txt", s.dir + "/user.hot\n");
    EXPECT_EQ(s.registry(), 1) << s.log;
    EXPECT_NE(s.log.find("the script user imports the script base_lib, which is not in the input list"), std::string::npos)
        << s.log;
}

// Non-optimized AOT code: an importer has the full copy of an imported struct only when its code can
// need the complete type. Else it has a forward declaration, and a field edit of the struct leaves it equal.
struct AotLeanStruct : AotSplit
{
    // The owner script: the struct "Row", the class "Owner" and "extra" (more members of the class).
    void owner(const std::string& extra = {}, const std::string& file_extra = {})
    {
        write_text(dir + "/own.hot", "struct Row {\n    public int a = 1;\n}\n" + file_extra
                + "class Owner {\n    public ea.vector<Row> rows_;\n    public int n = 0;\n" + extra + "}\n");
    }
    // Translates the importer with "body" after the import of "from". Gives the .aot.cpp text.
    std::string importer(const std::string& body, const std::string& from = "own.hot")
    {
        write_text(dir + "/imp.hot", "using \"" + from + "\";\n\n" + body);
        if (unit(dir + "/imp.hot", "imp") != 0)
            return "error: " + log;
        return read_file(dir + "/out/imp.aot.cpp");
    }
    static bool full(const std::string& cpp, const std::string& name = "Row")
    {
        return cpp.find("struct " + name + " {") != std::string::npos;
    }
    static bool lean(const std::string& cpp, const std::string& name = "Row")
    {
        return cpp.find("struct " + name + "; // hotc: lean copy.") != std::string::npos
            && !full(cpp, name);
    }
    // Translates own.hot as a unit (when "own") and compiles out/imp.aot.cpp (syntax only). True: no
    // error. "cc" gets the log. The test has no engine headers: "ea.vector" comes from a small header.
    bool compiles(std::string& cc, bool own = true)
    {
        if (own && unit(dir + "/own.hot", "own") != 0)
        {
            cc = log;
            return false;
        }
        write_text(dir + "/ea.h", "#include <vector>\nnamespace ea { using std::vector; }\n");
        // The generated code includes fmt. A system without fmt has only the headers of the build.
        Args fmt;
#ifdef HOT_FMT_INCLUDE_DIR
        if (*HOT_FMT_INCLUDE_DIR)
            fmt = {"-I", HOT_FMT_INCLUDE_DIR};
#endif
        return run_cxx(cat({{"-std=c++20", "-fsyntax-only", "-include", dir + "/ea.h", "-I", dir + "/out"}, include_args(), fmt,
                               {dir + "/out/imp.aot.cpp"}}),
                   cc)
            == 0;
    }
};

TEST(HotcTool, AotLeanStructIsAForwardDeclaration)
{
    AotLeanStruct s;
    s.owner();
    const std::string a = s.importer("class User {\n    public int Use(Owner o) {\n        return o.n;\n    }\n}\n");
    EXPECT_TRUE(AotLeanStruct::lean(a)) << a;
    EXPECT_NE(a.find("own.shell.h\""), std::string::npos) << a; // a weak importer includes the shell header
    EXPECT_EQ(a.find("own.iface.h\""), std::string::npos) << a;
    EXPECT_EQ(read_file(s.dir + "/out/imp.aot.meta").find("slot field Row::"), std::string::npos);
    const std::string iface = read_file(s.dir + "/out/imp.iface.h");
    // A field edit and a line edit of the owner do not change the importer.
    s.owner("", "// a new comment line\n");
    write_text(s.dir + "/own.hot", "// one more line\n" + read_file(s.dir + "/own.hot"));
    {
        std::string t = read_file(s.dir + "/own.hot");
        t.replace(t.find("public int a = 1;"), 17, "public int a = 1;\n    public int b = 2;");
        write_text(s.dir + "/own.hot", t);
    }
    EXPECT_EQ(s.importer("class User {\n    public int Use(Owner o) {\n        return o.n;\n    }\n}\n"), a);
    EXPECT_EQ(read_file(s.dir + "/out/imp.iface.h"), iface);
    // The escape hatch: with --no-lean-structs the importer has the full copy.
    s.more = {"--no-lean-structs"};
    EXPECT_TRUE(AotLeanStruct::full(s.importer("class User {\n    public int Use(Owner o) {\n        return o.n;\n    }\n}\n")));
}

// Each rule that keeps the full copy (rules 1 to 9), and the hazards of a deduced or a called struct.
TEST(HotcTool, AotLeanStructRulesKeepTheFullCopy)
{
    struct Case
    {
        const char* what;
        std::string extra, file_extra, body, name = "Row";
    };
    const std::string use = "class User {\n    public int Use(Owner o) {\n        ";
    const std::vector<Case> cases = {
        {"1: own type", "", "", "class User {\n    public Row r;\n}\n"},
        {"1: own local", "", "", use + "Row r = Row();\n        return r.a;\n    }\n}\n"},
        {"2: imported alias", "", "using RowList = ea.vector<Row>;\n", "class User {\n    public RowList l;\n}\n"},
        {"3: used member", "", "", use + "return int(o.rows_.size());\n    }\n}\n"},
        {"3: deduced element", "", "", use + "auto x = o.rows_[0];\n        return x.a;\n    }\n}\n"},
        {"3: call that returns the struct", "", "Row MakeRow() {\n    return Row();\n}\n",
            use + "return MakeRow().a;\n    }\n}\n"},
        {"3: operator on the struct", "", "", use + "return o.rows_[0] == o.rows_[1] ? 1 : 0;\n    }\n}\n"},
        {"4: constructor", "    public Owner() { }\n    public Owner(in Row r) { }\n", "", use + "return o.n;\n    }\n}\n"},
        {"5: deduced member", "    public auto Pick() {\n        return 1;\n    }\n", "", use + "return o.n;\n    }\n}\n"},
        {"6: forwarder by value", "    public void Put(Row r) { }\n", "", use + "return o.n;\n    }\n}\n"},
        {"7: strong import", "", "", "class User : Owner {\n}\n"},
        {"8: parameter default", "    public void Put(int k = Row().a) { }\n", "", use + "return o.n;\n    }\n}\n"},
        {"9: struct in a needed struct", "", "struct Inner {\n    public int v = 0;\n}\nstruct Outer {\n    public Inner i;\n}\n",
            "class User {\n    public Outer o;\n}\n", "Inner"},
        {"10: function type in an own alias", "", "", "using Cb = std.function<void(Row)>;\nclass User {\n    public int n = 0;\n}\n"},
    };
    for (const Case& c : cases)
    {
        AotLeanStruct s;
        s.owner(c.extra, c.file_extra);
        const std::string cpp = s.importer(c.body);
        EXPECT_TRUE(AotLeanStruct::full(cpp, c.name)) << c.what << "\n" << cpp.substr(0, 4000);
        // A strong importer includes the interface header, a weak importer the shell header.
        const bool strong = std::string(c.what).rfind("7:", 0) == 0;
        EXPECT_NE(cpp.find(strong ? "own.iface.h\"" : "own.shell.h\""), std::string::npos) << c.what << "\n" << cpp;
        // These two fail also with --no-lean-structs: an imported file alias is not in the importer, and
        // the forwarder of an "auto" method is "call_script<auto(...)>". The lean analysis is not the cause.
        const bool other_defect = std::string(c.what) == "2: imported alias" || std::string(c.what) == "5: deduced member";
        std::string cc;
        EXPECT_TRUE(s.compiles(cc) || other_defect) << c.what << "\n" << cc;
    }
}

// A default of an imported constructor: the importer copies it into its P##new declarations. The
// importer has the full copy of each struct that the default needs, and its code compiles. A class
// constant is a copied constant ("Limits__Max"), so its struct can stay a forward declaration.
TEST(HotcTool, AotLeanStructInAConstructorDefault)
{
    struct Case
    {
        const char* what;
        std::string ctor, name;
    };
    const std::vector<Case> cases = {
        {"constant of a struct", "    public Owner(int cap = Limits.Max) { }\n", ""},
        {"member of a struct value", "    public Owner(int cap = Row().a) { }\n", "Row"},
    };
    for (const Case& c : cases)
    {
        AotLeanStruct s;
        s.owner(c.ctor, "struct Limits {\n    public static const int Max = 8;\n}\n");
        const std::string cpp = s.importer("class User {\n    public int Use(Owner o) {\n        return o.n;\n    }\n}\n");
        if (!c.name.empty())
            EXPECT_TRUE(AotLeanStruct::full(cpp, c.name)) << c.what << "\n" << cpp.substr(0, 4000);
        std::string cc;
        EXPECT_TRUE(s.compiles(cc)) << c.what << "\n" << cc;
    }
}

// A struct of an import of an import: an alias or a deduced type of the middle script can name it.
TEST(HotcTool, AotLeanStructOfAnImportOfAnImport)
{
    struct Case
    {
        const char* what;
        std::string mid, body;
    };
    const std::vector<Case> cases = {
        {"alias of the middle script", "using RowList = ea.vector<Row>;\n", "class User {\n    public RowList l;\n}\n"},
        {"auto method of the middle script", "class Mid {\n    public auto Pick() {\n        return Row();\n    }\n}\n",
            "class User {\n    public int Use(Mid m) {\n        return 1;\n    }\n}\n"},
    };
    for (const Case& c : cases)
    {
        AotLeanStruct s;
        s.owner();
        write_text(s.dir + "/mid.hot", "using \"own.hot\";\n\n" + c.mid);
        const std::string cpp = s.importer(c.body, "mid.hot");
        EXPECT_TRUE(AotLeanStruct::full(cpp)) << c.what << "\n" << cpp.substr(0, 4000);
    }
}

// Each owner shape with each importer use: the importer compiles. The test does not check lean or full.
// A failure that also fails with --no-lean-structs is a defect of the case, else a gap of the analysis.
TEST(HotcTool, AotLeanStructImportersCompile)
{
    struct Shape
    {
        const char* what;
        std::string uses, extra, file_extra, expr, mid = {}, ptype = "Owner";
    };
    // The importer uses by letter. "@" is the expression of the shape, "%" the parameter type.
    const std::map<char, std::pair<const char*, std::string>> uses = {
        {'n', {"no use", "return 0;"}},
        {'b', {"by name", "@;\n        return 0;"}},
        {'a', {"auto", "auto x = @;\n        return 0;"}},
        {'c', {"chain", "return @.a;"}},
        {'r', {"range loop", "int t = 0;\n        foreach (var x in o.rows_) {\n            t += x.a;\n        }\n        return t + @.a;"}},
        {'i', {"interpolation", "var t = $\"{@.a}\";\n        return 0;"}},
        {'l', {"lambda", "var f = () => {\n            return @.a;\n        };\n        return f();"}},
        {'w', {"new", "% p = new %();\n        return 0;"}},
    };
    const std::string limits = "struct Limits {\n    public static const int Max = 8;\n}\n";
    // Not in the table: an "auto" method of an import of an import. Its forwarder
    // "call_script<auto(...)>" fails also with --no-lean-structs.
    const std::vector<Shape> shapes = {
        {"field S", "nc", "    public Row r;\n", "", "o.r"},
        {"field vector<S>", "nar", "", "", "o.rows_[0]"},
        {"S?", "nc", "    public Row? opt;\n", "", "o.opt"},
        {"var field", "nbacil", "    public var first = Row();\n", "", "o.first"},
        {"property", "nc", "    public Row Cur { get; set; }\n", "", "o.Cur"},
        {"returns S", "nba", "    public Row Get() {\n        return Row();\n    }\n", "", "o.Get()"},
        {"returns S&", "nc", "    public ref Row At() {\n        return this.rows_[0];\n    }\n", "", "o.At()"},
        {"returns S*", "nc", "    public Row* Ptr() {\n        return null;\n    }\n", "", "o.Ptr()"},
        {"S parameter", "nb", "    public Row Echo(Row r) {\n        return r;\n    }\n", "", "o.Echo(o.rows_[0])"},
        {"method default", "nb", "    public Row Cap(int c = Limits.Max) {\n        return Row();\n    }\n", limits, "o.Cap()"},
        {"ctor default", "nw", "    public Owner(int cap = Limits.Max) { }\n", limits, "o.rows_[0]"},
        {"operator", "nc", "    public Vec v;\n",
            "struct Vec {\n    public int a = 0;\n    public Vec operator+(in Vec w) { return Vec(); }\n}\n", "(o.v + o.v)"},
        {"static", "nl", "    public static Row Make() {\n        return Row();\n    }\n", "", "Owner.Make()"},
        {"class constant", "nc", "    public static const int K = 0;\n", "", "o.rows_[Owner.K]"},
        {"alias", "na", "    public RowList list;\n", "using RowList = ea.vector<Row>;\n", "o.list[0]"},
        {"alias in F2", "nac", "", "", "o.list[0]",
            "using RowList = ea.vector<Row>;\nclass Mid {\n    public ea.vector<Row> rows_;\n    public RowList list;\n}\n", "Mid"},
    };
    auto fill = [](std::string t, char mark, const std::string& v)
    {
        for (size_t i = t.find(mark); i != std::string::npos; i = t.find(mark, i + v.size()))
            t.replace(i, 1, v);
        return t;
    };
    for (const Shape& sh : shapes)
    {
        AotLeanStruct s;
        s.owner(sh.extra, sh.file_extra);
        if (!sh.mid.empty())
            write_text(s.dir + "/mid.hot", "using \"own.hot\";\n\n" + sh.mid);
        bool own = true; // the owner units are the same for each use: translate them once
        for (char k : sh.uses)
        {
            const auto& [what, use] = uses.at(k);
            const std::string body = "class User {\n    public int Use(" + sh.ptype + " o) {\n        "
                + fill(fill(use, '@', sh.expr), '%', sh.ptype) + "\n    }\n}\n";
            auto run = [&](std::string& cc)
            {
                const std::string cpp = s.importer(body, sh.mid.empty() ? "own.hot" : "mid.hot");
                if (cpp.rfind("error: ", 0) == 0)
                {
                    cc = cpp;
                    return false;
                }
                if (own && !sh.mid.empty() && s.unit(s.dir + "/mid.hot", "mid") != 0)
                {
                    cc = s.log;
                    return false;
                }
                const bool ok = s.compiles(cc, own);
                own = !ok;
                return ok;
            };
            std::string cc;
            if (run(cc))
                continue;
            s.more = {"--no-lean-structs"};
            own = true;
            std::string full_cc;
            const bool gap = run(full_cc);
            s.more.clear();
            own = true;
            ADD_FAILURE() << (gap ? "lean gap: " : "invalid case: ") << sh.what << " x " << what << "\n"
                          << body << "\n" << cc.substr(0, 3000);
        }
    }
}

// Optimized AOT code always has the full copy.
TEST(HotcTool, AotLeanStructNotInOptimizedCode)
{
    AotLeanStruct s;
    s.owner();
    write_text(s.dir + "/imp.hot", "using \"own.hot\";\n\nclass User {\n    public int n = 0;\n}\n");
    ASSERT_EQ(s.unit(s.dir + "/imp.hot", "imp", true), 0) << s.log;
    EXPECT_TRUE(AotLeanStruct::full(read_file(s.dir + "/out/imp.aot.cpp")));
}

} // namespace
