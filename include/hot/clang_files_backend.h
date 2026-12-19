// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// ClangFilesBackend: translate in memory, write a .cpp, run an external
// compiler to make a .so, then dlopen it.
#pragma once

#include "hot/backend.h"
#include "hot/command_line.h"
#include "hot/hotc_lib.h"
#include "hot/object_cache.h"
#include "hot/translate_cache.h"

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <map>
#include <memory>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace hot
{

// One entry of a compile database (the format of clangd and CMake's compile_commands.json).
struct CompileCommandEntry
{
    std::string directory; // the working directory of the command
    std::string file; // the source file
    std::vector<std::string> arguments;
    std::string output;
};

// The union of the "#include" lines of the prefixes (the include prefix of a translated unit, or
// a PCH header). A line that is in many prefixes stays once, at its first place. The result is
// the text of a shared PCH header.
std::string union_pch_header(const std::vector<std::string>& prefixes);

struct ClangFilesOptions
{
    std::string compiler = "clang++"; // the compiler command
    std::vector<std::string> include_dirs; // for the script imports and for the compile
    std::string resource_dir; // the Clang resource dir (empty: the default)
    // The C++ standard of the compile and of the import parse, for example "c++17". Empty: the
    // standard of the host (hot::cxx_std_name() in hot/config.h).
    std::string std_version;
    // The translator cache. Empty: the backend makes its own. Share one to keep the
    // cache between backends.
    std::shared_ptr<hotc::TranslatorSession> session;
    std::vector<std::string> extra_flags; // added to the compile command
    // Own fmt code in each unit (-DFMT_HEADER_ONLY). The compile uses the fmt code of the host only
    // when the extra flags have -DFMT_SHARED, the target is ELF, HOT_FMT_HEADER_ONLY is not "1" and
    // this flag is false. The backend sets the flag (it is shared by the copies of the options) after
    // a module had an fmt symbol that the host does not export: it compiles again with the own code.
    std::shared_ptr<std::atomic<bool>> fmt_header_only;
    // Tells if the linked module at the path needs an fmt symbol that the process does not export
    // (the name goes to the second argument). Empty: the check reads the dynamic symbols of the
    // ELF file. A test sets it.
    std::function<bool(const std::string&, std::string*)> missing_fmt_symbol;
    // Tells if the host exports the fmt code. Empty: host_exports_fmt. A test sets it.
    std::function<bool()> host_fmt_probe;
    // False: the compile has no "-g". The compile is faster. The default backend sets this from
    // the environment variable HOT_DEBUG_INFO (see default_backend.cpp).
    bool debug_info = true;
    std::string work_dir = "hot_work"; // the .cpp, .o and .so files go here
    // The directory of the generated .cpp files. Empty: the work dir, with a name from the .so.
    // Non-empty: the .cpp is "<generated_dir>/<unit>.cpp" (the unit of the source, else the stem
    // of its name). The "#line" name is then the same in each run, so the .cpp text is stable.
    // Two backends that build the same unit at the same time must not share the directory, unless
    // the object cache is on (cache_dir). The cache makes the compile read a private copy.
    std::string generated_dir;
    // The directory of the object cache (hot/object_cache.h). Empty: no cache. The environment
    // variable HOT_CACHE=0 turns the cache off. With a cache and an empty generated_dir, the
    // generated_dir is "<cache_dir>/src". The cache is off for a backend whose compiler does not
    // run "--version". Many processes can share one cache directory.
    std::string cache_dir;
    // The size limit of the cache. The backend trims the cache once at its creation. The
    // environment variable HOT_CACHE_MAX_MB (in MiB) overrides it. The value 0 means no limit.
    uint64_t cache_max_bytes = 4ULL << 30;
    // The build id of the translator for the key of the translate cache (hot/translate_cache.h).
    // Empty: hotc::translator_build_id(). A test gives an other id. The translate cache is on
    // with the object cache. HOT_TRANSLATE_CACHE=0 turns only the translate cache off.
    // The cache also keeps the linked modules. HOT_LINK_CACHE=0 turns only that level off.
    std::string translator_id;
    // The build identity of the game for a mod library (TranslateOptions::build_id). Empty: none.
    std::string build_id;
    // True: each unit is a part of one mod library (hotc --mod-library). The register function of
    // the unit gets the name hot::mod_register_symbol, and the module exports no symbol.
    bool mod_member = false;
    // The directory of "compile_commands.json" for the IDE plugins (clangd, hot-ls). Empty: the
    // backend writes no database. The environment variable HOT_COMPILE_COMMANDS_DIR overrides it in
    // make_default_backend. After each good build the backend sets the entry of the unit: the
    // file is the stable "<generated_dir>/<unit>.cpp". The backend writes nothing without a
    // generated_dir. At creation it keeps the old entries whose file still exists.
    std::string compile_commands_dir;
    std::string slots_file; // empty: <work_dir>/slots.txt
    // True: the destructor of the backend removes work_dir (remove_scratch). The owner must give
    // a directory that no other backend uses.
    bool remove_work_dir_at_exit = false;
    bool strict_borrowed = true; // false: a borrowed-storage finding is a warning
    // True: the error text is the raw output of the compiler. False (the default): it speaks
    // script names (hotc::rewrite_diagnostic).
    bool raw_diagnostics = false;
    // The file system of the host for the script imports and the "using "x.h";" headers. Null: the
    // disk only. For each directory the backend asks this file system first and then the disk.
    // It must be thread safe (hot/vfs.h).
    std::shared_ptr<hot::FileSystem> fs;
    // The preludes of the host (stub-only scripts), as name and text. The translator reads them
    // before each script, in this order (hotc::TranslateOptions::preludes).
    std::vector<std::pair<std::string, std::string>> preludes;
    // The import library of the host executable (Windows). Non-empty: the link of each module DLL
    // adds it, so the module reaches the HOT_EXPORT symbols of the host (hot/runtime/hidden.h).
    std::string host_import_library;
    // The target triple of the modules ("--target="). Empty: the default target of the compiler.
    // A MinGW triple adds the libstdc++ headers of the sysroot (hot/command_line.h).
    std::string target_triple;
    std::string sysroot; // the sysroot of the modules ("--sysroot="); empty: none
    // The linker flag of the module link, for example "-fuse-ld=lld". Empty: the default linker of
    // the compiler. The backend sets it for an ELF target when the compiler finds lld. The probe
    // runs with the object cache only (the lld version is part of the compiler id of the cache).
    // A backend with no cache links with the default linker. A failed lld link runs again with the
    // default linker.
    // The environment variable HOT_LINKER=default keeps the default linker.
    std::string linker_flag;
};

class ClangFilesBackend : public Backend
{
public:
    explicit ClangFilesBackend(ClangFilesOptions options);
    ~ClangFilesBackend() override;
    // The number of writes of compile_commands.json by this backend. For tests.
    size_t compile_commands_writes() const { return compile_db_writes_; }
    size_t compile_commands_reads() const { return compile_db_reads_; }
    // The reads of the file that the prewarm thread did. For tests.
    size_t compile_commands_prewarm_reads() const { return pw_reads_; }
    // Starts the background read of the compile database (HOT_PREWARM=0 turns it off). One thread
    // runs at a time. The PCH prewarm needs the translated jobs of a load, so begin_load_many does it.
    void prewarm(const std::vector<ScriptSource>& sources) override;
    // Waits for the prewarm thread. For tests. The destructor waits too.
    void wait_for_prewarm();
    // For tests: "hook" runs in the prewarm thread before the read. Set it before prewarm.
    void set_prewarm_hook(std::function<void()> hook) { pw_hook_ = std::move(hook); }
    // Records "n" units and does one flush. For the bench tools/bench/compile_db_bench.cpp.
    void flush_for_bench(size_t n, const std::string& script_dir)
    {
        for (size_t i = 0; i < n; ++i)
            record_compile_command("unit" + std::to_string(i), script_dir, opt_.work_dir + "/u" + std::to_string(i) + ".o", true);
        flush_compile_commands();
    }
    // Reads the compile database. For the bench tools/bench/compile_db_bench.cpp.
    size_t read_compile_db_for_bench(std::string& text) const
    {
        std::map<std::string, std::string> foreign;
        return read_compile_commands(text, foreign).size();
    }

    // Makes a new .so for each call, so a reload of the same generation is possible.
    // The slots file does not change here. The Module has an "on_accept" callback that writes
    // it, and the Loader calls it when the module is live. A rejected module leaves the file
    // as it is. The load fails when the slots file is not writable. Fresh mode: see backend.h.
    LoadResult load(const ScriptSource& source, uint32_t generation, LoadMode mode = LoadMode::Reload) override;
    // The two phase load. The first phase translates (one at a time). compile() runs the compiler
    // and the linker without a lock, so many PendingLoads of this backend can compile at the same
    // time. finish() opens the library on the calling thread. A host file system (opt.fs) also gives
    // a parallel compile: each job has its own mirror directory. On Windows it uses the serial default.
    std::unique_ptr<PendingLoad> begin_load(
        const ScriptSource& source, uint32_t generation, LoadMode mode = LoadMode::Reload) override;
    // The first phase of many scripts. It translates the units on min(build_jobs(), count) threads,
    // the calling thread included, and returns when all are done. The caller thread holds "mutex_"
    // for the whole call. The entries are in the order of the sources. A unit that fails (also by
    // an exception) gives a failed entry. The unit names must differ: a later unit with a used
    // name fails. Windows uses the serial default.
    std::vector<std::unique_ptr<PendingLoad>> begin_load_many(
        const std::vector<ScriptSource>& sources, uint32_t generation, LoadMode mode = LoadMode::Reload) override;
    const char* name() const override { return "CLANG_FILES"; }
    // The path of the slots file. The file changes only when the Loader accepts a module.
    const std::string& slots_file() const { return opt_.slots_file; }
    // Writes the text to the slots file when the file does not exist yet or when the text covers
    // the content of the file (backend.h: slots_cover). A failed write does nothing.
    void seed_slots(const std::string& text) override;
    // Puts the signature lines of the AOT code back in the slots file (Backend::revert_slots).
    void revert_slots(const std::string& text) override;
    // Replaces the preludes for the next loads (Backend::set_preludes).
    bool set_preludes(std::vector<std::pair<std::string, std::string>> preludes) override
    {
        opt_.preludes = std::move(preludes);
        return true;
    }

    // The hits and the misses of the object cache and of the translate cache of this backend.
    // All zero when the cache is off.
    CacheStats cache_stats() const override
    {
        if (!cache_)
            return {};
        const ObjectCache::Stats stats = cache_->stats();
        CacheStats r{stats.hits, stats.misses};
        r.module_hits = stats.module_hits;
        r.module_misses = stats.module_misses;
        if (tr_cache_)
        {
            const TranslateCache::Stats t = tr_cache_->stats();
            r.translate_hits = t.hits;
            r.translate_misses = t.misses;
        }
        return r;
    }

    // Translates, compiles and links one script into "out_so". It writes the .cpp next to the .so
    // (or into generated_dir), and the .o and .d next to the .so. It does not load the library. The slot file changes only
    // when the compile succeeds. On failure, "error" has the diagnostics. "dependencies" (when not
    // null) gets the files that the translation read (TranslateResult::dependencies), also on failure.
    bool build(const ScriptSource& source, uint32_t generation, const std::string& out_so, std::string& error,
        std::vector<std::string>* dependencies = nullptr);

    // Waits for the PCH build and the shape PCH build that a build call started. A build call does
    // not wait for them: the load of the module does not wait for a PCH. The destructor waits too.
    void wait_for_pch();

    // For tests: "hook" runs in the PCH thread after the PCH header is written and before the
    // compiler runs. A hook that throws models a failure in the PCH build. Set it before a build call.
    void set_pch_build_hook(std::function<void()> hook) { pch_build_hook_ = std::move(hook); }

private:
    class TwoPhaseLoad;
    // The data of one build that crosses the three stages (translate_stage, compile_stage,
    // record_stage).
    // The slot state that a translation read and the state that it gives (hot::slots_merge).
    struct SlotWrite
    {
        std::string base, text;
    };

    struct BuildJob
    {
        std::string source_name;
        std::string source_text;
        std::string unit;
        std::string line_name;
        std::string cpp_path;
        std::string out_so;
        std::string obj_path;
        std::string dep_path;
        std::string script_dir;
        hotc::TranslateResult tr;
        std::string slots_in; // the slot state that the translation read
        bool use_cache = false;
        bool use_module_cache = true;
        bool timing = false;
        bool translate_hit = false;
        unsigned seq = 0; // the number of the job, for the names of the temporary files
        // The mirror of the host files of this job: "<work_dir>/vfs.job/<pid>.<seq>". Empty: no mirror.
        // The root has a "/" at the end. compile_stage and the destructor of the load remove it.
        std::string mirror_dir;
        std::string mirror_root;
        std::chrono::steady_clock::time_point t0, t1;
        // HOT_TIMING: the end of each part of the translate and of the compile, in order.
        std::vector<std::pair<const char*, std::chrono::steady_clock::time_point>> marks;
        void mark(const char* name)
        {
            if (timing)
                marks.emplace_back(name, std::chrono::steady_clock::now());
        }
        std::filesystem::file_time_type translate_start;
        std::future<void> store; // the translate cache store, it reads "tr"
        std::string built_object; // the object file of the compile, for the compile database
        std::optional<ObjectCache::Key> cached_module;
        std::string error;
    };
    // Removes the mirror directory of the job (if it has one) and clears the two fields.
    static void remove_mirror(BuildJob& job);
    // The inputs that all units of one wave share. The serial part makes them, so translate_stage
    // calls no prepare_cache and reads no slots file. The caller holds "mutex_".
    struct TranslateInputs
    {
        bool use_cache = false;
        bool timing = false;
        std::string slots_in; // the text of the slots file (empty for a fresh load)
    };
    TranslateInputs make_translate_inputs(LoadMode mode);
    // The unit name of a source (the name of its .cpp file).
    static std::string unit_name_of(const ScriptSource& source);
    // Stage 1: translates and writes the .cpp files. It writes no member of the backend except the
    // atomics, so units of one wave can run it on many threads. Each unit needs its own "job".
    // "deferred" true: a load (the .cpp is not next to the .so, the text has no generation).
    bool translate_stage(BuildJob& job, const ScriptSource& source, uint32_t generation, const std::string& out_so,
        bool deferred, const TranslateInputs& in);
    // Stage 2: runs the compiler and the linker. It does not lock "mutex_" and it is safe on many
    // threads for different jobs. It reads only "opt_", "cache_", "pch_cache_", "compiler_id_",
    // "link_cache_" and the PCH state under "pch_mutex_".
    bool compile_stage(BuildJob& job);
    // The compile and the link of one job. "keep_mirror" true: the mirror stays for a second call.
    bool compile_stage_once(BuildJob& job, bool keep_mirror);
    // Stage 3: records the compile command of the job. With "defer" the file write waits for
    // flush_compile_commands. The caller holds "mutex_".
    void record_stage(const BuildJob& job, bool defer = false);
    // Writes the compile database when an entry changed. The caller holds "mutex_".
    void flush_compile_commands();
    // The path of the next library: stem, generation, epoch and sequence number.
    std::string library_path(const ScriptSource& source, uint32_t generation, LoadMode mode);
    // The end of a load: the slots probe and the library. "r" has the head of the first phase.
    LoadResult complete_load(const ScriptSource& source, uint32_t generation, LoadMode mode, const std::string& so,
        SlotWrite slots, std::optional<ObjectCache::Key> cached_module, LoadResult r);
    bool build_impl(const ScriptSource& source, uint32_t generation, LoadMode mode, const std::string& out_so,
        std::string& error, SlotWrite* deferred_slots, std::vector<std::string>* dependencies,
        LoadResult* hashes = nullptr, std::optional<ObjectCache::Key>* cached_module = nullptr,
        bool use_module_cache = true);
    // The load. "use_module_cache" false: link again, do not read the module cache (the retry
    // after a cached .so that does not load).
    LoadResult load_impl(const ScriptSource& source, uint32_t generation, LoadMode mode, bool use_module_cache);
    // Finds the compiler id for the cache key once. On a failure it turns the cache off.
    bool prepare_cache();
    // Reads the database file. It gives the entries of this backend (the files in the generated
    // directory) whose file exists. "foreign" gets the original text of each other entry whose
    // file exists, by "file". "text" gets the text of the file. A read error or a damaged file
    // gives an empty list.
    std::map<std::string, CompileCommandEntry> read_compile_commands(
        std::string& text, std::map<std::string, std::string>& foreign) const;
    // Sets the entry of a unit. Then it reads the file again, merges the entries of the file (the
    // entries of this backend win) and writes the result when its text changes. So two processes
    // keep the entries of each other. The caller holds "mutex_". "object" is the object file.

    void record_compile_command(
        const std::string& unit, const std::string& script_dir, const std::string& object, bool defer);

    // The precompiled header (PCH) of one compile. "key" is the key of the PCH entry. "header" is
    // the header file of the include prefix. "pch" is the valid PCH file, or empty when there is
    // none. "build" true: build the PCH next to the compile.
    struct PchPlan
    {
        ObjectCache::Key key;
        std::string prefix; // the include lines at the start of the translated text
        std::string header;
        std::string pch;
        bool build = false;
        // The key of the exact PCH of the unit. The per-unit marker "noshared" uses it.
        ObjectCache::Key unit_key;
        // True for the shared PCH. A good build writes shared.inc (the "prefix").
        bool shared = false;
        // The include lines of the unit that are not in the union. The caller adds them to
        // shared.extra after the unit compiled.
        std::string extra_add;
        // The epoch of the union (see "pch_extra_epoch_") at the time of the plan.
        uint64_t extra_epoch = 0;
        // Why the plan has no shared PCH (for HOT_TIMING). Empty when it has one.
        std::string why;
        // The fmt choice at plan time (the key has its flags). The build uses it, not a later value.
        bool own_fmt = false;
        // The codegen choice at plan time (the key has "-fpch-codegen"). See pch_codegen().
        bool codegen = false;
    };
    // The PCH plan for the translated text. No value: the compile does not use a PCH.
    // "mirror_files": the compile reads mirror files of the host file system.
    // "shadow_hash": the shadow hash of the object key (ObjectCache::KeyInputs::shadow_hash). The
    // exact PCH key has it. The shared PCH key has no shadow hash.
    std::optional<PchPlan> plan_pch(
        const std::string& cpp, const std::string& script_dir, bool mirror_files, uint64_t shadow_hash);
    // The plan of a PCH header text: the key, the header file and no build yet.
    // "shared": the key does not depend on "script_dir" (it is ignored) and has the reset salt.
    PchPlan make_pch_plan(
        const std::string& text, const std::string& script_dir, uint64_t shadow_hash, bool shared = false) const;
    // The text of "shared.salt" (empty: no file). Each reset of the shared PCH writes a new random value.
    std::string shared_pch_salt() const;
    // True when the plan has a "bad" marker that is younger than one day. Else it removes an old
    // marker. The caller holds "pch_mutex_".
    bool pch_is_bad(const PchPlan& plan, const char* ext = ".bad") const;
    // The shared startup PCH. After the translate of a batch, builds one PCH with the union of the
    // include lines of all units (see the .cpp file). "timing": print the build time.
    // "probe" (can be empty) has the result of start_pch_probe: the sweep of the probe paths that
    // ran beside the translates. It counts when its list generation is still the same.
    struct PchProbe
    {
        uint64_t generation = 0;
        bool exists = false;
    };
    std::future<PchProbe> start_pch_probe();
    void prewarm_pch(const std::vector<const BuildJob*>& jobs, bool timing, std::future<PchProbe> probe);
    // The probe (missing) paths of "shared.shadow", in two steps. snapshot_pch_shadow gives a copy
    // of the list and its generation. The caller tests the paths without the lock.
    // apply_pch_shadow then adds the paths of the batch to the grow-only list. "exists": a listed
    // path has a file now (the shared PCH can hide it): the list restarts from the batch paths
    // that have no file ("batch_existing" has the others). Both calls need "pch_mutex_".
    void snapshot_pch_shadow(std::vector<std::string>& paths, uint64_t& generation);
    // Writes "shared.shadow" from the list. The caller holds "pch_mutex_".
    void write_pch_shadow();
    bool apply_pch_shadow(const std::vector<std::string>& batch, bool exists, const std::set<std::string>& batch_existing);
    // Builds the PCH of the plan and stores it in pch_cache_. Gives false on a failure.
    bool build_pch(const PchPlan& plan, const std::string& script_dir, std::string& error);
    // A PCH build that waits for the end of an edit batch (see "pch_pending_").
    struct PendingPch
    {
        PchPlan plan;
        std::string script_dir;
        std::string unit;
        bool timing = false;
    };
    // Starts the first pending PCH build, when no build runs. It drops the other pending plans:
    // a later miss plans them again. The caller holds no lock.
    void start_pending_pch();
    // Starts build_pch in pch_thread_. "unit" and "timing" are for the messages.
    void start_pch_build(const PchPlan& plan, const std::string& script_dir, const std::string& unit, bool timing);
    // The size trim of pch_cache_ and the removal of old marker files (see the .cpp file).
    void trim_pch();
    // The path of a marker file of the PCH entry ("seen" or "bad").
    std::string pch_marker(const ObjectCache::Key& key, const char* ext) const;
    // The PCH lookup. A codegen PCH without its codegen object is a miss: the entry goes.
    std::optional<ObjectCache::Hit> pch_lookup(const PchPlan& plan);
    // True when a new base PCH gets "-fpch-codegen". Its inline functions then compile once into
    // "<hex>.cgo" beside the PCH, and each module that used the PCH links that object.
    // Off for Windows hosts and MinGW targets, with HOT_PCH_CODEGEN=0, and after a fallback.
    bool pch_codegen() const;
    // The fallback: codegen stays off for this backend and (marker "pch/codegen.off") for one day.
    // It removes the codegen objects, so a cached object that needs one is a miss. Gives true
    // only for the first call: the caller then tries once more.
    bool disable_pch_codegen(const std::string& why, bool timing);
    // The codegen object that the cached object "key" links, or an empty string.
    std::string codegen_object(const ObjectCache::Key& key) const;
    std::atomic<bool> pch_codegen_off_{false};
    // The modules that link a codegen object (under "pch_mutex_"). A load error of one of them
    // with an undefined symbol starts the fallback.
    std::set<std::string> codegen_modules_;

    // The shape PCH of a .hot unit. The text of a unit before its "function bodies" banner is the
    // shape: includes, types, declarations and tables. It stays the same when an edit changes only a
    // body. A PCH of the shape (chained on the PCH of the includes) lets the compile of the rest
    // skip the parse and the template instances of the shape. Files: "<cache_dir>/pch/shape/<key>.pch".
    // A miss compiles the whole unit and builds the shape PCH in "shape_thread_" after the compile.
    // The key has the compile arguments, the base PCH (its path, size and time) and the shape text.
    // A failure of a split compile makes "<key>.nosplit": the key uses the whole unit for one day.
    // "shape_mutex_" guards "shape_thread_" and "shape_building_". One shape build runs at a time.
    struct ShapeSplit
    {
        std::string key; // empty: no split for this unit
        std::string unit_id; // for the files of one script
        bool own_fmt = false; // the fmt choice at plan time
        std::string pch; // the shape PCH file (exists on a hit)
        std::string header_text; // the shape text with "#line 1 <unit>"
        std::string main_text; // the rest with "#line <N> <unit>"
        // Not empty: the split has two objects. The text is the record and the entry (R and T), a second
        // file for the compile with the same PCH. "main_text" then has only the function bodies.
        std::string second_text;
        std::vector<std::string> fns; // the functions of P with external linkage (two objects)
    };
    ShapeSplit plan_shape(const std::string& cpp_text, const std::string& unit_cpp, const std::string& base_pch,
        const std::string& base_key, const std::vector<std::string>& args, bool is_hot,
        const std::string& script_dir, bool two_objects) const;
    void start_shape_build(const ShapeSplit& split, const std::string& base_pch, const std::string& script_dir,
        const std::string& unit, bool timing);
    std::mutex shape_mutex_;
    std::thread shape_thread_;
    bool shape_building_ = false;

    ClangFilesOptions opt_;
    std::unique_ptr<ObjectCache> cache_; // null: no cache
    std::unique_ptr<ObjectCache> pch_cache_; // the PCH entries in "<cache_dir>/pch"; null: no PCH
    // The PCH build of the last build call. It runs after the build call ends. "pch_done_" true:
    // the thread ended (or no thread runs), so a join does not wait.
    // "pch_mutex_" guards "pch_thread_", the PCH plan and its marker files. Never hold it, or
    // "mutex_", during run_command.
    std::mutex pch_mutex_;
    std::thread pch_thread_;
    // True from the start of a PCH build until a join of its thread ends (under "pch_mutex_"). It
    // stays true while wait_for_pch joins a thread that it moved out, so one build runs at a time.
    bool pch_running_ = false;
    std::atomic<bool> pch_done_{true};
    // The first batch of the backend (the startup batch) starts its PCH builds at once. A later
    // batch (an edit batch) only queues them in "pch_pending_". The last unit of the batch starts
    // the first one, so a PCH build never competes with the compiles of the batch. Both are
    // guarded by "pch_mutex_". "pch_defer_" is true from the prewarm of an edit batch until its end.
    bool pch_startup_done_ = false;
    bool pch_defer_ = false;
    std::vector<PendingPch> pch_pending_;
    // The epoch of the union. It grows under "pch_mutex_" each time the union drops (a bad shared
    // build, or a new file at a probe path). A unit copies it at plan time and adds its include
    // lines to shared.extra only when it did not change. A shared build that started in an older
    // epoch does not write shared.inc.
    uint64_t pch_extra_epoch_ = 0;
    // The probe paths of "shared.shadow" (under "pch_mutex_"). Loaded on the first use.
    std::set<std::string> pch_shadow_;
    bool pch_shadow_loaded_ = false;
    // Grows each time the list changes. A test of the paths without the lock uses it.
    uint64_t pch_shadow_gen_ = 0;
    std::function<void()> pch_build_hook_; // see set_pch_build_hook
    std::unique_ptr<TranslateCache> tr_cache_; // null: no translate cache
    std::string compiler_id_;
    bool compiler_id_done_ = false;
    bool link_cache_ = false; // the module cache (cache_ is on and HOT_LINK_CACHE is not 0)
    std::map<std::string, CompileCommandEntry> commands_; // the entries of this backend, by "file"
    // The entries of the compile database file at the last read or write, and the stamp of the
    // file then. With the same stamp, a build reads the file again only for a change.
    // "disk_commands_" has only the entries of this backend. "disk_rendered_" has the JSON text of
    // each entry of the file, by "file": the text of the foreign entries is the text of the file.
    std::map<std::string, CompileCommandEntry> disk_commands_;
    std::map<std::string, std::string> disk_rendered_;
    bool disk_known_ = false;
    bool compile_db_dirty_ = false; // an entry in commands_ is not in the file yet
    size_t compile_db_writes_ = 0; // the writes of the file, for tests
    size_t compile_db_reads_ = 0; // the reads and parses of the file, for tests
    int64_t disk_mtime_ = 0;
    uintmax_t disk_size_ = 0;
    // The result of the prewarm read. "pw_mutex_" guards these members, not "mutex_": the thread
    // never takes "mutex_". flush_compile_commands waits for "pw_reading_", then takes the result
    // when "disk_known_" is false and the stamp of the file is the same.
    std::mutex pw_mutex_;
    std::condition_variable pw_cv_;
    std::thread pw_thread_;
    std::function<void()> pw_hook_;
    bool pw_reading_ = false;
    bool pw_ready_ = false;
    std::atomic<size_t> pw_reads_{0};
    std::map<std::string, CompileCommandEntry> pw_commands_;
    std::map<std::string, std::string> pw_rendered_;
    int64_t pw_mtime_ = 0;
    uintmax_t pw_size_ = 0;
    // HOT_TIMING sums of the finish phase, in microseconds. The caller thread writes them.
    int64_t record_us_ = 0;
    int64_t complete_us_ = 0;
    int64_t open_us_ = 0;
    // Guards the slot state, the translate, the compile database and the cache setup. The serial
    // build holds it for the whole build. The two phase load holds it only in the first phase
    // and in record_stage. compile_stage never takes it.
    std::mutex mutex_;
    std::atomic<unsigned> job_seq_{0};
    std::atomic<unsigned> sequence_{0};
    std::atomic<unsigned> epoch_{0}; // counts the fresh loads; it is in the name of the library
};

// The compile command of the backend for one generated .cpp and its object file. The backend
// and the compile database (hotc --compile-commands) both use it, so the flags are the same.
// The command has "-c" and, for a non-empty "depfile_path", "-MD -MF <depfile_path>".
// With a host file system ("options.fs"), the files of the host go to a mirror directory. The
// command then adds "-I<mirror_root><dir>" before each "-I<dir>", and one for "script_dir" (the
// directory of the script; empty: none). "mirror_root" empty: "<work_dir>/vfs/". A load that
// compiles with the root of its own job gives the same arguments, but for this root.
// True when the compile of the options uses its own fmt code (-DFMT_HEADER_ONLY): see the comment of
// "fmt_header_only" in ClangFilesOptions.
bool fmt_header_only(const ClangFilesOptions& options);
// Removes the old files of the shape PCH directory "dir": keeps the "keep_unit" newest PCH of the
// script with the id "unit_id" and the "keep_all" newest in all (by the time of the last use).
// Removes markers older than a day and temp files older than an hour.
// The local data symbols of the unit state (GEN, hot_live, *_slot, *_fields, *_layout) of an ELF64 object. A
// name in both objects of a two object unit is a second copy of the state. False: no ELF64 file.
// Test access to the two object split.
// The tag of the object key for the two object decision.
std::string split_object_tag_of(bool two_objects);
bool two_object_flags_ok_of(const std::vector<std::string>& args);
std::string merged_object_problem_of(const std::string& path, const std::vector<std::string>& fns);
std::string find_lld_of(const std::string& compiler);
bool split_unit_for_test(const std::string& text, const std::string& name, std::string& header, std::string& main,
    std::string& shape, std::vector<std::string>& fns);
std::vector<std::string> split_bodies_for_test(const std::string& text, size_t k);
bool unit_state_symbols_of(const std::string& object_path, std::set<std::string>& names);
void evict_shape_files(const std::string& dir, const std::string& unit_id, size_t keep_unit, size_t keep_all);
// True when the ELF module at "path" has an undefined fmt symbol that dlsym does not find. False on
// other targets.
bool has_missing_fmt_symbol(const std::string& path, std::string* first_name = nullptr,
    const std::string& host_library = std::string());
// True when the host exports the fmt code (a fixed fmt symbol, in the global scope or in the handle
// of "host_library" when that library is loaded). The backend asks it once, before the first compile.
bool host_exports_fmt(const std::string& host_library);

std::vector<std::string> compile_object_command(const ClangFilesOptions& options, const std::string& cpp_path,
    const std::string& obj_path, const std::string& depfile_path, const std::string& script_dir = std::string(),
    const std::string& mirror_root = std::string());

// The link command of the backend: it makes the module "out_so" from the object file "obj_path".
// It adds the import library of the host (host_import_library) after the object file.
// "pch_object": the codegen object of the PCH (see pch_codegen()), linked with dead section removal.
std::vector<std::string> link_module_command(const ClangFilesOptions& options, const std::string& obj_path,
    const std::string& out_so, const std::string& pch_object = std::string());

// The text of compile_commands.json. One entry takes 6 lines. The strings are escaped.
std::string compile_commands_json(const std::vector<CompileCommandEntry>& entries);

// Runs a command without a shell. "output" gets stdout and stderr together.
// Returns the exit code, or -1 when the command did not run.
int run_command(const std::vector<std::string>& argv, std::string& output);

} // namespace hot
