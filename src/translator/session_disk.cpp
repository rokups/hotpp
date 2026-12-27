// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The form: the magic, the header fields, then the entry fields in the order of the field lists below.
// An integer is little endian with the size of its type. A bool or an enum is one byte. A string, a
// vector, a set or a map has a 32-bit count, then the elements in order (a key before its value).
#include "session_disk.h"

#ifdef __linux__
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <set>
#include <sstream>
#include <type_traits>

namespace hotc::detail
{
namespace
{
using Entry = TranslatorSession::Impl::Entry;

constexpr std::string_view kMagic{"HOTCSESS"};
constexpr int kMaxTypeDepth = 256; // a corrupt file must not overflow the stack

constexpr uint8_t enum_max(ParamMode) { return static_cast<uint8_t>(ParamMode::ByVal); }
constexpr uint8_t enum_max(TypeRef::Kind) { return static_cast<uint8_t>(TypeRef::Kind::Number); }
constexpr uint8_t enum_max(TypeRef::Mark::Kind) { return static_cast<uint8_t>(TypeRef::Mark::Kind::Amp); }

// One field list for each struct: the writer and the reader use the same list, so they cannot differ.
template <class M, class F> void mark_fields(M& m, F& f)
{
    f(m.kind, m.literal, m.size, m.text, m.span, m.pos);
}
template <class T, class F> void type_fields(T& t, F& f)
{
    f(t.kind, t.handle, t.value_box, t.from_value, t.readonly, t.mode, t.words, t.path, t.has_args, t.args, t.marks,
        t.array_tpl, t.vector, t.name, t.pos, t.handle_pos, t.handle_end, t.args_end);
}
template <class V, class F> void virtual_fields(V& v, F& f)
{
    f(v.name, v.ret, v.owner, v.param_names, v.from, v.ptypes, v.canon, v.forms.params, v.forms.result, v.forms.ok,
        v.is_const, v.pure, v.final_, v.no_except, v.host, v.prot);
}
template <class B, class F> void base_fields(B& b, F& f)
{
    f(b.name, b.virtuals, b.members, b.virtual_dtor, b.ctor_kind, b.default_ctor, b.any_ctor, b.final_cls, b.too_deep,
        b.bases, b.walk_public, b.esft);
}
template <class T, class F> void facts_fields(T& t, F& f)
{
    f(t.known, t.is_class, t.copy, t.nothrow_move, t.polymorphic, t.final_, t.plain, t.arrow, t.esft, t.is_enum,
        t.is_union, t.shared_like, t.no_default_ctor, t.stub_handle, t.members);
}
template <class S, class F> void stamp_fields(S& s, F& f)
{
    f(s.path, s.mtime_ns, s.ctime_ns, s.size, s.ino, s.hashed, s.hash, s.virt, s.version, s.system, s.stale);
}
template <class D, class F> void decl_fields(D& d, F& f)
{
    f(d.qname, d.file, d.offset);
}
template <class P, class F> void index_fields(P& p, F& f)
{
    f(p.ready, p.declared, p.code);
}
template <class E, class F> void entry_fields(E& e, F& f)
{
    f(e.files, e.bases, e.hierarchy, e.facts, e.queries, e.global_types, e.has_global_types, e.index,
        e.parse_start_ns);
}

struct Writer
{
    std::string out;
    size_t len = 0; // the used bytes of "out"; the rest is room

    // The out-of-line std::string::append is slow for many small parts.
    char* room(size_t n)
    {
        if (out.size() - len < n)
            out.resize(std::max(out.size() * 2, len + n + 4096));
        char* p = out.data() + len;
        len += n;
        return p;
    }
    void bytes(const char* p, size_t n)
    {
        if (n)
            std::memcpy(room(n), p, n);
    }

