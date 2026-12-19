// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// AOT compilation (design M7). The generated C++ of all scripts is part of the game binary.
// There is no loader, no reload, no JIT and no Clang at run time.
//
// "hotc --aot" writes the C++ of each script and one registration file. The registration
// file defines the constant table hot::aot_table. The table lists the register function
// of each script. A script registers its classes through the same Registry calls as a
// generation module. The class records, the slot tables and the factories are constant data
// of the binary.
//
// A program with AOT scripts and no loader links hot_aot (the core of the runtime) and the
// static library of the scripts. It must not link hot_runtime (loader, migration, dlopen).
// A program with a loader can use the same scripts: Loader::load_aot takes the table. The
// library of the scripts then links only hot::runtime_core.
#pragma once
#include "hot/runtime/hashing.h"
#include "hot/runtime/migration.h"
#include "hot/runtime/records.h"
#include "hot/runtime/registry.h"

#include <cstddef>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hot
{

// One import of an AOT script: the unit name of the imported script and the interface hash that
// the importer compiled against (Module::imports).
struct AotImport
{
    const char* unit;
    uint64_t hash;
};

// One member entry of the fine interface data (hot::IfaceMember).
struct AotMember
{
    uint64_t name;
    uint64_t decl;
};

// The fine interface data of a script (hot::IfaceInfo, without "hash": it is AotScript::iface_hash).
// An array with no entry is null and has the count 0.
struct AotIface
{
    uint64_t shape;
    const AotMember* members;
    size_t member_count;
    const uint64_t* names;
    size_t name_count;
    const uint64_t* copied_names;
    size_t copied_name_count;
};

// The names that a script uses (hot::UseInfo).
struct AotUse
{
    const uint64_t* names;
    size_t name_count;
    const char* const* strong; // the unit names that the importer needs in full
    size_t strong_count;
};

// One script of the AOT table. Each script is one unit. The unit name is "name".
struct AotScript
{
    const char* name; // the file name of the script without the extension
    void (*register_fn)(Registry&); // the register function that hotc generated
    uint64_t iface_hash = 0; // the interface hash of the script (Module::iface_hash)
    const AotImport* imports = nullptr; // the imports of the script: the direct ones and their imports
    size_t import_count = 0;
    // The hash of the script text (hot::hash_script_text). It ignores the kind of line end. 0: unknown, no check.
    uint64_t source_hash = 0;
    // The fine interface data and the used names (importer_is_stale). Null: no fine data, the loader
    // gives an unknown IfaceInfo or UseInfo (an older table). These two fields stay at the end.
    const AotIface* iface = nullptr;
    const AotUse* use = nullptr;
};

struct AotTable
{
    const AotScript* scripts;
    size_t count;
    // The slot and signature manifests of all scripts as one text (the lines "Cls::fn gen" and
    // "sig Cls::fn Sig"). A run-time backend takes it through Backend::seed_slots, so a later
    // generation keeps the slot numbers of the AOT code. It can be null (an older table).
    const char* slots = nullptr;
    // True for optimized AOT code (hotc --aot-optimized): the scripts have no slots, so the
    // loader cannot override or reload them.
    bool optimized = false;
    // The hash of the build environment (hot::aot_env_hash): the preludes, the format library,
    // the view type and the standard option. 0: unknown, no check.
    uint64_t env_hash = 0;
    // The patterns of hot_add_scripts (GLOBS and EXCLUDE) and the names of the preludes, in the order
    // of the environment hash. A pattern matches a path relative to the script root: "*" matches each
    // character, also "/", and "?" matches one character. Null with a count of 0: the build gave none.
    const char* const* include_patterns = nullptr;
    size_t include_count = 0;
    const char* const* exclude_patterns = nullptr;
    size_t exclude_count = 0;
    const char* const* prelude_names = nullptr;
    size_t prelude_count = 0;
    // The build identity of the program (hotc --aot, a 16-digit hex text). A mod library must
    // name the same value (Module::build_id). Null: an older table.
    const char* build_id = nullptr;
};

// The glob rule of AotTable: "*" matches each character sequence, also with "/". "?" matches one character.
// Each other character matches only itself. CMake uses the same rule (_hot_glob_regex).
constexpr bool aot_glob_match(std::string_view pattern, std::string_view path)
{
    size_t p = 0, s = 0, star = std::string_view::npos, mark = 0;
    while (s < path.size())
    {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == path[s]))
            ++p, ++s;
        else if (p < pattern.size() && pattern[p] == '*')
            star = p++, mark = s;
        else if (star != std::string_view::npos)
            p = star + 1, s = ++mark;
        else
            return false;
    }
    while (p < pattern.size() && pattern[p] == '*')
        ++p;
    return p == pattern.size();
}
static_assert(aot_glob_match("*.hot", "Scripts/a/b.hot") && aot_glob_match("sub/sk?p.hot", "sub/skip.hot"));
static_assert(!aot_glob_match("*.hot", "a.cpp") && !aot_glob_match("sub/?.hot", "sub/ab.hot") && aot_glob_match("*", ""));

