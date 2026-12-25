// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The caches of a TranslatorSession and the facts that it keeps.
#include "session_disk.h"
#include "translator_internal.h"

namespace hotc
{

TranslatorSession::TranslatorSession()
    : impl_(new Impl)
{
}
TranslatorSession::~TranslatorSession() = default;

int TranslatorSession::parse_count() const
{
    return impl_->parses.load();
}

void TranslatorSession::set_tu_cache_limit(size_t n)
{
    impl_->tu_cache.set_max_units(n);
    impl_->probe_cache.set_max_units(n);
}

void TranslatorSession::set_tu_cache_idle_ms(long long ms)
{
    impl_->tu_cache.set_idle_limit(std::chrono::milliseconds(ms));
    impl_->probe_cache.set_idle_limit(std::chrono::milliseconds(ms));
}

size_t TranslatorSession::probe_cache_size() const
{
    return impl_->probe_cache.size();
}

size_t TranslatorSession::tu_cache_size() const
{
    return impl_->tu_cache.size();
}

void TranslatorSession::set_session_cache_limit(size_t n)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->entry_max = n;
}

size_t TranslatorSession::session_cache_size() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->entries.size();
}

size_t TranslatorSession::import_cache_size() const
{
    std::lock_guard<std::mutex> lock(impl_->import_mutex);
    return impl_->imports.size();
}

void TranslatorSession::clear()
{
    std::map<std::string, std::shared_ptr<Impl::Entry>> old;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        old.swap(impl_->entries);
    }
    impl_->tu_cache.clear();
    impl_->probe_cache.clear();
    {
        std::map<std::string, std::shared_ptr<Impl::ImportValue>> old_imports;
        std::lock_guard<std::mutex> lock(impl_->import_mutex);
        old_imports.swap(impl_->imports);
    }
    // A parse in progress keeps its entry alive. The old entries die here, outside the lock.
}

