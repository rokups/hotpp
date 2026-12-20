// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the facts cache on the disk (TranslateOptions::facts_cache_dir).
//
// A new session is a new process. A loaded entry must give the same output as a parse, and a
// changed, new or bad file must give a parse.
#include "hot/hotc_lib.h"
#include "session_disk.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <string_view>
#include <string>
#include <thread>
#include <vector>

using namespace translator_test;

namespace
{

const std::string kPanelScript = "using \"w.h\";\nclass Bar : Panel {\n    public override void Layout(int w) { }\n}\n";

hotc::TranslateOptions cached(const TempDir& dir, const TempDir& cache, const std::string& script)
{
    hotc::TranslateOptions o = temp_options(dir, script);
    o.facts_cache_dir = cache.path().string();
    return o;
}

// The one facts file of the cache directory, or an empty path.
fs::path facts_path(const TempDir& cache)
{
    fs::path found;
    int n = 0;
    for (const auto& f : fs::directory_iterator(cache.path()))
    {
        found = f.path();
        ++n;
    }
    return n == 1 && found.extension() == ".facts" ? found : fs::path();
}

// The parses of one translate in a new session, and the output.
int parses(const hotc::TranslateOptions& o, std::string* cpp = nullptr)
{
    hotc::TranslatorSession session;
    const hotc::TranslateResult r = hotc::translate(o, session);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    if (cpp)
        *cpp = r.cpp;
    return session.parse_count();
}

} // namespace

TEST(FactsCache, SecondProcessDoesNotParse)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateOptions o = cached(dir, cache, widget_script("Update(float dt)", "override "));
    std::string first, second;
    EXPECT_EQ(parses(o, &first), 1);
    ASSERT_FALSE(facts_path(cache).empty());
    EXPECT_EQ(parses(o, &second), 0);
    EXPECT_EQ(first, second);
    EXPECT_EQ(first, hotc::translate(temp_options(dir, widget_script("Update(float dt)", "override "))).cpp);
}

TEST(FactsCache, LoadedEntryServesADeltaParse)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    write_file(dir.path() / "w.h", kHeaderV1);
    EXPECT_EQ(parses(cached(dir, cache, widget_script("Update(float dt)", "override "))), 1);
    std::string delta;
    EXPECT_EQ(parses(cached(dir, cache, kPanelScript), &delta), 1); // Panel is a new name
    EXPECT_EQ(delta, hotc::translate(temp_options(dir, kPanelScript)).cpp);
    // The save after the delta keeps the facts of both scripts.
    EXPECT_EQ(parses(cached(dir, cache, kPanelScript)), 0);
    EXPECT_EQ(parses(cached(dir, cache, widget_script("Update(float dt)", "override "))), 0);
}

TEST(FactsCache, ChangedHeaderGivesAParse)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    write_file(dir.path() / "w.h", kHeaderV1);
    EXPECT_EQ(parses(cached(dir, cache, widget_script("Update(float dt)", "override "))), 1);
    // The same size and a new time: Update becomes Updat0, so the method is no override.
    std::string edited = kHeaderV1;
    edited.replace(edited.find("Update"), 6, "Updat0");
    write_file(dir.path() / "w.h", edited);
    fs::last_write_time(dir.path() / "w.h", fs::last_write_time(dir.path() / "w.h") + std::chrono::seconds(5));
    hotc::TranslatorSession session;
    const hotc::TranslateResult r = hotc::translate(cached(dir, cache, widget_script("Update(float dt)")), session);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(session.parse_count(), 1);
    EXPECT_NE(r.slots_out.find("Foo::Update"), std::string::npos) << r.slots_out;
}

TEST(FactsCache, NewShadowHeaderGivesAParse)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir first, second, cache;
    write_file(second.path() / "w.h", kHeaderV1);
    auto options = [&](const std::string& script)
    {
        hotc::TranslateOptions o = cached(first, cache, script);
        o.include_dirs = {first.path().string(), second.path().string()};
        return o;
    };
    EXPECT_EQ(parses(options(widget_script("Update(float dt)", "override "))), 1);
    EXPECT_EQ(parses(options(widget_script("Update(float dt)", "override "))), 0);
    write_file(first.path() / "w.h",
        "class Widget { public: virtual ~Widget() {} virtual void Draw() {} };\n"
        "class Panel { public: virtual ~Panel() {} virtual void Layout(int w) {} };\n");
    hotc::TranslatorSession session;
    const hotc::TranslateResult r = hotc::translate(options(widget_script("Update(float dt)")), session);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(session.parse_count(), 1);
    EXPECT_NE(r.slots_out.find("Foo::Update"), std::string::npos) << r.slots_out;
}

