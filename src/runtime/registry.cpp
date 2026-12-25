// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "hot/runtime/registry.h"

#include "runtime_internal.h"

#include "hot/runtime/errors.h"
#include "hot/runtime/shell.h"
#include "hot/runtime/state.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>

namespace hot
{

namespace
{
std::atomic<uint64_t> g_detached_calls{0};
std::atomic<uint64_t> g_removed_calls{0};
std::mutex g_detached_mutex;
std::set<std::pair<std::string, unsigned>> g_detached_logged;
std::atomic<bool> g_removed_logged{false}; // a commit that removes a class clears it

// This reference keeps errors.cpp in the link. The host must export the symbols of errors.cpp
// to the script modules, but no host code names them. The linker would drop errors.o.
#if defined(__GNUC__) || defined(__clang__)
[[gnu::used]]
#endif
void (*const g_keep_errors)(const char*) = &detail::throw_null_reference; // cl: the whole archive keeps it

// The resolvers of the cross-module access and the cache of class_ref. The cache keeps the canonical
// record of a class by name. A record lives as long as the session.
std::mutex g_resolver_mutex;
detail::ClassResolver g_class_resolver = nullptr;
detail::UnitResolver g_unit_resolver = nullptr;
std::unordered_map<std::string, ClassRecord*> g_class_cache;
std::atomic<uint64_t> g_fn_table_id{0};
std::atomic<const StagedClasses*> g_staged_classes{nullptr};

ClassRecord* staged_class(const char* name) // null outside step 2 of a commit
{
    const StagedClasses* classes = g_staged_classes.load(std::memory_order_acquire);
    if (!classes)
        return nullptr;
    const auto it = classes->find(name);
    return it == classes->end() ? nullptr : it->second;
}

// The type records of the session (types_add). An entry never goes, so a Type id stays valid.
// "rec" and "live" are null when the entry is dropped. The deque keeps each "name" at its address.
struct TypeSlot
{
    std::string name;
    std::string base;
    const TypeRecord* rec = nullptr;
    const uint32_t* live = nullptr;
};
// Recursive: type_new holds it while the script constructor runs, and the constructor can use the Type API.
std::recursive_mutex g_types_mutex;
std::deque<TypeSlot> g_types;
std::unordered_map<std::string, uint32_t> g_type_ids; // the name to the Type id

TypeSlot& type_slot(Type type) // the caller holds g_types_mutex
{
    if (type.id == 0 || type.id > g_types.size())
        detail::throw_null_reference("Type");
    return g_types[type.id - 1];
}

// The live record of the type. A dropped entry throws MissingMethod.
const TypeRecord& live_type(Type type) // the caller holds g_types_mutex
{
    const TypeSlot& s = type_slot(type);
    if (!s.rec)
        throw MissingMethod("the type " + s.name + " is not loaded");
    return *s.rec;
}

const void* find_attr(const TypeRecord& rec, const char* key)
{
    if (rec.attrs)
        for (const TypeAttr* a = rec.attrs; a->key; ++a)
            if (std::strcmp(a->key, key) == 0)
                return a->value;
    return nullptr;
}
} // namespace

void types_add(const TypeRecord* record, const uint32_t* live)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    auto [it, fresh] = g_type_ids.emplace(record->name, static_cast<uint32_t>(g_types.size() + 1));
    if (fresh)
        g_types.push_back(TypeSlot{record->name, {}, nullptr, nullptr});
    TypeSlot& s = g_types[it->second - 1];
    s.base = record->base ? record->base : "";
    s.rec = record;
    s.live = live;
}

void types_drop(const uint32_t* live)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    for (TypeSlot& s : g_types)
        if (s.rec && s.live == live)
            s.rec = nullptr, s.live = nullptr;
}

std::vector<Type> types_with(const char* attr_key)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    std::vector<Type> out;
    for (uint32_t i = 0; i < g_types.size(); ++i)
        if (g_types[i].rec && find_attr(*g_types[i].rec, attr_key))
            out.push_back(Type{i + 1});
    return out;
}

Type type_of(const char* name)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    const auto it = g_type_ids.find(name);
    return it == g_type_ids.end() ? Type{} : Type{it->second};
}

const std::string& type_name(Type type)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    return type_slot(type).name; // the name of an entry never changes
}

Type type_base(Type type)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    const TypeSlot& s = type_slot(type);
    const auto it = s.base.empty() ? g_type_ids.end() : g_type_ids.find(s.base);
    return it == g_type_ids.end() || !g_types[it->second - 1].rec ? Type{} : Type{it->second};
}

bool type_has(Type type, const char* attr_key)
{
    return type_get(type, attr_key) != nullptr;
}

const void* type_get(Type type, const char* attr_key)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    return find_attr(live_type(type), attr_key);
}

bool type_get_copy(Type type, const char* attr_key, void (*copy)(const void* value, void* out), void* out)
{
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex); // the value is in the module: copy it before a drop
    const void* v = find_attr(live_type(type), attr_key);
    if (v)
        copy(v, out);
    return v != nullptr;
}