void store_body_facts(TranslatorSession& session, const BodyJob& job, const std::vector<BodyFact>& found)
{
    std::shared_ptr<TranslatorSession::Impl::Entry> entry;
    {
        std::lock_guard<std::mutex> lock(session.impl_->mutex);
        const auto it = session.impl_->entries.find(job.key);
        if (it == session.impl_->entries.end())
            return;
        entry = it->second;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    // The entry changed (a header changed, a reset): the facts are from the old text.
    const auto& at_parse = *static_cast<const std::vector<FileStamp>*>(job.stamps.get());
    if (entry->files.size() != at_parse.size())
        return;
    for (size_t i = 0; i < at_parse.size(); ++i)
        if (entry->files[i].path != at_parse[i].path || entry->files[i].mtime_ns != at_parse[i].mtime_ns
            || entry->files[i].size != at_parse[i].size)
            return;
    for (const BodyFact& f : found)
        if (const auto it = entry->facts.find(f.type); it != entry->facts.end())
            it->second.members[f.member] = f.value;
}


namespace detail
{

// Gives the base classes for one key. A cache hit needs all names in the entry and
// the same stamp for each file. Otherwise it parses again and keeps the new result.
std::map<std::string, BaseInfo> session_bases(hotc::TranslatorSession::Impl& S, const std::string& key,
    const std::set<std::string>& names, const std::vector<FactReq>& reqs, const std::vector<std::string>& queries,
    const std::function<void(std::map<std::string, BaseInfo>&, std::vector<FileStamp>&, Hierarchy&, FactMap&,
        std::map<std::string, std::string>&, const std::set<std::string>&, const std::vector<FactReq>&,
        const std::vector<std::string>&, bool, bool, ProbeIndex&)>& parse,
    Hierarchy& hierarchy, FactMap& facts_out, std::map<std::string, std::string>& answers_out, hot::FileSystem* fs,
    std::vector<std::string>* deps, std::vector<std::string>* system_headers, std::vector<std::string>* shadows,
    int64_t* parse_start_ns, hotc::TranslateTiming* timing, const std::string& marker, const std::string& cache_dir)
{
    // A name with the marker is not declared: it is no miss, and the answer is the one of a failed lookup.
    const auto marked = [&](const std::string& s) { return !marker.empty() && s.find(marker) != std::string::npos; };
    const std::shared_ptr<hotc::TranslatorSession::Impl::Entry> entry = S.entry_for(key);
    const auto wait_start = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(entry->mutex);
    if (timing)
        timing->parse_wait_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - wait_start).count();
    auto& e = *entry;
    // A loaded entry is a warm entry: the stamp check below decides if it is fresh.
    SessionDiskHeader header;
    std::string disk_file;
    if (!cache_dir.empty() && !fs)
    {
        header = disk_header(key);
        if (!header.exe_stamp.empty())
            disk_file = facts_file(cache_dir, key);
    }
    if (!disk_file.empty() && e.files.empty())
    {
        const auto load_start = std::chrono::steady_clock::now();
        load_entry_file(disk_file, header, e);
        if (timing)
            timing->disk_load_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - load_start).count();
    }
    const auto stamps_start = std::chrono::steady_clock::now();
    bool fresh = !e.files.empty();
    for (size_t i = 0; fresh && i < e.files.size(); ++i)
        fresh = stamp_fresh(fs, e.files[i]);
    if (timing)
        timing->stamps_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - stamps_start).count();
    if (!fresh)
        e.reset();
    // The entry misses these names: the count and the first one go to the timing.
    // A fresh entry parses only these (the delta probe).
    int64_t absent = 0;
    std::string first_absent;
    const auto miss = [&](const std::string& what)
    {
        if (absent++ == 0)
            first_absent = what;
    };
    std::set<std::string> absent_names;
    std::vector<FactReq> absent_reqs;
    std::vector<std::string> absent_queries;
    for (const auto& n : names)
        if (!e.bases.count(n) && !marked(n))
        {
            miss(n);
            absent_names.insert(n);
        }
    for (const FactReq& r : reqs)
    {
        if (marked(r.type))
            continue;
        const int64_t before = absent;
        auto it = e.facts.find(r.type);
        if (it == e.facts.end())
            miss(r.type);
        else
            for (const std::string& m : r.members)
                if (!it->second.members.count(m) && !marked(m))
                    miss(r.type + "::" + m);
        if (absent != before)
            absent_reqs.push_back(r); // all lines of the type: the probe sets each fact of it again
    }
    for (const std::string& q : queries)
        if (!marked(q) && !(is_global_type_query(q) ? e.has_global_types : e.queries.count(q) != 0))
        {
            miss(q);
            absent_queries.push_back(q);
        }
    const bool complete = fresh && absent == 0;
    if (timing && !complete && timing->absent++ == 0)
        timing->first_absent = first_absent.empty() ? "(stale entry)" : first_absent;
    if (!complete)
    {
        std::map<std::string, BaseInfo> out = std::move(e.bases);
        FactMap facts = std::move(e.facts);
        std::map<std::string, std::string> answers = std::move(e.queries);
        std::vector<FileStamp> files;
        Hierarchy hier;
        ++S.parses;
        // A file can change during the parse. The facts are then from the old text or the new text.
        const int64_t start = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::filesystem::file_time_type::clock::now().time_since_epoch())
                                  .count();
        const auto parse_start = std::chrono::steady_clock::now();
        const auto count_parse = [&]
        {
            if (timing)
            {
                timing->parse_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - parse_start).count();
                ++timing->parses;
            }
        };
        // A delta keeps the stamps, the hierarchy and the index of the entry. The files must be the same
        // after the parse; else a file changed after the check, and a full parse starts from an empty entry.
        const bool delta = fresh && !e.hierarchy.empty();
        try
        {
            if (delta)
            {
                files = e.files;
                parse(out, files, hier, facts, answers, absent_names, absent_reqs, absent_queries, true, true, e.index);
                // The same check as at the start, on a copy: a "stamp_fresh" call can change the record.
                const auto check_start = std::chrono::steady_clock::now();
                std::vector<FileStamp> check = e.files;
                bool same = true;
                for (size_t i = 0; same && i < check.size(); ++i)
                    same = stamp_fresh(fs, check[i]);
                if (timing)
                    timing->stamps_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - check_start).count();
                if (same)
                {
                    hier = std::move(e.hierarchy);
                }
                else
                {
                    e.reset();
                    out.clear();
                    facts.clear();
                    answers.clear();
                    parse(out, files, hier, facts, answers, names, reqs, queries, false, false, e.index);
                }
            }
            else
                parse(out, files, hier, facts, answers, names, reqs, queries, fresh, false, e.index);
        }
        catch (...)
        {
            count_parse();
            // The moves above left the entry members in an unknown state. A waiter that already
            // holds the entry must not read them: clear them under the entry lock before the erase.
            e.reset();
            {
                std::lock_guard<std::mutex> map_lock(S.mutex);
                const auto it = S.entries.find(key);
                if (it != S.entries.end() && it->second == entry)
                    S.entries.erase(it);
            }
            throw;
        }
        count_parse();
        e.bases = std::move(out);
        e.files = std::move(files);
        e.hierarchy = std::move(hier);
        e.facts = std::move(facts);
        // The global types leave "answers": they go to the map of the entry.
        if (answers.erase(kGlobalTypeAll))
        {
            e.global_types.clear();
            for (auto it = answers.begin(); it != answers.end();)
                if (is_global_type_query(it->first))
                {
                    e.global_types.emplace(it->first.substr(7), std::move(it->second));
                    it = answers.erase(it);
                }
                else
                    ++it;
            e.has_global_types = true;
        }
        e.queries = std::move(answers);
        // The facts of a fresh entry stay. They come from the earlier parse.
        e.parse_start_ns = e.parse_start_ns != 0 ? std::min(e.parse_start_ns, start) : start;
        if (!disk_file.empty())
            save_entry_file(disk_file, header, e);
    }
    for (const FileStamp& f : e.files)
    {
        if (f.system)
        { // a system header is no dependency: only the translate cache checks it
            if (system_headers && !f.virt) // a missing one vanished in the parse: no cache entry
                system_headers->push_back(std::filesystem::path(f.path).generic_string());
            continue;
        }
        // A stamp of a missing file is a shadow path, not a dependency. A stale one was deleted in
        // the parse: it stays a dependency, so the translate cache refuses the entry.
        const bool exists = f.virt || f.mtime_ns >= 0 || f.stale;
        if (deps && exists)
            deps->push_back(std::filesystem::path(f.path).generic_string()); // a cache hit and a miss; "/" on Windows
        if (shadows && !exists)
            shadows->push_back(f.path);
    }
    if (parse_start_ns)
        *parse_start_ns = e.parse_start_ns;
    hierarchy = e.hierarchy;
    for (const FactReq& r : reqs)
        if (marked(r.type))
        { // the facts of a type that is not known: each value false
            TypeFacts f;
            for (const std::string& m : r.members)
                f.members[m] = false;
            facts_out[r.type] = std::move(f);
        }
        else
        {
            TypeFacts& f = facts_out[r.type] = e.facts[r.type];
            for (const std::string& m : r.members)
                if (marked(m) && !f.members.count(m))
                    f.members[m] = false; // a member name with the marker is not declared
        }
    for (const std::string& q : queries)
        if (marked(q))
            answers_out[q] = is_code_query(q) || is_decl_query(q) ? "0" : ""; // see answer_code_queries, answer_decl_queries
        else if (is_global_type_query(q))
        {
            const auto it = e.global_types.find(q.substr(7));
            answers_out[q] = it == e.global_types.end() ? std::string() : it->second;
        }
        else
            answers_out[q] = e.queries[q];
    std::map<std::string, BaseInfo> r;
    for (const auto& n : names)
    {
        auto it = e.bases.find(n);
        if (it != e.bases.end())
            r.emplace(n, it->second);
    }
    return r;
}
} // namespace detail
} // namespace hotc