TEST(FactsCache, BadFileGivesAParse)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateOptions o = cached(dir, cache, widget_script("Update(float dt)", "override "));
    std::string good;
    EXPECT_EQ(parses(o, &good), 1);
    const fs::path file = facts_path(cache);
    ASSERT_FALSE(file.empty());
    const std::string bytes = read_file(file.string());
    // A cut file, a changed byte in the data, and bytes with no form.
    std::string flipped = bytes;
    flipped[bytes.size() * 3 / 4] ^= 0x5a;
    for (const std::string& bad : {bytes.substr(0, bytes.size() / 2), flipped, std::string(100, '\xff')})
    {
        write_file(file, bad);
        std::string out;
        EXPECT_EQ(parses(o, &out), 1);
        EXPECT_EQ(out, good);
        EXPECT_EQ(parses(o), 0); // the parse wrote a good file again
    }
}

// Writes "bytes" with a new hash trailer (see load_entry_file): only the header compare can reject them.
void write_with_sum(const fs::path& file, const std::string& bytes)
{
    const uint64_t sum = std::hash<std::string_view>{}(bytes);
    write_file(file, bytes + std::string(reinterpret_cast<const char*>(&sum), 8));
}

TEST(FactsCache, OtherExecutableStampIsAMiss)
{
    const std::string stamp = hotc::detail::exe_stamp();
    if (stamp.empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateOptions o = cached(dir, cache, widget_script("Update(float dt)", "override "));
    EXPECT_EQ(parses(o), 1);
    const fs::path file = facts_path(cache);
    std::string bytes = read_file(file.string());
    bytes.resize(bytes.size() - 8);
    write_with_sum(file, bytes);
    EXPECT_EQ(parses(o), 0); // the new trailer is good
    const size_t at = bytes.find(stamp);
    ASSERT_NE(at, std::string::npos);
    bytes[at] = bytes[at] == '1' ? '2' : '1'; // another size of the executable
    write_with_sum(file, bytes);
    EXPECT_EQ(parses(o), 1);
}

TEST(FactsCache, OtherIncludePathVariableIsAMiss)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache, extra;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateOptions o = cached(dir, cache, widget_script("Update(float dt)", "override "));
    // An empty value removes the variable (the Windows form of _putenv_s).
    const auto set = [](const std::string& value)
    {
#ifdef _WIN32
        _putenv_s("CPLUS_INCLUDE_PATH", value.c_str());
#else
        if (value.empty())
            ::unsetenv("CPLUS_INCLUDE_PATH");
        else
            ::setenv("CPLUS_INCLUDE_PATH", value.c_str(), 1);
#endif
    };
    set("");
    EXPECT_EQ(parses(o), 1);
    set(extra.path().string());
    EXPECT_EQ(parses(o), 1);
    EXPECT_EQ(parses(o), 0);
    set("");
    EXPECT_EQ(parses(o), 1);
}

namespace
{
using Entry = hotc::TranslatorSession::Impl::Entry;

// An entry with one header stamp and the fact "T::m".
void fill(Entry& e, const fs::path& header, bool system, bool stale, const char* member)
{
    hotc::detail::FileStamp f;
    f.path = header.string();
    f.mtime_ns = 1;
    f.size = 2;
    f.system = system;
    f.stale = stale;
    e.files = {f};
    e.facts["T"].known = true;
    e.facts["T"].members[member] = true;
}
} // namespace

TEST(FactsCache, StaleFactsDoNotGoToTheFile)
{
    TempDir cache;
    const std::string file = (cache.path() / "k.facts").string();
    const hotc::detail::SessionDiskHeader h = hotc::detail::disk_header("k");
    Entry stale, good, back;
    fill(stale, cache.path() / "w.h", false, true, "old");
    hotc::detail::save_entry_file(file, h, stale);
    EXPECT_FALSE(fs::exists(file)); // a stale entry is never saved
    // A file with a stale stamp (from another writer) gives no facts to a merge.
    stale.files[0].stale = false;
    hotc::detail::save_entry_file(file, h, stale);
    std::string bytes = read_file(file);
    bytes.resize(bytes.size() - 8);
    const size_t at = bytes.find("w.h") + 3 + 8 * 4 + 1 + 8 + 1 + 8 + 1; // the "stale" byte: see stamp_fields
    ASSERT_EQ(bytes[at], 0);
    bytes[at] = 1;
    write_with_sum(file, bytes);
    fill(good, cache.path() / "w.h", false, false, "new");
    hotc::detail::save_entry_file(file, h, good);
    ASSERT_TRUE(hotc::detail::load_entry_file(file, h, back));
    EXPECT_EQ(back.facts["T"].members.count("old"), 0u);
    EXPECT_EQ(back.facts["T"].members.count("new"), 1u);
}

