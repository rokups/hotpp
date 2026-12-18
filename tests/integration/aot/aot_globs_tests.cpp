// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The ROOT form of hot_add_scripts (doc/plan-single-aot-mode.md, step 4). The program reads the table
// that the call made. AOT_GLOBS_EMPTY: the patterns select no file, so the table has no script.
#include "hot/aot.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace
{
std::vector<std::string> texts(const char* const* items, size_t count)
{
    return items ? std::vector<std::string>(items, items + count) : std::vector<std::string>();
}
} // namespace

#if AOT_GLOBS_EMPTY
TEST(AotGlobs, NoMatchGivesATableWithNoScript)
{
    EXPECT_EQ(hot::aot_table.count, 0u);
    EXPECT_EQ(texts(hot::aot_table.include_patterns, hot::aot_table.include_count),
        std::vector<std::string>{"none/*.hot"});
    EXPECT_EQ(hot::aot_table.exclude_count, 0u);
    EXPECT_EQ(hot::aot_table.prelude_names, nullptr);
    EXPECT_EQ(hot::aot_table.prelude_count, 0u);
}
#else
TEST(AotGlobs, ThePatternsSelectTheUnits)
{
    std::vector<std::string> units;
    for (size_t i = 0; i < hot::aot_table.count; ++i)
        units.emplace_back(hot::aot_table.scripts[i].name);
    // "*.hot" matches "sub/b.hot". "sub/sk?p.hot" excludes "sub/skip.hot". The prelude is no unit.
    EXPECT_EQ(units, (std::vector<std::string>{"a", "sub/b"}));
}

TEST(AotGlobs, TheTableHoldsThePatternsAndThePreludeNames)
{
    EXPECT_EQ(texts(hot::aot_table.include_patterns, hot::aot_table.include_count),
        std::vector<std::string>{"*.hot"});
    EXPECT_EQ(texts(hot::aot_table.exclude_patterns, hot::aot_table.exclude_count),
        std::vector<std::string>{"sub/sk?p.hot"});
    EXPECT_EQ(texts(hot::aot_table.prelude_names, hot::aot_table.prelude_count),
        std::vector<std::string>{"rules.prelude.hot"});
}
#endif
