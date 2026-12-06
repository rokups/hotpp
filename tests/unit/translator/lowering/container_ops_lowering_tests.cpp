// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of front, back, top, pop, pop_back, pop_front and at (hot::front and the
// like), and for the conversion of a native exception in a try block.
#include "lower.h"
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace hotc;
using namespace lowering_test;

TEST(ContainerOpsLowering, EmptyCheckedCallsUseTheHelper)
{
    Fixture f;
    f.param("xs");
    f.cx.local_type["xs"] = "int[]";
    EXPECT_EQ(f.expr("xs.front()"), "hot::front(xs)");
    EXPECT_EQ(f.expr("xs.back()"), "hot::back(xs)");
    EXPECT_EQ(f.expr("xs.top()"), "hot::top(xs)");
    EXPECT_EQ(f.expr("xs.pop()"), "hot::pop(xs)");
    EXPECT_EQ(f.expr("xs.pop_back()"), "hot::pop_back(xs)");
    EXPECT_EQ(f.expr("xs.pop_front()"), "hot::pop_front(xs)");
    EXPECT_EQ(f.expr("xs.at(2)"), "hot::at(xs, 2)");
    EXPECT_EQ(f.expr("xs.back() + 1"), "hot::back(xs) + 1");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ContainerOpsLowering, OtherCallsStayPlain)
{
    Fixture f;
    f.param("xs");
    f.cx.local_type["xs"] = "int[]";
    EXPECT_EQ(f.expr("xs.size()"), "hot::deref(xs).size()");
    EXPECT_EQ(f.expr("xs.push_back(1)"), "hot::deref(xs).push_back(1)");
    EXPECT_EQ(f.expr("xs.back(1)"), "hot::deref(xs).back(1)"); // not the call without arguments
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

// HOT-132: no conversion at a try. The clauses apply in source order, as in C++.
TEST(ContainerOpsLowering, TryHasNoNativeConversion)
{
    for (const char* clause : {"catch (Exception e)", "catch (IndexOutOfRangeException e)", "catch (...)", "catch (std.exception e)"})
    {
        Fixture f;
        const std::string out = f.body(std::string("try { this.n = 1; } ") + clause + " { this.n = 2; }");
        EXPECT_EQ(out.find("rethrow_as_script_error"), std::string::npos) << clause << "\n" << out;
        EXPECT_EQ(out.find("try { try"), std::string::npos) << clause << "\n" << out;
        EXPECT_EQ(f.errors(), std::vector<std::string>{});
    }
}

TEST(ContainerOpsLowering, ValidClauseOrdersHaveNoError)
{
    for (const char* clauses : {"catch (IndexOutOfRangeException e) { this.n = 2; } catch (Exception e) { this.n = 3; }",
             "catch (Exception e) { this.n = 2; } catch (std.out_of_range e) { this.n = 3; }",
             "catch (Exception e) { this.n = 2; } catch (std.exception e) { this.n = 3; }",
             "catch (std.out_of_range e) { this.n = 2; } catch (std.exception e) { this.n = 3; } ",
             "catch (Exception e) { this.n = 2; } catch (...) { this.n = 3; }"})
    {
        Fixture f;
        f.body(std::string("try { this.n = 1; } ") + clauses);
        EXPECT_EQ(f.errors(), std::vector<std::string>{}) << clauses;
    }
}

TEST(ContainerOpsLowering, UnreachableCatchClauseIsAnError)
{
    for (const char* clauses : {"catch (std.exception e) { this.n = 2; } catch (Exception e) { this.n = 3; }",
             "catch (std.exception e) { this.n = 2; } catch (std.out_of_range e) { this.n = 3; }",
             "catch (...) { this.n = 2; } catch (IndexOutOfRangeException e) { this.n = 3; }",
             "catch (...) { this.n = 2; } catch (std.exception e) { this.n = 3; }",
             "catch (Exception e) { this.n = 2; } catch (IndexOutOfRangeException e) { this.n = 3; }",
             "catch (Exception e) { this.n = 2; } catch (KeyNotFoundException e) { this.n = 3; }"})
    {
        Fixture f;
        f.body(std::string("try { this.n = 1; } ") + clauses);
        const auto errs = f.errors();
        ASSERT_FALSE(errs.empty()) << clauses;
        EXPECT_NE(errs[0].find("this catch clause cannot run"), std::string::npos) << clauses << "\n" << errs[0];
    }
}

TEST(ContainerOpsLowering, UnknownTypeAndScriptClassStayPlain)
{
    Fixture f;
    f.param("u");
    f.param("o");
    f.cx.local_type["o"] = "Actor?"; // the suffix "?" is removed before the lookup
    EXPECT_EQ(f.expr("u.back()"), "hot::deref(u).back()"); // the type is not known
    EXPECT_EQ(f.expr("this.items.back()"), "hot::deref(__self->items).back()");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ContainerOpsLowering, OptionalReceiverOfAKnownTypeUsesTheHelper)
{
    Fixture f;
    f.param("xs");
    f.cx.local_type["xs"] = "std.vector<int>?";
    EXPECT_EQ(f.expr("xs.back()"), "hot::back(xs)");
}