TEST(FactsCache, NewToolchainFolderIsAMiss)
{
    // The temporary folder has fewer than 3 parts only on Linux (see system_dir_stamps); the cache is Linux-only.
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP();
    TempDir cache, sys;
    const fs::path gcc = sys.path() / "lib" / "gcc" / "triple";
    fs::create_directories(gcc / "16");
    fs::create_directories(sys.path() / "include" / "c++" / "16");
    write_file(sys.path() / "include" / "c++" / "16" / "vector", "");
    const std::string file = (cache.path() / "k.facts").string();
    const hotc::detail::SessionDiskHeader h = hotc::detail::disk_header("k");
    // The two path forms: a plain path, and the form of libclang with ".." from the GCC folder.
    const fs::path plain = sys.path() / "include" / "c++" / "16" / "vector";
    const fs::path driver = gcc / "16" / ".." / ".." / ".." / ".." / "include" / "c++" / "16" / "vector";
    for (const fs::path& header : {plain, driver})
        for (const fs::path& versions : {sys.path() / "include" / "c++", gcc})
        {
            fs::remove_all(versions / "17");
            Entry e, back;
            fill(e, header, true, false, "m");
            hotc::detail::save_entry_file(file, h, e);
            ASSERT_TRUE(hotc::detail::load_entry_file(file, h, back)) << header;
            fs::create_directories(versions / "17"); // a new version beside the used one
            fs::last_write_time(versions, fs::last_write_time(versions) + std::chrono::seconds(5));
            const bool seen = !hotc::detail::load_entry_file(file, h, back);
            EXPECT_EQ(seen, header == driver || versions != gcc) << header << " " << versions;
        }
}

TEST(FactsCache, ParallelWritersOfOneKey)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    write_file(dir.path() / "w.h", kHeaderV1);
    const std::string widget = widget_script("Update(float dt)", "override ");
    const std::string want_widget = hotc::translate(temp_options(dir, widget)).cpp;
    const std::string want_panel = hotc::translate(temp_options(dir, kPanelScript)).cpp;
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 16; ++i)
        threads.emplace_back([&, i]
        {
            const bool panel = i % 2 != 0;
            hotc::TranslatorSession session;
            const hotc::TranslateResult r = hotc::translate(cached(dir, cache, panel ? kPanelScript : widget), session);
            if (!r.ok || r.cpp != (panel ? want_panel : want_widget))
                ++wrong;
        });
    for (std::thread& t : threads)
        t.join();
    EXPECT_EQ(wrong.load(), 0);
    ASSERT_FALSE(facts_path(cache).empty()); // one file and no temporary file
    std::string out;
    EXPECT_LE(parses(cached(dir, cache, widget), &out), 1); // a lost race can lose facts
    EXPECT_EQ(out, want_widget);
    EXPECT_LE(parses(cached(dir, cache, kPanelScript), &out), 1);
    EXPECT_EQ(out, want_panel);
}

// A probe PCH (TranslateOptions::pch) that holds a header of the script directory. The system flags of
// the PCH headers come from the PCH list. A changed PCH header gives a parse in the session and from the disk.
TEST(FactsCache, PchHeaderChangeGivesAParse)
{
    if (hotc::detail::exe_stamp().empty())
        GTEST_SKIP() << "no executable stamp on this system";
    TempDir dir, cache;
    const fs::path header = dir.path() / "mv.h";
    write_file(header, "#pragma once\n#include <vector>\nnamespace mylib { template <class T> struct vec : std::vector<T> {}; }\n");
    hotc::TranslateOptions o = cached(dir, cache, "class Data {\n    public int[] items;\n}\n");
    o.preludes.emplace_back("host.prelude", "[lib(StdTypes.Vector, type=\"mylib::vec<{T}>\", header=\"<mv.h>\")];\n");
    o.pch = (dir.path() / "p.pch").string();
    hotc::TranslateOptions make = o;
    make.make_pch = true;
    make.facts_cache_dir.clear();
    hotc::translate(make);
    const std::string list = read_file(o.pch + ".txt");
    ASSERT_NE(list.find("file " + header.string() + "\n"), std::string::npos) << list;
    EXPECT_EQ(list.find("system " + header.string() + "\n"), std::string::npos); // a user header
    EXPECT_NE(list.find("\nsystem "), std::string::npos); // <vector>

    hotc::TranslatorSession session;
    const hotc::TranslateResult first = hotc::translate(o, session);
    ASSERT_TRUE(first.ok) << first.diagnostics;
    EXPECT_EQ(session.parse_count(), 1);
    EXPECT_TRUE(std::any_of(first.dependencies.begin(), first.dependencies.end(),
        [](const std::string& d) { return fs::path(d).filename() == "mv.h"; }));
    // An unchanged header keeps the session entry and the disk entry.
    EXPECT_EQ(hotc::translate(o, session).cpp, first.cpp);
    EXPECT_EQ(session.parse_count(), 1);
    EXPECT_EQ(parses(o), 0);

    write_file(header, "#pragma once\n#include <vector>\nnamespace mylib { template <class T> struct vec : std::vector<T> { int n; }; }\n");
    EXPECT_EQ(parses(o), 1); // the disk entry
    EXPECT_TRUE(hotc::translate(o, session).ok);
    EXPECT_EQ(session.parse_count(), 2); // the session entry
}
