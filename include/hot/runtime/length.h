// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// hot::length(x): the member "Length" of each array form ("T[N]", "T[]" and a span) as an int.
#pragma once

#include <iterator>
#include <type_traits>
#include <utility>

namespace hot
{
namespace detail
{
template <class C, class = void> struct has_length_member : std::false_type
{
};
template <class C> struct has_length_member<C, std::void_t<decltype(std::declval<const C&>().Length)>> : std::true_type
{
};
} // namespace detail

// The length of a C array, std::array, a vector, hot::span or std::span: an int.
// A type with a data member "Length" gives that member.
template <class C> constexpr int length(const C& x)
{
    if constexpr (detail::has_length_member<C>::value)
        return static_cast<int>(x.Length);
    else
        return static_cast<int>(std::size(x));
}

} // namespace hot
