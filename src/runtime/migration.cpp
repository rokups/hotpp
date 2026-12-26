// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "hot/runtime/migration.h"

#include "runtime_internal.h"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#if defined(__has_include)
    #if __has_include(<cxxabi.h>)
        #include <cxxabi.h>
        #define HOT_HAVE_CXXABI 1
    #endif
#elif !defined(_MSC_VER)
    #include <cxxabi.h>
    #define HOT_HAVE_CXXABI 1
#endif

namespace hot
{

std::string readable_type(const char* type_key)
{
    if (!type_key)
        return "?";
    const std::string plain(type_key, std::strcspn(type_key, "#")); // without a layout hash
#if defined(HOT_HAVE_CXXABI)
    int status = 0;
    char* d = abi::__cxa_demangle(plain.c_str(), nullptr, nullptr, &status);
    if (status != 0 || !d)
    {
        std::free(d);
        return plain;
    }
    std::string out = d;
    std::free(d);
#elif defined(_MSC_VER)
    // The MSVC type name is readable, but it has the keywords of the class kind:
    // "class std::basic_string<char,struct std::char_traits<char>,class std::allocator<char> >".
    std::string out = plain;
    for (const char* kind : {"class ", "struct ", "union ", "enum "})
    {
        const size_t n = std::strlen(kind);
        for (size_t at = 0; (at = out.find(kind, at)) != std::string::npos;)
        {
            const char before = at == 0 ? ' ' : out[at - 1];
            if (before == ' ' || before == '<' || before == ',' || before == '(')
                out.erase(at, n);
            else
                at += n;
        }
    }
#else
    return plain; // no demangler: the raw name
#endif
#if defined(HOT_HAVE_CXXABI) || defined(_MSC_VER)
    // An inline ABI namespace of the standard library is not part of the name that a user
    // writes: libc++ "std::__1::" (Apple, Android "std::__ndk1::") and libstdc++ "std::__cxx11::".
    // The text is then the same on each platform.
    for (size_t at = 0; (at = out.find("std::__", at)) != std::string::npos;)
    {
        size_t end = at + 7;
        if (out.compare(end, 3, "ndk") == 0)
            end += 3;
        else if (out.compare(end, 5, "cxx11") == 0)
            end += 5;
        const size_t digits = end;
        while (end < out.size() && out[end] >= '0' && out[end] <= '9')
            ++end;
        const bool abi = (end > digits || out.compare(at + 7, 5, "cxx11") == 0) && out.compare(end, 2, "::") == 0;
        if (abi)
            out.erase(at + 5, end + 2 - (at + 5));
        else
            at += 7;
    }
    // The long names of the standard string types get their short names.
    static const std::pair<const char*, const char*> kShort[] = {
        {"std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> >", "std::string"},
        {"std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char>>", "std::string"},
        {"std::basic_string<char, std::char_traits<char>, std::allocator<char> >", "std::string"},
        {"std::basic_string<char, std::char_traits<char>, std::allocator<char>>", "std::string"},
        {"std::basic_string<char,std::char_traits<char>,std::allocator<char> >", "std::string"}, // MSVC
    };
    for (const auto& [from, to] : kShort)
        for (size_t at; (at = out.find(from)) != std::string::npos;)
            out.replace(at, std::strlen(from), to);
    return out;
#endif
}

std::string readable_layout(const char* layout_name)
{
    std::string n = layout_name ? layout_name : "?";
    // A generated layout: "hot_state_<Class>". The text has no generation number.
    if (n.size() > 10 && n.compare(0, 10, "hot_state_") == 0)
        return n.substr(10);
    // A hand-written module can name the generation: "<Class>State_g<N>".
    const size_t at = n.rfind("State_g");
    if (at == std::string::npos || at == 0 || at + 7 >= n.size())
        return n;
    for (size_t i = at + 7; i < n.size(); ++i)
        if (n[i] < '0' || n[i] > '9')
            return n;
    return n.substr(0, at);
}

namespace
{
// The parameter list of a constructor key: "hot::CtorSignature<int, float>" gives "(int, float)".
std::string signature_text(const char* key)
{
    std::string t = readable_type(key);
    const std::string head = "hot::CtorSignature<";
    if (t.rfind(head, 0) == 0 && !t.empty() && t.back() == '>')
        return "(" + t.substr(head.size(), t.size() - head.size() - 1) + ")";
    return t; // no demangler: the text stays as it is
}
} // namespace

std::string constructor_list(const ClassEntry& entry)
{
    std::string out;
    if (entry.record && entry.record->ctors)
        for (const CtorEntry* c = entry.record->ctors; c->key; ++c)
            out += (out.empty() ? "" : ", ") + signature_text(c->key);
    return out.empty() ? std::string("none") : out;
}

void throw_no_constructor(const ClassEntry& entry, const char* key, int const_arg)
{
    const std::string name = entry.record && entry.record->name ? entry.record->name : "?";
    if (const_arg >= 0)
        throw std::invalid_argument("constructor " + signature_text(key) + " of script class '" + name
            + "': argument " + std::to_string(const_arg) + " is const, but the constructor can change it");
    throw std::invalid_argument("script class '" + name + "' has no constructor " + signature_text(key)
        + "; its constructors: " + constructor_list(entry));
}

MigrationPlan build_plan(const StateLayout& o, const StateLayout& n)
{
    MigrationPlan plan;
    plan.steps.assign(n.field_count, FieldStep{FieldAction::Init, 0});
    std::vector<bool> claimed(o.field_count, false);
    std::vector<bool> done(n.field_count, false);

    auto match = [&](uint32_t i, uint32_t j)
    {
        const FieldInfo& nf = n.fields[i];
        const FieldInfo& of = o.fields[j];
        claimed[j] = true;
        done[i] = true;
        if (std::strcmp(nf.type_key, of.type_key) == 0)
        {
            if (nf.sub && of.sub)
            {
                // A struct: the type name is the same, the layout may differ.
                auto sub = std::make_shared<MigrationPlan>(build_plan(*of.sub, *nf.sub));
                for (const std::string& w : sub->warnings)
                    plan.warnings.push_back(readable_layout(n.name) + "." + nf.name + ": " + w);
                plan.steps[i] = {FieldAction::Nested, j, std::move(sub)};
                return;
            }
            plan.steps[i] = {FieldAction::Move, j};
            if (nf.init_hash && of.init_hash && nf.init_hash != of.init_hash)
                plan.init_changed.push_back(i);
            return;
        }
        // The type changed (design 4.7): the convert hook, else the default value.
        plan.changed.push_back(j);
        // A convert hook handles the change, also for a native container.
        if (nf.convert && nf.convert_from && std::strcmp(nf.convert_from, of.type_key) == 0)
        {
            plan.steps[i] = {FieldAction::Convert, j};
            return;
        }
        // A native container of a struct with a changed layout (design 5.3). The
        // runtime cannot migrate the elements of a native container, so the container resets.
        const char* nh = std::strchr(nf.type_key, '#');
        const char* oh = std::strchr(of.type_key, '#');
        if (nh && oh && nh - nf.type_key == oh - of.type_key
            && std::strncmp(nf.type_key, of.type_key, static_cast<size_t>(nh - nf.type_key)) == 0)
        {
            plan.warnings.push_back(readable_layout(n.name) + ": field " + nf.name + " (" +
                                    readable_type(nf.type_key) +
                                    ") holds a script value type whose layout changed; the native "
                                    "container resets to the default value");
            return;
        }
        plan.warnings.push_back(readable_layout(n.name) + ": field " + nf.name + " changed its type ("
            + readable_type(of.type_key) + " -> " + readable_type(nf.type_key)
            + "); no matching convert hook, the default value is used");
    };

    // Pass 1: same name.
    for (uint32_t i = 0; i < n.field_count; ++i)
        for (uint32_t j = 0; j < o.field_count; ++j)
            if (!claimed[j] && std::strcmp(n.fields[i].name, o.fields[j].name) == 0)
            {
                match(i, j);
                break;
            }
    // Pass 2: the "alias" name of a new field.
    for (uint32_t i = 0; i < n.field_count; ++i)
    {
        if (done[i] || !n.fields[i].alias)
            continue;
        for (uint32_t j = 0; j < o.field_count; ++j)
            if (!claimed[j] && std::strcmp(n.fields[i].alias, o.fields[j].name) == 0)
            {
                match(i, j);
                break;
            }
    }
    for (uint32_t j = 0; j < o.field_count; ++j)
        if (!claimed[j])
            plan.removed.push_back(j);

    // A removed field and a new field of the same type look like a rename without [alias].
    // The value is lost (design 5.3). Pair each removed field with one new field.
    std::vector<bool> paired(n.field_count, false);
    std::vector<bool> warned(o.field_count, false);
    for (uint32_t j : plan.removed)
        for (uint32_t i = 0; i < n.field_count; ++i)
        {
            if (done[i] || paired[i] || std::strcmp(n.fields[i].type_key, o.fields[j].type_key) != 0)
                continue;
            paired[i] = true;
            warned[j] = true;
            plan.warnings.push_back(readable_layout(n.name) + ": field " + o.fields[j].name + " is removed and field "
                + n.fields[i].name + " is added. This looks like a rename; the value is lost. Add [alias(\""
                + o.fields[j].name + "\")] to keep it");
            break;
        }
    // A removed field and a new field of another type can be a rename with a type change.
    // Pair each removed field that is still unpaired with the first unpaired new field.
    for (uint32_t j : plan.removed)
    {
        if (warned[j])
            continue;
        for (uint32_t i = 0; i < n.field_count; ++i)
        {
            if (done[i] || paired[i])
                continue;
            paired[i] = true;
            warned[j] = true;
            plan.warnings.push_back(readable_layout(n.name) + ": field " + o.fields[j].name + " is removed and field "
                + n.fields[i].name + " is added. This looks like a rename with a type change ("
                + readable_type(o.fields[j].type_key) + " -> " + readable_type(n.fields[i].type_key)
                + "); the value is lost. Add [alias(\"" + o.fields[j].name
                + "\")] and a convert_ hook to keep it");
            break;
        }
        if (!warned[j])
            plan.warnings.push_back(readable_layout(n.name) + ": field " + o.fields[j].name
                + " is removed and no new field takes its place; the value is lost");
    }
    return plan;
}

namespace
{
// True when the initializer of the field runs in place of a move.
bool waits_for_init(const FieldInfo& nf, FieldAction a)
{
    return a == FieldAction::Init || (a == FieldAction::Move && (nf.flags & kNotMovable));
}

// Runs "make" into a buffer. Then its result replaces the value of the field. When "make" throws,
// the field keeps its value. "*alive" null: "make" destroyed the object, so the field is gone.
template <class F> void replace_value(const FieldInfo& f, char* field, ShellBase* const* alive, F&& make)
{
    const auto destroy = [&](void* p)
    {
        if (f.destroy)
            f.destroy(p);
    };
    if (f.flags & kNotMovable)
    {
        // shortcut: "make" writes to the field itself, so an initializer that destroys its own object
        // writes to a freed block; keep the block alive for the call when a case shows
        destroy(field);
        try
        {
            make(field);
        }
        catch (...)
        {
            f.blank(field);
            throw;
        }
        return;
    }
    alignas(std::max_align_t) char small[128];
    char* buf = small;
    if (f.size > sizeof small || f.align > alignof(std::max_align_t))
        buf = static_cast<char*>(aligned_alloc(f.align, (f.size + f.align - 1) & ~size_t(f.align - 1)));
    if (!buf)
        throw std::bad_alloc();
    struct Free
    {
        char *p, *small;
        ~Free()
        {
            if (p != small)
                aligned_free(p);
        }
    } free_buf{buf, small};
    make(buf);
    if (alive && !*alive)
    {
        destroy(buf);
        return;
    }
    destroy(field);
    try
    {
        f.move(field, buf);
    }
    catch (...)
    {
        destroy(buf);
        if (f.blank)
            f.blank(field);
        else
            std::memset(field, 0, f.size); // a handle: the null value (kNeverNull)
        throw;
    }
    destroy(buf);
}

// Moves the kept fields. Each other field gets a blank value, so no field is raw memory.
void move_fields(const StateLayout& o, const StateLayout& n, const MigrationPlan& plan, char* from, char* to)
{
    for (uint32_t i = 0; i < n.field_count; ++i)
    {
        const FieldStep& s = plan.steps[i];
        const FieldInfo& nf = n.fields[i];
        if (s.action == FieldAction::Convert || waits_for_init(nf, s.action))
        {
            if (nf.blank)
                nf.blank(to + nf.offset);
            continue;
        }
        const FieldInfo& of = o.fields[s.old_index];
        if (s.action == FieldAction::Nested)
            move_fields(*of.sub, *nf.sub, *s.nested, from + of.offset, to + nf.offset);
        else if ((nf.flags & kTriviallyCopyable) && (of.flags & kTriviallyCopyable))
            std::memcpy(to + nf.offset, from + of.offset, nf.size);
        else
            nf.move(to + nf.offset, from + of.offset);
    }
}

void convert_fields(const StateLayout& o, const StateLayout& n, const MigrationPlan& plan, char* from, char* to)
{
    for (uint32_t i = 0; i < n.field_count; ++i)
    {
        const FieldStep& s = plan.steps[i];
        if (s.action != FieldAction::Convert && s.action != FieldAction::Nested)
            continue;
        const FieldInfo& nf = n.fields[i];
        const FieldInfo& of = o.fields[s.old_index];
        char* const dst = to + nf.offset;
        if (s.action == FieldAction::Nested)
            convert_fields(*of.sub, *nf.sub, *s.nested, from + of.offset, dst);
        else if (nf.blank)
            replace_value(nf, dst, nullptr, [&](char* p) { nf.convert(p, from + of.offset); });
        else
            nf.convert(dst, from + of.offset); // raw memory: the type has no blank value
    }
}
} // namespace

// Fills a new block. The convert hooks run last, so a hook sees a complete module block. The old
// block stays valid. The caller destroys its fields later.
void migrate_block(const StateLayout& o, const StateLayout& n, const MigrationPlan& plan, char* from, char* to)
{
    move_fields(o, n, plan, from, to);
    convert_fields(o, n, plan, from, to);
}

const FieldInfo* field_without_blank(const StateLayout& n, const MigrationPlan& plan)
{
    for (uint32_t i = 0; i < n.field_count; ++i)
    {
        const FieldInfo& nf = n.fields[i];
        const FieldStep& s = plan.steps[i];
        if (s.action == FieldAction::Nested)
        {
            if (const FieldInfo* f = field_without_blank(*nf.sub, *s.nested))
                return f;
        }
        else if (waits_for_init(nf, s.action) && nf.init && !nf.blank)
            return &nf;
    }
    return nullptr;
}

bool init_block(const StateLayout& n, const MigrationPlan& plan, char* block, ShellBase* const* alive)
{
    for (uint32_t i = 0; i < n.field_count; ++i)
    {
        const FieldInfo& nf = n.fields[i];
        const FieldStep& s = plan.steps[i];
        char* const field = block + nf.offset;
        if (s.action == FieldAction::Nested)
        {
            if (!init_block(*nf.sub, *s.nested, field, alive))
                return false;
            continue;
        }
        const bool waits = waits_for_init(nf, s.action);
        // shortcut: a handle holds its pointer in the first word (shared_ptr, intrusive pointer); upgrade if a handle type breaks this
        const bool nulled = !waits && s.action == FieldAction::Move && (nf.flags & kNeverNull)
            && nf.size >= sizeof(void*) && !*reinterpret_cast<const void* const*>(field);
        if (!nf.init || (!waits && !nulled))
            continue;
        if (nulled)
            std::fprintf(stderr, "[script] %s.%s: the old value is null, the field is never null: the initializer ran\n",
                readable_layout(n.name).c_str(), nf.name);
        const auto log = [&](const char* what)
        {
            std::fprintf(stderr,
                "[script] ERROR: the initializer of %s.%s threw: %s; the field keeps its default value\n",
                readable_layout(n.name).c_str(), nf.name, what);
        };
        try
        {
            replace_value(nf, field, alive, [&](char* p) { nf.init(block, p); });
        }
        catch (const std::exception& e)
        {
            log(e.what());
        }
        catch (...)
        {
            log("an unknown exception");
        }
        if (alive && !*alive)
            return false;
    }
    return true;
}

} // namespace hot
