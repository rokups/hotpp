// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// A user function template that takes the type of a variant alternative. The stub note "ptr_args"
// gives it the pointer type of a script class.
#pragma once

#include <variant>

namespace userns
{
template <class T, class V> T pick(const V& v)
{
    return std::get<T>(v);
}
} // namespace userns
