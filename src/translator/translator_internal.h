// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Internal to hotc_lib: the declarations that hotc_lib.cpp, file_stamps.cpp, probe.cpp and
// session.cpp share.
#pragma once


#include "ast.h"
#include "ast_walk.h"
#include "builtin_types.h"
#include "check.h"
#include "const_infer.h"
#include "cpp_attrs.h"
#include "cpp_form.h"
#include "alive_flow.h"
#include "await_ptr.h"
#include "nullcheck.h"
#include "lambda_key.h"
#include "lint.h"
#include "refs.h"
#include "diag.h"
#include "operator_names.h"
#include "file_time.h"
#include "emit.h"
#include "lower.h"
#include "parser/cpp_frontend.h"
#include "parser/parser.h"
#include "parser/generics.h"
#include "parser/migrate_marks.h" // MIGRATION-TEMP: remove after migration (marks for the migrate rules)
#include "std_ns.h"
#include "surface_types.h"
#include "hot/command_line.h"
#include "hot/config.h"
#include "types.h"

#include <clang-c/Index.h>

#include <algorithm>
#include <stdexcept>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <regex>
#include <atomic>
#include <memory>
#include <mutex>
#include <set>
#include <cstring>
#include <iterator>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

namespace hotc::detail
{

using namespace hotc::ast;

// State of the call in progress. Each thread has its own copy (defined in hotc_lib.cpp).
extern thread_local std::string g_script;
extern thread_local hotc::Diagnostics g_diag;
extern thread_local std::vector<std::pair<std::string, std::string>> g_generic_display;

struct TranslateAbort
{
};

[[noreturn]] void fail(int line, const std::string& msg);
[[noreturn]] void fail_at(const hotc::LineMap& map, uint32_t pos, const std::string& msg);

// The recorded writes and calls of one script function, for the alias guard of a parameter (HOT-174).
struct FnEntry
{
    std::string unit, owner, name; // empty unit: the main script; empty owner: a module function
    hotc::FnFacts facts;
};
struct ScriptFacts
{
    std::vector<FnEntry> fns;
    std::map<std::string, std::string> vars; // the module variables: name and type
};

template <class F> void visit(CXCursor c, F&& f)
{
    auto tramp = [](CXCursor cur, CXCursor, CXClientData d) -> CXChildVisitResult
    { return (*static_cast<std::remove_reference_t<F>*>(d))(cur); };
    clang_visitChildren(c, tramp, &f);
}


// Calls "fn(identifier, begin, end)" for each identifier of a type text that is not the part of a
// qualified name after "::" or ".". A bare name of "using ns;" is such an identifier.
template <class F> void for_each_bare_ident(const std::string& t, F fn)
{
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t i = 0; i < t.size();)
    {
        if (!word(t[i]))
        {
            ++i;
            continue;
        }
        size_t e = i;
        while (e < t.size() && word(t[e]))
            ++e;
        const bool after_scope = (i >= 2 && t[i - 1] == ':' && t[i - 2] == ':') || (i >= 1 && t[i - 1] == '.');
        if (!after_scope && !std::isdigit(static_cast<unsigned char>(t[i])))
            fn(t.substr(i, e - i), i, e);
        i = e;
    }
}


std::string key_norm(const std::string& s);

struct NativeVirtual
{
    std::string name, ret, owner;
    std::vector<std::string> param_names; // from the declaration; "argN" when it has none
    std::string from; // the direct native base of the script class that gives the virtual
    std::vector<std::string> ptypes;
    // The canonical (fully qualified) parameter types. They match an override in a derived native
    // class that spells a type in another way, for example "Urho3D::StringHash" and "StringHash".
    std::vector<std::string> canon;
    // The Hot++ forms of the parameters and the result (cpp_form.h). The parse has no stubs (the
    // bases cache has no stubs in its key): the forms use an empty type model. A reader maps them
    // again with hotc::with_model and the model of the script.
    struct
    {
        std::vector<hotc::ast::TypeRef> params;
        hotc::ast::TypeRef result;
        bool ok = false; // false for the pattern of a class template: its types are names of parameters
    } forms;
    bool is_const = false, pure = false, final_ = false, no_except = false;
    bool host = false; // a cpp_prelude text of the host overrides it in the shell (cpp_overrides)
    bool prot = false; // a protected member: only the shell can call the native implementation
    std::string key() const
    {
        std::string k = name + "(";
        for (const auto& p : ptypes)
            k += key_norm(p) + ",";
        return k + ")" + (is_const ? "const" : "");
    }
    std::string text() const
    {
        std::string k = name + "(";
        for (size_t i = 0; i < ptypes.size(); ++i)
            k += (i ? ", " : "") + ptypes[i];
        return k + ")";
    }
};

