// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The text of a script enum. The translator emits a name table and a "hot_enum_str" function for
// each enum. The code uses no RTTI and no JIT: it is safe for AOT.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

namespace hot
{

// One member. The table ends with a null name.
struct EnumName
{
    int64_t value;
    const char* name;
};

// The name of the member with the value "v", or an empty view if no member has it.
constexpr std::string_view enum_name(int64_t v, const EnumName* names)
{
    for (const EnumName* n = names; n->name; ++n)
        if (n->value == v)
            return n->name;
    return {};
}

// A plain enum gives the member name, or the number if no member has the value. A flag enum
// gives the names of the set bits joined with " | ". An empty set gives "0".
inline std::string enum_string(int64_t v, const EnumName* names, bool flags)
{
    for (const EnumName* n = names; n->name; ++n)
        if (n->value == v)
            return n->name;
    if (!flags)
        return std::to_string(v);
    std::string out;
    int64_t rest = v;
    for (const EnumName* n = names; n->name; ++n)
        if (n->value != 0 && (rest & n->value) == n->value)
        {
            out += out.empty() ? "" : " | ";
            out += n->name;
            rest &= ~n->value;
        }
    if (rest != 0)
        out += (out.empty() ? "" : " | ") + std::to_string(rest);
    return out.empty() ? "0" : out;
}

// True if all bits of "flag" are set in "e".
template <class E>
constexpr bool has_flag(E e, E flag)
{
    using U = std::underlying_type_t<E>;
    return (static_cast<U>(e) & static_cast<U>(flag)) == static_cast<U>(flag);
}

// True if the format spec "[[fill]align][width]" has more: a type letter, a sign, "#", a leading
// "0" or a precision. Then the enum prints as its integer. The range ends at "}" or at the end.
template <class It>
constexpr bool enum_spec_is_number(It b, It e)
{
    size_t n = 0;
    while (b + n != e && b[n] != '}')
        ++n;
    auto al = [&](size_t i) { return b[i] == '<' || b[i] == '>' || b[i] == '^'; };
    size_t k = n > 1 && al(1) ? 2 : n > 0 && al(0) ? 1 : 0;
    if (k < n && b[k] == '0')
        return true;
    for (; k < n; ++k)
        if (b[k] < '0' || b[k] > '9')
            return true;
    return false;
}

namespace detail
{
// The same class template with the first argument U: rebind_first_t<fmt::formatter<E>, int> is
// fmt::formatter<int>. HOT_ENUM_FORMATTER_AS uses it for the underlying integer.
template <class F, class U> struct rebind_first;
template <template <class...> class F, class T, class... R, class U> struct rebind_first<F<T, R...>, U>
{
    using type = F<U, R...>;
};
template <class F, class U> using rebind_first_t = typename rebind_first<F, U>::type;
} // namespace detail

namespace detail
{
// A view of the text of "hot_enum_str". The String entry can be a non-std string (for example eastl::string).
template <class S> std::string_view enum_view(const S& s) { return {s.data(), s.size()}; }
} // namespace detail

} // namespace hot

// The formatter of a script enum for the format library "NS" (std or fmt). It uses the function
// "hot_enum_str" of the enum. A spec with no type prints the name as a string. Other specs format
// the underlying integer. Use it at global scope after "hot_enum_str".
#define HOT_ENUM_FORMATTER(NS, E) \
    template <> struct NS::formatter<E> \
    { \
        using U = std::underlying_type_t<E>; \
        mutable NS::formatter<U> n_; \
        mutable NS::formatter<std::string_view> s_; \
        bool num_ = false; \
        template <class C> constexpr auto parse(C& ctx) \
        { \
            num_ = hot::enum_spec_is_number(ctx.begin(), ctx.end()); \
            return num_ ? n_.parse(ctx) : s_.parse(ctx); \
        } \
        template <class C> auto format(E v, C& ctx) const \
        { \
            return num_ ? n_.format(static_cast<U>(v), ctx) : s_.format(hot::detail::enum_view(hot_enum_str(v)), ctx); \
        } \
    };

// The formatter of a script enum for the Formatter entry (std_entries.h). SPEC is the entry text
// for the enum, for example "fmt::formatter<E>". BASE is the entry text for std::string_view: it
// prints the name. The integer formatter is SPEC with the underlying type. Use it like
// HOT_ENUM_FORMATTER.
// shortcut: a comma in SPEC or BASE splits the macro argument; wrap the text in a macro if a library needs it.
#define HOT_ENUM_FORMATTER_AS(SPEC, BASE, E) \
    template <> struct SPEC \
    { \
        using U = std::underlying_type_t<E>; \
        mutable hot::detail::rebind_first_t<SPEC, U> n_; \
        mutable BASE s_; \
        bool num_ = false; \
        template <class C> constexpr auto parse(C& ctx) \
        { \
            num_ = hot::enum_spec_is_number(ctx.begin(), ctx.end()); \
            return num_ ? n_.parse(ctx) : s_.parse(ctx); \
        } \
        template <class C> auto format(E v, C& ctx) const \
        { \
            return num_ ? n_.format(static_cast<U>(v), ctx) : s_.format(hot::detail::enum_view(hot_enum_str(v)), ctx); \
        } \
    };

// The bit operators of a [Flags] enum. Use it at global scope.
#define HOT_FLAGS_ENUM(E) \
    [[maybe_unused]] constexpr E operator|(E a, E b) { using U = std::underlying_type_t<E>; return static_cast<E>(static_cast<U>(a) | static_cast<U>(b)); } \
    [[maybe_unused]] constexpr E operator&(E a, E b) { using U = std::underlying_type_t<E>; return static_cast<E>(static_cast<U>(a) & static_cast<U>(b)); } \
    [[maybe_unused]] constexpr E operator^(E a, E b) { using U = std::underlying_type_t<E>; return static_cast<E>(static_cast<U>(a) ^ static_cast<U>(b)); } \
    [[maybe_unused]] constexpr E operator~(E a) { using U = std::underlying_type_t<E>; return static_cast<E>(~static_cast<U>(a)); } \
    [[maybe_unused]] constexpr E& operator|=(E& a, E b) { return a = a | b; } \
    [[maybe_unused]] constexpr E& operator&=(E& a, E b) { return a = a & b; } \
    [[maybe_unused]] constexpr E& operator^=(E& a, E b) { return a = a ^ b; }
