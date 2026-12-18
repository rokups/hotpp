// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The backend interface: it turns script source into a loadable Module.
//
// The Loader does not know how a Module is made. A backend can run an external
// compiler (ClangFilesBackend) or compile in the process (JitBackend).
// The CMake options HOT_ENABLE_CLANG_FILES and HOT_ENABLE_JIT decide which backends the build has.
// The program chooses one at run time (make_default_backend).
// A library that the tool hotc made ahead of time needs no backend: call
// module_from_library (module.h) and give the Module to the Loader.
#pragma once

#include "hot/module.h"
#include "hot/vfs.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hot
{

struct ScriptSource
{
    std::string name; // the script name or path; the diagnostics and "#line" use it
    std::string text; // the content of the script
    // The imported scripts ("using "parent.hot";"), as the path in the "using" line and the text.
    // One generation holds them all (design 4.10). A path that is not here is read from disk.
    std::vector<std::pair<std::string, std::string>> modules = {};
    // The unit name of the script (doc/module-level.md, "Unit names"). The backend gives it to the
    // translator and sets Module::unit to it. Empty: the translator uses the stem of "name", and
    // Module::unit stays empty.
    std::string unit = {};
};

// Reload: the new generation continues the slot numbering of the earlier generations.
// Fresh: the load ignores the slot state of the earlier generations (the backend does not read
// the slots file, and the slot numbering starts empty). It builds a new library with a new name,
// so it never overwrites a library that the process still maps. A full reload uses it
// (the host calls Loader::reset first).
enum class LoadMode
{
    Reload,
    Fresh
};

// The hits and the misses of the object cache of a backend (counted since the backend started),
// and the same for the translate cache.
struct CacheStats
{
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t translate_hits = 0;
    uint64_t translate_misses = 0;
    uint64_t module_hits = 0; // the linked modules
    uint64_t module_misses = 0;
};

// A load in two phases. Backend::begin_load makes it. The first phase (begin_load) does the work
// that must run in order: the translation and the slot state. The second phase (compile) is the
// slow build. The last phase (finish) opens the library and makes the Module.
//
// Thread contract:
//  - begin_load, begin_load_many and finish run one at a time, on one thread.
//  - begin_load_many can translate on build_jobs() threads. It returns when all are done.
//  - The unit names of one begin_load_many call are different. The backend does not check the
//    import order: an import can be in the same call as its importer.
//  - A host hot::FileSystem must permit parallel read calls. A TranslatorSession permits parallel
//    translate calls.
//  - compile runs on any thread. Many compile calls can run at the same time.
//  - Do not call Loader::commit_pending, seed_slots, revert_slots or set_preludes between the
//    first begin_load (or begin_load_many) and the last finish.
//  - A PendingLoad does not outlive its backend.
class PendingLoad
{
public:
    virtual ~PendingLoad() = default;
    // The result of the first phase, without the module: error, reason, dependencies, iface_hash
    // and import_hashes.
    LoadResult head;
    // False when the first phase failed (head.error is not empty).
    bool ok = true;
    // The cost of compile, as a size in bytes (the generated C++ text, else the source text). Zero
    // means unknown. run_compiles starts the units with the largest cost first.
    size_t cost = 0;
    // The slow build. The default does nothing.
    virtual void compile() {}
    // Makes the result. Call it after compile. The result has the module when the load succeeds.
    virtual LoadResult finish() = 0;
};

class Backend
{
public:
    virtual ~Backend() = default;
    // Starts a load in two phases (see PendingLoad). The default calls load, keeps the result, and
    // finish returns it.
    virtual std::unique_ptr<PendingLoad> begin_load(
        const ScriptSource& source, uint32_t generation, LoadMode mode = LoadMode::Reload);
    // Starts the loads of many scripts. It gives one entry for each source, in the order of the
    // sources, and no entry is null. The default calls begin_load in a loop on the calling thread.
    // A unit that throws gives a failed entry (ok false, head.error, reason CompileError). A backend
    // can translate the units in parallel (ClangFilesBackend). The thread contract is at PendingLoad.
    virtual std::vector<std::unique_ptr<PendingLoad>> begin_load_many(
        const std::vector<ScriptSource>& sources, uint32_t generation, LoadMode mode = LoadMode::Reload);
    // Makes the Module of one script for one generation. On failure the result has
    // an error text with the compiler diagnostics and a "reason". It does not touch the live
    // generation. It does not write the slot state: the Module has an "on_accept" callback that
    // writes it, and the Loader calls the callback when the module is live.
    // Threads: load can run on a worker thread while the old code runs on other threads. Run one
    // load at a time for each backend. Do not run Loader::commit_pending or Loader::load during a
    // load: they call "on_accept", and load reads the slot state. The library of the script opens
    // on the thread of the call, so its static initializers run on that thread.
    virtual LoadResult load(const ScriptSource& source, uint32_t generation, LoadMode mode = LoadMode::Reload) = 0;
    virtual const char* name() const = 0;

    // Starts cold work in the background before the first load. The host calls it once at start,
    // with the sources that it will load first. The default does nothing. The call returns at once.
    virtual void prewarm(const std::vector<ScriptSource>& sources) { (void)sources; }

    // Gives the backend the slot and signature manifest of the AOT scripts (AotTable::slots), so
    // the next generation keeps the slot numbers of the AOT code. Call it before the first load.
    // The rule: the backend keeps its slot state only when the state has every line of the text
    // (see slots_cover). Such a state comes from a later generation of the same scripts. Else the
    // backend takes the text, because the state is empty or stale (for example a file of an
    // earlier run). The default does nothing.
    virtual void seed_slots(const std::string& text) { (void)text; }

    // Gives the signature lines of the AOT code back to the slot state. Loader::revert_unit calls
    // it at the commit, with the AOT slot lines of the classes of the reverted unit. The backend
    // learns an override only in on_accept, and a revert has no such callback of the backend. So
    // without this call the state still has the signatures of the override, and a later override
    // that has the same signatures emits no key for them (see slots_revert). The default does nothing.
    virtual void revert_slots(const std::string& text) { (void)text; }

    // Replaces the preludes (name and text) for the next loads. A host calls it when a prelude
    // file changes, and then loads its scripts again. Do not call it during a load. Return false
    // when the backend has no preludes: the default does nothing.
    virtual bool set_preludes(std::vector<std::pair<std::string, std::string>> preludes)
    {
        (void)preludes;
        return false;
    }

    // The statistics of the object cache. All zero when the backend has no cache or the cache is
    // off. A thread can call it during a load. The default returns zeros.
    virtual CacheStats cache_stats() const { return {}; }
};

// The upper limit of the default number of jobs. HOT_JOBS can set a higher value.
constexpr unsigned kDefaultMaxJobs = 16;

// The memory that one compile job can use, an estimate for a unit with the engine headers.
constexpr unsigned long long kJobMemoryBytes = 1ull << 30;

// The job cap from the free memory: available_bytes / kJobMemoryBytes, from 1 to kDefaultMaxJobs.
// 0 means "not known" and gives kDefaultMaxJobs.
unsigned memory_job_cap(unsigned long long available_bytes);
// The cap from the free memory of this machine (MemAvailable of /proc/meminfo). Other systems:
// kDefaultMaxJobs.
unsigned memory_job_cap();

// The number of parallel build jobs. It reads the environment variable HOT_JOBS. A valid value of
// 1 or more wins. A value that is not set, not valid or 0 gives
// min(max(1, hardware threads), memory_job_cap()). The minimum is 1. On Windows it returns 1.
unsigned build_jobs();

// The job count of a compile phase with this many units. It is the unit count when the count is
// not more than the hardware threads and not above the memory based cap (memory_job_cap()). Else,
// and for one unit, it is build_jobs(). HOT_JOBS overrides it. The minimum is 1.
unsigned build_jobs_for(size_t units);
unsigned build_jobs_for(size_t units, unsigned hardware, unsigned cap);

// Runs compile() of each entry. It uses min(jobs, count) jobs: the caller thread and jobs - 1
// started threads. One entry or one job runs on the caller thread, with no new thread. It catches
// each exception and joins all threads on every path. It returns one error text for each entry:
// empty when the compile succeeds.
std::vector<std::string> run_compiles(std::vector<PendingLoad*>& pending, unsigned jobs);

// Replaces each line "sig Cls::fn Sig" of "state" with the line of "aot" for the same function.
// Other lines of "state" stay, so the slot numbers of the methods that an override added stay.
inline std::string slots_revert(const std::string& state, const std::string& aot)
{
    auto name_of = [](const std::string& line)
    {
        const size_t sp = line.find(' ', 4);
        return line.rfind("sig ", 0) == 0 && sp != std::string::npos ? line.substr(4, sp - 4) : std::string();
    };
    std::vector<std::pair<std::string, std::string>> aot_sigs; // function, line
    for (size_t pos = 0; pos < aot.size();)
    {
        size_t eol = aot.find('\n', pos);
        if (eol == std::string::npos)
            eol = aot.size();
        const std::string line = aot.substr(pos, eol - pos);
        pos = eol + 1;
        if (std::string n = name_of(line); !n.empty())
            aot_sigs.emplace_back(std::move(n), line);
    }
    std::string out;
    for (size_t pos = 0; pos < state.size();)
    {
        size_t eol = state.find('\n', pos);
        const bool last = eol == std::string::npos;
        if (last)
            eol = state.size();
        std::string line = state.substr(pos, eol - pos);
        pos = eol + 1;
        if (const std::string n = name_of(line); !n.empty())
            for (const auto& [fn, aot_line] : aot_sigs)
                if (fn == n)
                {
                    line = aot_line;
                    break;
                }
        out += line;
        if (!last)
            out += '\n';
    }
    return out;
}

// Merges the slot state "next" of one translation into "state". "base" is the slot state that the
// translation read (empty for a fresh load). Lines that the translation did not change stay as "state"
// has them, so the lines of other units stay. A line with a known key keeps its position. A new key
// goes at the end. Every writer of the slot state uses it.
inline std::string slots_merge(const std::string& state, const std::string& base, const std::string& next)
{
    struct Line
    {
        int kind; // 0: "Cls::fn gen", 1: "sig Cls::fn Sig", 2: "field Cls::name type"
        std::string key, text;
    };
    using Lines = std::vector<Line>;
    auto parse = [](const std::string& text)
    {
        Lines lines;
        for (size_t pos = 0; pos < text.size();)
        {
            size_t eol = text.find('\n', pos);
            if (eol == std::string::npos)
                eol = text.size();
            const std::string line = text.substr(pos, eol - pos);
            pos = eol + 1;
            const int kind = line.rfind("sig ", 0) == 0 ? 1 : line.rfind("field ", 0) == 0 ? 2 : 0;
            if (!line.empty())
                lines.push_back({kind, line.substr(0, line.find(' ', kind == 0 ? 0 : kind == 1 ? 4 : 6)), line});
        }
        return lines;
    };
    auto find = [](Lines& lines, const std::string& key)
    { return std::find_if(lines.begin(), lines.end(), [&](const Line& l) { return l.key == key; }); };
    // For a manifest line only. The class name can hold "::".
    auto cls = [](const Line& l) { return l.key.substr(0, l.key.rfind("::")); };
    auto has_class = [&](const Lines& lines, const std::string& name)
    { return std::any_of(lines.begin(), lines.end(), [&](const Line& l) { return l.kind == 0 && cls(l) == name; }); };
    Lines out = parse(state), was = parse(base), now = parse(next);
    // A fresh load (no "base") drops the old manifest lines of each class that "next" has, and their
    // "sig" lines.
    if (base.empty())
    {
        std::vector<std::string> gone;
        for (const Line& l : out)
            if (l.kind == 0 && has_class(now, cls(l)) && find(now, l.key) == now.end())
                gone.insert(gone.end(), {l.key, "sig " + l.key});
        auto old = [&](const Line& l) { return std::find(gone.begin(), gone.end(), l.key) != gone.end(); };
        out.erase(std::remove_if(out.begin(), out.end(), old), out.end());
    }
    // The translation drops a line on purpose. A "sig" line stays: an importer does not repeat the
    // "sig" lines of the unit that it imports. The same is true for all manifest lines of a class.
    // shortcut: a class that loses all methods at the same generation keeps its manifest lines.
    for (const Line& b : was)
    {
        if (find(now, b.key) != now.end() || b.kind == 1 || (b.kind == 0 && !has_class(now, cls(b))))
            continue;
        if (auto it = find(out, b.key); it != out.end() && it->text == b.text)
            out.erase(it);
    }
    for (const Line& n : now)
    {
        if (auto it = find(was, n.key); it != was.end() && it->text == n.text)
            continue;
        if (auto it = find(out, n.key); it != out.end())
            *it = n;
        else
            out.push_back(n);
    }
    // The order of the manifest lines gives the slot numbers of the new code, so the lines of "next"
    // get the order of "next". Only a line that is out of order moves. A line that "next" does not
    // have never moves.
    size_t cursor = 0;
    for (const Line& n : now)
    {
        if (n.kind != 0)
            continue;
        const auto it = find(out, n.key);
        if (it == out.end())
            continue;
        const size_t at = static_cast<size_t>(it - out.begin());
        if (at >= cursor)
        {
            cursor = at + 1;
            continue;
        }
        std::rotate(it, it + 1, out.end());
        cursor = out.size();
    }
    std::string text;
    for (int kind = 0; kind < 3; ++kind)
        for (const Line& l : out)
            if (l.kind == kind)
                text += l.text + '\n';
    return text;
}

// True when every non-empty line of "have" is a line of "text". The backends use it in seed_slots.
inline bool slots_cover(const std::string& text, const std::string& have)
{
    std::vector<std::string> lines;
    for (size_t pos = 0; pos < text.size();)
    {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos)
            eol = text.size();
        lines.push_back(text.substr(pos, eol - pos));
        pos = eol + 1;
    }
    for (size_t pos = 0; pos < have.size();)
    {
        size_t eol = have.find('\n', pos);
        if (eol == std::string::npos)
            eol = have.size();
        const std::string line = have.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && std::find(lines.begin(), lines.end(), line) == lines.end())
            return false;
    }
    return true;
}