struct BaseInfo
{
    std::string name;
    std::vector<NativeVirtual> virtuals;
    // The names of the public and protected members of the class and of its bases: methods,
    // fields and static members. A bare name in a script class can name one of them.
    std::set<std::string> members;
    bool virtual_dtor = false;
    int ctor_kind = 0; // the constructor argument: 0 none, 1 std::string, 2 const char*
    bool default_ctor = false;
    bool any_ctor = false; // the class declares a constructor
    bool final_cls = false; // the class is "final": no class can derive from it
    bool esft = false; // the class or a public base is std::enable_shared_from_this
    bool too_deep = false; // the chain of bases has more than 32 levels (a recursive template)
    // The public bases of the class and of its bases, as C++ names. A type record lists them (design 15:111).
    std::vector<std::string> bases;
    bool walk_public = true; // the walk: the path from the class to the current base is public
};

// The class that a base specifier names. The type declaration is the right one for a template
// base: it is the instance (Tmpl<int>), not the template pattern.
// What the headers say about a type. "known" is false when libclang cannot name the type.
// The facts come from C++ traits that the probe file evaluates (see facts_text).
struct TypeFacts
{
    bool known = false;
    bool is_class = false, copy = false, nothrow_move = false, polymorphic = false, final_ = false;
    bool plain = false; // trivially copyable and standard layout
    bool arrow = false; // a pointer, or a type with operator->
    bool esft = false; // a base is std::enable_shared_from_this<X>
    bool is_enum = false; // the type is an enumeration
    bool is_union = false; // the type is a union
    bool shared_like = false; // a shared pointer (the form of hot::is_handle), also through an alias
    bool no_default_ctor = false; // a complete class that is not abstract and has no usable constructor without arguments
    bool stub_handle = false; // a specialization of a stub handle template (FactReq::handle_templates)
    std::map<std::string, bool> members; // for each asked name: "&T::name" is valid
};
using FactMap = std::map<std::string, TypeFacts>;

// The question for one type: the type text and the member names to look for.
struct FactReq
{
    std::string type;
    std::vector<std::string> members;
    // The stub handle templates: TypeFacts::stub_handle tells if the type is a specialization of one.
    std::vector<std::string> handle_templates{};
};

// The direct bases of each native class, by qualified name, in declaration order.
using Hierarchy = std::map<std::string, std::vector<std::string>>;
// Headers that exist only in the file system of the host: path and text.
using VirtualFiles = std::vector<std::pair<std::string, std::string>>;

// The qualified name of a declaration: the namespaces and the classes, joined with "::".
// The identity of a header file: the path, the time of the last change, the size, the inode
// and the time of the last status change (ctime). A file has the hash of its content. An edit
// can set the old time back and keep the size (for example "touch -r", rsync or a restore of a
// backup). Such an edit changes the ctime or the inode, so a difference of these two values
// makes the check read the content. A file that changed lately is always hashed, because the
// ctime has a coarse tick. A missing file has the time -1.
struct FileStamp
{
    std::string path;
    long long mtime_ns = -1;
    long long ctime_ns = -1;
    long long size = -1;
    unsigned long long ino = 0;
    bool hashed = false; // the file is recent: each check reads the content
    unsigned long long hash = 0;
    // The file is in the file system of the host, not on the disk. The fields mtime_ns, ctime_ns,
    // size and ino are not used then. The file is the same when it exists and "version" is the
    // same. The version 0 means unknown: "hashed" is true and each check reads the content.
    bool virt = false;
    uint64_t version = 0;
    // The file is a system header (a standard library header, for example). It is no dependency
    // of the translation that a build system or a host must track.
    bool system = false;
    // The file changed during the parse: the facts can be older than the stamp. Never fresh.
    bool stale = false;
};

// A file is recent when its time is less than this value before the check.
constexpr long long kRecentNs = 2000000000LL;

using hotc::host_read;
using hotc::host_stat;

// pointer and may be trivially copyable (a class with a destructor already counts as a holder).
// The answers of a full parse for the walks of the root, kept in the session entry. A reparse
// with a preamble loads the AST lazily, so its first walk of the root is slow. A delta probe
// answers "@decl" and "@code" from this index. The headers are the same (the stamps are equal).
struct ProbeIndex
{
    bool ready = false;
    std::map<std::string, char> declared; // see answer_decl_queries
    struct Decl
    {
        std::string qname, file;
        unsigned offset = 0;
    };
    std::map<std::string, std::vector<Decl>> code; // the declarations of answer_code_queries, by the last name
};

