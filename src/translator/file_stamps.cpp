// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// File stamps and shadow paths: is a header file the same as at the time of its parse?
#include "translator_internal.h"

namespace hotc::detail
{

long long now_ns()
{
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch())
                                      .count());
}

// FNV-1a hash of the content of a file.
unsigned long long hash_file(const std::string& path)
{
    uint64_t h = hash_text({});
    std::ifstream f(path, std::ios::binary);
    char buf[8192];
    while (f.read(buf, sizeof buf) || f.gcount() > 0)
        h = hash_text({buf, static_cast<size_t>(f.gcount())}, h);
    return h;
}

// The lookups in the host file system that also try the normal spellings (file_time.h).

// Reads the stamp. The stamp has the hash of the content of an existing file.
// The host file system "fs" (can be null) wins over the disk for the same path.
FileStamp stamp_of(hot::FileSystem* fs, const std::string& path, std::string* text)
{
    FileStamp f;
    f.path = path;
    if (fs)
    {
        const hot::VfsStat vs = host_stat(*fs, path);
        if (vs.exists)
        {
            f.virt = true;
            f.version = vs.version;
            if (vs.version == 0)
            {
                std::string text;
                f.hashed = true;
                f.hash = host_read(*fs, path, text) ? hash_text(text) : 0;
            }
            return f;
        }
    }
    const hotc::FileTimes t = hotc::file_times(path);
    if (t.exists)
    {
        f.mtime_ns = static_cast<long long>(t.mtime_ns);
        f.ctime_ns = static_cast<long long>(t.ctime_ns);
        f.size = static_cast<long long>(t.size);
        f.ino = static_cast<unsigned long long>(t.ino);
        f.hashed = f.mtime_ns > now_ns() - kRecentNs;
        if (!text)
            f.hash = hash_file(path);
        else
        {
            std::ifstream in(path, std::ios::binary);
            text->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            f.hash = hash_text(*text);
        }
    }
    return f;
}

// True when the file is the same as at the time of the record. The check reads the content
// when the record is recent, or when the inode or the ctime differ although the time and the
// size are equal. A new ctime with the same content is accepted, and the record learns it.
bool stamp_fresh(hot::FileSystem* fs, FileStamp& rec)
{
    if (rec.stale)
        return false;
    if (rec.virt)
    {
        // A virtual file is the same when the host file system still has it with the same version.
        // The version 0 is unknown, so the content decides.
        if (!fs)
            return false;
        const hot::VfsStat vs = host_stat(*fs, rec.path);
        if (!vs.exists || vs.version != rec.version)
            return false;
        if (rec.version != 0)
            return true;
        std::string text;
        return host_read(*fs, rec.path, text) && hash_text(text) == rec.hash;
    }
    // A file on the disk is hidden when the host file system now has the same path.
    if (fs && host_stat(*fs, rec.path).exists)
        return false;
    long long mtime = -1, ctime = -1, size = -1;
    unsigned long long ino = 0;
    const hotc::FileTimes t = hotc::file_times(rec.path);
    if (t.exists)
    {
        mtime = static_cast<long long>(t.mtime_ns);
        ctime = static_cast<long long>(t.ctime_ns);
        size = static_cast<long long>(t.size);
        ino = static_cast<unsigned long long>(t.ino);
    }
    if (mtime != rec.mtime_ns || size != rec.size)
        return false;
    if (size < 0)
        return true; // the file is still missing
    const bool moved = ctime != rec.ctime_ns || ino != rec.ino;
    if (rec.hashed || moved)
    {
        if (hash_file(rec.path) != rec.hash)
            return false;
        rec.ctime_ns = ctime;
        rec.ino = ino;
        if (mtime <= now_ns() - kRecentNs)
            rec.hashed = false;
    }
    return true;
}