    template <class... A> void operator()(const A&... a) { (put(a), ...); }
    template <class T> void put(const T& v)
    {
        static_assert(std::is_integral_v<T> || std::is_enum_v<T>);
        if constexpr (std::is_enum_v<T>)
            *room(1) = static_cast<char>(v);
        else
        {
            char* b = room(sizeof(T));
            for (size_t i = 0; i < sizeof(T); ++i)
                b[i] = static_cast<char>(static_cast<uint64_t>(v) >> (8 * i));
        }
    }
    void put(const std::string& s)
    {
        put(static_cast<uint32_t>(s.size()));
        bytes(s.data(), s.size());
    }
    template <class T> void put(const std::vector<T>& v)
    {
        put(static_cast<uint32_t>(v.size()));
        for (const T& x : v)
            put(x);
    }
    template <class T> void put(const std::set<T>& v)
    {
        put(static_cast<uint32_t>(v.size()));
        for (const T& x : v)
            put(x);
    }
    template <class K, class V> void put(const std::map<K, V>& m)
    {
        put(static_cast<uint32_t>(m.size()));
        for (const auto& [k, v] : m)
            (*this)(k, v);
    }
    void put(const TypeRef::Mark& m) { mark_fields(m, *this); }
    void put(const TypeRef& t) { type_fields(t, *this); }
    void put(const NativeVirtual& v) { virtual_fields(v, *this); }
    void put(const BaseInfo& b) { base_fields(b, *this); }
    void put(const TypeFacts& t) { facts_fields(t, *this); }
    void put(const FileStamp& s) { stamp_fields(s, *this); }
    void put(const ProbeIndex::Decl& d) { decl_fields(d, *this); }
    void put(const ProbeIndex& p) { index_fields(p, *this); }
    void put(const Entry& e) { entry_fields(e, *this); }
};

// After the first error "ok" stays false and each read stops at once.
struct Reader
{
    std::string_view in;
    size_t pos = 0;
    bool ok = true;
    int depth = 0;

    bool take(size_t n)
    {
        ok = ok && in.size() - pos >= n;
        return ok;
    }
    // Each element has one byte at least, so a count above the remaining bytes is corrupt.
    uint32_t count()
    {
        uint32_t n = 0;
        get(n);
        ok = ok && n <= in.size() - pos;
        return ok ? n : 0;
    }