// The class definitions, the typedefs and the aliases with a last name in "last" (all when null).
extern const char* const kGlobalQuery;
extern const char* const kGlobalTypeQuery;
extern const char* const kFnQuery;
extern const char* const kFnParamQuery;
extern const char* const kCodeQuery;
extern const char* const kDeclQuery;
extern const char* const kHeadQuery;
extern const char* const kVarHeadQuery;
extern const char* const kStdPrelude;
extern const char* const kProbeRuntimeStd;

std::string norm(const std::string& s);
std::string method_sig(const hotc::ast::Method& m);
std::string overload_key(const std::string& name, const std::string& sig);
bool implements_iface_method(const std::vector<hotc::ast::InterfaceDef>& ifaces, const std::vector<const ClassDef*>& chain, const Method& m);
void mark_override_sig(
    const hotc::ast::Method& m, const NativeVirtual& v, const hotc::TypeModel& types, const hotc::LineMap& map);
CXCursor find_class(CXCursor root, const std::string& written);
using hot::hash_text;
std::string handle_type(std::string tpl, const std::string& name);
bool is_global_query(const std::string& q);
bool is_code_query(const std::string& q);
const Script& default_stubs();
std::string alias_type(CXCursor alias);
// A PCH that the plain parse of the probe uses (use_pch). Its headers get stamps as the other inclusions.
struct PchUse
{
    std::string path;
    std::vector<std::string> files;
    std::set<std::string> system; // the files of "files" that are system headers (make_pch records them)
};
void parse_bases(const std::string& script_probe, const std::string& shared_probe, const std::vector<std::string>& args,
    const std::set<std::string>& names,
    const std::set<std::string>& import_paths, std::map<std::string, BaseInfo>& out, std::vector<FileStamp>& files,
    Hierarchy& hierarchy, const std::vector<FactReq>& reqs, FactMap& facts, const std::vector<std::string>& queries,
    std::map<std::string, std::string>& answers, const VirtualFiles& virtual_files, hot::FileSystem* fs,
    hotc::TuCache* cache, const std::string& key, bool reuse, bool delta, ProbeIndex& index,
    hotc::TranslateTiming* timing, hotc::BodyJob* defer, const std::vector<std::string>& script_classes = {},
    const PchUse* pch = nullptr, bool want_index = false);
// "path" with a suffix that no other call (thread or process) makes: a temporary file for a rename.
std::string unique_temp_name(const std::string& path);
// The PCH of the fixed probe head (hotc --make-pch). "args" has no "-I" of the script directory.
void make_pch(const std::string& out, const std::vector<std::string>& args, const std::string& head);
// True: the PCH "pch" fits "args" and the start of "probe". "use" then has the headers of the PCH.
bool use_pch(const std::string& pch, const std::vector<std::string>& args, const std::string& probe,
    const std::string& script_dir, PchUse& use);
std::map<std::string, BaseInfo> session_bases(hotc::TranslatorSession::Impl& S, const std::string& key,
    const std::set<std::string>& names, const std::vector<FactReq>& reqs, const std::vector<std::string>& queries,
    const std::function<void(std::map<std::string, BaseInfo>&, std::vector<FileStamp>&, Hierarchy&, FactMap&,
        std::map<std::string, std::string>&, const std::set<std::string>&, const std::vector<FactReq>&,
        const std::vector<std::string>&, bool, bool, ProbeIndex&)>& parse,
    Hierarchy& hierarchy, FactMap& facts_out, std::map<std::string, std::string>& answers_out, hot::FileSystem* fs,
    std::vector<std::string>* deps, std::vector<std::string>* system_headers, std::vector<std::string>* shadows,
    int64_t* parse_start_ns, hotc::TranslateTiming* timing, const std::string& marker,
    const std::string& cache_dir = {});

long long now_ns();
// "text" (can be null) gets the content of a file on the disk.
FileStamp stamp_of(hot::FileSystem* fs, const std::string& path, std::string* text = nullptr);
bool stamp_fresh(hot::FileSystem* fs, FileStamp& rec);
bool changed_in_parse(hot::FileSystem* fs, const FileStamp& f,
    const std::vector<std::pair<std::string, std::string>>& parsed, long long start);
void add_shadow_stamps(hot::FileSystem* fs, const std::string& rel, const std::vector<std::string>& dirs,
    std::set<std::string>& seen, std::vector<FileStamp>& files, long long start);
void quoted_includes(std::string_view text, const std::string& path, std::set<std::pair<std::string, std::string>>& out);
bool is_global_type_query(const std::string& q);
bool is_decl_query(const std::string& q);
extern const char* const kGlobalTypeAll;

} // namespace hotc::detail

using namespace hotc::detail;

