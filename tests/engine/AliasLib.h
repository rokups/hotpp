// A library with a namespace alias and a typedef, like "namespace ea = eastl;" and "eastl::string"
// (HOT-157). The translator finds the real class templates with the probe.
#pragma once

#include <vector>

namespace aliaslib
{
template <class T> struct vec : std::vector<T>
{
};
template <class C> struct basic_str
{
    basic_str(const C* = nullptr) {}
    C first{};
};
using str = basic_str<char>;
} // namespace aliaslib

namespace al = aliaslib;