    template <class... A> void operator()(A&... a) { (get(a), ...); }
    template <class T> void get(T& v)
    {
        static_assert(std::is_integral_v<T> || std::is_enum_v<T>);
        if constexpr (std::is_same_v<T, bool>)
        {
            uint8_t b = 0;
            get(b);
            ok = ok && b <= 1;
            v = b != 0;
        }
        else if constexpr (std::is_enum_v<T>)
        {
            uint8_t b = 0;
            get(b);
            ok = ok && b <= enum_max(T{});
            v = static_cast<T>(b);
        }
        else if (take(sizeof(T)))
        {
            uint64_t x = 0;
            for (size_t i = 0; i < sizeof(T); ++i)
                x |= uint64_t{static_cast<uint8_t>(in[pos + i])} << (8 * i);
            pos += sizeof(T);
            v = static_cast<T>(x);
        }
    }
    void get(std::string& s)
    {
        uint32_t n = 0;
        get(n);
        if (!take(n))
            return;
        s.assign(in.data() + pos, n);
        pos += n;
    }
    template <class T> void get(std::vector<T>& v)
    {
        v.clear();
        uint32_t n = count();
        v.reserve(std::min<uint32_t>(n, 64)); // the cap keeps a corrupt count from a large allocation
        for (; n > 0 && ok; --n)
            get(v.emplace_back());
    }
    template <class T> void get(std::set<T>& v)
    {
        v.clear();
        const uint32_t total = count();
        for (uint32_t i = 0; i < total && ok; ++i)
        {
            T x{};
            get(x);
            v.emplace_hint(v.end(), std::move(x));
            ok = ok && v.size() == size_t{i} + 1; // a repeated element is corrupt
        }
    }
    template <class K, class V> void get(std::map<K, V>& m)
    {
        m.clear();
        const uint32_t total = count();
        for (uint32_t i = 0; i < total && ok; ++i)
        {
            K k{};
            V v{};
            (*this)(k, v);
            m.emplace_hint(m.end(), std::move(k), std::move(v));
            ok = ok && m.size() == size_t{i} + 1; // a repeated key is corrupt
        }
    }
    void get(TypeRef::Mark& m) { mark_fields(m, *this); }
    void get(TypeRef& t)
    {
        ok = ok && ++depth <= kMaxTypeDepth;
        if (ok)
            type_fields(t, *this);
        --depth;
    }
    void get(NativeVirtual& v) { virtual_fields(v, *this); }
    void get(BaseInfo& b) { base_fields(b, *this); }
    void get(TypeFacts& t) { facts_fields(t, *this); }
    void get(FileStamp& s) { stamp_fields(s, *this); }
    void get(ProbeIndex::Decl& d) { decl_fields(d, *this); }
    void get(ProbeIndex& p) { index_fields(p, *this); }
    void get(Entry& e) { entry_fields(e, *this); }
};

} // namespace

std::string serialize_entry(const SessionDiskHeader& header, const Entry& entry)
{
    Writer w;
    w.bytes(kMagic.data(), kMagic.size());
    w(header.version, header.libclang_version, header.exe_stamp, header.key, header.env, header.system_dirs);
    w.put(entry);
    w.out.resize(w.len);
    return std::move(w.out);
}

bool deserialize_entry(std::string_view bytes, const SessionDiskHeader& expected, Entry& out, SessionDiskHeader* got)
{
    Reader r{bytes};
    SessionDiskHeader h;
    bool ok = r.take(kMagic.size()) && bytes.substr(0, kMagic.size()) == kMagic;
    if (ok)
    {
        r.pos = kMagic.size();
        r(h.version);
        ok = r.ok && h.version == expected.version; // an older version can have other header fields
        if (ok)
            r(h.libclang_version, h.exe_stamp, h.key, h.env, h.system_dirs);
        ok = ok && r.ok && h.libclang_version == expected.libclang_version && h.exe_stamp == expected.exe_stamp
            && h.key == expected.key && h.env == expected.env;
    }
    if (ok)
    {
        r.get(out);
        ok = r.ok && r.pos == bytes.size();
    }
    if (!ok)
        out.reset();
    else if (got)
        *got = std::move(h);
    return ok;
}

std::string system_dir_stamps(const std::vector<FileStamp>& files)
{
    // libclang picks the newest toolchain folder (/usr/include/c++/<ver>, /usr/lib/gcc/<triple>/<ver>): a new
    // one adds an entry to a folder above a used header, and that changes the time of the folder. libclang gives
    // paths such as "/usr/bin/../lib64/gcc/<triple>/<ver>/../../../../include/c++/<ver>/vector": the lexical
    // parents then also hold the folder of the GCC versions.
    // shortcut: no folders with fewer than 3 parts ("/", "/usr", "/usr/lib", "/tmp/x"), as they change often;
    // a toolchain directly in such a folder (/opt/<ver>) is not seen. Add a stamp of the sysroot when a build needs it.
    std::set<std::string> raw; // the parents in the form of libclang, once each
    for (const FileStamp& f : files)
        if (f.system)
            for (std::filesystem::path p = std::filesystem::path(f.path).parent_path();
                 p.has_relative_path() && raw.insert(p.string()).second;)
                p = p.parent_path();
    std::set<std::filesystem::path> dirs;
    for (const std::string& r : raw)
    {
        // The real path: a lexical ".." after a symbolic link (/usr/lib64) gives another folder.
        std::error_code ec;
        const std::filesystem::path n = std::filesystem::weakly_canonical(r, ec);
        const std::filesystem::path rel = n.relative_path();
        if (!ec && std::distance(rel.begin(), rel.end()) >= 3)
            dirs.insert(n);
    }
    std::string text;
    for (const std::filesystem::path& d : dirs)
    {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(d, ec);
        text += d.string() + " " + std::to_string(ec ? -1 : static_cast<long long>(t.time_since_epoch().count())) + "\n";
    }
    return text;
}

std::string exe_stamp()
{
#ifdef __linux__
    std::error_code e1, e2;
    const auto size = std::filesystem::file_size("/proc/self/exe", e1);
    const auto time = std::filesystem::last_write_time("/proc/self/exe", e2);
    if (!e1 && !e2)
        return std::to_string(size) + ":" + std::to_string(static_cast<long long>(time.time_since_epoch().count()));
#endif
    return {}; // shortcut: no stamp off Linux, so no facts cache there; add the exe path of Windows and macOS when a build needs it
}

SessionDiskHeader disk_header(const std::string& key)
{
    static const std::string clang_version = []
    {
        const CXString v = clang_getClangVersion();
        std::string s = clang_getCString(v);
        clang_disposeString(v);
#ifdef __linux__
        // A shared libclang is not in the stamp of the executable.
        Dl_info info{};
        std::error_code e1, e2;
        if (dladdr(reinterpret_cast<void*>(&clang_getClangVersion), &info) && info.dli_fname)
        {
            const auto size = std::filesystem::file_size(info.dli_fname, e1);
            const auto time = std::filesystem::last_write_time(info.dli_fname, e2);
            s += " " + std::string(info.dli_fname) + " " + (e1 || e2 ? std::string("?")
                : std::to_string(size) + ":" + std::to_string(static_cast<long long>(time.time_since_epoch().count())));
        }
#endif
        return s;
    }();
    static const std::string exe = exe_stamp();
    SessionDiskHeader h;
    h.libclang_version = clang_version;
    h.exe_stamp = exe;
    h.key = key;
    for (const char* name : {"CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH"})
        if (const char* v = std::getenv(name))
            h.env += std::string(name) + "=" + v + "\n";
    return h;
}

std::string facts_file(const std::string& dir, const std::string& key)
{
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.facts", static_cast<unsigned long long>(std::hash<std::string>{}(key)));
    return (std::filesystem::path(dir) / name).string();
}

bool load_entry_file(const std::string& path, const SessionDiskHeader& header, Entry& out)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream bytes;
    if (!(in && bytes << in.rdbuf()))
        return false;
    // The last 8 bytes are a hash of the others: a changed byte must not give a valid entry with a wrong value.
    const std::string all = bytes.str();
    const std::string_view data = std::string_view(all).substr(0, all.size() < 8 ? 0 : all.size() - 8);
    uint64_t sum = std::hash<std::string_view>{}(data);
    SessionDiskHeader got;
    if (all.size() >= 8 && std::memcmp(&sum, all.data() + data.size(), 8) == 0
        && deserialize_entry(data, header, out, &got) && got.system_dirs == system_dir_stamps(out.files))
        return true;
    out.reset();
    return false;
}

