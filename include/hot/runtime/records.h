// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Records of the script runtime: the field table, the state layout and the class record.
#pragma once
#include <memory>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <typeinfo>

#include "hot/runtime/export.h"

namespace hot
{

// The type of a type key. The cv-qualifiers of the elements of an array are qualifiers of the
// array, and typeid ignores them. MSVC keeps them in the name, clang does not. A host that MSVC
// compiles and a module that clang compiles must give the same key, so the key removes them.
template <class T> struct typekey
{
    using type = std::remove_cv_t<T>;
};
template <class T, size_t N> struct typekey<T[N]>
{
    using type = typename typekey<T>::type[N];
};
template <class T> struct typekey<T[]>
{
    using type = typename typekey<T>::type[];
};
template <class T> using typekey_t = typename typekey<T>::type;

struct ShellBase;
struct ShellCore;
struct StateLayout;
struct Instance;

// The decayed type of a constructor parameter (design 7.3). It removes the reference and the
// top-level const and volatile. A type alias is the same type, so it gives the same key.
template <class P> using ctor_param_t = typekey_t<std::remove_reference_t<P>>;

// The key type of a constructor signature. It is an empty class, so a parameter can be a
// reference to an incomplete type. The key is typeid(CtorSignature<decayed parameters>).name().
template <class... P> struct CtorSignature
{
};

// The signature key of a constructor with the parameters "P". The key of the host arguments and
// the key of the script constructor are equal when the decayed types are equal. Compare keys
// with std::strcmp: a type_info address or hash_code can be different in two modules.
template <class... P> inline const char* ctor_key()
{
    return typeid(CtorSignature<ctor_param_t<P>...>).name();
}

// Bit i is set when parameter i can change its argument: a "T&" or a "T&&" of a type that is not
// const. Such a parameter does not accept a const argument of the host.
template <class... P> constexpr uint64_t ctor_write_mask()
{
    [[maybe_unused]] uint64_t mask = 0, bit = 1;
    ((mask |= (std::is_reference_v<P> && !std::is_const_v<std::remove_reference_t<P>>) ? bit : 0, bit <<= 1), ...);
    return mask;
}

// Gives the argument "p" of a constructor thunk to a parameter of type "P". "p" points to an
// object of type ctor_param_t<P>. A "T&&" parameter moves the object. A value parameter copies
// it, or moves it when the type cannot be copied.
template <class P> constexpr decltype(auto) ctor_arg(void* p)
{
    using D = ctor_param_t<P>;
    D& v = *static_cast<D*>(p);
    if constexpr (std::is_rvalue_reference_v<P>)
        return static_cast<D&&>(v);
    else if constexpr (std::is_lvalue_reference_v<P> || std::is_copy_constructible_v<D>)
        return static_cast<D&>(v);
    else
        return static_cast<D&&>(v);
}

// One script constructor in the constructor table of a class (design 7.3).
//  - key: ctor_key<parameters>(). It is unique in the table.
//  - make: makes the object with the constructor. "args[i]" points to an object of type
//    ctor_param_t of parameter i. The array has one entry for each parameter.
//  - write_mask: ctor_write_mask<parameters>().
//  - make_at: makes a value object (HOT-159) with the constructor in "mem" (size and alignment of the
//    shell). Null: the class cannot be a value object.
// The table ends with an entry whose key is null.
struct CtorEntry
{
    const char* key;
    Instance (*make)(void** args);
    uint64_t write_mask;
    ShellCore* (*make_at)(void* mem, void** args) = nullptr;
};

// An opaque state type. A slot holds a pointer to a member function of the script state. The
// runtime stores it as a member of this type and casts it back at the call (shell.h).
struct StateBase
{
    // The slot of a removed class or a removed function (loader.cpp). The generated slot table of a
    // module names it, so it must be exported: a module with its own runtime copy must see the
    // address of the host.
    HOT_EXPORT void* __removed();
};
using SlotFn = void (StateBase::*)();
// Gives the slot "f" the member function pointer type "Pmf" of the call. The slot table keeps one
// pointer type for all signatures. GCC warns about this cast, so the cast has its own guard.
template <class Pmf> inline Pmf slot_cast(SlotFn f)
{
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#endif
    return reinterpret_cast<Pmf>(f);
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
}
// The signature key of a slot of a removed class. No typeid name has this text, so a call of the
// slot detaches (a silent default result) and does not call StateBase::__removed (see call_script).
inline constexpr const char* kRemovedSlotKey = "!removed";
// The signature key of a defunct slot of a live class: the function is removed from the source.
// A call of the slot detaches, as for a removed class (a default result, one log line).
inline constexpr const char* kDefunctSlotKey = "!defunct";
class OldState;

// Tag type. It marks the constructor of a shell that the script runtime makes.
struct Construct
{
};
// Tag type. A derived shell (design 4.5) gives it to the shell of its script parent. That
// constructor builds the native base only. The derived shell makes the state block.
struct ConstructChild
{
};
// Tag type. It marks the clone constructor of a shell. The constructor builds a shell that has a
// copy of the state of another object (design 5.3, [value]). It does not run a script constructor.
struct CloneFrom
{
};
// The key of the clone constructor in ClassRecord::construct and ClassRecord::construct_keys. The
// "args" of "construct" point to a "const ShellBase*": the object to copy. The text is the same in
// all modules. The compare uses strcmp.
inline constexpr const char* kCloneKey = "hot::CloneFrom";

enum FieldFlags : uint8_t
{
    kTriviallyCopyable = 1,
    kNothrowMove = 2,
    kScriptStruct = 4,
    // A value of the field type can point into the code of the module that made it: a vtable or
    // a function pointer. Examples: the control block of a std::shared_ptr, a std::function.
    // While a live state block has such a field, no retired generation unloads (design 4.9).
    kMayHoldCode = 8,
    // The field type has no copy constructor and no move constructor (for example std::atomic).
    // The migration cannot carry the value, so the new field runs its initializer again.
    kNotMovable = 16,
    // The field is a bare handle value of the script: it is never null. A migration that moves a
    // null handle into it runs the initializer instead.
    kNeverNull = 32,
};

// A script attribute tag on a field: "[Name]" or "[Name("a", "b")]". "args" is null for a
// tag without strings, else a list of the strings that ends with nullptr.
struct AttributeTag
{
    const char* name;
    const char* const* args;
};

// One row of the reflection table of a state struct (section 4.7).
struct FieldInfo
{
    const char* name; // stable field identifier
    const char* alias; // previous name from [alias("...")], or null
    const char* type_key; // mangled C++ type name of the field
    uint32_t offset, size, align;
    uint8_t flags;
    void (*init)(void* self, void* field); // runs the field initializer
    void (*move)(void* dst, const void* src); // move-construct
    void (*destroy)(void* field); // null for a trivial type
    // Optional convert hook for a change of the field type. "convert_from" is the type key
    // of the parameter. The hook runs when the old field has that type key. "dst" is raw
    // memory. The hook constructs the new field there. Both members are null without a hook.
    const char* convert_from = nullptr;
    void (*convert)(void* dst, const void* src) = nullptr;
    // The layout of a [value] script class stored inline in this field (design 5.3), else
    // null. The flag kScriptStruct is set then. The migration recurses into the layout.
    const StateLayout* sub = nullptr;
    // Copy-constructs the field in raw memory "dst" from the field "src". Null when the type
    // cannot be copied (hot::field_copy in state.h). The copy of a [value] object uses it.
    void (*copy)(void* dst, const void* src) = nullptr;
    // The script attribute tags of the field in source order, or null. The list ends with a
    // row with "name" null. The text lives in the module of the record.
    const AttributeTag* attributes = nullptr;
    // Hash of the tokens of the field initializer (white space and comments do not count), or 0
    // when the module has no data (an AOT build). A reload compares it to log a changed initializer.
    uint64_t init_hash = 0;
};

// One property with script attribute tags (a property with no tag has no row). The thunks
// call the accessors of the current generation, so a host needs no reflection. "get" assigns to a constructed value of the type "type_key".
// "set" copies from a value of that type.
struct PropertyInfo
{
    const char* name;
    const char* type_key; // mangled C++ type name of the property (as FieldInfo::type_key)
    void (*get)(ShellBase* shell, void* out);
    void (*set)(ShellBase* shell, const void* in);
    const AttributeTag* attributes; // the tags in source order, ends with a row with "name" null
};

// Size, alignment and fields of the state struct of one generation.
struct StateLayout
{
    const char* name;
    uint32_t size, align;
    uint32_t field_count;
    const FieldInfo* fields;
    // When true, the block starts with a ShellBase* that the runtime writes (set_owner).
    bool has_owner = false;
    // The properties with tags of the class itself (not of a script parent), or null.
    const PropertyInfo* props = nullptr;
    uint32_t prop_count = 0;
};

// The slot value of an interface method that a class does not implement.
inline constexpr uint32_t kNoIfaceSlot = 0xFFFFFFFFu;

// One implemented interface method of a script class. The table of rows ends with a row with
// "iface" null. "sig" is typeid(R(P...)).name(): the signature without the base pointer.
// The text lives in the module of the record. "slot" is the slot of the implementation.
// Contract: the rows of a class list ALL the interface methods that the class implements,
// also the methods that it inherits from a script parent. The id table of a class is built from
// its own rows only, and the lookup does not walk "super". A slot of a parent keeps its index in
// the child table, so an inherited row uses the slot index of the parent. The check "is_iface"
// walks "super" and the "ifaces" list of each record.
struct IfaceRow
{
    const char* iface;
    const char* method;
    const char* sig;
    uint32_t slot;
};

// Runtime record of a script class. It lives as long as the session.
struct ClassRecord
{
    const char* name;
    uint32_t generation;
    const SlotFn* slots; // dispatch table: one entry for each slot
    uint32_t slot_count;
    const StateLayout* layout;
    ClassRecord* super;
    // The names of the native bases: the primary base, then the interface bases, with ", "
    // between them (design 4.4). For example "Actor, IDamageable".
    const char* base_name;
    uint64_t shell_hash; // hash of the shell layout (see shell_layout_hash)
    // The onReload hook of the script class, or null. The commit calls it after the migration.
    void (*on_reload)(ShellBase* self, const OldState& old) = nullptr;
    // Script constructors (design 7.3). The canonical record of a class keeps "construct" and
    // "construct_key". They live in the module that made the shell: the core module (module.h),
    // or the first generation of the class when there is no core.
    //  - construct: makes a shell and gives it the base arguments. "args" points to a
    //    std::tuple of the decayed types of the "base(...)" arguments. "key" is
    //    typeid(tuple).name(). Each constructor overload of the first generation gives a
    //    known key. An unknown key gives nullptr. A later generation with a new key gets a new core
    //    module, and its "construct" replaces this one (S27).
    //    Each script shell class has it (S20a). Null for a record without a script shell.
    //    "mem" null: the shell comes from "new". Else "construct" makes the shell in "mem"
    //    (placement new). Then "mem" has the size and the alignment of the shell, and the caller
    //    frees it (make_shared_shell in shell.h).
    //  - construct_key: the key of the first overload. Information only.
    //  - new_default: makes a new object with default constructor arguments. It evaluates
    //    the "base(...)" arguments one time, makes the shell through "construct" and runs
    //    the constructor chain. The factory of the engine calls it. A commit copies it from
    //    the new record, so the current generation runs. Null: no constructor.
    //  - canonical: set by the loader in each generation record that is not canonical. It
    //    points to the canonical record of the class: the record of the core module, or the
    //    first record of the class when there is no core.
    ShellBase* (*construct)(void* mem, const char* key, const void* args) = nullptr;
    const char* construct_key = nullptr;
    ShellCore* (*new_default)() = nullptr;
    ClassRecord* canonical = nullptr;
    // The script destructor, or null. destroy_state calls it before it destroys the fields.
    // A commit copies it from the new record, so the current generation runs at destruction.
    void (*dtor)(ShellCore* self) = nullptr;
    // The signature key of each slot (typeid(Sig).name()), or null (design 5.3). The loader
    // sets it when a reload changes the signature of a script function. hot::call compares
    // the key with its own signature. A call with another signature detaches: it does not run.
    // A slot of a removed class has the key kRemovedSlotKey: a call gives a default result. A
    // defunct slot of a live class (a removed function) has the key kDefunctSlotKey: a call gives a
    // default result too. A result that is a reference throws ScriptError. No signature matches these keys.
    const char* const* slot_keys = nullptr;
    // True when the shell derives from std::enable_shared_from_this (design 7.10.1): the class
    // uses "this" as a handle or has script children. The bit changes the shell layout.
    bool shares_this = false;
    // The keys that "construct" accepts: the keys of all constructor overloads of the module
    // that made it, ending with nullptr. Null without "construct". The loader compares the keys
    // of a new generation with this list. A new key makes a new core module, and its "construct"
    // replaces the canonical one (S27). The generation record has its own list.
    const char* const* construct_keys = nullptr;
    // The script attributes of the class: the names of the tags "[Name]" on the class, in source
    // order, ending with nullptr. Null: no attribute. The text lives in the module of the record.
    // A commit copies the pointer into the canonical record.
    const char* const* attributes = nullptr;
    // The constructor table of the class: one entry for each script constructor, ending with
    // a null key. Null: no table, for example a removed class. A commit copies it from the
    // new record, so the constructors of the current generation run. ClassEntry::construct
    // uses it.
    const CtorEntry* ctors = nullptr;
    // True when the class is abstract. The class has no default constructor then (new_default is
    // null), and a call of an abstract slot throws ScriptError (abstract_called in errors.h).
    // A null new_default also means a removed class, so it does not prove "abstract". The host
    // factory (ClassEntry::create) can still make an instance of an abstract class. A call of an
    // abstract slot of that instance throws ScriptError at call time. Script code cannot use "new".
    bool is_abstract = false;
    // Hash of the tokens of all script constructors, or 0 (no constructor, or an AOT build). The
    // translator sets it in script_register. A reload compares it to log a changed constructor.
    uint64_t ctor_hash = 0;
    // The interface methods of the class (see IfaceRow). Null: none. The text lives in the module
    // of the record. Only the loader reads it, when it builds "iface_slots".
    const IfaceRow* iface_rows = nullptr;
    // The names of the interfaces that the class implements, ending with nullptr. Null: none.
    // The loader replaces it in the canonical record with a copy that lives for the session.
    const char* const* ifaces = nullptr;
    // The table of the interface methods: the index is the id from iface_method_id (iface.h),
    // the value is the slot or kNoIfaceSlot. The loader owns the table and sets it at each adopt.
    // An id outside the table (id >= iface_slot_count) means "not implemented".
    const uint32_t* iface_slots = nullptr;
    uint32_t iface_slot_count = 0;
    // A script parent in another unit (modules step 5). "super_name" is the name of the parent,
    // and "super" is null in the module. The loader sets "super" to the canonical parent record.
    // An inherited slot is null in "slots": the loader fills it from the parent at each commit.
    // "super_layout_hash" is the layout_hash (state.h) of the parent state that the child
    // compiled against. The loader rejects a parent with another layout.
    const char* super_name = nullptr;
    uint64_t super_layout_hash = 0;
    // The Clone() that the class defines (HOT-117): it makes the copy of "src", which has this real class.
    // Null: the default copy (clone_shell_in). A commit copies it from the new record.
    std::shared_ptr<ShellBase> (*clone)(const ShellBase* src) = nullptr;
};

// One user attribute value of a type (design 15, user attributes). "key" is the type key of the
// attribute struct. "value" points to the constant value of the struct in the module.
struct TypeAttr
{
    const char* key;
    const void* value;
};

// The type record of a script class, struct or enum (design 15, type records). The module keeps it
// as a constant and adds it with Registry::add_type. The text and the tables live in the module.
// The session copies "name" and "base", so a Type value never points into the module.
struct TypeRecord
{
    const char* name = nullptr; // the full name of the type
    // The name of the base type, or null. type_base finds the live record with this name.
    const char* base = nullptr;
    // The type keys of the type and of all its base types (also native bases), ending with nullptr.
    // type_new compares the key of TBase with them.
    const char* const* supers = nullptr;
    // The attribute values, ending with a null key. Null: no attribute.
    const TypeAttr* attrs = nullptr;
    // The class record for New. Null for a struct or an enum.
    ClassRecord* cls = nullptr;
    // One function for each entry of "supers": the pointer to that base from the shell. A null
    // function (a script base) gives the shell. Null: no function.
    void* (*const* casts)(ShellCore* shell) = nullptr;
};

} // namespace hot