// True when a file time says that a write happened at or after "start". A time later than now
// is not such a sign: a file with a future time must not give a parse on each request. The ctime
// of a write is not in the future, so it still shows a change of that file.
bool time_in_parse(uint64_t time_ns, long long start)
{
    const long long t = static_cast<long long>(time_ns);
    // A time in whole seconds is from a file system with coarse times (FAT: 2 s).
    // shortcut: a file time can be one clock tick (some ms) behind now_ns(). A write in the first
    // tick of the parse is not seen. Read the start time from the file system if that occurs.
    const long long slack = t % 1000000000LL == 0 ? kRecentNs : 0;
    return t >= start - slack && t <= now_ns() + slack;
}

bool disk_changed_in_parse(const std::string& path, long long start)
{
    const hotc::FileTimes t = hotc::file_times(path);
    // A missing file: the parse read it, so a delete happened after that.
    return !t.exists || time_in_parse(t.mtime_ns, start) || time_in_parse(t.ctime_ns, start);
}

// True when the included file of "f" can differ from the text that the parse read.
// "parsed" has the texts of the host files that the parse got.
bool changed_in_parse(hot::FileSystem* fs, const FileStamp& f,
    const std::vector<std::pair<std::string, std::string>>& parsed, long long start)
{
    for (const auto& [path, text] : parsed)
        if (path == f.path)
        {
            if (!f.virt)
                return true;
            if (f.version == 0)
                return f.hash != hash_text(text);
            std::string now;
            return !host_read(*fs, path, now) || now != text;
        }
    return !f.virt && disk_changed_in_parse(f.path, start);
}

// Adds the stamps of the paths that a search of the include dirs tried before it found
// "rel". A new file at one of these paths would hide the file that the parse used.
void add_shadow_stamps(hot::FileSystem* fs, const std::string& rel, const std::vector<std::string>& dirs,
    std::set<std::string>& seen, std::vector<FileStamp>& files, long long start)
{
    for (const auto& d : dirs)
    {
        const std::string cand = d + "/" + rel;
        if (fs && host_stat(*fs, cand).exists)
            return; // the first file that exists
        if (hotc::file_times(cand).exists)
        {
            // A new file that the parse did not include can hide the one that it used.
            if (disk_changed_in_parse(cand, start) && seen.insert(cand).second)
            {
                files.push_back(stamp_of(fs, cand));
                files.back().stale = true;
            }
            return;
        }
        if (seen.insert(cand).second)
        { // the stamp_of of a missing file, without a second stat
            files.emplace_back();
            files.back().path = cand;
        }
    }
}

// Adds (directory of "path", name) for each quoted "#include" line of the text of "f". The
// search of a quoted include starts in the directory of the includer. A line in a comment or in
// "#if 0" also counts: that costs one stamp only.
void quoted_includes(std::string_view text, const std::string& path, std::set<std::pair<std::string, std::string>>& out)
{
    std::string dir = std::filesystem::path(path).parent_path().string();
    if (dir.empty())
        dir = ".";
    for (size_t at = 0; at < text.size();)
    {
        const size_t eol = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, eol - at);
        at = eol + 1;
        size_t i = line.find_first_not_of(" \t");
        if (i == std::string_view::npos || line[i] != '#')
            continue;
        i = line.find_first_not_of(" \t", i + 1);
        if (i == std::string_view::npos || line.compare(i, 7, "include") != 0)
            continue;
        i = line.find_first_not_of(" \t", i + 7);
        if (i == std::string_view::npos || line[i] != '"')
            continue;
        const size_t close = line.find('"', i + 1);
        if (close == std::string_view::npos)
            continue;
        const std::string name(line.substr(i + 1, close - i - 1));
        if (!std::filesystem::path(name).is_absolute())
            out.emplace(dir, name);
    }
}
} // namespace hotc::detail

namespace hotc
{

bool shadow_exists(hot::FileSystem* fs, const std::string& path, bool disk)
{
    return (fs && host_stat(*fs, path).exists) || (disk && file_times(path).exists);
}

bool disk_changed_since(const std::string& path, int64_t start_ns)
{
    // file_times() uses the system clock, so move "start_ns" to that clock by its age.
    const long long age = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::filesystem::file_time_type::clock::now().time_since_epoch())
                              .count()
        - start_ns;
    return detail::disk_changed_in_parse(path, detail::now_ns() - age);
}

} // namespace hotc