namespace hotc
{

// The cache of one key (flags + imports): the base classes and the files that the parse read.
struct TranslatorSession::Impl
{
    struct Entry
    {
        std::mutex mutex; // one parse at a time for the key; other keys parse at the same time
        std::vector<FileStamp> files;
        std::map<std::string, BaseInfo> bases;
        Hierarchy hierarchy;
        FactMap facts;
        std::map<std::string, std::string> queries; // the type queries (S20b); empty: not known
        // All global types of the probe: name -> file name. Valid only when "has_global_types" is set.
        // An absent name has no declaration. The map does not depend on the script classes.
        std::map<std::string, std::string> global_types;
        bool has_global_types = false;
        ProbeIndex index; // the walks of the root for a delta probe
        // The start of the earliest parse that gave facts to the entry (TranslateResult::parse_start_ns).
        int64_t parse_start_ns = 0;
        uint64_t used = 0; // the LRU tick; the map "mutex" guards it, so "reset" keeps it
        // Clears all data fields. The caller holds "mutex". If you add a field, add it here.
        // Also add a new field to entry_fields in session_disk.cpp and change kSessionDiskVersion.
        void reset()
        {
            files.clear();
            bases.clear();
            hierarchy = {};
            facts.clear();
            queries.clear();
            global_types.clear();
            has_global_types = false;
            index = {};
            parse_start_ns = 0;
        }
    };
    // The least recently used entry goes out at "entry_max" (256) entries.
    // "mutex" guards only the map, the tick and the limit. Lock order: an entry first, then the map. Never lock an
    // entry while the map is locked. An entry stays alive while a call holds its pointer.
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<Entry>> entries;
    static constexpr size_t kEntryCacheMax = 256;
    size_t entry_max = kEntryCacheMax;
    uint64_t entry_tick = 0;
    // Gives the entry of the key, a new one if necessary. An evicted entry stays alive while a call
    // holds its pointer; its results are then lost. A BodyJob has only the key: it finds no entry.
    std::shared_ptr<Entry> entry_for(const std::string& key)
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto& slot = entries[key];
        if (!slot)
            slot = std::make_shared<Entry>();
        std::shared_ptr<Entry> entry = slot;
        entry->used = ++entry_tick;
        while (entries.size() > entry_max)
        {
            auto oldest = entries.begin();
            for (auto it = entries.begin(); it != entries.end(); ++it)
                if (it->second->used < oldest->second->used)
                    oldest = it;
            entries.erase(oldest);
        }
        return entry;
    }
    std::atomic<int> parses{0};
    // The libclang units of the .cpp scripts, kept for the reparse. See hotc::TuCache for the
    // thread rule: a parse takes the unit out, so one thread at a time uses a unit.
    hotc::TuCache tu_cache;
    // The probe units of the native facts (parse_bases), one for each key of "entries". The same
    // rules as "tu_cache". A probe takes its unit under the entry lock.
    hotc::TuCache probe_cache;

    // The import cache (TranslateOptions::import_cache). A value is immutable: a user copies the
    // script before it changes it. "mutex" guards the map and the tick. The least recently used
    // entry goes out at 256 entries.
    struct ImportValue
    {
        std::string text; // the text of the key: a hit compares it, so a hash clash gives no hit
        std::shared_ptr<const Script> script;
        unsigned long long iface_hash = 0;
        hotc::ImportView view;
        ScriptFacts facts;
        // The syntax errors of a lenient parse (TranslateOptions::lenient_imports). A strict lookup
        // never sees such a value: the key of it has the suffix "\0L".
        std::string diag_text;
        std::vector<std::string> lost; // see TranslateResult::import_lost
        uint64_t used = 0;
        // The entry bits and the written heads that the parse sets (map_array_marks). A hit adds them.
        std::array<bool, hotc::kStdTypesCount> entry_used{};
        std::set<std::vector<std::string>> heads;
    };
    static constexpr size_t kImportCacheMax = 256;
    std::mutex import_mutex;
    std::map<std::string, std::shared_ptr<ImportValue>> imports;
    uint64_t import_tick = 0;

    std::shared_ptr<const ImportValue> import_get(const std::string& key, const std::string& text)
    {
        std::lock_guard<std::mutex> lock(import_mutex);
        const auto it = imports.find(key);
        if (it == imports.end() || it->second->text != text)
            return nullptr;
        it->second->used = ++import_tick;
        return it->second;
    }
    void import_put(const std::string& key, std::shared_ptr<ImportValue> v)
    {
        std::lock_guard<std::mutex> lock(import_mutex);
        v->used = ++import_tick;
        imports[key] = std::move(v);
        while (imports.size() > kImportCacheMax)
        {
            auto oldest = imports.begin();
            for (auto it = imports.begin(); it != imports.end(); ++it)
                if (it->second->used < oldest->second->used)
                    oldest = it;
            imports.erase(oldest);
        }
    }
};

} // namespace hotc
