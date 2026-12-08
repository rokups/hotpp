// MIGRATION-TEMP: remove after migration (tests of the rule "array_view")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rule "array_view": "T[]" becomes "Span<T>", "const T[]" becomes "ReadOnlySpan<T>".
#include "migrate.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

namespace
{

hotc::MigrateResult run(const std::string& text)
{
    hotc::TranslateOptions o;
    o.script_name = "t.hot";
    o.script_text = text;
    o.generation = 1;
    return hotc::migrate(o);
}

std::string members(const std::string& m)
{
    return "class C {\n" + m + "}\n";
}

void expect_migrates(const std::string& before, const std::string& after)
{
    const hotc::MigrateResult r = run(members(before));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, members(after));
    const hotc::MigrateResult again = run(r.text);
    ASSERT_TRUE(again.ok) << again.diagnostics;
    EXPECT_EQ(again.text, r.text); // the second run gives no edit
}

} // namespace

TEST(MigrateArrayView, ParameterAndResult)
{
    expect_migrates("    public int[] F(int[] s) { return s; }\n", "    public Span<int> F(Span<int> s) { return s; }\n");
}

TEST(MigrateArrayView, ConstViewIsReadOnlySpan)
{
    expect_migrates("    public void F(const int[] s) { }\n", "    public void F(ReadOnlySpan<int> s) { }\n");
    expect_migrates("    public void F(const  int[] s) { }\n", "    public void F(ReadOnlySpan<int> s) { }\n");
}

TEST(MigrateArrayView, ConstPointerElementKeepsTheConst)
{
    expect_migrates("    public void F(readonly int*[] s) { }\n", "    public void F(Span<readonly int*> s) { }\n");
}

TEST(MigrateArrayView, LocalAndOptional)
{
    expect_migrates("    public void F(int[] s) { int[] t = s; int[]? u = t; }\n",
        "    public void F(Span<int> s) { Span<int> t = s; Span<int>? u = t; }\n");
}

TEST(MigrateArrayView, NestedForms)
{
    expect_migrates("    public void F(std.vector<int>[] s, void(int[] a) cb) { }\n",
        "    public void F(Span<std.vector<int>> s, void(Span<int> a) cb) { }\n");
}

TEST(MigrateArrayView, FixedArrayStaysAndNewFormIsIdempotent)
{
    const std::string same = members("    public int[4] a;\n    public void F(Span<int> s, ReadOnlySpan<int> c) { }\n");
    const hotc::MigrateResult r = run(same);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, same);
}
