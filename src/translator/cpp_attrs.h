// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The C++ attributes that a script can put on a function or a method (design 15:45-71).
// The table gives the script name and the C++ spelling. The translator does not make the C++
// name from the capital letters. The table has only the names that the design writes.
#pragma once

#include <string_view>

namespace hotc
{

struct CppAttr
{
    std::string_view name; // the script name, case-sensitive
    std::string_view cpp; // the C++ spelling between "[[" and "]]"
    int max_args; // the number of string arguments
    bool after_params; // the attribute goes after the ")" of the function: the implicit object
};

inline constexpr CppAttr kCppAttrs[] = {
    {"NoDiscard", "nodiscard", 1, false}, // design 15:52, 15:67
    {"Deprecated", "deprecated", 1, false}, // design 15:53, 15:68
    {"NoReturn", "noreturn", 0, false}, // design 15:57, 15:69
    {"Gnu.AlwaysInline", "gnu::always_inline", 0, false}, // design 15:47, 15:54
    {"Gnu.NoInline", "gnu::noinline", 0, false},
    {"Clang.NoDebug", "clang::nodebug", 0, false},
    {"Clang.LifetimeBound", "clang::lifetimebound", 0, true}, // design 15:57
};

// The row of a script name, or null.
constexpr const CppAttr* find_cpp_attr(std::string_view name)
{
    for (const CppAttr& a : kCppAttrs)
        if (a.name == name)
            return &a;
    return nullptr;
}

} // namespace hotc