ShellCore* type_new(
    Type type, const char* base_key, const char* key, void** args, size_t count, uint64_t const_mask, void** base_out)
{
    // The lock stays while the constructor runs: the record and the class are in the module, and
    // the loader drops them under the same lock.
    std::lock_guard<std::recursive_mutex> lock(g_types_mutex);
    const TypeRecord& rec = live_type(type);
    size_t at = 0;
    bool derives = false;
    if (rec.supers)
        for (; rec.supers[at]; ++at)
            if (std::strcmp(rec.supers[at], base_key) == 0)
            {
                derives = true;
                break;
            }
    if (!derives)
        throw InvalidCast(std::string("the type ") + rec.name + " does not derive from " + base_key);
    if (!rec.cls)
        throw MissingMethod(std::string("the type ") + rec.name + " is not a class and has no constructor");
    ShellCore* made = detail::construct_raw(ClassRef{rec.cls->name, rec.cls}, key, args, count, const_mask);
    if (base_out)
        *base_out = rec.casts && rec.casts[at] ? rec.casts[at](made) : made;
    return made;
}

void note_removed_call()
{
    g_removed_calls.fetch_add(1, std::memory_order_relaxed);
    if (!g_removed_logged.exchange(true, std::memory_order_relaxed))
        std::fprintf(stderr,
            "[script] call of a method of a removed script class or function ignored (it is no "
            "longer in the source); later calls are counted only\n");
}

void rearm_removed_call_log()
{
    g_removed_logged.store(false, std::memory_order_relaxed);
}

uint64_t removed_call_count()
{
    return g_removed_calls.load(std::memory_order_relaxed);
}

void detached_call(const ClassRecord* cls, unsigned slot)
{
    if (slot_is_removed(cls, slot) || slot_is_defunct(cls, slot))
    {
        note_removed_call(); // a removed function or class: no warning about a signature
        return;
    }
    g_detached_calls.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_detached_mutex);
    if (g_detached_logged.emplace(cls->name, slot).second)
        std::fprintf(stderr,
            "[script] WARNING: a native delegate calls slot %u of %s with an old signature; the "
            "delegate is detached and the call does not run\n",
            slot, cls->name);
}

const char* layout_keyed(const char* type, const char* hash)
{
    static std::mutex m;
    static std::set<std::string> text; // node addresses are stable
    std::lock_guard<std::mutex> lock(m);
    return text.insert(std::string(type) + "#" + hash).first->c_str();
}

uint64_t detached_call_count()
{
    return g_detached_calls.load(std::memory_order_relaxed);
}

void Registry::add(ClassRecord* record, Factory create)
{
    entries_[record->name] = ClassEntry{record, create};
    if (record->generation > max_generation_)
        max_generation_ = record->generation;
}

void Registry::add_fn(const std::string& name, const char* sig_key, void* fn)
{
    fns_.entries.insert_or_assign(name, FnEntry{name, sig_key ? sig_key : "", fn});
}

void Registry::add_lambda(const LambdaRecord& record)
{
    lambdas_.insert_or_assign(record.key, record);
    if (record.aliases)
        for (const char* const* a = record.aliases; *a; ++a)
            lambda_aliases_.insert_or_assign(*a, record.key);
}

const LambdaRecord* Registry::find_lambda(const std::string& key) const
{
    auto it = lambdas_.find(key);
    if (it == lambdas_.end())
    {
        // An old key of a renamed lambda.
        const auto al = lambda_aliases_.find(key);
        if (al == lambda_aliases_.end())
            return nullptr;
        it = lambdas_.find(al->second);
    }
    return it == lambdas_.end() ? nullptr : &it->second;
}

void Registry::drop_lambdas(const uint32_t* live)
{
    for (auto it = lambdas_.begin(); it != lambdas_.end();)
        it = it->second.live == live ? lambdas_.erase(it) : std::next(it);
    for (auto it = lambda_aliases_.begin(); it != lambda_aliases_.end();)
        it = lambdas_.count(it->second) ? std::next(it) : lambda_aliases_.erase(it);
}

void Registry::add_thunk(const std::string& name, void* fn)
{
    add_thunk(ThunkEntry{fn, name, {}, 0});
}

void Registry::add_thunk(const std::string& name, void* fn, const char* sig, unsigned slot)
{
    add_thunk(ThunkEntry{fn, name, sig ? sig : "", slot});
}

void Registry::add_thunk(const ThunkEntry& entry)
{
    const std::string key = thunk_key(entry.name, entry.sig);
    thunks_.emplace(key, entry); // the first address stays
    current_[entry.name] = key;
}

std::string Registry::current_thunk_key(const std::string& name) const
{
    auto it = current_.find(name);
    return it == current_.end() ? std::string() : it->second;
}

const ClassEntry* Registry::find(const std::string& name) const
{
    auto it = entries_.find(name);
    return it == entries_.end() ? nullptr : &it->second;
}

ClassEntry* Registry::find(const std::string& name)
{
    auto it = entries_.find(name);
    return it == entries_.end() ? nullptr : &it->second;
}