// The table that the registration file of "hotc --aot" defines. A program that does not
// use AOT scripts does not refer to it.
extern const AotTable aot_table;

// Registers the classes of all scripts of a table at start-up. The registry lives as long as
// the program uses script objects. The constructor and the destructor run on the main thread.
class AotRegistry
{
public:
    // Calls the register function of each script. It makes the module variable blocks.
    // It throws std::runtime_error when two scripts have a class of the same name or
    // an initializer of a module variable throws.
    explicit AotRegistry(const AotTable& table);
    ~AotRegistry();
    AotRegistry(const AotRegistry&) = delete;
    AotRegistry& operator=(const AotRegistry&) = delete;

    bool has(const std::string& class_name) const { return registry_.find(class_name) != nullptr; }
    // The names of all script classes, sorted.
    std::vector<std::string> class_names() const;
    const ClassRecord* record(const std::string& class_name) const;

    // Makes an object with the factory of the class (the constructor runs with default
    // arguments). The caller owns the object, or gives it to the engine, for example
    // World::Add. Throws std::runtime_error for an unknown class.
    Instance create(const std::string& class_name) const;

    // The entry of the class, or null.
    const ClassEntry* find(const std::string& class_name) const { return registry_.find(class_name); }

    // Like create. "Native" is the native base of the class, for example Actor. The object
    // must have that base. Without "args" the factory makes the object. With "args" the
    // constructor that matches the decayed types of "args" makes it (ClassEntry::construct).
    // Throws std::runtime_error for an unknown class, and std::invalid_argument when no
    // constructor matches.
    template <class Native, class... Args> Native* create_as(const std::string& class_name, Args&&... args) const
    {
        if constexpr (sizeof...(Args) == 0)
            return static_cast<Native*>(create(class_name).native);
        else
        {
            const ClassEntry* e = find(class_name);
            if (!e)
                throw std::runtime_error("no AOT script class " + class_name);
            return static_cast<Native*>(e->construct(std::forward<Args>(args)...).native);
        }
    }

    // The stable function address for a native delegate (design 4.11), or null.
    void* thunk(const std::string& name) const { return registry_.thunk(name); }

    size_t class_count() const { return registry_.entries().size(); }
    size_t script_count() const { return script_count_; }

private:
    void link_parents();
    void unlink();
    static ClassRecord* resolve_class(const char* name);
    static bool resolve_unit(const char* name, UnitInfo& out);

    Registry registry_;
    std::vector<ModuleStateInfo> module_blocks_;
    // The units of the scripts: the free functions and the module block (cross-module access).
    struct Unit
    {
        std::unique_ptr<FnTable> fns;
        ModuleStateInfo block;
    };
    std::map<std::string, Unit> units_;
    // A script parent in another unit: the linked slot table of the child and the record values
    // before the link. The destructor puts them back, because the records are constant data.
    struct Linked
    {
        std::vector<SlotFn> slots;
        const SlotFn* own_slots = nullptr;
    };
    std::map<std::string, Linked> linked_;
    // The tables of the interface methods (ClassRecord::iface_slots), by class name. The records
    // point into them, so the destructor clears the pointers first.
    std::map<std::string, std::vector<uint32_t>> iface_slots_;
    size_t script_count_ = 0;
};

} // namespace hot