namespace
{
bool same_stamps(const std::vector<FileStamp>& a, const std::vector<FileStamp>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const FileStamp& x, const FileStamp& y)
        {
            return x.path == y.path && x.mtime_ns == y.mtime_ns && x.ctime_ns == y.ctime_ns && x.size == y.size
                && x.ino == y.ino && x.hashed == y.hashed && x.hash == y.hash && x.virt == y.virt
                && x.version == y.version && !x.stale && !y.stale; // a stale stamp has facts of the old text
        });
}
} // namespace

void save_entry_file(const std::string& path, const SessionDiskHeader& header_in, Entry& entry)
{
    // A stale entry is never fresh: a save gives no later hit.
    if (std::any_of(entry.files.begin(), entry.files.end(), [](const FileStamp& f) { return f.stale; }))
        return;
    SessionDiskHeader header = header_in;
    Entry old;
    if (load_entry_file(path, header, old) && same_stamps(old.files, entry.files))
    { // another process of the key wrote facts of the same files: keep them; ours win on a conflict
        entry.bases.insert(old.bases.begin(), old.bases.end());
        for (auto& [type, f] : old.facts)
            if (const auto it = entry.facts.find(type); it == entry.facts.end())
                entry.facts.emplace(type, std::move(f));
            else
                it->second.members.insert(f.members.begin(), f.members.end());
        entry.queries.insert(old.queries.begin(), old.queries.end());
        if (!entry.has_global_types && old.has_global_types)
        {
            entry.global_types = std::move(old.global_types);
            entry.has_global_types = true;
        }
        if (!entry.index.ready && old.index.ready)
            entry.index = std::move(old.index);
        if (old.parse_start_ns != 0)
            entry.parse_start_ns = entry.parse_start_ns != 0 ? std::min(entry.parse_start_ns, old.parse_start_ns)
                                                             : old.parse_start_ns;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    // A new name for each writer, then a rename: a reader never sees a half written file.
    const std::string part = unique_temp_name(path);
    header.system_dirs = system_dir_stamps(entry.files);
    std::string bytes = serialize_entry(header, entry);
    const uint64_t sum = std::hash<std::string_view>{}(bytes);
    bytes.append(reinterpret_cast<const char*>(&sum), 8);
    std::ofstream out(part, std::ios::binary);
    out.write(bytes.data(), bytes.size());
    out.close(); // the close writes the buffer: a full disk fails here
    const bool ok = !out.fail();
    if (ok)
        std::filesystem::rename(part, path, ec);
    if (!ok || ec)
        std::filesystem::remove(part, ec);
}

} // namespace hotc::detail