void* Registry::thunk(const std::string& name) const
{
    auto cur = current_.find(name);
    auto it = thunks_.find(cur == current_.end() ? name : cur->second);
    return it == thunks_.end() ? nullptr : it->second.fn;
}

OwnerHook*& owner_hook_slot() noexcept
{
    static thread_local OwnerHook* slot = nullptr;
    return slot;
}

void set_staged_classes(const StagedClasses* classes)
{
    std::lock_guard<std::mutex> lock(g_resolver_mutex);
    g_staged_classes.store(classes, std::memory_order_release);
    g_class_cache.clear();
}

namespace detail
{

uint64_t next_fn_table_id()
{
    return g_fn_table_id.fetch_add(1, std::memory_order_relaxed) + 1;
}

void set_class_resolver(ClassResolver fn)
{
    std::lock_guard<std::mutex> lock(g_resolver_mutex);
    g_class_resolver = fn;
    g_class_cache.clear();
}

void set_unit_resolver(UnitResolver fn)
{
    std::lock_guard<std::mutex> lock(g_resolver_mutex);
    g_unit_resolver = fn;
}

ClassRecord* resolve_class(const char* name)
{
    ClassResolver resolver = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_resolver_mutex);
        auto it = g_class_cache.find(name);
        if (it != g_class_cache.end())
            return it->second;
        resolver = g_class_resolver;
    }
    // The resolver runs without the lock: it can take locks of the loader.
    ClassRecord* rec = resolver ? resolver(name) : nullptr;
    if (!rec)
        rec = staged_class(name);
    if (!rec)
        throw ScriptError(std::string("unknown script class '") + name + "' of another unit");
    if (rec->canonical)
        rec = rec->canonical;
    std::lock_guard<std::mutex> lock(g_resolver_mutex);
    if (g_class_resolver == resolver)
        g_class_cache[name] = rec;
    return rec;
}

UnitInfo resolve_unit(const char* name)
{
    UnitResolver resolver;
    {
        std::lock_guard<std::mutex> lock(g_resolver_mutex);
        resolver = g_unit_resolver;
    }
    UnitInfo info;
    if (!resolver || !resolver(name, info))
        throw ScriptError(std::string("unknown script unit '") + name + "'");
    return info;
}

uint32_t resolve_field_offset(const StateLayout* layout, const char* name, const char* type, const char* owner)
{
    if (!layout)
        throw ScriptError(std::string(owner) + " has no state layout for the field '" + name + "'");
    for (uint32_t i = 0; i < layout->field_count; ++i)
    {
        const FieldInfo& f = layout->fields[i];
        if (std::strcmp(f.name, name) != 0)
            continue;
        if (!type_key_matches(f.type_key, type))
            throw ScriptError(std::string("the field '") + owner + "." + name + "' has type key '" +
                f.type_key + "', not '" + type + "'");
        return f.offset;
    }
    throw ScriptError(std::string(owner) + " has no field '" + name + "'");
}

void* resolve_fn(const UnitRef& unit, const char* name, const char* sig_key)
{
    if (!unit.info.fns)
        throw ScriptError(std::string("unit '") + unit.name + "' has no function table");
    const FnEntry* e = unit.info.fns->find(name);
    if (!e)
        throw ScriptError(std::string("unit '") + unit.name + "' has no function '" + name + "'");
    if (e->sig != sig_key)
        throw ScriptError(std::string("the function '") + unit.name + "." + name + "' has signature key '" +
            e->sig.c_str() + "', not '" + sig_key + "'");
    return e->fn;
}

ShellCore* construct_raw(
    const ClassRef& cls, const char* key, void** args, size_t count, uint64_t const_mask, void* mem)
{
    const ClassRecord* rec = cls.record;
    if (!rec)
        throw ScriptError(std::string("construct of the null class reference '") + (cls.name ? cls.name : "") + "'");
    const auto find = [key](const ClassRecord* r) -> const CtorEntry*
    {
        if (r->ctors)
            for (const CtorEntry* c = r->ctors; c->key; ++c)
                if (std::strcmp(c->key, key) == 0)
                    return c;
        return nullptr;
    };
    const ClassRecord* staged = staged_class(rec->name);
    const CtorEntry* found = find(rec);
    if (!found)
    {
        if (count == 0 && rec->new_default && !mem)
            return rec->new_default();
        if (staged && (found = find(staged)))
            rec = staged;
    }
    if (!found)
    {
        throw MissingMethod(std::string("class ") + rec->name + " has no constructor for the arguments (" +
            key + ")");
    }
    if (found->write_mask & const_mask)
        throw ScriptError(std::string("a constructor of class ") + rec->name +
            " changes an argument that is const (" + key + ")");
    if (mem)
    {
        if (!found->make_at)
            throw ScriptError(std::string("class ") + rec->name + " cannot be a value object (" + key + ")");
    }
    ShellCore* made = mem ? found->make_at(mem, args) : found->make(args).shell;
    // The staged module has the vtable of the object, so its generation stays loaded.
    if (rec == staged)
        note_creator(static_cast<ShellBase*>(made), rec->generation);
    return made;
}

} // namespace detail

} // namespace hot
