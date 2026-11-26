// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-143: a lambda without captures (Caps = std::tuple<>) must compile with a strict standard library.
#include "hot/runtime/lambda.h"

#include <tuple>

namespace
{
struct Tag
{
};
using F = decltype([](std::tuple<>&) { return 1; });
} // namespace

template int hot::detail::lambda_entry<Tag, std::tuple<>, F, int>(void*);
