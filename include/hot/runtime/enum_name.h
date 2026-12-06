// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The text of a script enum. The translator emits a name table and a "hot_enum_str" function for
// each enum. The code uses no RTTI and no JIT: it is safe for AOT.
#pragma once

#include <cstdint>
#include <string>
#include <type_traits>

namespace hot
{

// One member. The table ends with a null name.
struct EnumName
{
    int64_t value;
    const char* name;
};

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

} // namespace hot

// The bit operators of a [Flags] enum. Use it at global scope.
#define HOT_FLAGS_ENUM(E) \
    [[maybe_unused]] constexpr E operator|(E a, E b) { using U = std::underlying_type_t<E>; return static_cast<E>(static_cast<U>(a) | static_cast<U>(b)); } \
    [[maybe_unused]] constexpr E operator&(E a, E b) { using U = std::underlying_type_t<E>; return static_cast<E>(static_cast<U>(a) & static_cast<U>(b)); } \
    [[maybe_unused]] constexpr E operator^(E a, E b) { using U = std::underlying_type_t<E>; return static_cast<E>(static_cast<U>(a) ^ static_cast<U>(b)); } \
    [[maybe_unused]] constexpr E operator~(E a) { using U = std::underlying_type_t<E>; return static_cast<E>(~static_cast<U>(a)); } \
    [[maybe_unused]] constexpr E& operator|=(E& a, E b) { return a = a | b; } \
    [[maybe_unused]] constexpr E& operator&=(E& a, E b) { return a = a & b; } \
    [[maybe_unused]] constexpr E& operator^=(E& a, E b) { return a = a ^ b; }