// The backends that make_default_backend can return.
//   Auto:       the environment variable HOT_BACKEND ("jit" or "files") when it is set. Else the
//               clang files backend when the build has it, else the JIT backend.
//   ClangFiles: the clang files backend (CMake option HOT_ENABLE_CLANG_FILES).
//   Jit:        the JIT backend (CMake option HOT_ENABLE_JIT).
enum class BackendKind
{
    Auto,
    ClangFiles,
    Jit
};

// True when the build has the backend. Auto is true when the build has at least one backend.
bool backend_available(BackendKind kind);

// The backend that the run-time choice selects (BackendKind::Auto, see above).
// It throws std::runtime_error when the backend is not in the build or the variable is wrong.
std::unique_ptr<Backend> make_default_backend();

// Additions to the build-time defaults of make_default_backend.
struct DefaultBackendOptions
{
    std::vector<std::string> include_dirs; // after HOT_DEFAULT_INCLUDES
    std::vector<std::string> extra_flags;  // after HOT_DEFAULT_CXXFLAGS
    // The file system of the host for the script imports and the "using "x.h";" headers. Null: the
    // disk only. For each directory the backend asks this file system first and then the disk.
    // It must be thread safe (hot/vfs.h).
    std::shared_ptr<hot::FileSystem> fs;
    // The preludes of the host (stub-only scripts), as name and text. The translator reads them
    // before each script, in this order (hotc::TranslateOptions::preludes).
    std::vector<std::pair<std::string, std::string>> preludes;
    // The backend to make. An explicit value wins over the environment variable HOT_BACKEND.
    BackendKind kind = BackendKind::Auto;
    // The C++ standard of the scripts, for example "c++20" for "async" scripts. Empty: the
    // standard of the host (hot::cxx_std_name()).
    std::string std_version;
    // The work directory of the clang files backend (the .cpp and .so files). Empty: the default
    // directory of the build. The backend makes the sub-directory "p<pid>" in it, so two processes
    // can use the same directory. The backend owns "<work_dir>/p<pid>". It removes the directory at
    // start and at exit, so do not keep files there. A crash can leave stale "p<pid>" directories.
    // The JIT backend ignores it.
    std::string work_dir;
    // The directory of the cache: a restart of the host reuses the object files of the unchanged
    // scripts (clang files backend) and the translate output (both backends). Empty: no cache. The
    // environment variable HOT_CACHE_DIR overrides it. HOT_CACHE=0 turns the cache off. The JIT
    // backend has the translate cache in "<cache_dir>/tr" and the JIT objects in
    // "<cache_dir>/jit" (Linux only).
    std::string cache_dir;
    // The directory where the clang files backend writes "compile_commands.json" for the IDE
    // plugins (hot-ls, clangd). The entries name the generated .cpp files in the cache. It needs
    // cache_dir. Empty: no database. The environment variable HOT_COMPILE_COMMANDS_DIR overrides
    // it. An empty value of the variable turns the database off. The JIT backend ignores it.
    std::string compile_commands_dir;
};
std::unique_ptr<Backend> make_default_backend(const DefaultBackendOptions& options);

} // namespace hot
