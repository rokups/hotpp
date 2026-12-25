// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "hot/translate_cache.h"

#include "../translator/file_time.h"
#include "cache_io.h"
#include "parallel_probe.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

namespace hot
{

namespace fs = std::filesystem;
using namespace cache_io;

namespace
{

// Version 7 adds the fine interface data (iface_info, use_names, use_strong). Version 8 adds
// IfaceInfo::copied_names to iface_info. Version 9 adds indirect_names. An entry without the data gives an unknown
// hot::IfaceInfo and hot::UseInfo: "no fine data" (importer_is_stale rule 2). Version 10 adds the fact hash of each
// function to the interface text. Version 11 adds the calls on fields ("f.M()") to the fact hash. Version 12 adds
// the ctime of each disk header. The mtime uses the system clock. Version 13 adds keeps_fn_table.
// Version 14 adds shell_header. Version 15 adds "system": the stamps of the system headers.
constexpr int entry_version = 15;
// The maximum number of entries of a key. Each entry has other imported texts or slot lines.
constexpr int entry_count = 4;
constexpr uint64_t second_seed = 0x9e3779b97f4a7c15ULL;

// ------------------------------------------------------------ The fields of TranslateOptions

// The number of the fields of an aggregate: the largest count of initializers that compile.
struct AnyField
{
    template <class T>
    operator T() const;
};

template <class T, class... A>
constexpr size_t field_count(long)
{
    return sizeof...(A);
}

template <class T, class... A>
constexpr auto field_count(int) -> decltype(T{std::declval<A>()..., std::declval<AnyField>()}, size_t{})
{
    return field_count<T, A..., AnyField>(0);
}

// A new field of TranslateOptions needs a decision: add it to add_options() when it can change
// the output, or tell here why not. Then change the number.
//   - slots_in: not in the key. The manifest has the digest of the lines that the output reads,
//     with each generation relative to the generation of the translate.
//   - generation: in the key only when the text has the number (export_generation). See add_options.
//   - fs: only "is there a file system" is in the key. The manifest checks the files.
//   - import_cache: in the key only when true. The output does not change. A key with false stays
//     the same as before the option.
//   - lenient_imports: in the key only when true. The result can be ok with a broken import. A key
//     with false stays the same as before the option.
//   - resolve_refs: not in the key. The output does not change. An entry has no table,
//     so a lookup with this option gives no hit.
//   - unknown_marker: not in the key. The output does not change: the shortcut gives the answer of a parse.
//   - probe_unit: not in the key. The output does not change: a kept unit gives the facts of a plain parse.
//   - allow_body_parse: not in the key. Only hot-ls sets it false, and hot-ls has no translate cache.
//   - body_job: not in the key. A hot-ls job only; it moves the bodies parse out of the translate.
//   - build_id: in the key only when not empty (a mod library). Other keys stay the same.
//   - register_name: in the key only when not empty (a unit of one mod library).
//   - pch: not in the key. The output does not change: the parse with the PCH gives the facts of a plain parse.
//   - make_pch: not in the key. A translate with it makes no output; only hotc --make-pch sets it.
//   - facts_cache_dir: not in the key. A loaded entry gives the facts of a parse; the stamps check them.
static_assert(field_count<hotc::TranslateOptions>(0) == 35,
    "TranslateOptions has a new field: decide if it goes into the key of the translate cache");

void add_list(Hash64& h, const std::vector<std::string>& v)
{
    h.add_u64(v.size());
    for (const std::string& s : v)
        h.add_text(s);
}

void add_pairs(Hash64& h, const std::vector<std::pair<std::string, std::string>>& v)
{
    h.add_u64(v.size());
    for (const auto& [a, b] : v)
    {
        h.add_text(a);
        h.add_text(b);
    }
}

void add_options(Hash64& h, const hotc::TranslateOptions& o, const std::string& build_id, const std::string& extra,
    const std::string& cwd)
{
    h.add_text("hot-translate-cache");
    h.add_u64(entry_version);
    h.add_text(build_id);
    h.add_text(extra);
    h.add_text(cwd); // the relative paths of the options start here
    h.add_text(o.script_text);
    h.add_text(o.script_name);
    h.add_text(o.unit_name);
    h.add_text(o.output_name);
    // The generation is in the text only with the exported generation number. Else the entry
    // keeps its generation, and the slot check compares the generations of the slot lines
    // relative to the generation of the lookup (hotc::SlotCarry::relative).
    if (o.export_generation && !o.aot && !o.aot_optimized)
        h.add_u64(static_cast<uint64_t>(static_cast<int64_t>(o.generation)));
    add_list(h, o.include_dirs);
    h.add_text(o.resource_dir);
    h.add_text(o.target);
    h.add_text(o.sysroot);
    // The defaults of the build for an empty target or sysroot.
    add_list(h, hotc::target_parse_args(o.target, o.sysroot));
    h.add_text(o.std_version);
    add_list(h, o.defines);
    add_pairs(h, o.preludes);
    add_pairs(h, o.modules);
    h.add_u64(o.strict_borrowed);
    h.add_text(o.format_lib);
    h.add_text(o.view_type);
    h.add_u64(o.fs != nullptr);
    h.add_u64(o.aot);
    h.add_u64(o.aot_optimized);
    h.add_u64(o.split_shell);
    h.add_u64(o.lean_structs);
    h.add_u64(o.export_generation);
    if (!o.build_id.empty())
        h.add_text("build-id:" + o.build_id);
    if (!o.register_name.empty())
        h.add_text("register-name:" + o.register_name);
    if (o.import_cache)
        h.add_text("import-cache");
    if (o.lenient_imports)
        h.add_text("lenient-imports");
}

// ------------------------------------------------------------ JSON

std::string hex64(uint64_t v)
{
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string hash_hex(const std::string& text)
{
    return hex64(hotc::text_hash(text));
}

class Writer
{
public:
    std::string out;

    void begin(char c) { sep(); out.push_back(c); first_ = true; }
    void end(char c) { out.push_back(c); first_ = false; }
    void key(const char* name)
    {
        sep();
        append_json_string(out, name);
        out.push_back(':');
        first_ = true; // the value has no comma in front
    }
    void str(const std::string& s) { sep(); append_json_string(out, s); }
    void num(int64_t n) { sep(); out += std::to_string(n); }
    void field(const char* name, const std::string& s) { key(name); str(s); }
    void field(const char* name, int64_t n) { key(name); num(n); }
    void list(const char* name, const std::vector<std::string>& v)
    {
        key(name);
        begin('[');
        for (const std::string& s : v)
            str(s);
        end(']');
    }

private:
    void sep()
    {
        if (!first_)
            out.push_back(',');
        first_ = false;
    }
    bool first_ = true;
};

const std::string* get_str(const Json& j, const char* name)
{
    const Json* v = j.find(name);
    return v && v->type == Json::Type::String ? &v->text : nullptr;
}

const Json* get_array(const Json& j, const char* name)
{
    const Json* v = j.find(name);
    return v && v->type == Json::Type::Array ? v : nullptr;
}

bool get_num(const Json& j, const char* name, int64_t& out)
{
    const Json* v = j.find(name);
    if (!v || v->type != Json::Type::Number)
        return false;
    out = v->number;
    return true;
}

bool get_list(const Json& j, const char* name, std::vector<std::string>& out)
{
    const Json* a = get_array(j, name);
    if (!a)
        return false;
    for (const Json& i : a->items)
    {
        if (i.type != Json::Type::String)
            return false;
        out.push_back(i.text);
    }
    return true;
}

// The shadow paths in a short form. The paths with the same folder part (the text up to the
// last '/') are one group. Groups with the same names share one name list. A game has many
// include folders, so the full list has thousands of paths.
void write_shadows(Writer& man, const std::vector<std::string>& paths)
{
    std::vector<std::string> prefixes;
    std::map<std::string, std::vector<std::string>> names;
    for (const std::string& p : paths)
    {
        const size_t slash = p.rfind('/');
        const std::string prefix = slash == std::string::npos ? std::string() : p.substr(0, slash + 1);
        const auto [it, added] = names.try_emplace(prefix);
        if (added)
            prefixes.push_back(prefix);
        it->second.push_back(p.substr(prefix.size()));
    }
    std::map<std::vector<std::string>, int64_t> set_index;
    std::vector<const std::vector<std::string>*> sets;
    man.key("shadow_dirs");
    man.begin('[');
    for (const std::string& prefix : prefixes)
    {
        const auto [it, added] = set_index.try_emplace(names[prefix], static_cast<int64_t>(sets.size()));
        if (added)
            sets.push_back(&it->first);
        man.begin('[');
        man.str(prefix);
        man.num(it->second);
        man.end(']');
    }
    man.end(']');
    man.key("shadow_sets");
    man.begin('[');
    for (const std::vector<std::string>* set : sets)
    {
        man.begin('[');
        for (const std::string& n : *set)
            man.str(n);
        man.end(']');
    }
    man.end(']');
}

struct ShadowGroups
{
    std::vector<std::pair<std::string, size_t>> dirs; // the folder part and the index of its names
    std::vector<std::vector<std::string>> sets;
};

bool read_shadows(const Json& m, ShadowGroups& out)
{
    const Json* dirs = get_array(m, "shadow_dirs");
    const Json* sets = get_array(m, "shadow_sets");
    if (!dirs || !sets)
        return false;
    for (const Json& s : sets->items)
    {
        if (s.type != Json::Type::Array)
            return false;
        std::vector<std::string>& names = out.sets.emplace_back();
        for (const Json& n : s.items)
        {
            if (n.type != Json::Type::String)
                return false;
            names.push_back(n.text);
        }
    }
    for (const Json& d : dirs->items)
    {
        if (d.type != Json::Type::Array || d.items.size() != 2 || d.items[0].type != Json::Type::String
            || d.items[1].type != Json::Type::Number || d.items[1].number < 0
            || static_cast<uint64_t>(d.items[1].number) >= out.sets.size())
            return false;
        out.dirs.emplace_back(d.items[0].text, static_cast<size_t>(d.items[1].number));
    }
    return true;
}

// True when a file is at a shadow path. A folder that is not on the disk has no disk file, so
// one test of the folder replaces the disk tests of its names. The host file system has no
// folders, so each name gets its test there.
bool any_shadow(hot::FileSystem* host, const ShadowGroups& g)
{
    for (const auto& [prefix, set] : g.dirs)
    {
        std::error_code ec;
        const bool disk = prefix.empty() || fs::is_directory(prefix, ec);
        for (const std::string& name : g.sets[set])
            if (hotc::shadow_exists(host, prefix + name, disk))
                return true;
    }
    return false;
}

bool parse_hex64(const std::string& s, uint64_t& out)
{
    if (s.size() != 16)
        return false;
    char* end = nullptr;
    out = std::strtoull(s.c_str(), &end, 16);
    return end == s.c_str() + s.size();
}

// The times and the size of a disk file. A move into place can keep the mtime and the size, not the ctime.
bool disk_stamp(const std::string& path, int64_t& mtime, int64_t& size, int64_t& ctime)
{
    const hotc::FileTimes t = hotc::file_times(path);
    mtime = static_cast<int64_t>(t.mtime_ns);
    size = static_cast<int64_t>(t.size);
    ctime = static_cast<int64_t>(t.ctime_ns);
    return t.exists;
}

// True when each file of "system" (lines "mtime size ctime path") has the same stamp. The stat calls run in parallel.
bool same_system_headers(const std::string& system, hot::FileSystem* fs)
{
    std::vector<const char*> lines;
    for (size_t at = 0, end; (end = system.find('\n', at)) != std::string::npos; at = end + 1)
        lines.push_back(system.data() + at);
    std::atomic<bool> same{true};
    detail::parallel_for(lines.size(), [&](size_t i) {
        char* p = nullptr;
        const int64_t mtime = std::strtoll(lines[i], &p, 10);
        const int64_t size = std::strtoll(p, &p, 10);
        const int64_t ctime = std::strtoll(p, &p, 10);
        if (*p != ' ') // a damaged line
        {
            same = false;
            return;
        }
        const std::string path(p + 1, std::strchr(p, '\n'));
        int64_t have_mtime = 0, have_size = 0, have_ctime = 0;
        // A file of the host file system now hides the disk file.
        if ((fs && fs->stat(path).exists) || !disk_stamp(path, have_mtime, have_size, have_ctime) || have_mtime != mtime
            || have_size != size || have_ctime != ctime)
            same = false;
    });
    return same;
}

// The parts of the slot output that belong to the classes of the script (hotc::SlotCarry).
struct OwnSlots
{
    std::string manifest, sigs, fields;
};

bool split_slots(const hotc::SlotCarry& carry, const hotc::TranslateResult& r, OwnSlots& own)
{
    if (r.slots_out.compare(0, carry.manifest.size(), carry.manifest) != 0)
        return false;
    if (r.sigs_out.compare(0, carry.sigs.size(), carry.sigs) != 0)
        return false;
    own.manifest = r.slots_out.substr(carry.manifest.size());
    const std::string rest = r.sigs_out.substr(carry.sigs.size());
    size_t pos = 0;
    while (pos < rest.size() && rest.compare(pos, 4, "sig ") == 0)
    {
        const size_t nl = rest.find('\n', pos);
        pos = nl == std::string::npos ? rest.size() : nl + 1;
    }
    own.sigs = rest.substr(0, pos);
    if (rest.compare(pos, carry.fields.size(), carry.fields) != 0)
        return false;
    own.fields = rest.substr(pos + carry.fields.size());
    // The parts must give the output again, else the entry is not safe.
    return carry.manifest + own.manifest == r.slots_out
        && carry.sigs + own.sigs + carry.fields + own.fields == r.sigs_out;
}

// The own manifest lines of a translate at generation "from" with the number "to". Each line of
// the new generation is "Cls::fn <from>". Another line gives no value: the rewrite is not known
// to give the output of a translate at "to".
std::optional<std::string> move_manifest(const std::string& own, int from, int to)
{
    const std::string tail = " " + std::to_string(from);
    std::string out;
    size_t pos = 0;
    while (pos < own.size())
    {
        const size_t nl = own.find('\n', pos);
        if (nl == std::string::npos)
            return std::nullopt;
        const std::string line = own.substr(pos, nl - pos);
        const size_t sp = line.find(' ');
        if (sp == std::string::npos || sp == 0 || line.compare(sp, std::string::npos, tail) != 0
            || line.find("::") == std::string::npos || line.find("::") > sp)
            return std::nullopt;
        out += line.substr(0, sp) + " " + std::to_string(to) + "\n";
        pos = nl + 1;
    }
    return out;
}

// The masked ranges of an import with a view hit: the ranges of the stored text and of the current
// text. The chunks between the ranges are equal (the views are equal).
struct MovedFile
{
    std::vector<uint32_t> before, now;
};

// The offset in the current text of a source map segment of the stored text. No value when the
// segment touches a masked range: the text there is not known to be the same.
std::optional<uint32_t> moved_offset(const MovedFile& m, uint32_t begin, uint32_t len)
{
    const size_t n = m.before.size() / 2;
    if (m.now.size() != m.before.size())
        return std::nullopt;
    // The first range that ends after "begin".
    size_t k = 0;
    while (k < n && m.before[2 * k + 1] <= begin)
        ++k;
    if (k < n && static_cast<uint64_t>(begin) + std::max<uint32_t>(len, 1) > m.before[2 * k])
        return std::nullopt;
    if (k == 0)
        return begin;
    const int64_t moved = static_cast<int64_t>(begin) - m.before[2 * k - 1] + m.now[2 * k - 1];
    if (moved < 0 || moved > 0xffffffffLL)
        return std::nullopt;
    return static_cast<uint32_t>(moved);
}

// The number of the first line that differs in two texts (1 is the first line).
size_t first_other_line(const std::string& a, const std::string& b)
{
    size_t line = 1;
    for (size_t i = 0; i < a.size() && i < b.size() && a[i] == b[i]; ++i)
        if (a[i] == '\n')
            ++line;
    return line;
}

bool same_indirect_names(const hotc::IndirectNames& a, const hotc::IndirectNames& b)
{
    return a.size() == b.size()
        && std::equal(a.begin(), a.end(), b.begin(),
            [](const auto& x, const auto& y)
            { return x.first == y.first && x.second.unit == y.second.unit && x.second.is_var == y.second.is_var; });
}

// The first part of "hit" that differs from "real", or an empty text.
std::string first_difference(const hotc::TranslateResult& hit, const hotc::TranslateResult& real)
{
    auto text = [](const char* what, const std::string& a, const std::string& b)
    { return a == b ? std::string() : std::string(what) + " line " + std::to_string(first_other_line(a, b)); };
    if (!real.ok)
        return "the new translate has errors";
    for (const std::string& d : {text("cpp", hit.cpp, real.cpp), text("warnings", hit.warnings, real.warnings),
             text("slots_out", hit.slots_out, real.slots_out), text("sigs_out", hit.sigs_out, real.sigs_out),
             text("iface", hit.iface, real.iface), text("iface_header", hit.iface_header, real.iface_header),
             text("shell_header", hit.shell_header, real.shell_header)})
        if (!d.empty())
            return d;
    if (hit.iface_hash != real.iface_hash)
        return "iface_hash";
    if (hit.unit != real.unit)
        return "unit";
    if (hit.keeps_fn_table != real.keeps_fn_table)
        return "keeps_fn_table";
    if (hit.import_hashes != real.import_hashes)
        return "import_hashes";
    if (!same_indirect_names(hit.indirect_names, real.indirect_names))
        return "indirect_names";
    if (hit.iface_info != real.iface_info)
        return "iface_info";
    if (hit.use_info != real.use_info)
        return "use_info";
    if (hit.slot_classes != real.slot_classes || hit.slot_keys != real.slot_keys)
        return "slot_keys";
    if (hit.import_lookups.size() != real.import_lookups.size())
        return "import_lookups";
    for (size_t i = 0; i < real.import_lookups.size(); ++i)
    {
        const hotc::ImportLookup& a = hit.import_lookups[i];
        const hotc::ImportLookup& b = real.import_lookups[i];
        if (a.path != b.path || a.from_dir != b.from_dir || a.from_unit_dir != b.from_unit_dir || a.file != b.file
            || a.text_hash != b.text_hash || a.view_hash != b.view_hash || a.array_tpl != b.array_tpl
            || a.view_masked != b.view_masked)
            return "import lookup " + std::to_string(i);
    }
    const auto& sa = hit.source_map.segments();
    const auto& sb = real.source_map.segments();
    for (size_t i = 0; i < sa.size() || i < sb.size(); ++i)
    {
        if (i >= sa.size() || i >= sb.size() || sa[i].script_begin != sb[i].script_begin
            || sa[i].script_len != sb[i].script_len || sa[i].gen_begin != sb[i].gen_begin
            || sa[i].gen_len != sb[i].gen_len || sa[i].file != sb[i].file)
            return "source map segment " + std::to_string(i);
    }
    const auto& fa = hit.source_map.files();
    const auto& fb = real.source_map.files();
    if (fa.size() != fb.size())
        return "source map files";
    for (size_t i = 0; i < fa.size(); ++i)
        if (fa[i].name != fb[i].name || fa[i].text != fb[i].text)
            return "source map file " + fa[i].name;
    if (hit.source_map.generic_names() != real.source_map.generic_names())
        return "source map generic names";
    // The lookups of each generated line give the same places.
    const int lines = static_cast<int>(std::count(real.cpp.begin(), real.cpp.end(), '\n')) + 1;
    for (int line = 1; line <= lines; ++line)
    {
        const std::optional<hotc::SourceLocation> la = hit.source_map.locate(line, 1);
        const std::optional<hotc::SourceLocation> lb = real.source_map.locate(line, 1);
        if (la.has_value() != lb.has_value()
            || (la && (la->file != lb->file || la->pos.line != lb->pos.line || la->pos.col != lb->pos.col)))
            return "source map lookup of cpp line " + std::to_string(line);
    }
    if (hit.imports != real.imports)
        return "imports";
    if (hit.dependencies != real.dependencies)
        return "dependencies";
    return std::string();
}

bool ends_with(const std::string& s, const char* tail)
{
    const size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

} // namespace

TranslateCache::TranslateCache(fs::path dir, std::string build_id, std::string extra)
    : dir_(std::move(dir))
    , build_id_(build_id.empty() ? std::string(hotc::translator_build_id()) : std::move(build_id))
    , extra_(std::move(extra))
{
    if (const char* v = std::getenv("HOT_TRANSLATE_VERIFY"); v && std::strcmp(v, "1") == 0)
        verify_hits_ = true;
}

bool TranslateCache::enabled_by_env()
{
    for (const char* name : {"HOT_CACHE", "HOT_TRANSLATE_CACHE"})
        if (const char* v = std::getenv(name); v && std::strcmp(v, "0") == 0)
            return false;
    return true;
}

ObjectCache::Key TranslateCache::make_key(const hotc::TranslateOptions& options) const
{
    std::error_code ec;
    const std::string cwd = fs::current_path(ec).generic_string();
    Hash64 a;
    Hash64 b(second_seed);
    add_options(a, options, build_id_, extra_, cwd);
    add_options(b, options, build_id_, extra_, cwd);
    return {a.value(), b.value()};
}

fs::path TranslateCache::entry_file(const ObjectCache::Key& key, int entry, const char* ext) const
{
    const std::string suffix = entry == 0 ? std::string() : "-" + std::to_string(entry);
    return dir_ / "tr" / (key.hex() + suffix + ext);
}

void TranslateCache::remove(const ObjectCache::Key& key)
{
    std::error_code ec;
    for (int i = 0; i < entry_count; ++i)
    {
        fs::remove(entry_file(key, i, ".json"), ec);
        fs::remove(entry_file(key, i, ".cpp"), ec);
        fs::remove(entry_file(key, i, ".data"), ec);
    }
}

std::optional<hotc::TranslateResult> TranslateCache::lookup(const hotc::TranslateOptions& options)
{
    std::optional<hotc::TranslateResult> r;
    if (options.resolve_refs)
        return r;
    bool by_view = false;
    bool by_generation = false;
    try
    {
        const ObjectCache::Key key = make_key(options);
        for (int i = 0; i < entry_count && !r; ++i)
        {
            by_view = false;
            by_generation = false;
            r = lookup_entry(options, key, i, by_view, by_generation);
        }
    }
    catch (...)
    {
        r.reset();
    }
    if (!r)
    {
        ++misses_;
        return r;
    }
    ++hits_;
    if (by_view)
        ++view_hits_;
    if (!by_view && !by_generation)
        return r;
    if (!verify_hits_)
        return r;
    // The check of a view hit or of a hit at another generation: a new translate must give the
    // same result.
    std::string diff;
    try
    {
        diff = first_difference(*r, hotc::translate(options));
    }
    catch (...)
    {
        diff = "the new translate throws";
    }
    if (diff.empty())
        return r;
    hotc::TranslateResult e;
    e.ok = false;
    e.imports = std::move(r->imports);
    e.diagnostics = options.script_name + ":1:1: error: the translate cache hit differs from a new translate: " + diff
        + " (HOT_TRANSLATE_VERIFY)\n";
    return e;
}

std::optional<hotc::TranslateResult> TranslateCache::lookup_entry(
    const hotc::TranslateOptions& o, const ObjectCache::Key& key, int entry, bool& by_view, bool& by_generation)
{
    const fs::path manifest = entry_file(key, entry, ".json");
    std::string text;
    Json m;
    if (!read_file(manifest, text) || !parse_json(text, m) || m.type != Json::Type::Object)
        return std::nullopt;
    int64_t version = 0;
    const std::string* hex = get_str(m, "key");
    if (!get_num(m, "version", version) || version != entry_version || !hex || *hex != key.hex())
        return std::nullopt;

    // The slot lines of the classes: the same lines give the same output. Each generation of a
    // line is relative to the generation of the translate, so an entry hits at another generation.
    // A translate at a generation less than 1 fails, so it has no hit.
    std::vector<std::string> classes, keys;
    const std::string* slots = get_str(m, "slots");
    int64_t made_at = 0;
    if (!get_list(m, "classes", classes) || !get_list(m, "keys", keys) || !slots || !get_num(m, "generation", made_at)
        || made_at < 1 || made_at > std::numeric_limits<int>::max() || o.generation < 1)
        return std::nullopt;
    const hotc::SlotCarry carry = hotc::carry_slots(o.slots_in, classes, keys, o.generation);
    if (hash_hex(carry.relative) != *slots)
        return std::nullopt;

    // Each search for an imported script finds the same file with the same text, or with a text
    // that has the same import view. A view hit moves the source map segments of the file.
    std::map<std::string, std::string> import_text;
    std::map<std::string, MovedFile> moved;
    std::vector<hotc::ImportLookup> lookups;
    const Json* imports = get_array(m, "imports");
    if (!imports)
        return std::nullopt;
    for (const Json& i : imports->items)
    {
        hotc::ImportLookup l;
        const std::string* path = get_str(i, "path");
        const std::string* from_dir = get_str(i, "from_dir");
        const std::string* from_unit_dir = get_str(i, "from_unit_dir");
        const std::string* file = get_str(i, "file");
        const std::string* hash = get_str(i, "hash");
        const std::string* view = get_str(i, "view");
        const std::string* array_tpl = get_str(i, "array_tpl");
        const Json* masked = get_array(i, "masked");
        int64_t view_hit = 0;
        if (!get_num(i, "view_hit", view_hit))
            return std::nullopt;
        if (!path || !from_dir || !from_unit_dir || !file || !hash || !parse_hex64(*hash, l.text_hash) || !view
            || !array_tpl || !masked)
            return std::nullopt;
        std::vector<uint32_t> before;
        for (const Json& n : masked->items)
        {
            if (n.type != Json::Type::Number || n.number < 0 || n.number > 0xffffffffLL)
                return std::nullopt;
            before.push_back(static_cast<uint32_t>(n.number));
        }
        std::string found_text, found_file, unit;
        if (!hotc::find_import(o, *path, *from_dir, *from_unit_dir, found_text, found_file, unit)
            || found_file != *file)
            return std::nullopt;
        if (!view->empty())
        {
            l.array_tpl = *array_tpl;
            l.view_masked = before;
            uint64_t v = 0;
            if (!parse_hex64(*view, v))
                return std::nullopt;
            l.view_hash = v;
        }
        const uint64_t found_hash = hotc::text_hash(found_text);
        if (found_hash != l.text_hash)
        {
            // Another text: the view must be the same. No stored view is a miss. An entry with a
            // warning in the file has no view hit (the store tells why).
            if (view->empty() || view_hit != 1)
                return std::nullopt;
            const std::optional<hotc::ImportView> now = hotc::import_view(found_text, *array_tpl);
            if (!now || now->hash != *l.view_hash || now->masked.size() != before.size())
                return std::nullopt;
            // Two searches of one file have the same text and the same ranges.
            moved[*file] = {before, now->masked};
            l.text_hash = found_hash;
            l.view_masked = now->masked;
            by_view = true;
        }
        l.path = *path;
        l.from_dir = *from_dir;
        l.from_unit_dir = *from_unit_dir;
        l.file = *file;
        import_text[*file] = std::move(found_text);
        lookups.push_back(std::move(l));
    }

    // The headers of the host file system have the same text.
    std::vector<std::pair<std::string, std::string>> virtual_files;
    std::set<std::string> virtual_paths;
    const Json* virtuals = get_array(m, "virtual");
    if (!virtuals)
        return std::nullopt;
    for (const Json& v : virtuals->items)
    {
        const std::string* path = get_str(v, "path");
        const std::string* hash = get_str(v, "hash");
        std::string content;
        if (!path || !hash || !o.fs || !o.fs->read(*path, content) || hash_hex(content) != *hash)
            return std::nullopt;
        virtual_paths.insert(*path);
        virtual_files.emplace_back(*path, std::move(content));
    }

    // The disk headers have the same stamps.
    const Json* deps = get_array(m, "deps");
    if (!deps)
        return std::nullopt;
    for (const Json& d : deps->items)
    {
        const std::string* path = get_str(d, "path");
        const std::string* kind = get_str(d, "kind");
        if (!path || !kind)
            return std::nullopt;
        if (*kind == "import")
        {
            if (!import_text.count(*path))
                return std::nullopt;
            continue;
        }
        if (*kind == "vfs")
        {
            if (!virtual_paths.count(*path))
                return std::nullopt;
            continue;
        }
        int64_t mtime = 0, size = 0, ctime = 0, have_mtime = 0, have_size = 0, have_ctime = 0;
        if (*kind != "disk" || !get_num(d, "mtime", mtime) || !get_num(d, "size", size) || !get_num(d, "ctime", ctime))
            return std::nullopt;
        // A file of the host file system now hides the disk file.
        if (o.fs && o.fs->stat(*path).exists)
            return std::nullopt;
        if (!disk_stamp(*path, have_mtime, have_size, have_ctime) || have_mtime != mtime || have_size != size
            || have_ctime != ctime)
            return std::nullopt;
    }

    const std::string* system = get_str(m, "system");
    if (!system || !same_system_headers(*system, o.fs.get()))
        return std::nullopt;

    // No file is at a shadow path: the header search finds the same headers.
    ShadowGroups shadows;
    if (!read_shadows(m, shadows) || any_shadow(o.fs.get(), shadows))
        return std::nullopt;

    // The payload files have the hashes of the store.
    std::string cpp, data_text;
    Json data;
    const std::string* cpp_hash = get_str(m, "cpp_hash");
    const std::string* data_hash = get_str(m, "data_hash");
    if (!cpp_hash || !data_hash || !read_file(entry_file(key, entry, ".cpp"), cpp) || hash_hex(cpp) != *cpp_hash
        || !read_file(entry_file(key, entry, ".data"), data_text) || hash_hex(data_text) != *data_hash
        || !parse_json(data_text, data) || data.type != Json::Type::Object)
        return std::nullopt;

    hotc::TranslateResult r;
    const std::string* unit = get_str(data, "unit");
    const std::string* warnings = get_str(data, "warnings");
    const std::string* iface = get_str(data, "iface");
    const std::string* iface_hash = get_str(data, "iface_hash");
    const std::string* iface_header = get_str(data, "iface_header");
    const std::string* shell_header = get_str(data, "shell_header");
    const std::string* own_manifest = get_str(data, "own_manifest");
    const std::string* own_sigs = get_str(data, "own_sigs");
    const std::string* own_fields = get_str(data, "own_fields");
    int64_t keeps_fn_table = 0;
    std::vector<std::string> import_files;
    if (!get_num(data, "keeps_fn_table", keeps_fn_table) || !unit || !warnings || !iface || !iface_hash || !parse_hex64(*iface_hash, r.iface_hash) || !iface_header || !shell_header
        || !own_manifest || !own_sigs || !own_fields || !get_list(data, "dependencies", r.dependencies)
        || !get_list(data, "imports", import_files))
        return std::nullopt;
    const Json* import_hashes = get_array(data, "import_hashes");
    const Json* segments = get_array(data, "segments");
    const Json* generic_names = get_array(data, "generic_names");
    if (!import_hashes || !segments || !generic_names || segments->items.size() % 5 != 0
        || generic_names->items.size() % 2 != 0)
        return std::nullopt;
    for (const Json& h : import_hashes->items)
    {
        const std::string* u = get_str(h, "unit");
        const std::string* v = get_str(h, "hash");
        uint64_t value = 0;
        if (!u || !v || !parse_hex64(*v, value))
            return std::nullopt;
        r.import_hashes.emplace_back(*u, value);
    }
    // An entry from before the version 9 has no list: the version check rejects it. The list can be empty.
    const Json* indirect = get_array(data, "indirect_names");
    if (!indirect)
        return std::nullopt;
    for (const Json& n : indirect->items)
    {
        const std::string* name = get_str(n, "name");
        const std::string* unit = get_str(n, "unit");
        const std::string* kind = get_str(n, "kind");
        if (!name || !unit || !kind)
            return std::nullopt;
        r.indirect_names[*name] = hotc::IndirectName{*unit, *kind == "var"};
    }
    std::vector<const MovedFile*> moved_of_file{nullptr}; // by the file number of the source map
    for (const std::string& f : import_files)
    {
        auto it = import_text.find(f);
        if (it == import_text.end())
            return std::nullopt;
        r.imports.emplace_back(f, it->second);
        r.source_map.add_file(f, it->second);
        const auto m = moved.find(f);
        moved_of_file.push_back(m == moved.end() ? nullptr : &m->second);
    }
    for (size_t i = 0; i < segments->items.size(); i += 5)
    {
        uint32_t v[5];
        for (size_t k = 0; k < 5; ++k)
        {
            const Json& n = segments->items[i + k];
            if (n.type != Json::Type::Number || n.number < 0 || n.number > 0xffffffffLL)
                return std::nullopt;
            v[k] = static_cast<uint32_t>(n.number);
        }
        // A segment of an import with a view hit: the masked bodies before it can have another size.
        if (v[4] != 0 && v[4] < moved_of_file.size() && moved_of_file[v[4]])
        {
            const std::optional<uint32_t> at = moved_offset(*moved_of_file[v[4]], v[0], v[1]);
            if (!at)
                return std::nullopt;
            v[0] = *at;
        }
        r.source_map.add({v[0], v[1], v[2], v[3], v[4]});
    }
    hotc::SourceMap::GenericNames names;
    for (size_t i = 0; i < generic_names->items.size(); i += 2)
    {
        const Json& a = generic_names->items[i];
        const Json& b = generic_names->items[i + 1];
        if (a.type != Json::Type::String || b.type != Json::Type::String)
            return std::nullopt;
        names.emplace_back(a.text, b.text);
    }
    r.source_map.set_generic_names(std::move(names));
    r.source_map.build(o.script_text, cpp);

    r.ok = true;
    r.cpp = std::move(cpp);
    // The new manifest lines of another generation have the number of this generation.
    if (made_at != o.generation)
    {
        const std::optional<std::string> moved_manifest =
            move_manifest(*own_manifest, static_cast<int>(made_at), o.generation);
        if (!moved_manifest)
            return std::nullopt;
        r.slots_out = carry.manifest + *moved_manifest;
        by_generation = true;
    }
    else
        r.slots_out = carry.manifest + *own_manifest;
    r.sigs_out = carry.sigs + *own_sigs + carry.fields + *own_fields;
    r.warnings = *warnings;
    r.virtual_files = std::move(virtual_files);
    r.iface = *iface;
    r.unit = *unit;
    r.keeps_fn_table = keeps_fn_table != 0;
    // The fine interface data. A missing or bad field gives unknown data (rule 2), not a miss.
    const std::string* fine = get_str(data, "iface_info");
    if (!fine || !hot::decode_iface_info(*fine, r.iface_info) || r.iface_info.hash != r.iface_hash)
        r.iface_info = hot::IfaceInfo{};
    if (const std::string* names = get_str(data, "use_names");
        names && hot::decode_use_names(*names, r.use_info.names) && get_list(data, "use_strong", r.use_info.strong))
        r.use_info.known = true;
    else
        r.use_info = hot::UseInfo{};
    r.iface_header = *iface_header;
    r.shell_header = *shell_header;
    r.import_lookups = std::move(lookups);
    r.slot_classes = std::move(classes);
    r.slot_keys = std::move(keys);
    for (const auto& [prefix, set] : shadows.dirs)
        for (const std::string& name : shadows.sets[set])
            r.shadow_paths.push_back(prefix + name);

    // The time of the manifest is the age of the entry for ObjectCache::trim.
    std::error_code touch_ec;
    fs::last_write_time(manifest, fs::file_time_type::clock::now(), touch_ec);
    return r;
}

bool TranslateCache::store(const hotc::TranslateOptions& o, const hotc::TranslateResult& r,
    fs::file_time_type started, std::string& error)
{
    try
    {
        if (!r.ok || !r.diagnostics.empty())
        {
            error = "the translate has errors";
            return false;
        }
        // The front end of a ".cpp" script parses its own includes. Its list of dependencies is
        // not known to be complete, so it gets no entry.
        if (ends_with(o.script_name, ".cpp"))
        {
            error = "a .cpp script has no entry";
            return false;
        }
        const hotc::SlotCarry carry = hotc::carry_slots(o.slots_in, r.slot_classes, r.slot_keys, o.generation);
        OwnSlots own;
        if (!split_slots(carry, r, own))
        {
            error = "the slot output does not split";
            return false;
        }
        // A lookup at another generation changes the numbers of the new manifest lines. Each
        // line must have the generation of the translate.
        if (o.generation < 1 || move_manifest(own.manifest, o.generation, o.generation) != own.manifest)
        {
            error = "the new slot lines have another generation";
            return false;
        }
        // Each imported script has a search with the hash of its text.
        std::map<std::string, uint64_t> lookup_hash;
        for (const hotc::ImportLookup& l : r.import_lookups)
            lookup_hash[l.file] = l.text_hash;
        std::set<std::string> import_files;
        for (const auto& [file, text] : r.imports)
        {
            auto it = lookup_hash.find(file);
            if (it == lookup_hash.end() || it->second != hotc::text_hash(text))
            {
                error = "the import '" + file + "' has no search";
                return false;
            }
            import_files.insert(file);
        }
        // The source map has the imported scripts as files, in the same order.
        const std::vector<hotc::SourceFile>& map_files = r.source_map.files();
        bool same_files = map_files.size() == r.imports.size();
        for (size_t i = 0; same_files && i < map_files.size(); ++i)
            same_files = map_files[i].name == r.imports[i].first && map_files[i].text == r.imports[i].second;
        if (!same_files)
        {
            error = "the source map has other files than the imports";
            return false;
        }

        Writer man;
        man.begin('{');
        man.field("version", entry_version);
        man.field("key", make_key(o).hex());
        man.list("classes", r.slot_classes);
        man.list("keys", r.slot_keys);
        man.field("slots", hash_hex(carry.relative));
        man.field("generation", o.generation);
        // The variant: the slot digest and the imported texts. A store replaces the entry of the
        // same variant, because that entry is not valid now (a lookup of it missed).
        std::string variant_text = hash_hex(carry.relative);
        for (const hotc::ImportLookup& l : r.import_lookups)
            variant_text += "\n" + l.file + "\n" + hex64(l.text_hash);
        const std::string variant = hash_hex(variant_text);
        man.field("variant", variant);
        man.key("imports");
        man.begin('[');
        for (const hotc::ImportLookup& l : r.import_lookups)
        {
            man.begin('{');
            man.field("path", l.path);
            man.field("from_dir", l.from_dir);
            man.field("from_unit_dir", l.from_unit_dir);
            man.field("file", l.file);
            man.field("hash", hex64(l.text_hash));
            // The import view: a lookup takes another text with the same view. A warning can have a
            // place in the import, for example a field of an imported class. A body edit can move that
            // place, and the view does not see it. So the entry keeps no view when a warning names the file.
            const size_t slash = l.file.find_last_of("/\\");
            const std::string base_name = slash == std::string::npos ? l.file : l.file.substr(slash + 1);
            const bool warned = !base_name.empty() && r.warnings.find(base_name) != std::string::npos;
            man.field("view", l.view_hash ? hex64(*l.view_hash) : std::string());
            man.key("view_hit");
            man.num(warned ? 0 : 1);
            man.field("array_tpl", l.array_tpl);
            man.key("masked");
            man.begin('[');
            for (const uint32_t v : l.view_masked)
                man.num(v);
            man.end(']');
            man.end('}');
        }
        man.end(']');
        std::set<std::string> virtual_paths;
        man.key("virtual");
        man.begin('[');
        for (const auto& [path, content] : r.virtual_files)
        {
            virtual_paths.insert(path);
            man.begin('{');
            man.field("path", path);
            man.field("hash", hash_hex(content));
            man.end('}');
        }
        man.end(']');
        // A header that changed after the start of the parse (or near it, with a coarse file
        // time) can differ from the text of the parse. A session entry can come from a parse of
        // an earlier translate, so the earlier time of the two starts applies.
        int64_t start_ns = to_ns(started);
        if (r.parse_start_ns != 0)
            start_ns = std::min(start_ns, r.parse_start_ns);
        // The stamps use the system clock, so move the start to that clock by its age.
        const int64_t age = to_ns(fs::file_time_type::clock::now()) - start_ns;
        const int64_t newest = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count()
            - age - int64_t(2000000000);
        // The stat calls of a few thousand headers run in parallel. The loop below reads the results.
        struct Stamp
        {
            int64_t mtime = 0, size = 0, ctime = 0;
            bool ok = false, changed = false;
        };
        // The system headers get the same stamps and the same checks.
        std::vector<std::string> inputs = r.dependencies;
        inputs.insert(inputs.end(), r.system_headers.begin(), r.system_headers.end());
        std::vector<Stamp> stamps(inputs.size());
        detail::parallel_for(stamps.size(), [&](size_t i) {
            stamps[i].ok = disk_stamp(inputs[i], stamps[i].mtime, stamps[i].size, stamps[i].ctime);
            // The stamp comes first: a later change gives a different stamp at the lookup.
            stamps[i].changed = hotc::disk_changed_since(inputs[i], start_ns);
        });
        man.key("deps");
        man.begin('[');
        size_t dep_index = 0;
        for (const std::string& d : r.dependencies)
        {
            const Stamp stamp = stamps[dep_index++];
            man.begin('{');
            man.field("path", d);
            if (import_files.count(d))
                man.field("kind", "import");
            else if (virtual_paths.count(d))
                man.field("kind", "vfs");
            else
            {
                if (o.fs && o.fs->stat(d).exists)
                {
                    error = "the host file '" + d + "' is not in the virtual files";
                    return false;
                }
                const int64_t mtime = stamp.mtime, size = stamp.size;
                if (!stamp.ok)
                {
                    error = "cannot stat '" + d + "'";
                    return false;
                }
                if (mtime > newest || stamp.changed) // a moved file keeps its mtime, not its ctime
                {
                    error = "the header '" + d + "' changed during the translate";
                    return false;
                }
                man.field("kind", "disk");
                man.field("mtime", mtime);
                man.field("size", size);
                man.field("ctime", stamp.ctime);
            }
            man.end('}');
        }
        man.end(']');
        // One text, not one object for each file: a unit has about 1000 system headers, and each lookup reads them.
        std::string system;
        for (const std::string& d : r.system_headers)
        {
            const Stamp stamp = stamps[dep_index++];
            if (!stamp.ok || stamp.mtime > newest || stamp.changed || d.find('\n') != std::string::npos)
            {
                error = "the system header '" + d + "' changed during the translate";
                return false;
            }
            system += std::to_string(stamp.mtime) + ' ' + std::to_string(stamp.size) + ' ' + std::to_string(stamp.ctime)
                + ' ' + d + '\n';
        }
        man.field("system", system);
        // A file at a shadow path now hides a header of the parse.
        write_shadows(man, r.shadow_paths);
        const size_t hidden = detail::find_any_parallel(r.shadow_paths,
            [&](const std::string& s) { return hotc::shadow_exists(o.fs.get(), s); });
        if (hidden != r.shadow_paths.size())
        {
            error = "the file '" + r.shadow_paths[hidden] + "' hides a header of the parse";
            return false;
        }

        Writer data;
        data.begin('{');
        data.field("unit", r.unit);
        data.field("keeps_fn_table", int64_t{r.keeps_fn_table});
        data.field("warnings", r.warnings);
        data.field("iface", r.iface);
        data.field("iface_hash", hex64(r.iface_hash));
        data.field("iface_header", r.iface_header);
        data.field("shell_header", r.shell_header);
        data.field("own_manifest", own.manifest);
        data.field("own_sigs", own.sigs);
        data.field("own_fields", own.fields);
        data.list("dependencies", r.dependencies);
        std::vector<std::string> files;
        for (const auto& i : r.imports)
            files.push_back(i.first);
        data.list("imports", files);
        if (r.iface_info.known)
            data.field("iface_info", hot::encode_iface_info(r.iface_info));
        if (r.use_info.known)
        {
            data.field("use_names", hot::encode_use_names(r.use_info.names));
            data.list("use_strong", r.use_info.strong);
        }
        data.key("import_hashes");
        data.begin('[');
        for (const auto& [unit, hash] : r.import_hashes)
        {
            data.begin('{');
            data.field("unit", unit);
            data.field("hash", hex64(hash));
            data.end('}');
        }
        data.end(']');
        data.key("indirect_names");
        data.begin('[');
        for (const auto& [name, n] : r.indirect_names)
        {
            data.begin('{');
            data.field("name", name);
            data.field("unit", n.unit);
            data.field("kind", std::string(n.is_var ? "var" : "fn"));
            data.end('}');
        }
        data.end(']');
        data.key("segments");
        data.begin('[');
        for (const hotc::SourceSegment& s : r.source_map.segments())
            for (const uint32_t v : {s.script_begin, s.script_len, s.gen_begin, s.gen_len, s.file})
                data.num(v);
        data.end(']');
        data.key("generic_names");
        data.begin('[');
        for (const auto& [a, b] : r.source_map.generic_names())
        {
            data.str(a);
            data.str(b);
        }
        data.end(']');
        data.end('}');

        man.field("cpp_hash", hash_hex(r.cpp));
        man.field("data_hash", hash_hex(data.out));
        man.end('}');

        const ObjectCache::Key key = make_key(o);
        std::error_code ec;
        fs::create_directories(dir_ / "tr", ec);
        if (ec)
        {
            error = "cannot create " + (dir_ / "tr").string() + ": " + ec.message();
            return false;
        }
        // The entry of the store: the entry of the same variant, else a free entry, else the entry
        // with the oldest use (a hit sets the time of the manifest).
        int entry = -1;
        int free_entry = -1;
        int oldest = 0;
        fs::file_time_type oldest_time = fs::file_time_type::max();
        for (int i = 0; i < entry_count && entry < 0; ++i)
        {
            const fs::path old = entry_file(key, i, ".json");
            std::string old_text;
            Json old_m;
            int64_t old_version = 0;
            std::error_code tec;
            const fs::file_time_type time = fs::last_write_time(old, tec);
            if (tec || !read_file(old, old_text) || !parse_json(old_text, old_m) || old_m.type != Json::Type::Object
                || !get_num(old_m, "version", old_version) || old_version != entry_version)
            {
                if (free_entry < 0)
                    free_entry = i;
                continue;
            }
            const std::string* old_variant = get_str(old_m, "variant");
            if (old_variant && *old_variant == variant)
                entry = i;
            else if (time < oldest_time)
            {
                oldest_time = time;
                oldest = i;
            }
        }
        if (entry < 0)
            entry = free_entry >= 0 ? free_entry : oldest;
        // The manifest comes last: an entry without it is a miss.
        if (!write_file_atomic(entry_file(key, entry, ".cpp"), r.cpp, error)
            || !write_file_atomic(entry_file(key, entry, ".data"), data.out, error)
            || !write_file_atomic(entry_file(key, entry, ".json"), man.out, error))
            return false;
        return true;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
    catch (...)
    {
        error = "unknown error";
        return false;
    }
}

} // namespace hot
