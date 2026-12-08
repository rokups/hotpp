// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The registry that a generation module fills in script_register.
#pragma once
#include "hot/runtime/hidden.h"
#include "hot/runtime/lambda.h"
#include "hot/runtime/migration.h"
#include "hot/runtime/records.h"
#include "hot/runtime/shell.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace hot
{

// The module state block of a generation (design 5.3, 4.7): the module-level script variables.
// "layout" is the field table. "slot" is the pointer variable inside the generation module. The
// loader writes the address of the live block there. The code of the generation reads it.
struct ModuleStateInfo
{
    const StateLayout* layout = nullptr;
    void** slot = nullptr;
};

// A thunk in the registry (section 4.11, design 5.3). The key of a thunk is its name for the
// first signature of a function. A thunk for a changed signature has the key "name#sig".
struct ThunkEntry
{
    void* fn = nullptr;
    std::string name; // "Cls::fn"
    // The signature key: typeid(Sig).name() of the slot signature. Empty: the first signature
    // of the function. Then the slot has no key and the thunk is not checked.
    std::string sig;
    unsigned slot = 0; // the slot that the thunk calls (only with a signature key)
};

// A free function of a unit for the code of another unit (call_fn). "sig" is typeid(Sig).name() of
// the function type. The text lives in the module of the entry.
struct FnEntry
{
    std::string name;
    std::string sig;
    void* fn = nullptr;
};

namespace detail
{
// A new unique id for each function table. The count is global to all modules of the process.
HOT_EXPORT uint64_t next_fn_table_id();
} // namespace detail

// The free functions of a unit, by name. "id" is unique for the process, so a call site can find a
// table swap even when a new table has the address of an old one.
struct FnTable
{
    uint64_t id = detail::next_fn_table_id();
    std::unordered_map<std::string, FnEntry> entries;
    const FnEntry* find(const std::string& name) const
    {
        auto it = entries.find(name);
        return it == entries.end() ? nullptr : &it->second;
    }
};

// A generation module fills the registry in script_register.
class Registry
{
public:
    // A module with module variables calls it once. Without a call the module has no block.
    void set_module_state(const StateLayout* layout, void** slot) { module_state_ = {layout, slot}; }
    const ModuleStateInfo& module_state() const { return module_state_; }
    void clear_module_state() { module_state_ = {}; }

    // The generated code calls it once. "flag" is the live flag of the module: the guard of each
    // function of the module reads it. The Loader sets it to 1 when the module is live and to 0
    // when a newer module of the same unit replaces it. Without a call the flag is null: the
    // module has the old guard, which compares the generation with hot::active_generation.
    void set_live_flag(uint32_t* flag) { live_flag_ = flag; }
    uint32_t* live_flag() const { return live_flag_; }

    HOT_EXPORT void add(ClassRecord* record, Factory create);
    // A thunk is a stable function address for a native delegate (section 4.11). The first
    // registration of a key keeps its address (append-only).
    HOT_NODEBUG HOT_EXPORT void add_thunk(const std::string& name, void* fn);
    // A thunk for a changed signature of a script function (design 5.3). "sig" is
    // typeid(Sig).name() of the slot signature. "slot" is the slot that the thunk calls.
    HOT_NODEBUG HOT_EXPORT void add_thunk(const std::string& name, void* fn, const char* sig, unsigned slot);
    HOT_NODEBUG HOT_EXPORT void add_thunk(const ThunkEntry& entry);
    // A free function for other units. A second call with the same name replaces the entry.
    // "sig_key" is typeid(Sig).name() of the function type.
    HOT_NODEBUG HOT_EXPORT void add_fn(const std::string& name, const char* sig_key, void* fn);
    // A reloadable lambda (lambda.h). A second call with the same key replaces the record. Each
    // alias key of the record finds the record too.
    HOT_NODEBUG HOT_EXPORT void add_lambda(const LambdaRecord& record);
    // The record of a key or of an alias key. A key comes before an alias key.
    const LambdaRecord* find_lambda(const std::string& key) const;
    // Removes the records of the module with the live flag "live" (a retired module).
    void drop_lambdas(const uint32_t* live);
    const std::unordered_map<std::string, LambdaRecord>& lambdas() const { return lambdas_; }
    // A type record of the module (design 15). The loader adds it to the session at the commit.
    void add_type(const TypeRecord* record) { types_.push_back(record); }
    const std::vector<const TypeRecord*>& types() const { return types_; }
    const FnEntry* find_fn(const std::string& name) const { return fns_.find(name); }
    const FnTable& fn_table() const { return fns_; }
    const ClassEntry* find(const std::string& name) const;
    ClassEntry* find(const std::string& name);
    // The thunk of the latest signature of a name, or the thunk with this exact key.
    void* thunk(const std::string& name) const;
    bool has_thunk(const std::string& key) const { return thunks_.count(key) != 0; }
    // The key of the latest thunk of a name, or empty.
    std::string current_thunk_key(const std::string& name) const;
    static std::string thunk_key(const std::string& name, const std::string& sig)
    {
        return sig.empty() ? name : name + "#" + sig;
    }
    uint32_t max_generation() const { return max_generation_; }
    // The generation of the load that fills this registry. The loader sets it before it calls
    // script_register. The generated script_register reads it first: the generation is not in
    // the text of the module, so equal script text gives equal text at each generation.
    void set_generation(uint32_t generation) { generation_ = generation; }
    uint32_t generation() const { return generation_; }
    const std::unordered_map<std::string, ClassEntry>& entries() const { return entries_; }
    const std::unordered_map<std::string, ThunkEntry>& thunks() const { return thunks_; }

private:
    std::unordered_map<std::string, ClassEntry> entries_;
    std::unordered_map<std::string, ThunkEntry> thunks_; // by key
    std::unordered_map<std::string, std::string> current_; // the name to the latest key
    uint32_t max_generation_ = 0;
    uint32_t generation_ = 0;
    FnTable fns_;
    std::unordered_map<std::string, LambdaRecord> lambdas_; // by key
    std::unordered_map<std::string, std::string> lambda_aliases_; // an alias key to the key
    ModuleStateInfo module_state_;
    uint32_t* live_flag_ = nullptr;
    std::vector<const TypeRecord*> types_;
};

// A handle to a type record of the session (design 15, "Type"). "id" is the index of the session
// entry plus 1; 0 is the null Type. The entry of a name stays for the session and never points
// into a module, so a Type stays valid across a reload. When no live module has the type, the
// entry is dropped: type_name and type_base still work, and type_has, type_get and type_new throw
// MissingMethod.
struct Type
{
    uint32_t id = 0;
    explicit operator bool() const { return id != 0; }
    friend bool operator==(Type a, Type b) { return a.id == b.id; }
    friend bool operator!=(Type a, Type b) { return a.id != b.id; }
};

// The type records of the session. A single mutex guards them, so any thread can call these.
// The loader adds the records of a module at the commit. "live" is the live flag of the module.
// A later record with the same name replaces the earlier one.
HOT_EXPORT void types_add(const TypeRecord* record, const uint32_t* live);
// The loader drops the records of a retired or unloaded module.
HOT_EXPORT void types_drop(const uint32_t* live);
// Types.With<A>(): the live types that have the attribute with the key "attr_key".
HOT_EXPORT std::vector<Type> types_with(const char* attr_key);
// typeof(T): the Type of the name, or a null Type when the session has no entry for it.
HOT_EXPORT Type type_of(const char* name);
// type.Name. The text lives for the session. A null Type throws NullReference.
HOT_EXPORT const std::string& type_name(Type type);
// type.BaseType: the live entry of the base type, or a null Type.
HOT_EXPORT Type type_base(Type type);
// type.Has<A>() and type.Get<A>(). type_get gives the constant value of the attribute, or null.
HOT_EXPORT bool type_has(Type type, const char* attr_key);
HOT_EXPORT const void* type_get(Type type, const char* attr_key);
// type.New<TBase>(args): "base_key" is the type key of TBase. "key", "args", "count" and
// "const_mask" are as in detail::construct_raw. It throws InvalidCast when the type does not
// derive from TBase, and MissingMethod when the type is not a class or no constructor matches.
// The result has the ownership of a "new". "base_out" gets the pointer to the TBase part.
HOT_EXPORT ShellCore* type_new(Type type, const char* base_key, const char* key, void** args, size_t count,
    uint64_t const_mask, void** base_out = nullptr);
// type.Get<A>(): "copy" copies the value to "out" under the lock of the session table. False: no value.
HOT_EXPORT bool type_get_copy(Type type, const char* attr_key, void (*copy)(const void* value, void* out), void* out);

// The script form "type.Get<A>()": a copy of the constant value, or null.
template <class A> std::optional<A> type_get_value(Type type, const char* attr_key)
{
    std::optional<A> out;
    type_get_copy(
        type, attr_key, [](const void* v, void* o) { static_cast<std::optional<A>*>(o)->emplace(*static_cast<const A*>(v)); },
        &out);
    return out;
}

namespace detail
{
// A text argument of "New" is a std::string: the script type of a text, so the constructor key fits.
template <class A> decltype(auto) new_arg(A&& a)
{
    if constexpr (std::is_convertible_v<A&&, const char*>)
        return std::string(a);
    else
        return std::forward<A>(a);
}
template <class TBase, class... Args> HOT_HIDDEN TBase type_new_raw(Type type, const char* base_key, Args&&... args)
{
    void* ptrs[sizeof...(Args) + 1] = {
        const_cast<void*>(static_cast<const volatile void*>(std::addressof(args)))..., nullptr};
    void* base = nullptr;
    ShellCore* made = type_new(
        type, base_key, ctor_key<Args...>(), ptrs, sizeof...(Args), detail::arg_const_mask<Args...>(), &base);
    using E = typename std::pointer_traits<TBase>::element_type;
    if constexpr (std::is_base_of_v<ShellCore, E>)
        return TBase(static_cast<E*>(made)); // a script shell: the layout of each generation fits (as construct)
    else
        return TBase(static_cast<E*>(base));
}
} // namespace detail

// The script form "type.New<TBase>(args)". "TBase" is the C++ type of a TBase owner.
template <class TBase, class... Args> HOT_HIDDEN TBase type_new_as(Type type, const char* base_key, Args&&... args)
{
    return detail::type_new_raw<TBase>(type, base_key, detail::new_arg(std::forward<Args>(args))...);
}

// The slot of a call site of call_fn: the function that the site found, and the id of the table it
// came from. The site is a static variable of the generated code. Worker threads share it. One
// thread fills the site: it moves "table_id" from an older id to "busy", then writes "fn", then
// writes the new id. Table ids only grow, so a thread with an older table cannot move the site
// back. A reader accepts "fn" only when "table_id" is the same before and after it reads "fn".
struct FnSite
{
    std::atomic<uint64_t> table_id{0};
    std::atomic<void*> fn{nullptr};
};

namespace detail
{
template <class Sig> struct sig_fnptr;
template <class R, class... P> struct sig_fnptr<R(P...)>
{
    using type = R (*)(P...);
};
// Finds the function "name" in the table of the unit and checks the signature key. It throws
// ScriptError when the unit has no table, the name is missing or the key differs.
HOT_NODEBUG HOT_EXPORT void* resolve_fn(const UnitRef& unit, const char* name, const char* sig_key);
} // namespace detail

// Calls the free function "name" of another unit through its function table. "Sig" is the type of
// the function, for example "int(int, float)". A different signature throws ScriptError. The
// site caches the function while the table of the unit stays the same.
template <class Sig, class... A>
HOT_HIDDEN typename detail::sig_result<Sig>::type call_fn(
    const UnitRef& unit, FnSite& site, const char* name, A&&... a)
{
    using Fn = typename detail::sig_fnptr<Sig>::type;
    constexpr uint64_t busy = ~uint64_t(0); // a fill runs now; no table has this id
    // "unit" is a snapshot (unit_ref) that the caller owns. No other thread writes "unit.info", so
    // "t" and the read in resolve_fn always agree. The loader changes only its own tables.
    const FnTable* t = unit.info.fns;
    uint64_t id = site.table_id.load(std::memory_order_acquire);
    if (t && id == t->id)
    {
        void* fn = site.fn.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (site.table_id.load(std::memory_order_relaxed) == id)
            return reinterpret_cast<Fn>(fn)(std::forward<A>(a)...);
    }
    void* fn = detail::resolve_fn(unit, name, typeid(Sig).name()); // throws when "t" is null
    if (id < t->id && site.table_id.compare_exchange_strong(id, busy, std::memory_order_relaxed))
    {
        std::atomic_thread_fence(std::memory_order_release);
        site.fn.store(fn, std::memory_order_relaxed);
        site.table_id.store(t->id, std::memory_order_release);
    }
    return reinterpret_cast<Fn>(fn)(std::forward<A>(a)...);
}

} // namespace hot

// The entry point of a generation module. The loader finds it by name. This declaration gives it
// default visibility (a DLL export on Windows), so the module can build with -fvisibility=hidden.
// The generated definition has no attribute: it takes the attribute of this declaration.
extern "C" HOT_MODULE_EXPORT void script_register(hot::Registry& reg);
