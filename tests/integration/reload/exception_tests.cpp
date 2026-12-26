// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests of the statements throw, try, catch and finally with the backend that HOT_BACKEND selected.
//
// CMake defines the macro HOT_SOURCE_DIR.
#include "hot/backend.h"
#include "hot/config.h"
#include "hot/runtime/errors.h"
#include "support/backend_fixture.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include "Damageable.h"
#include "Guarded.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

using test_support::kDt;
using test_support::Session;
using test_support::source;

// The statements throw, try and catch translate to C++ that compiles and runs.
TEST_P(BackendTests, TryCatchThrowRun)
{
    const hot::ScriptSource src = {"exc.hot", R"(
using "Actor.h";
using <stdexcept>;

class Player : Actor {
    public float total = 0.0;

    public override void Tick(float dt) {
        try {
            throw std.runtime_error("boom");
        } catch (std.exception e) {
            var w = e.what();
            if (w[0] == 'b') {
                this.total = this.total + 1.0;
            }
        }
        try {
            try {
                throw 3;
            } catch (...) {
                throw;
            }
        } catch (double v) {
            this.total = 100.0;
        } catch (int v) {
            this.total = this.total + v;
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    ASSERT_NE(s.field("total"), nullptr);
    EXPECT_EQ(*s.field("total"), 4.0f);
}

// A finally block runs on the normal path and on the throw path. An exception from
// a finally body is dropped. Nested finally blocks run from the inside out.
TEST_P(BackendTests, TryFinallyRun)
{
    const hot::ScriptSource src = {"fin.hot", R"(
using "Actor.h";

class Player : Actor {
    public float total = 0.0;

    public override void Tick(float dt) {
        try {
            this.total = this.total + 1.0;
        } finally {
            this.total = this.total + 10.0;
        }
        try {
            try {
                throw 5;
            } finally {
                this.total = this.total + 100.0;
            }
        } catch (int v) {
            this.total = this.total + v;
        }
        try {
            this.total = this.total + 1000.0;
        } catch (...) {
            this.total = -1.0;
        } finally {
            throw 1;
        }
        try {
            try {
                this.total = this.total + 0.0;
            } finally {
                this.total = this.total + 2.0;
            }
        } finally {
            this.total = this.total * 2.0;
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    ASSERT_NE(s.field("total"), nullptr);
    // (1 + 10 + 100 + 5 + 1000 + 2) * 2
    EXPECT_EQ(*s.field("total"), 2236.0f);
}

// Restores the default handler at the end of the scope, also when an assertion fails.
struct HandlerGuard
{
    ~HandlerGuard() { hot::set_script_error_handler({}); }
};

// The class of the recursion tests. Tick calls the body that the test gives.
const char* const kRecursionHead = R"(
using "Actor.h";

class Player : Actor {
    public int result = 0;
    public float caught = 0.0;
    public float after = 0.0;

    public int Down(int n) {
        if (n == 0) { return 0; }
        return this.Down(n - 1) + 1;
    }

    public int Forever(int n) {
        return this.Forever(n + 1) + 1;
    }

    public virtual int VForever(int n) {
        return this.VForever(n + 1) + 1;
    }

    public int Probe(int n) {
        this.result = n;
        return this.Probe(n + 1) + 1;
    }

    public override void Tick(float dt) {
)";
const char* const kRecursionTail = R"(
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)";

hot::ScriptSource recursion_source(const char* name, const std::string& body)
{
    return {name, std::string(kRecursionHead) + body + kRecursionTail};
}

// A recursion under the limit works, and the depth is 0 after it.
TEST_P(BackendTests, RecursionUnderTheLimitWorks)
{
    // The depth is under the limit. The limit is 1000 on Windows, so the depth is the smaller value.
    const int depth = static_cast<int>(std::min<uint32_t>(1000, hot::max_call_depth() - 10));
    const hot::ScriptSource src =
        recursion_source("rec_ok.hot", "this.result = this.Down(" + std::to_string(depth) + ");");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), depth);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// An infinite recursion throws ScriptError "stack overflow". The script catches it, and the
// depth is 0 after it.
TEST_P(BackendTests, InfiniteRecursionIsCaughtInScript)
{
    const hot::ScriptSource src = recursion_source("rec_catch.hot", R"(
        try {
            this.result = this.Forever(0);
            this.after = 1.0;
        } catch (Exception e) {
            this.caught = 1.0;
        }
        this.result = this.Down(10);
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    int reports = 0;
    hot::set_script_error_handler([&reports](const hot::ScriptErrorReport&) { ++reports; });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), 10);
    EXPECT_EQ(reports, 0);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// "Exception" catches a plain std exception from a C++ call, and "Message" is what().
// OutOfMemoryException is std::bad_alloc. StackOverflowException is the depth check.
TEST_P(BackendTests, ExceptionNamesCatchPlainStdExceptions)
{
    const hot::ScriptSource src = recursion_source("exc_names.hot", R"(
        try {
            std.stoi("abc");
        } catch (Exception e) {
            if (e.Message.size() > 0) { this.after = 1.0; }
        }
        try {
            throw std.bad_alloc();
        } catch (OutOfMemoryException e) {
            if (e.Message.size() > 0) { this.result = 7; }
        }
        try {
            this.Forever(0);
        } catch (StackOverflowException e) {
            this.caught = 1.0;
        }
)");
    hot::LoadResult r = backend->load({src.name, "using <string>;\nusing <new>;\n" + src.text}, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), 7);
}

// HOT-138: a recursion only through a lambda throws "stack overflow", and the script catches it.
TEST_P(BackendTests, InfiniteRecursionThroughALambdaIsCaught)
{
    const hot::ScriptSource src = {"rec_lambda.hot", R"(
using "Actor.h";

class Player : Actor {
    public int result = 0;
    public float caught = 0.0;
    public std.function<int(int)> fn;

    public override void Tick(float dt) {
        this.fn = (int n) => this.fn(n + 1) + 1;
        try {
            this.result = this.fn(0);
        } catch (Exception e) {
            this.caught = 1.0;
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    s.world.Tick(kDt); // the host continues
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// An infinite recursion of a virtual function that nobody catches goes to the error handler. The
// host stays alive, and the next tick works.
TEST_P(BackendTests, InfiniteVirtualRecursionIsReported)
{
    const hot::ScriptSource src = recursion_source("rec_report.hot", R"(
        this.after = this.after + 1.0;
        this.result = this.VForever(0);
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    s.world.Tick(kDt);
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_EQ(messages[0], "hot::ScriptError: stack overflow");
    EXPECT_EQ(*s.field("after"), 2.0f);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// Restores the call depth limit at the end of the scope, also when an assertion fails.
struct LimitGuard
{
    uint32_t old = hot::max_call_depth();
    ~LimitGuard() { hot::set_max_call_depth(old); }
};

// The setter keeps the limit in the range that the 16 bit frame field holds.
TEST(CallDepthLimit, SetterClampsTheLimit)
{
    LimitGuard guard;
    hot::set_max_call_depth(50);
    EXPECT_EQ(hot::max_call_depth(), 50u);
    hot::set_max_call_depth(65519);
    EXPECT_EQ(hot::max_call_depth(), 65519u);
    hot::set_max_call_depth(65520);
    EXPECT_EQ(hot::max_call_depth(), 65519u);
    hot::set_max_call_depth(0xFFFFFFFFu);
    EXPECT_EQ(hot::max_call_depth(), 65519u);
}

// The limit is exact: with the limit 50, the frames are Tick and 49 calls of Probe. The call that
// would be the 51st frame throws.
TEST_P(BackendTests, RecursionLimitIsExactAndCanChange)
{
    const hot::ScriptSource src = recursion_source("rec_exact.hot", R"(
        try {
            this.Probe(0);
        } catch (Exception e) {
            this.caught = 1.0;
        }
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    LimitGuard guard;
    hot::set_max_call_depth(50);
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), 48);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
    hot::set_max_call_depth(100);
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), 98);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// A free function and a static method count their frames too.
TEST_P(BackendTests, FreeFunctionAndStaticMethodRecursionThrow)
{
    const hot::ScriptSource src = {"rec_free.hot", R"(
using "Actor.h";

int FreeForever(int n) {
    return FreeForever(n + 1) + 1;
}

class Player : Actor {
    public float caught = 0.0;
    public float caught2 = 0.0;
    public float after = 0.0;

    public static int StaticForever(int n) {
        return Player.StaticForever(n + 1) + 1;
    }

    public override void Tick(float dt) {
        try {
            var a = FreeForever(0);
        } catch (Exception e) {
            this.caught = 1.0;
        }
        try {
            var b = Player.StaticForever(0);
        } catch (Exception e) {
            this.caught2 = 1.0;
        }
        this.after = 1.0;
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("caught2"), 1.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// A destructor that runs while the "stack overflow" unwinds the stack calls a script function at the
// limit. That call must not throw: the runtime would log "the destructor of Sentinel threw" on stderr
// and skip the rest of the destructor.
TEST_P(BackendTests, DestructorDuringTheUnwindOfAStackOverflow)
{
    const hot::ScriptSource src = {"rec_dtor.hot", R"(
using "Actor.h";

class Sentinel {
    public int Touch() { return 1; }
    public ~Sentinel() { var x = this.Touch(); }
}

class Player : Actor {
    public float caught = 0.0;
    public float after = 0.0;

    public int Deep(int n) {
        Sentinel s = new Sentinel();
        return this.Deep(n + 1) + 1;
    }

    public override void Tick(float dt) {
        try {
            var a = this.Deep(0);
        } catch (Exception e) {
            this.caught = 1.0;
        }
        this.after = 1.0;
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    LimitGuard guard;
    hot::set_max_call_depth(200);
    HandlerGuard handler;
    int reports = 0;
    hot::set_script_error_handler([&reports](const hot::ScriptErrorReport&) { ++reports; });
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string err = testing::internal::GetCapturedStderr();
    EXPECT_EQ(err.find("threw"), std::string::npos) << err;
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_EQ(reports, 0);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

// The integer divide and modulo are checked. The checks do not depend on HOT_RUNTIME_CHECKS.
const char* const kArithSource = R"(
using "Actor.h";
using "Damageable.h";

class Boss : Actor, IDamageable {
    public int zero = 0;
    public int three = 3;
    public int imin = -2147483647 - 1;
    public long lmin = -9223372036854775807 - 1;
    public int[2] arr = [7, 9];
    public int next_calls = 0;
    public float caught = 0.0;
    public float after = 0.0;
    public float r_div = 0.0;
    public float r_mod = 0.0;
    public float r_ldiv = 0.0;
    public float r_lmod = 0.0;
    public float r_short = 0.0;
    public float r_udiv = 0.0;
    public float r_assign = 0.0;
    public float r_amod = 0.0;
    public float r_elem = 0.0;
    public float r_inf = 0.0;
    public float r_lit = 0.0;
    public float r_prop = 0.0;
    public float r_ass_min = 0.0;
    public float r_unsigned = 0.0;
    public float n_div0 = 0.0;
    public float n_mod0 = 0.0;
    public float n_assign0 = 0.0;
    public float n_amod0 = 0.0;
    public float n_ldiv0 = 0.0;
    public float n_udiv0 = 0.0;
    public float n_byte0 = 0.0;
    public float n_lit0 = 0.0;
    public float n_elem0 = 0.0;
    public float n_prop0 = 0.0;
    public float msg_ok = 0.0;
    public int P { get; set; } = 8;

    public int Div(int a, int b) { return a / b; }
    public int Mod(int a, int b) { return a % b; }
    public long LDiv(long a, long b) { return a / b; }
    public long LMod(long a, long b) { return a % b; }
    public uint UDiv(uint a, uint b) { return a / b; }
    public int ShortDiv(short a, short b) { return a / b; }
    public int ByteDiv(sbyte a, sbyte b) { return a / b; }
    public int Assign(int a, int b) { a /= b; return a; }
    public int AssignMod(int a, int b) { a %= b; return a; }
    public int LitDiv(int a) { return a / 2; }
    public int LitZero(int a) { return a / 0; }
    public float FDiv(float a, float b) { return a / b; }
    public int Next() { this.next_calls = this.next_calls + 1; return 1; }

    public override int Absorb(int amount) { return 100 / amount; }

    public override void Tick(float dt) {
        this.r_div = this.Div(this.imin, -1);
        this.r_mod = this.Mod(this.imin, -1);
        this.r_ldiv = this.LDiv(this.lmin, -1);
        this.r_lmod = this.LMod(this.lmin, -1);
        this.r_short = this.ShortDiv(-32768, -1);
        this.r_udiv = this.UDiv(7, 2);
        this.r_assign = this.Assign(9, 2);
        this.r_amod = this.AssignMod(9, 4);
        this.r_ass_min = this.Assign(this.imin, -1);
        this.r_lit = this.LitDiv(9);
        this.r_inf = this.FDiv(1.0, this.zero);
        this.arr[this.Next()] /= this.three;
        this.r_elem = this.arr[1];
        this.P /= this.three;
        this.r_prop = this.P;
        try { var x = this.Div(1, this.zero); } catch (DivideByZeroException e) {
            this.n_div0 = 1.0;
            if (e.what()[0] == 'i') { this.msg_ok = 1.0; }
        }
        try { var x = this.Mod(1, this.zero); } catch (DivideByZeroException e) { this.n_mod0 = 1.0; }
        try { var x = this.Assign(1, this.zero); } catch (Exception e) { this.n_assign0 = 1.0; }
        try { var x = this.AssignMod(1, this.zero); } catch (Exception e) { this.n_amod0 = 1.0; }
        try { var x = this.LDiv(1, 0); } catch (DivideByZeroException e) { this.n_ldiv0 = 1.0; }
        try { var x = this.UDiv(1, 0); } catch (DivideByZeroException e) { this.n_udiv0 = 1.0; }
        try { var x = this.ByteDiv(1, 0); } catch (DivideByZeroException e) { this.n_byte0 = 1.0; }
        try { var x = this.LitZero(1); } catch (DivideByZeroException e) { this.n_lit0 = 1.0; }
        try { this.arr[0] %= this.zero; } catch (DivideByZeroException e) { this.n_elem0 = 1.0; }
        try { this.P /= this.zero; } catch (DivideByZeroException e) { this.n_prop0 = 1.0; }
        try { var x = HitThrough(*this, 0); } catch (Exception e) { this.caught = 1.0; }
        this.after = 1.0;
    }
}
)";

TEST_P(BackendTests, IntegerDivideAndModuloAreChecked)
{
    const hot::ScriptSource src = {"arith.hot", kArithSource};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    int reports = 0;
    hot::set_script_error_handler([&reports](const hot::ScriptErrorReport&) { ++reports; });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("r_div"), -2147483648.0f); // INT_MIN / -1 wraps
    EXPECT_EQ(*s.field("r_mod"), 0.0f);
    EXPECT_EQ(*s.field("r_ldiv"), -9223372036854775808.0f);
    EXPECT_EQ(*s.field("r_lmod"), 0.0f);
    EXPECT_EQ(*s.field("r_short"), 32768.0f); // short promotes to int
    EXPECT_EQ(*s.field("r_udiv"), 3.0f);
    EXPECT_EQ(*s.field("r_assign"), 4.0f);
    EXPECT_EQ(*s.field("r_amod"), 1.0f);
    EXPECT_EQ(*s.field("r_ass_min"), -2147483648.0f);
    EXPECT_EQ(*s.field("r_lit"), 4.0f);
    EXPECT_TRUE(std::isinf(*s.field("r_inf"))); // a float divide by zero does not throw
    EXPECT_EQ(*s.field("r_elem"), 3.0f);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "next_calls"), 1); // the target is evaluated one time
    EXPECT_EQ(*s.field("r_prop"), 2.0f);
    for (const char* name : {"n_div0", "n_mod0", "n_assign0", "n_amod0", "n_ldiv0", "n_udiv0", "n_byte0", "n_lit0",
             "n_elem0", "n_prop0", "msg_ok", "caught", "after"})
        EXPECT_EQ(*s.field(name), 1.0f) << name;
    EXPECT_EQ(reports, 0);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
    // A call from the host reports the error as a ScriptError and gives a default value.
    std::vector<std::string> types;
    hot::set_script_error_handler([&types](const hot::ScriptErrorReport& e) { types.push_back(e.type); });
    auto* dmg = dynamic_cast<IDamageable*>(s.actor);
    ASSERT_NE(dmg, nullptr);
    EXPECT_EQ(dmg->Absorb(5), 20);
    EXPECT_TRUE(types.empty());
    EXPECT_EQ(dmg->Absorb(0), 0);
    ASSERT_EQ(types.size(), 1u);
    EXPECT_EQ(types[0], "hot::ArithmeticError");
}

// The shifts, the signed overflow and the cast from a float to an integer. The checks and the wrap
// do not depend on HOT_RUNTIME_CHECKS. The values come from fields and parameters, so the C++
// compiler cannot fold them.
const char* const kShiftSource = R"(
using "Actor.h";
using "Util.h";

class Boss : Actor {
    public int imax = 2147483647;
    public int imin = -2147483647 - 1;
    public float fz = 0.0;
    public float caught = 0.0;
    public float after = 0.0;
    public float ok = 0.0;
    public float bad = 0.0;
    public int P { get; set; } = 1;

    public int Shl(int a, int n) { return a << n; }
    public int Shr(int a, int n) { return a >> n; }
    public uint UShl(uint a, int n) { return a << n; }
    public uint UShr(uint a, int n) { return a >> n; }
    public long LShl(long a, int n) { return a << n; }
    public long LShr(long a, long n) { return a >> n; }
    public int ByteShl(byte a, int n) { return a << n; }
    public int SByteShl(sbyte a, int n) { return a << n; }
    public int ShortShr(short a, int n) { return a >> n; }
    public int ShlAssign(int a, int n) { a <<= n; return a; }
    public int ShrAssign(int a, int n) { a >>= n; return a; }
    public byte ByteAssign(byte a, int n) { a <<= n; return a; }
    public int LitShl(int a) { return a << 3; }
    public int LitBad(int a) { return a << 32; }
    public int LitNeg(int a) { return a >> -1; }
    public int Add(int a, int b) { return a + b; }
    public int Sub(int a, int b) { return a - b; }
    public int Mul(int a, int b) { return a * b; }
    public int Neg(int a) { return -a; }
    public int Inc(int a) { a++; return a; }
    public int PlusOneIsGreater(int a) { if (a + 1 > a) { return 1; } return 0; }
    public int AbsIsNegative(int a) { if (a < 0) { a = -a; } if (a < 0) { return 1; } return 0; }
    public int F2I(float f) { return (int)f; }
    public int D2I(double d) { return (int)d; }
    public int Fn2I(double d) { return int(d); }
    public int Sc2I(double d) { return (int)(d); }
    public long D2L(double d) { return (long)d; }
    public uint D2U(double d) { return (uint)d; }
    // A local goes to a native "int*" out-parameter as a real address: Bump writes through it.
    public int BumpLocal() { int n = 5; Bump(n, 2); Bump(n, 3); return n; }
    // A local "char*" goes to a native "char**" out-parameter. Consumed counts the parsed characters.
    public int OutPointer() { char* end = null; float v = ParseFloat("12.5xyz", end); return Consumed("12.5xyz", end) * 100 + (int)v; }
    public byte D2B(double d) { return (byte)d; }
    public sbyte D2SB(double d) { return (sbyte)d; }

    public void Check(bool cond) { if (cond) { this.ok = this.ok + 1.0; } else { this.bad = this.bad + 1.0; } }

    public override void Tick(float dt) {
        this.Check(this.Shl(1, 31) == this.imin);
        this.Check(this.Shl(1, 0) == 1);
        this.Check(this.Shl(3, 4) == 48);
        this.Check(this.Shl(-1, 4) == -16);
        this.Check(this.Shl(this.imax, 1) == -2);
        this.Check(this.Shr(this.imin, 31) == -1);
        this.Check(this.Shr(-8, 1) == -4);
        this.Check(this.Shr(48, 4) == 3);
        this.Check(this.UShl(1, 31) == 2147483648);
        this.Check(this.UShr(2147483648, 31) == 1);
        this.Check(this.LShl(1, 63) == -9223372036854775807 - 1);
        this.Check(this.LShl(1, 40) == 1099511627776);
        this.Check(this.LShr(-1, 63) == -1);
        this.Check(this.ByteShl(255, 24) == -16777216);
        this.Check(this.ByteShl(1, 8) == 256);
        this.Check(this.SByteShl(-1, 7) == -128);
        this.Check(this.ShortShr(-32768, 15) == -1);
        this.Check(this.ShlAssign(3, 2) == 12);
        this.Check(this.ShrAssign(-16, 2) == -4);
        this.Check(this.ByteAssign(129, 1) == 2);
        this.Check(this.LitShl(5) == 40);
        this.P <<= 4;
        this.Check(this.P == 16);
        this.P >>= 2;
        this.Check(this.P == 4);
        // A shift count wraps to the width of the promoted left operand.
        this.Check(this.Shl(1, 32) == 1);
        this.Check(this.Shl(1, -1) == this.imin);
        this.Check(this.Shr(1, 32) == 1);
        this.Check(this.Shr(1, -1) == 0);
        this.Check(this.UShl(1, 33) == 2);
        this.Check(this.LShl(1, 64) == 1);
        this.Check(this.LShr(1, -1) == 0);
        this.Check(this.ByteShl(1, 32) == 1);
        this.Check(this.ShlAssign(1, 32) == 1);
        this.Check(this.ShrAssign(1, -1) == 0);
        this.Check(this.ByteAssign(1, 32) == 1);
        this.Check(this.LitBad(1) == 1);
        this.Check(this.LitNeg(1) == 0);
        this.P <<= 32;
        this.Check(this.P == 4);
        this.Check(this.P == 4);
        // The signed overflow wraps.
        this.Check(this.Add(this.imax, 1) == this.imin);
        this.Check(this.Sub(this.imin, 1) == this.imax);
        this.Check(this.Mul(this.imax, 2) == -2);
        this.Check(this.Neg(this.imin) == this.imin);
        this.Check(this.Inc(this.imax) == this.imin);
        this.Check(this.PlusOneIsGreater(this.imax) == 0);
        this.Check(this.PlusOneIsGreater(5) == 1);
        this.Check(this.AbsIsNegative(this.imin) == 1);
        this.Check(this.AbsIsNegative(-5) == 0);
        // A float cast cuts the fraction, saturates, and gives 0 for NaN.
        this.Check(this.F2I(3.9) == 3);
        this.Check(this.F2I(-3.9) == -3);
        this.Check(this.D2I(3.9) == 3);
        this.Check(this.D2I(-3.9) == -3);
        this.Check(this.D2I(1e20) == this.imax);
        this.Check(this.D2I(-1e20) == this.imin);
        this.Check(this.F2I(1e20) == this.imax);
        this.Check(this.F2I(-1e20) == this.imin);
        this.Check(this.F2I(this.fz / this.fz) == 0);
        this.Check(this.F2I(1.0 / this.fz) == this.imax);
        this.Check(this.F2I(-1.0 / this.fz) == this.imin);
        this.Check(this.Fn2I(1e20) == this.imax);
        this.Check(this.Fn2I(3.9) == 3);
        this.Check(this.Sc2I(-1e20) == this.imin);
        this.Check(this.Sc2I(-3.9) == -3);
        this.Check(this.D2L(1e30) == 9223372036854775807);
        this.Check(this.D2L(-1e30) == -9223372036854775807 - 1);
        this.Check(this.D2L(this.fz / this.fz) == 0);
        this.Check(this.BumpLocal() == 10);
        this.Check(this.OutPointer() == 412);
        this.Check(this.D2U(1e20) == 4294967295);
        this.Check(this.D2U(-5.0) == 0);
        this.Check(this.D2B(300.0) == 255);
        this.Check(this.D2B(-1.0) == 0);
        this.Check(this.D2SB(-300.0) == -128);
        this.Check(this.D2SB(300.0) == 127);
        this.after = 1.0;
    }
}
)";

// Loads the script with the backend, runs one tick and reads the counters of the script checks.
void run_shift_script(hot::Backend& be)
{
    const hot::ScriptSource src = {"shift.hot", kShiftSource};
    hot::LoadResult r = be.load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    int reports = 0;
    hot::set_script_error_handler([&reports](const hot::ScriptErrorReport&) { ++reports; });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("bad"), 0.0f);
    EXPECT_EQ(*s.field("ok"), 73.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_EQ(reports, 0);
    EXPECT_EQ(hot::detail::call_depth(), 0u);
}

TEST_P(BackendTests, ShiftsOverflowAndFloatCastsAreDefined)
{
    run_shift_script(*backend);
}

// The "checked" block: "+", "-", "*" and unary "-" in it throw OverflowException. Outside the block the
// overflow wraps.
const char* const kCheckedSource = R"(
using "Actor.h";

class Boss : Actor {
    public int imax = 2147483647;
    public int imin = -2147483647 - 1;
    public float ok = 0.0;
    public float bad = 0.0;
    public float after = 0.0;

    public int AddChecked(int a, int b) { checked { return a + b; } }
    public int SubChecked(int a, int b) { checked { return a - b; } }
    public int MulChecked(int a, int b) { checked { return a * b; } }
    public int NegChecked(int a) { checked { return -a; } }
    public int AddAssign(int a, int b) { checked { a += b; } return a; }
    public long MixedChecked(int a, long b) { checked { return a + b; } }
    public int AddWrap(int a, int b) { return a + b; }

    public void Check(bool cond) { if (cond) { this.ok = this.ok + 1.0; } else { this.bad = this.bad + 1.0; } }

    public override void Tick(float dt) {
        this.Check(this.AddChecked(1, 2) == 3);
        this.Check(this.SubChecked(5, 7) == -2);
        this.Check(this.MulChecked(-3, 4) == -12);
        this.Check(this.NegChecked(5) == -5);
        this.Check(this.AddAssign(40, 2) == 42);
        this.Check(this.MixedChecked(this.imax, 1) == 2147483648);
        this.Check(this.AddWrap(this.imax, 1) == this.imin);
        try { var x = this.AddChecked(this.imax, 1); this.Check(false); } catch (OverflowException e) { this.Check(true); }
        try { var x = this.SubChecked(this.imin, 1); this.Check(false); } catch (OverflowException e) { this.Check(true); }
        try { var x = this.MulChecked(this.imax, 2); this.Check(false); } catch (OverflowException e) { this.Check(true); }
        try { var x = this.NegChecked(this.imin); this.Check(false); } catch (OverflowException e) { this.Check(true); }
        try { var x = this.AddAssign(this.imax, 1); this.Check(false); } catch (OverflowException e) { this.Check(true); }
        this.after = 1.0;
    }
}
)";

TEST_P(BackendTests, CheckedBlockThrowsOverflowException)
{
    const hot::ScriptSource src = {"checked.hot", kCheckedSource};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    int reports = 0;
    hot::set_script_error_handler([&reports](const hot::ScriptErrorReport&) { ++reports; });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("bad"), 0.0f);
    EXPECT_EQ(*s.field("ok"), 12.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_EQ(reports, 0);
}

// The same script with the optimizer. The compiler exploits a signed overflow unless the
// script compile has -fwrapv.
TEST_P(BackendTests, SignedOverflowWrapsWithTheOptimizer)
{
    hot::DefaultBackendOptions o;
    o.extra_flags = {"-O2"};
    std::unique_ptr<hot::Backend> optimized = hot::make_default_backend(o);
    run_shift_script(*optimized);
}

// front, back, pop and at on an empty container throw. A native std exception is not a ScriptError:
// catch (Exception e) does not take it, catch (std.exception e) and catch (...) do. The checks do
// not depend on HOT_RUNTIME_CHECKS.
const char* const kContainerSource = R"(
using "Actor.h";
using "Damageable.h";
using <vector>;
using <deque>;
using <list>;
using <queue>;
using <stack>;
using <map>;
using <string>;
using <optional>;
using <stdexcept>;

class Boss : Actor, IDamageable {
    public std.vector<int> v = [];
    public std.deque<int> d = [];
    public std.list<int> l = [];
    public std.queue<int> q;
    public std.stack<int> st;
    public std.priority_queue<int> pq;
    public std.map<std.string, int> m = ["a": 1];
    public float n_front = 0.0;
    public float n_back = 0.0;
    public float n_pop_back = 0.0;
    public float n_pop_front = 0.0;
    public float n_dq_front = 0.0;
    public float n_list_back = 0.0;
    public float n_queue_pop = 0.0;
    public float n_stack_top = 0.0;
    public float n_stack_pop = 0.0;
    public float n_pq_top = 0.0;
    public float n_at = 0.0;
    public float n_native = 0.0;
    public float n_native_type = 0.0;
    public float n_native_sub = 0.0;
    public float n_finally = 0.0;
    public float n_order = 0.0;
    public float n_std = 0.0;
    public float r_ok = 0.0;
    public float r_at = 0.0;
    public float after = 0.0;

    public override int Absorb(int amount) { return this.v.back(); }

    public override void Tick(float dt) {
        try { var x = this.v.front(); } catch (IndexOutOfRangeException e) { this.n_front = 1.0; }
        try { var x = this.v.back(); } catch (Exception e) { this.n_back = 1.0; }
        try { this.v.pop_back(); } catch (IndexOutOfRangeException e) { this.n_pop_back = 1.0; }
        try { this.d.pop_front(); } catch (IndexOutOfRangeException e) { this.n_pop_front = 1.0; }
        try { var x = this.d.front(); } catch (IndexOutOfRangeException e) { this.n_dq_front = 1.0; }
        try { var x = this.l.back(); } catch (IndexOutOfRangeException e) { this.n_list_back = 1.0; }
        try { this.q.pop(); } catch (IndexOutOfRangeException e) { this.n_queue_pop = 1.0; }
        try { var x = this.st.top(); } catch (IndexOutOfRangeException e) { this.n_stack_top = 1.0; }
        try { this.st.pop(); } catch (IndexOutOfRangeException e) { this.n_stack_pop = 1.0; }
        try { var x = this.pq.top(); } catch (IndexOutOfRangeException e) { this.n_pq_top = 1.0; }
        this.v.push_back(4);
        this.v.push_back(5);
        this.r_ok = this.v.front() * 10 + this.v.back();
        this.v.pop_back();
        this.r_at = this.m.at("a");
        try { var x = this.m.at("zz"); } catch (KeyNotFoundException e) {
            this.n_at = 1.0;
        }
        // Exception is std::exception (design 08): it takes a native exception too. The clause of the
        // native type comes first and takes this one.
        try { throw std.out_of_range("native"); }
        catch (std.out_of_range e) { this.n_native_type = 1.0; }
        catch (Exception e) { this.n_native = 5.0; }
        try { throw std.out_of_range("native"); } catch (...) { this.n_native_sub = 1.0; }
        try {
            try { throw std.bad_optional_access(); } finally { this.n_finally = 1.0; }
        } catch (std.exception e) { this.n_native = this.n_native + 1.0; }
        // std.exception takes a script error too.
        try { var x = this.d.front(); } catch (std.exception e) { this.n_native = this.n_native + 1.0; }
        try { throw std.out_of_range("order"); }
        catch (std.out_of_range e) { this.n_order = 1.0; }
        catch (std.exception e) { this.n_order = 5.0; }
        try { throw std.out_of_range("order"); }
        catch (std.exception e) { if (e.what()[0] == 'o') { this.n_std = 1.0; } }
        this.after = 1.0;
    }
}
)";

TEST_P(BackendTests, EmptyContainerOperationsAndNativeExceptionsAreCatchable)
{
    const hot::ScriptSource src = {"container_ops.hot", kContainerSource};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    std::vector<std::string> types, messages;
    hot::set_script_error_handler(
        [&](const hot::ScriptErrorReport& e)
        {
            types.push_back(e.type);
            messages.push_back(e.message);
        });
    s.world.Tick(kDt);
    for (const char* name : {"n_front", "n_back", "n_pop_back", "n_pop_front", "n_dq_front", "n_list_back",
             "n_queue_pop", "n_stack_top", "n_stack_pop", "n_pq_top", "n_at", "n_native_type", "n_native_sub",
             "n_finally", "n_order", "n_std", "after"})
        EXPECT_EQ(*s.field(name), 1.0f) << name;
    EXPECT_EQ(*s.field("n_native"), 2.0f); // two std.exception catches
    EXPECT_EQ(*s.field("r_ok"), 45.0f);
    EXPECT_EQ(*s.field("r_at"), 1.0f);
    EXPECT_TRUE(types.empty());
    EXPECT_EQ(hot::detail::call_depth(), 0u);
    // A call from the host reports the error and gives a default value.
    auto* dmg = dynamic_cast<IDamageable*>(s.actor);
    ASSERT_NE(dmg, nullptr);
    EXPECT_EQ(dmg->Absorb(0), 4); // v has one element left
    EXPECT_TRUE(types.empty());
}

// HOT-131: a missing key throws KeyNotFound for an integer key and a string key. A vector index stays IndexOutOfRange.
TEST_P(BackendTests, MissingMapKeyThrowsKeyNotFoundForEachKeyType)
{
    const hot::ScriptSource src = {"key_not_found.hot", R"(
using "Actor.h";
using <map>;
using <string>;
using <vector>;

class Boss : Actor {
    public std.map<int, int> mi = [];
    public std.map<std.string, int> ms = [];
    public std.vector<int> v = [];
    public float k_int = 0.0;
    public float k_str = 0.0;
    public float idx = 0.0;
    public override void Tick(float dt) {
        try { var a = this.mi.at(5); } catch (KeyNotFoundException e) { this.k_int = 1.0; }
        try { var b = this.ms.at("x"); } catch (KeyNotFoundException e) { this.k_str = 1.0; }
        try { var c = this.v.at(2); } catch (IndexOutOfRangeException e) { this.idx = 1.0; }
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("k_int"), 1.0f);
    EXPECT_EQ(*s.field("k_str"), 1.0f);
    EXPECT_EQ(*s.field("idx"), 1.0f);
}

// HOT-134: only "m[k] = v" inserts. Each other use of m[k] reads and throws KeyNotFound for a missing key.
TEST_P(BackendTests, MapIndexReadThrowsAndOnlyAssignmentInserts)
{
    const hot::ScriptSource src = {"map_index.hot", R"(
using "Actor.h";
using <map>;

class Box { public int n = 0; }

class Boss : Actor {
    public std.map<int, int> m = [];
    public std.map<int, Box> boxes = [];
    public float t_read = 0.0;
    public float t_inc = 0.0;
    public float t_add = 0.0;
    public float t_field = 0.0;
    public float t_ref = 0.0;
    public float inserted = 0.0;
    public float size_after = 0.0;
    public override void Tick(float dt) {
        try { var x = this.m[1]; } catch (KeyNotFoundException e) { this.t_read = 1.0; }
        try { this.m[2]++; } catch (KeyNotFoundException e) { this.t_inc = 1.0; }
        try { this.m[3] += 4; } catch (KeyNotFoundException e) { this.t_add = 1.0; }
        try { this.boxes[4].n = 5; } catch (KeyNotFoundException e) { this.t_field = 1.0; }
        try { ref var r = this.m[5]; r = 1; } catch (KeyNotFoundException e) { this.t_ref = 1.0; }
        this.size_after = (float)this.m.size();
        this.m[6] = 9;
        this.inserted = (float)this.m[6];
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.world.Tick(kDt);
    for (const char* f : {"t_read", "t_inc", "t_add", "t_field", "t_ref"})
        EXPECT_EQ(*s.field(f), 1.0f) << f;
    EXPECT_EQ(*s.field("size_after"), 0.0f); // no read inserted a key
    EXPECT_EQ(*s.field("inserted"), 9.0f);
}

TEST_P(BackendTests, NativeExceptionOutsideTryIsReportedWithItsType)
{
    const hot::ScriptSource src = {"native_report.hot", R"(
using "Actor.h";
using "Damageable.h";
using <map>;
using <string>;

class Boss : Actor, IDamageable {
    public std.map<std.string, int> m = [];
    public override int Absorb(int amount) { return this.m.at("none"); }
    public override void Tick(float dt) { }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    std::vector<std::string> types, messages;
    hot::set_script_error_handler(
        [&](const hot::ScriptErrorReport& e)
        {
            types.push_back(e.type);
            messages.push_back(e.message);
        });
    auto* dmg = dynamic_cast<IDamageable*>(s.actor);
    ASSERT_NE(dmg, nullptr);
    EXPECT_EQ(dmg->Absorb(1), 0);
    ASSERT_EQ(types.size(), 1u);
    EXPECT_EQ(types[0], "hot::KeyNotFound"); // the helper maps out_of_range of a map
    EXPECT_NE(messages[0].find("key not found: \"none\""), std::string::npos) << messages[0];
}

// A null handle passed to a native "const T&" parameter throws NullReference. A null handle passed
// to a native "T*" parameter gives nullptr. The checks do not depend on HOT_RUNTIME_CHECKS.
TEST_P(BackendTests, NullHandleToNativeReferenceParameterIsCatchable)
{
    const hot::ScriptSource src = {"null_native_ref.hot", R"(
using "Actor.h";
using "Equip.h";

[native, handle("std::shared_ptr<{T}>")] class Charm;

class Boss : Actor {
    public Charm last;
    public float n_ref = 0.0;
    public float n_ptr = 0.0;
    public float after = 0.0;

    public override void Tick(float dt) {
        Charm local = this.last;
        try { var x = Shine(*local); } catch (NullReferenceException e) { this.n_ref = 1.0; }
        try { var x = Shine(*this.last); } catch (NullReferenceException e) { this.n_ref = this.n_ref + 1.0; }
        this.n_ptr = Polish((Charm*)local);
        this.after = 1.0;
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    std::vector<std::string> types;
    hot::set_script_error_handler([&](const hot::ScriptErrorReport& e) { types.push_back(e.type); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("n_ref"), 2.0f);
    EXPECT_EQ(*s.field("n_ptr"), -1.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_TRUE(types.empty());
}

// A plain handle can be null. A call that gives a null handle is stored as null at the initializer
// and at the assignment. The use of the null handle throws NullReference. The test does not depend on
// HOT_RUNTIME_CHECKS.
TEST_P(BackendTests, NullCallResultInAPlainHandleStaysNull)
{
    const hot::ScriptSource src = {"null_call_result.hot", R"(
using "Actor.h";
using "Equip.h";

[native, handle("std::shared_ptr<{T}>")] class Charm;

class Boss : Actor, Vault {
    public float n = 0.0;

    public override void Tick(float dt) {
        Charm a = this.Held();
        if (a == null) { this.n = 1.0; }
        Charm b;
        b = this.Held();
        if (b == null) { this.n = this.n + 1.0; }
        try { var x = Shine(*a); } catch (NullReferenceException e) { this.n = this.n + 10.0; }
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("n"), 12.0f);
}

// A callee sets a narrowed field to null. The next access of the field still throws NullReference.
TEST_P(BackendTests, NarrowedFieldStillChecksAtRunTime)
{
    const hot::ScriptSource src = {"chk_field_narrow.hot", R"(
using "Actor.h";

class Box {
    public int n = 3;
}

class Player : Actor {
    public Box box = new Box();
    public float caught = 0.0;
    public float after = 0.0;

    public void Clear() { this.box = null; }

    public override void Tick(float dt) {
        if (this.box != null) {
            Clear();
            try {
                var v = this.box.n;
                this.after = 1.0;
            } catch (NullReferenceException e) {
                this.caught = 1.0;
            }
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
}

#if HOT_RUNTIME_CHECKS

// The class of the checks tests. Tick runs the body that the test gives. The handle is null.
const char* const kChecksHead = R"(
using "Actor.h";
using "Weapon.h";

[native, handle("std::shared_ptr<{T}>")] class Weapon;

class Player : Actor {
    public Weapon weapon = null;
    public int[4] vals;
    public float caught = 0.0;
    public float caught2 = 0.0;
    public float ticks = 0.0;
    public float after = 0.0;
    public float v = 0.0;

    public override void Tick(float dt) {
)";
const char* const kChecksTail = R"(
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)";

hot::ScriptSource checks_source(const char* name, const std::string& body)
{
    return {name, std::string(kChecksHead) + body + kChecksTail};
}

struct RecordedReport
{
    std::string type, message, class_name;
    int count = 0;
};

// A null handle in a try block throws hot::NullReference. The script catches it.
TEST_P(BackendTests, NullDerefCaughtInScript)
{
    const hot::ScriptSource src = checks_source("chk_null.hot", R"(
        try {
            this.v = this.weapon.dmg;
            this.after = 1.0;
        } catch (NullReferenceException e) {
            this.caught = 1.0;
        }
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
}

const char* const kBoxClass = R"(
class Box {
    public int n = 3;
    public Box next;
}
)";

// "a?.b" in an expression gives an optional for a value member. A null handle gives an empty one.
// A handle member keeps its type. A chain of "?." stops at the first null.
TEST_P(BackendTests, SafeAccessInAnExpression)
{
    const hot::ScriptSource src = {"chk_safe_expr.hot", std::string(kChecksHead) + R"(
        var d = this.weapon?.dmg;
        if (d == null) { this.caught = 1.0; }
        this.v = this.weapon?.dmg ?? 7.0;
        Box a = new Box();
        var n = a?.n;
        if (n != null) { this.caught2 = 1.0; }
        Box none = null;
        var np = none?.n;
        if (np == null) { this.after = 1.0; }
        var deep = a?.next?.n;
        if (deep == null) { this.ticks = 1.0; }
)" + kChecksTail + kBoxClass};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("v"), 7.0f);
    EXPECT_EQ(*s.field("caught2"), 1.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
    EXPECT_EQ(*s.field("ticks"), 1.0f);
}

// HOT-128: the arguments in the tail of a "?." chain do not run for a null receiver.
TEST_P(BackendTests, SafeChainArgumentsDoNotRunForANullReceiver)
{
    const hot::ScriptSource src = {"chk_safe_args.hot", std::string(kChecksHead) + R"(
        Cnt none = null;
        var r0 = none?.next.Bump(this.after = 1.0);
        Cnt a = new Cnt();
        a.next = a;
        var r1 = a?.next.Bump(this.v = 2.0);
        if (r1 != null) { this.caught = 1.0; }
        a.next = null; // the cycle keeps the object alive after the loader unloads the code
)" + kChecksTail + R"(
class Cnt {
    public Cnt next;
    public float Bump(float x) { return x; }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("after"), 0.0f); // the argument did not run
    EXPECT_EQ(*s.field("v"), 2.0f); // the argument ran for a non-null receiver
    EXPECT_EQ(*s.field("caught"), 1.0f);
}

// A cast to the same handle type never throws: a null handle stays null.
TEST_P(BackendTests, SameTypeCastKeepsNull)
{
    const hot::ScriptSource src = {"chk_unwrap.hot", std::string(kChecksHead) + R"(
        Box a = new Box();
        var ok = (Box)a;
        this.v = 5.0;
        Box none = null;
        try {
            var bad = (Box)none;
            if (bad == null) this.after = 1.0;
        } catch (NullReferenceException e) {
            this.caught = 1.0;
        }
)" + kChecksTail + kBoxClass};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 5.0f);
    EXPECT_EQ(*s.field("caught"), 0.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
}

// HOT-129: "x as C" gives null for a wrong class or a null source. A cast "(C)x" throws InvalidCast for a
// wrong class, gives null for a null source and works after a reload.
TEST_P(BackendTests, BadAsGivesNullAndBadCastThrows)
{
    auto script = [](const char* extra) {
        return std::string(R"(
using "Actor.h";

class Base { public int n = 3; }
class Derived : Base { public int m = 4; }

class Player : Actor {
    public float asnull = 0.0;
    public float bad = 0.0;
    public float nul = 0.0;
    public float good = 0.0;
    public float ticks = 0.0;

    public override void Tick(float dt) {
        this.ticks = this.ticks + 1.0;
        Base b = new Base();
        Base none = null;
        Base d = new Derived();
        if ((b as Derived) == null) { this.asnull = this.asnull + 1.0; }
        if ((none as Derived) == null) { this.nul = this.nul + 1.0; }
        try { Derived x = (Derived)b; } catch (InvalidCastException e) { this.bad = this.bad + 1.0; }
        Derived n = (Derived)none;
        if (n == null) { this.nul = this.nul + 1.0; }
        Derived ok = (Derived)d;
        if (ok != null) { this.good = this.good + 1.0; }
)") + extra + R"(
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)";
    };
    const hot::ScriptSource src1 = {"chk_bad_as.hot", script("")};
    const hot::ScriptSource src2 = {"chk_bad_as.hot", script("        this.good = this.good + 10.0;")};
    hot::LoadResult v1 = backend->load(src1, 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("asnull"), 1.0f);
    EXPECT_EQ(*s.field("bad"), 1.0f);
    EXPECT_EQ(*s.field("nul"), 2.0f);
    EXPECT_EQ(*s.field("good"), 1.0f);
    hot::LoadResult v2 = backend->load(src2, 2);
    ASSERT_TRUE(v2) << v2.error;
    EXPECT_TRUE(s.loader.request_reload(std::move(*v2.module)));
    EXPECT_TRUE(s.loader.commit_pending());
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("bad"), 2.0f); // the cast still throws after the reload
    EXPECT_EQ(*s.field("good"), 12.0f);
}

// A null handle at its first use throws hot::NullReference. A handle that is not null passes.
TEST_P(BackendTests, NullHandleThrowsAtFirstUse)
{
    const std::string full = std::string(kChecksHead) + R"(
        Box a = new Box();
        this.v = a.n;
        Box none = null;
        this.after = none.n;
)" + kChecksTail + kBoxClass;
    const hot::ScriptSource src = {"chk_assert.hot", full};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 3.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_NE(messages[0].find("hot::NullReference"), std::string::npos) << messages[0];
    EXPECT_NE(messages[0].find("the handle is null"), std::string::npos) << messages[0];
}

// A value "T?" as the operand of "+" has the implicit checked unwrap. A null value throws
// hot::NullReference with the same message form as "x!".
TEST_P(BackendTests, ImplicitUnwrapThrowsWithPlaceAndText)
{
    const std::string full = std::string(kChecksHead) + R"(
        int? some = 3;
        this.v = some + 1;
        int? none = null;
        this.after = none + 1;
)" + kChecksTail;
    const hot::ScriptSource src = {"chk_unwrap.hot", full};
    const size_t use = full.find("none + 1");
    ASSERT_NE(use, std::string::npos);
    const auto line = std::count(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(use), '\n') + 1;
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 4.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_NE(messages[0].find("hot::NullReference"), std::string::npos) << messages[0];
    EXPECT_NE(messages[0].find("chk_unwrap.hot:" + std::to_string(line) + ": 'none' is null"), std::string::npos)
        << messages[0];
}

// A comparison with "<" on a null "int?" throws: Hot++ has no lifted operators.
TEST_P(BackendTests, ImplicitUnwrapThrowsOnOrdering)
{
    const std::string full = std::string(kChecksHead) + R"(
        int? some = 3;
        if (some < 5) { this.v = 1.0; }
        int? none = null;
        if (none < 5) { this.after = 2.0; }
)" + kChecksTail;
    const hot::ScriptSource src = {"chk_unwrap_lt.hot", full};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_NE(messages[0].find("hot::NullReference"), std::string::npos) << messages[0];
    EXPECT_NE(messages[0].find("'none' is null"), std::string::npos) << messages[0];
}

// A null "int?" as the argument of a std.function call (also inside a ternary) throws before the call.
TEST_P(BackendTests, ImplicitUnwrapThrowsOnFunctionArgument)
{
    const std::string full = std::string(kChecksHead) + R"(
        std.function<int(int)> twice = (int n) => n * 2;
        int? some = 3;
        this.v = twice(some);
        int? none = null;
        bool pick = true;
        this.after = twice(pick ? none : 1);
)" + kChecksTail;
    const hot::ScriptSource src = {"chk_unwrap_arg.hot", full};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 6.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_NE(messages[0].find("hot::NullReference"), std::string::npos) << messages[0];
    EXPECT_NE(messages[0].find("'none' is null"), std::string::npos) << messages[0];
}

// A null "bool?" as the operand of "!" and "&&" throws.
TEST_P(BackendTests, ImplicitUnwrapThrowsOnBoolOptional)
{
    const std::string full = std::string(kChecksHead) + R"(
        bool? some = true;
        if (!some) { this.v = 5.0; }
        if (some && true) { this.v = 1.0; }
        bool? none = null;
        if (none && true) { this.after = 2.0; }
)" + kChecksTail;
    const hot::ScriptSource src = {"chk_unwrap_bool.hot", full};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_NE(messages[0].find("hot::NullReference"), std::string::npos) << messages[0];
    EXPECT_NE(messages[0].find("'none' is null"), std::string::npos) << messages[0];
}

// A "bool?" condition gives its value, not its presence. A false value is false. A null value throws.
TEST_P(BackendTests, ImplicitUnwrapBoolOptionalCondition)
{
    const std::string full = std::string(kChecksHead) + R"(
        bool? f = false;
        if (f) { this.v = 5.0; }
        if (!f) { this.v = 1.0; }
        bool? none = null;
        if (none) { this.after = 2.0; }
)" + kChecksTail;
    const hot::ScriptSource src = {"chk_unwrap_cond.hot", full};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> messages;
    hot::set_script_error_handler([&messages](const hot::ScriptErrorReport& e)
                                  { messages.push_back(std::string(e.type) + ": " + e.message); });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("v"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_NE(messages[0].find("hot::NullReference"), std::string::npos) << messages[0];
    EXPECT_NE(messages[0].find("'none' is null"), std::string::npos) << messages[0];
}

// An index past the end throws hot::IndexOutOfRange. A catch of the base ScriptError also
// catches a null reference.
TEST_P(BackendTests, IndexOutOfRangeCaughtInScript)
{
    const hot::ScriptSource src = checks_source("chk_index.hot", R"(
        int i = 4;
        try {
            this.vals[i] = 1;
            this.after = 1.0;
        } catch (IndexOutOfRangeException e) {
            this.caught = 1.0;
        }
        try {
            this.v = this.weapon.dmg;
        } catch (Exception e) {
            this.caught2 = 1.0;
        }
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("caught2"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
}

// Design 05: "a[i]" on a "T[N]" and on a "T[]" has a bounds test. A negative index and an index
// at the size throw IndexOutOfRange, for a read and for a write.
TEST_P(BackendTests, ArrayIndexOutOfRangeThrows)
{
    const hot::ScriptSource src = checks_source("chk_array_index.hot", R"(
        int[] w = new int[3];
        int i = -1;
        try { this.v = this.vals[i]; } catch (IndexOutOfRangeException e) { this.caught = 1.0; }
        try { w[3] = 1; this.after = 1.0; } catch (IndexOutOfRangeException e) { this.caught2 = 1.0; }
        try { this.v = w[i]; } catch (IndexOutOfRangeException e) { this.ticks = 1.0; }
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("caught2"), 1.0f);
    EXPECT_EQ(*s.field("ticks"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
}

// The script type "T[]" is a hot::span<T> (std::span<T> with HOT_VIEW_TYPE=std). A vector and an array convert to it for a call. A
// write through the view changes the owner. An index past the end throws and does not crash.
TEST_P(BackendTests, ViewParameterConvertsAndChecksIndex)
{
    const hot::ScriptSource src = {"view_param.hot", R"(
using "Actor.h";
using <vector>;

class Player : Actor {
    public std.vector<int> list = [1, 2, 3];
    public int[3] fixed;
    public float sum = 0.0;
    public float caught = 0.0;
    public float after = 0.0;

    public int Pick(Span<int> s, int i) { return s[i]; }

    public int Sum(ReadOnlySpan<int> s) {
        int total = 0;
        foreach (var x in s) { total += x; }
        return total;
    }

    public void Bump(Span<int> s) {
        foreach (ref var x in s) { x += 1; }
    }

    public override void Tick(float dt) {
        this.fixed[2] = 4;
        Bump(this.list);
        Bump(this.fixed);
        this.sum = Sum(this.list) + Pick(this.fixed, 2);
        try {
            this.after = Pick(this.list, 3);
        } catch (IndexOutOfRangeException e) {
            this.caught = 1.0;
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::DefaultBackendOptions options; // the default view type hot::span works with the host standard
    std::unique_ptr<hot::Backend> view_backend = hot::make_default_backend(options);
    hot::LoadResult r = view_backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("sum"), 14.0f); // (2 + 3 + 4) + 5
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
}

// The prefix "*" of a null handle throws hot::NullReference.
TEST_P(BackendTests, StarNullCaught)
{
    const hot::ScriptSource src = checks_source("chk_star.hot", R"(
        try {
            var w = *this.weapon;
            this.after = 1.0;
        } catch (NullReferenceException e) {
            this.caught = 1.0;
        }
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
}

// An exception that the script does not catch goes to the handler at the end of the script
// stack. The object stays alive, and the next Tick runs.
TEST_P(BackendTests, UnhandledReportsToHandler)
{
    const hot::ScriptSource src = checks_source("chk_report.hot", R"(
        this.ticks = this.ticks + 1.0;
        int i = 4;
        this.vals[i] = 1;
        this.after = 1.0;
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    RecordedReport rec;
    hot::set_script_error_handler([&rec](const hot::ScriptErrorReport& e)
    {
        rec.type = e.type;
        rec.message = e.message;
        rec.class_name = e.class_name;
        ++rec.count;
    });
    s.world.Tick(kDt);
    EXPECT_EQ(rec.count, 1);
    EXPECT_EQ(rec.type, "hot::IndexOutOfRange");
    EXPECT_NE(rec.message.find("4"), std::string::npos) << rec.message;
    EXPECT_EQ(rec.class_name, "Player");
    EXPECT_EQ(*s.field("ticks"), 1.0f);
    s.world.Tick(kDt);
    EXPECT_EQ(rec.count, 2);
    EXPECT_EQ(*s.field("ticks"), 2.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
}

// Without a handler, the report is one line on stderr.
TEST_P(BackendTests, UnhandledDefaultPrintsToStderr)
{
    const hot::ScriptSource src = checks_source("chk_stderr.hot", R"(
        int i = 4;
        this.vals[i] = 1;
)");
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    hot::set_script_error_handler({});
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string err = testing::internal::GetCapturedStderr();
    EXPECT_NE(err.find("[script] ERROR: unhandled hot::IndexOutOfRange in Player: "), std::string::npos) << err;
}

// A null handle in a script function that another script function calls. The report has the
// traceback with HOT_TRACEBACK=1, and an empty traceback without it.
TEST_P(BackendTests, UnhandledReportHasTheScriptTraceback)
{
    const std::string text = std::string(R"(
using "Actor.h";
using "Weapon.h";

[native, handle("std::shared_ptr<{T}>")] class Weapon;

class Player : Actor {
    public Weapon weapon = null;
    public float v = 0.0;

    public void Inner() {
        this.v = this.weapon.dmg;
    }

    public void Outer() {
        this.v = 1.0;
        this.Inner();
    }

    public override void Tick(float dt) {
        this.Outer();
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)");
    const auto line_of = [&text](const std::string& needle)
    {
        const size_t at = text.find(needle);
        return 1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n');
    };
    hot::LoadResult r = backend->load({"chk_trace.hot", text}, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    std::vector<std::string> tracebacks;
    hot::set_script_error_handler([&tracebacks](const hot::ScriptErrorReport& e) { tracebacks.push_back(e.traceback); });
    s.world.Tick(kDt);
    ASSERT_EQ(tracebacks.size(), 1u);
#if HOT_TRACEBACK
    const std::string& t = tracebacks[0];
    const std::string inner = "  at Player.Inner (chk_trace.hot:" + std::to_string(line_of("this.weapon.dmg")) + ")\n";
    const std::string outer = "  at Player.Outer (chk_trace.hot:" + std::to_string(line_of("this.Inner();")) + ")\n";
    const std::string tick = "  at Player.Tick (chk_trace.hot:" + std::to_string(line_of("this.Outer();")) + ")\n";
    EXPECT_EQ(t, inner + outer + tick);
    // The default handler prints the lines under the error line.
    hot::set_script_error_handler({});
    testing::internal::CaptureStderr();
    s.world.Tick(kDt);
    const std::string err = testing::internal::GetCapturedStderr();
    EXPECT_NE(err.find("[script] ERROR: unhandled hot::NullReference in Player: "), std::string::npos) << err;
    EXPECT_NE(err.find(inner + outer + tick), std::string::npos) << err;
#else
    (void)line_of;
    EXPECT_TRUE(tracebacks[0].empty()) << tracebacks[0];
#endif
}

// A script override of a native virtual function that throws a ScriptError: the host call
// reports the exception and gets a value-initialized result.
TEST_P(BackendTests, ThrowInVirtualOverrideReportsAndReturnsDefault)
{
    const hot::ScriptSource src = {"chk_virtual.hot", R"(
using "Actor.h";
using "Damageable.h";

class Boss : Actor, IDamageable {
    public int[2] a = [10, 20];

    public override int Absorb(int amount) {
        return this.a[amount];
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    auto* dmg = dynamic_cast<IDamageable*>(s.actor);
    ASSERT_NE(dmg, nullptr);
    HandlerGuard guard;
    std::vector<std::string> types;
    hot::set_script_error_handler([&types](const hot::ScriptErrorReport& e) { types.push_back(e.type); });
    EXPECT_EQ(dmg->Absorb(1), 20);
    EXPECT_TRUE(types.empty());
    EXPECT_EQ(dmg->Absorb(5), 0);
    ASSERT_EQ(types.size(), 1u);
    EXPECT_EQ(types[0], "hot::IndexOutOfRange");
}

// The module makes and throws a ScriptError, and the catch of the host (hot::call) gets it. On
// Windows the module is a DLL with its own static libstdc++. The type of the exception must match
// in the host, and the message (a std::string) must cross from the module to the host.
TEST_P(BackendTests, ScriptErrorFromModuleIsCaughtInHost)
{
    const hot::ScriptSource src = {"chk_module_throw.hot", R"(
using "Actor.h";

class Player : Actor {
    public float ticks = 0.0;

    public override void Tick(float dt) {
        this.ticks = this.ticks + 1.0;
        throw hot.Exception("module boom");
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    RecordedReport rec;
    hot::set_script_error_handler([&rec](const hot::ScriptErrorReport& e)
    {
        rec.type = e.type;
        rec.message = e.message;
        rec.class_name = e.class_name;
        ++rec.count;
    });
    s.world.Tick(kDt);
    EXPECT_EQ(rec.count, 1);
    EXPECT_EQ(rec.type, "hot::ScriptError");
    EXPECT_EQ(rec.message, "module boom");
    EXPECT_EQ(rec.class_name, "Player");
    EXPECT_EQ(*s.field("ticks"), 1.0f);
}

// A struct with the base ScriptError is an exception type. A child struct is caught by the parent type.
TEST_P(BackendTests, ExceptionStructCaughtByParentType)
{
    const hot::ScriptSource src = {"chk_exc_struct.hot", R"(
using "Actor.h";

struct GameError : Exception {
    public int code = 0;
    public GameError(int c) : base("game error") { code = c; }
}

struct NetError : GameError {
    public NetError(int c) : base(c) { }
}

class Player : Actor {
    public int code = 0;
    public std.string msg = "";

    public override void Tick(float dt) {
        try {
            throw NetError(7);
        } catch (GameError e) {
            this.code = e.code;
            this.msg = e.what();
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "code"), 7);
    EXPECT_EQ(*hot::field_ptr<std::string>(s.inst.shell, "msg"), "game error");
}

// An exception struct that nothing catches reaches the handler of the host as a hot::ScriptError.
TEST_P(BackendTests, ExceptionStructEscapesToTheHost)
{
    const hot::ScriptSource src = {"chk_exc_escape.hot", R"(
using "Actor.h";

struct GameError : Exception {
    public int code = 0;
    public GameError(int c) : base("game error") { code = c; }
}

struct NetError : GameError {
    public NetError(int c) : base(c) { }
}

class Player : Actor {
    public override void Tick(float dt) {
        throw GameError(3);
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module)));
    HandlerGuard guard;
    RecordedReport rec;
    hot::set_script_error_handler([&rec](const hot::ScriptErrorReport& e)
    {
        rec.type = e.type;
        rec.message = e.message;
        rec.class_name = e.class_name;
        ++rec.count;
    });
    s.world.Tick(kDt);
    EXPECT_EQ(rec.count, 1);
    EXPECT_EQ(rec.type, "hot::ScriptError");
    EXPECT_EQ(rec.message, "game error");
    EXPECT_EQ(rec.class_name, "Player");
}

// A reload that adds a field to an exception struct: the new code throws and catches its own type.
TEST_P(BackendTests, ExceptionStructSurvivesAReload)
{
    const hot::ScriptSource src1 = {"chk_exc_reload.hot", R"(
using "Actor.h";

struct GameError : Exception {
    public int code = 0;
    public GameError(int c) : base("game error") { code = c; }
}

struct NetError : GameError {
    public NetError(int c) : base(c) { }
}

class Player : Actor {
    public int result = 0;

    public override void Tick(float dt) {
        try {
            throw NetError(4);
        } catch (GameError e) {
            this.result = e.code;
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    const hot::ScriptSource src2 = {"chk_exc_reload.hot", R"(
using "Actor.h";

struct GameError : Exception {
    public int code = 0;
    public int extra = 5;
    public GameError(int c) : base("game error") { code = c; extra = 10; }
}

struct NetError : GameError {
    public NetError(int c) : base(c) { }
}

class Player : Actor {
    public int result = 0;

    public override void Tick(float dt) {
        try {
            throw NetError(4);
        } catch (GameError e) {
            this.result = e.code + e.extra;
        }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult v1 = backend->load(src1, 1);
    ASSERT_TRUE(v1) << v1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*v1.module)));
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), 4);
    hot::LoadResult v2 = backend->load(src2, 2);
    ASSERT_TRUE(v2) << v2.error;
    EXPECT_TRUE(s.loader.request_reload(std::move(*v2.module)));
    EXPECT_TRUE(s.loader.commit_pending());
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<int>(s.inst.shell, "result"), 14);
}

// Script code calls native code, and the native code calls a script override that throws. The
// error is not at the end of the script stack, so it passes to the catch of the calling script.
// Only a call from the host reports.
TEST_P(BackendTests, ErrorInNestedOverrideReachesTheCallingScript)
{
    const hot::ScriptSource src = {"chk_nested.hot", R"(
using "Actor.h";
using "Damageable.h";

class Boss : Actor, IDamageable {
    public int[2] a = [10, 20];
    public float caught = 0.0;
    public float after = 0.0;

    public override void Tick(float dt) {
        try {
            var x = HitThrough(*this, 5);
            this.after = 1.0;
        } catch (NullReferenceException e) {
            this.caught = 2.0;
        } catch (IndexOutOfRangeException e) {
            this.caught = 1.0;
        }
    }

    public override int Absorb(int amount) {
        return this.a[amount];
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    int reports = 0;
    hot::set_script_error_handler([&reports](const hot::ScriptErrorReport&) { ++reports; });
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("caught"), 1.0f);
    EXPECT_EQ(*s.field("after"), 0.0f);
    EXPECT_EQ(reports, 0);
    auto* dmg = dynamic_cast<IDamageable*>(s.actor);
    ASSERT_NE(dmg, nullptr);
    EXPECT_EQ(dmg->Absorb(5), 0);
    EXPECT_EQ(reports, 1);
}

// The script overrides a noexcept native virtual function and throws. An exception must not leave
// a noexcept function, so the override reports at once, also inside another script call. The
// calling script goes on, and the call gives a default value.
TEST_P(BackendTests, ErrorInNoexceptOverrideReportsAndDoesNotTerminate)
{
    const hot::ScriptSource src = {"chk_noexcept.hot", R"(
using "Actor.h";
using "Guarded.h";

class Boss : Actor, IGuarded {
    public int[2] a = [10, 20];
    public float result = -1.0;
    public float after = 0.0;

    public override void Tick(float dt) {
        try {
            this.result = CallGuard(*this, 5);
        } catch (Exception e) {
            this.result = -2.0;
        }
        this.after = 1.0;
    }

    public override int Guard(int x) {
        return this.a[x];
    }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    std::vector<std::string> types;
    hot::set_script_error_handler([&types](const hot::ScriptErrorReport& e) { types.push_back(e.type); });
    s.world.Tick(kDt);
    ASSERT_EQ(types.size(), 1u);
    EXPECT_EQ(types[0], "hot::IndexOutOfRange");
    EXPECT_EQ(*s.field("result"), 0.0f);
    EXPECT_EQ(*s.field("after"), 1.0f);
}

#endif // HOT_RUNTIME_CHECKS

} // namespace

// The run-time guard of "foreach" (foreach.h): a change of the shape of the container in the loop
// body throws hot::ContainerChanged. A write to an element is allowed. No case crashes.
TEST_P(BackendTests, ForeachContainerChangeThrowsContainerChanged)
{
    const hot::ScriptSource src = {"foreach_guard.hot", R"(
using "Actor.h";
using <map>;
using <string>;
using <vector>;

class Player : Actor {
    public std.vector<int> v = [1, 2, 3];
    public std.vector<std.vector<int>> rows = [[1, 2], [3]];
    public std.map<std.string, int> m = ["a": 1, "b": 2];
    public float n_push = 0.0;
    public float n_map_same_size = 0.0;
    public float n_local_clear = 0.0;
    public float n_path = 0.0;
    public float n_enumerate = 0.0;
    public float n_base = 0.0;
    public float sum = 0.0;

    public void Reset() {
        this.v.clear();
        this.v.push_back(1);
        this.v.push_back(2);
        this.v.push_back(3);
    }

    public override void Tick(float dt) {
        try { foreach (var x in this.v) { this.v.push_back(x); } } catch (InvalidOperationException e) { this.n_push = 1.0; }
        this.Reset();
        try {
            foreach (var (k, val) in this.m) { this.m.erase(k); this.m[k + "z"] = val; }
        } catch (InvalidOperationException e) { this.n_map_same_size = 1.0; }
        var xs = std.vector<int>();
        xs.push_back(1);
        xs.push_back(2);
        try { foreach (var x in xs) { xs.clear(); } } catch (InvalidOperationException e) { this.n_local_clear = 1.0; }
        try {
            foreach (var x in this.rows[0]) { this.rows.push_back(std.vector<int>()); }
        } catch (InvalidOperationException e) { this.n_path = 1.0; }
        try {
            foreach (var (i, x) in enumerate(this.v)) { this.v.push_back(1); x = 3; }
        } catch (InvalidOperationException e) { this.n_enumerate = 1.0; }
        this.Reset();
        try { foreach (var x in this.v) { this.v.erase(this.v.begin()); } } catch (Exception e) { this.n_base = 1.0; }
        this.Reset();
        foreach (ref var x in this.v) { x = x + 1; }
        foreach (var x in this.v) { this.sum = this.sum + x; }
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Player"));
    s.commit_at_frame_boundary();
    HandlerGuard guard;
    std::vector<std::string> types;
    hot::set_script_error_handler([&](const hot::ScriptErrorReport& e) { types.push_back(e.type); });
    s.world.Tick(kDt);
    for (const char* name :
        {"n_push", "n_map_same_size", "n_local_clear", "n_path", "n_enumerate", "n_base"})
        EXPECT_EQ(*s.field(name), 1.0f) << name;
    EXPECT_EQ(*s.field("sum"), 9.0f);
    EXPECT_TRUE(types.empty());
}

// The guard of a "ref" local (hot::Elem in foreach.h). ASan shows a read of freed memory.
TEST_P(BackendTests, RefGuardThrowsAfterAContainerChange)
{
    hot::LoadResult r = backend->load(test_support::source("ref_guard.hot"), 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Player"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<std::string>(s.inst.shell, "log"),
        "other=1;param=!;field=!;free=!;stored=!;dtor=!;write=!;front=!;back=!;at=!;out=!;typed=!;"
        "ret=7;nested=!;tail=!;maptail=!;refref=!;loopref=!;kept=42;index=43;mapkept=11;whole=20;"
        "loop=23;switch=!;try=-1;list=6;listsum=5;deque=9;pair=13;pairgone=!;bind=7;");
}

// "Set(g.V)" and Set releases g: the object of the argument lives to the end of the call. Each case
// has the value, the dead objects at the end of the callee and the dead objects after the call. A
// case with a std::shared_ptr adds 10 to the second number when the shared object lives there.
TEST_P(BackendTests, RefArgumentKeepsItsObjectAlive)
{
    hot::LoadResult r = backend->load(test_support::source("ref_arg_hold.hot"), 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Player"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<std::string>(s.inst.shell, "log"),
        "module=0,0,1;field=0,0,1;chain=0,1,2;static=0,0,1;element=0,0,1;effect=0,0,1;free=0,0,1;in=3,0,1;local=3,0,0;"
        "RefLocal=0,1,2;OutLocal=0,1,2;PinOutLocal=0,1,2;PlainLoop=0,1,2;PlainParam=0,1,2;"
        "RefLoop=0,1,2;OutLoop=0,1,2;Param=0,1,2;Captured=0,2,3;SameCall=0,0,1;"
        "Front=0,1,2;Shared=0,12,2;SharedField=0,12,2;SharedRef=0,12,2;SharedLoop=0,12,2;PinFront=0,1,2;"
        "PinShared=0,12,2;PinSharedField=0,12,2;PinSharedRef=0,12,2;");
}

// A foreach over a member of a temporary. Each case gives ContainerChanged or a defined
// value. Each case is a separate test: ASan shows each old use after free.
namespace
{
std::string paths_script(const std::string& tick)
{
    return R"(
using "Actor.h";
using <vector>;

class Q {
    public int hp = 0;
    public std.vector<int> items;
    public Q() { this.items.push_back(1); this.items.push_back(2); }
}

class Player : Actor {
    public std.vector<std.vector<int>> rows;
    public std.vector<int> xs;
    public std.vector<int> other;
    public Value<Q> p;
    public float res = 0.0;
    public float res2 = 0.0;

    public void Fill(ref std.vector<int> v) {
        for (int k = 0; k < 100; k++) { v.push_back(k); }
    }

    public void Grow() {
        for (int k = 0; k < 100; k++) { this.rows.push_back(this.xs); }
    }

    public override void Tick(float dt) {
        this.xs.push_back(1);
        this.xs.push_back(2);
        this.rows.push_back(this.xs);
        this.other.push_back(5);
        this.other.push_back(6);
)" + tick + R"(
    }

    public override void TakeDamage(float amount) {}
    public override void TakeDamage(ref Actor source, float amount) {}
}
)";
}
} // namespace

#define HOT_PATH_CASE(NAME, TICK, OUT, OUT2)                                                         \
    TEST_P(BackendTests, NAME)                                                                       \
    {                                                                                                \
        const std::string text = paths_script(TICK);                                                 \
        const hot::ScriptSource src = {"foreach_paths.hot", text.c_str()};                           \
        hot::LoadResult r = backend->load(src, 1);                                                   \
        ASSERT_TRUE(r) << r.error;                                                                   \
        Session s;                                                                                   \
        ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Player"));                            \
        s.commit_at_frame_boundary();                                                                \
        HandlerGuard guard;                                                                          \
        std::vector<std::string> types;                                                              \
        hot::set_script_error_handler([&](const hot::ScriptErrorReport& e) { types.push_back(e.type); }); \
        s.world.Tick(kDt);                                                                           \
        EXPECT_EQ(*s.field("res"), OUT);                                                             \
        EXPECT_EQ(*s.field("res2"), OUT2);                                                           \
        EXPECT_TRUE(types.empty());                                                                  \
    }

// The guard keeps the new object alive during the loop.
HOT_PATH_CASE(ForeachOverAMemberOfATemporaryKeepsTheRoot,
    "foreach (var x in new Q().items) { this.res += x; }\n"
    "foreach (ref var x in this.xs) { x += 1; }\n"
    "this.res2 = this.xs[0];\n",
    3.0f, 2.0f)

#undef HOT_PATH_CASE

// HOT-206: the right side grows the container. No element reference lives across the right side.
const char* const kGrowSource = R"(
using "Actor.h";
using <vector>;
using <memory>;
using <utility>;

class U { public static void S(ref int x, int n) { x += n; } }
class Box { public int f = 10; public Box inner; public std.vector<int> items; public ref std.vector<int> Items() { return this.items; }
    public void R(ref int x, int n) { this.got = n; x += n; } public int got = 0; public void Take(int v) { this.got = v; } public int Plus(int v) { return this.got + v; } }
struct Pt { public int f; }
struct Cell { public int got; public void Take(int v) { this.got = v; } public void Ref(ref int x, int n) { x += n; } }
struct St
{
    public std.vector<int> v;
    public void Add(int n) { this.v.push_back(n); }
    public void Ref(ref int x, int n) { x += n; }
    public int Sum(int n) { int s = 0; foreach (var e in this.v) s += e; return s * 10 + n; }
    public Pt Mk(int n) { var p = new Pt(); p.f = Sum(n); return p; }
}

class Boss : Actor {
    public float res = 0.0;
    public int calls = 0;
    public int cur = 0;
    public int gets = 0;
    public std.vector<int> xs;
    public std.vector<Box> boxes;
    public std.vector<Pt?> pts;
    public std.vector<std.shared_ptr<Cell>> sps;
    public std.shared_ptr<Cell> kept;
    public std.vector<Box?> hs;
    public std.vector<std.shared_ptr<Box>> sbs;
    public Box? hf;
    public std.shared_ptr<Box> sf;
    public std.vector<St> sts;
    public std.vector<std.vector<int>> ls;
    public std.vector<St?> osts;
    public std.pair<std.vector<std.shared_ptr<Cell>>, int> hp;
    public void Bump(ref int x, int n) { x += n; }
    public int GrowHp() { for (int i = 0; i < 1000; ++i) this.hp.first.push_back(std.make_shared<Cell>()); return 2; }
    public Box target;
    public St? os;
    public Cell? n;
    public Box GetH() { this.calls = this.calls * 10 + 1; return this.target; }
    public int Log() { this.calls = this.calls * 10 + 2; return 1; }
    public int Swap() { this.old = this.target; this.target = new Box(); return 1; }
    public static void St2(ref int x, int n) { x += n; }
    public std.vector<Box> Items { get { this.gets += 1; return this.boxes; } }
    public int Next { get { this.gets += 1; return 0; } }
    public int Growing { get { return GrowBoxes(); } }
    public int Advance() { this.cur = 1; this.boxes.push_back(new Box()); return 2; }
    public int Grow() { for (int i = 0; i < 1000; ++i) this.xs.push_back(1); return 2; }
    public int GrowBoxes() { for (int i = 0; i < 1000; ++i) this.boxes.push_back(new Box()); return 2; }
    public int GrowPts() { for (int i = 0; i < 1000; ++i) this.pts.push_back(new Pt()); return 2; }
    public int Idx() { this.calls += 1; return 0; }
    public Box? old = null;
    public int Keep() { this.old = this.boxes[0]; return GrowBoxes(); }
    public int GrowSps() { this.kept = this.sps.back(); for (int i = 0; i < 1000; ++i) this.sps.push_back(std.make_shared<Cell>()); return 2; }
    public int Front() { this.old = this.boxes[0]; this.boxes.insert(this.boxes.begin(), new Box()); return 2; }
    public int Replace() { this.old = this.boxes[0]; this.boxes[0] = new Box(); return 2; }
    public int Null() { this.old = this.boxes[0]; this.boxes[0] = null; return 2; }
    public int GrowSts() { for (int i = 0; i < 1000; ++i) this.sts.push_back(new St()); return 2; }
    public int GrowLs() { for (int i = 0; i < 1000; ++i) this.ls.push_back(std.vector<int>()); return 2; }
    public int GrowOsts() { for (int i = 0; i < 1000; ++i) this.osts.push_back(new St()); return 2; }

    public override void Tick(float dt) {
        this.xs.clear(); this.xs.push_back(10);
        this.boxes.clear(); this.boxes.push_back(new Box());
        this.hs.clear(); this.hs.push_back(new Box());
        this.sbs.clear(); this.sbs.push_back(new Box()); this.hf = new Box(); this.sf = new Box();
        this.pts.clear(); this.pts.push_back(new Pt());
        this.sps.clear(); this.sps.push_back(std.make_shared<Cell>());
        this.sts.clear(); this.sts.push_back(new St());
        this.ls.clear(); this.ls.push_back(std.vector<int>());
        this.osts.clear(); this.osts.push_back(new St()); this.os = new St(); this.n = new Cell();
        @BODY@
    }
}
)";

void run_grow(hot::Backend& backend, const std::string& body, float expected)
{
    std::string text = kGrowSource;
    text.replace(text.find("@BODY@"), 6, body);
    hot::LoadResult r = backend.load(hot::ScriptSource{"grow.hot", text}, 1);
    ASSERT_TRUE(r) << r.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*r.module), "Boss"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*s.field("res"), expected);
}

#define HOT_GROW_CASE(name, body, expected) \
    TEST_P(BackendTests, Grow##name) { run_grow(*backend, body, expected); }

HOT_GROW_CASE(CheckedAdd, "checked { this.xs[0] += Grow(); } this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(DivAssign, "this.xs[0] /= Grow(); this.res = this.xs[0];", 5.0f)
HOT_GROW_CASE(ShiftAssign, "this.xs[0] <<= Grow(); this.res = this.xs[0];", 40.0f)
HOT_GROW_CASE(CheckedValue, "checked { this.res = (this.xs[0] -= Grow()); }", 8.0f)
HOT_GROW_CASE(SafeClass, "this.boxes[0]?.f += GrowBoxes(); this.res = (this.boxes[0]?.f ?? 0);", 12.0f)
HOT_GROW_CASE(SafeStruct, "this.pts[0]?.f += GrowPts(); this.res = (this.pts[0]?.f ?? 0);", 2.0f)
HOT_GROW_CASE(SafeChecked, "checked { this.boxes[0]?.f += GrowBoxes(); } this.res = (this.boxes[0]?.f ?? 0);", 12.0f)
HOT_GROW_CASE(SafeIndexCall, "this.boxes[Idx()]?.f = GrowBoxes(); this.res = (this.boxes[0]?.f ?? 0) * 10 + this.calls;", 21.0f)
HOT_GROW_CASE(SafeGetterRoot, "this.Items[0]?.f = GrowBoxes(); this.res = (this.boxes[0]?.f ?? 0) * 10 + this.gets;", 21.0f)
HOT_GROW_CASE(SafeGetterIndex, "this.boxes[this.Next]?.f = GrowBoxes(); this.res = (this.boxes[0]?.f ?? 0) * 10 + this.gets;", 21.0f)
HOT_GROW_CASE(SafeChangedIndex, "this.boxes[this.cur]?.f = Advance(); this.res = (this.boxes[0]?.f ?? 0) * 100 + (this.boxes[1]?.f ?? 0);", 210.0f)
HOT_GROW_CASE(SafeGetterRight, "this.boxes[0]?.f = this.Growing; this.res = (this.boxes[0]?.f ?? 0);", 2.0f)

// HOT-208: an argument grows the container of the object of a call.
HOT_GROW_CASE(CallStruct, "this.sts[0].Add(GrowSts()); this.res = this.sts[0].v[0];", 2.0f)
HOT_GROW_CASE(CallValue, "this.sts[0].Add(1); this.res = this.sts[0].Sum(GrowSts());", 12.0f)
HOT_GROW_CASE(CallContainer, "this.ls[0].push_back(GrowLs()); this.res = this.ls[0][0];", 2.0f)
// "back()" names the last element after the arguments run.
HOT_GROW_CASE(CallBack, "this.sts.back().Add(GrowSts()); this.res = this.sts.back().v[0];", 2.0f)
HOT_GROW_CASE(CallAt, "this.ls.at(Idx()).push_back(GrowLs()); this.res = this.ls[0][0] * 10 + this.calls;", 21.0f)
HOT_GROW_CASE(CallClass, "this.boxes[0].Take(GrowBoxes()); this.res = this.boxes[0].got;", 2.0f)
HOT_GROW_CASE(CallChangedIndex, "this.boxes[this.cur].Take(Advance()); this.res = this.boxes[0].got * 10 + this.boxes[1].got;", 20.0f)
HOT_GROW_CASE(CallRefArg, "int k = 1; this.sts[0].Ref(k, GrowSts()); this.res = k;", 3.0f)
HOT_GROW_CASE(CallSafe, "this.osts[0]?.Add(GrowOsts()); this.res = (this.osts[0]?.v[0] ?? 0);", 2.0f)
HOT_GROW_CASE(CallSafeValue, "this.res = (this.osts[Idx()]?.Sum(GrowOsts()) ?? 0) * 10 + this.calls;", 21.0f)
// The object of a handle element is the one that the element held before the arguments.
HOT_GROW_CASE(HandleBack, "this.boxes.back().Take(Keep()); this.res = (this.old?.got ?? 0) * 10 + this.boxes.back().got;", 20.0f)
HOT_GROW_CASE(SharedBack, "this.sps.back().Take(GrowSps()); this.res = this.kept.got * 10 + this.sps.back().got;", 20.0f)
HOT_GROW_CASE(SharedAt, "this.sps.at(0).Take(GrowSps()); this.res = this.sps.at(0).got;", 2.0f)
HOT_GROW_CASE(SharedVar, "var v = this.sps; v.back().Take(GrowSps()); this.res = this.kept.got;", 2.0f)
HOT_GROW_CASE(HandleFront, "this.boxes[0].Take(Front()); this.res = (this.old?.got ?? 0) * 10 + this.boxes[0].got;", 20.0f)
HOT_GROW_CASE(HandleReplaced, "this.boxes[0].Take(Replace()); this.res = (this.old?.got ?? 0) * 10 + this.boxes[0].got;", 20.0f)
HOT_GROW_CASE(HandleSafeNull, "this.boxes[0]?.Take(Null()); this.res = (this.old?.got ?? 0);", 2.0f)
HOT_GROW_CASE(HandleSafeNullValue, "this.res = (this.boxes[Idx()]?.Plus(Null()) ?? 0) * 10 + this.calls;", 21.0f)

// HOT-211: a member through a "Box?" element and a "std.shared_ptr" of a script class.
HOT_GROW_CASE(OptElement, "this.hs[0]?.Take(2); this.res = (this.hs[0]?.got ?? 0) + this.hs[0].got * 10;", 22.0f)
HOT_GROW_CASE(OptElementDot, "this.hs.back().Take(3); this.hs[0].f += 1; this.res = this.hs.at(0).got * 100 + this.hs[0].f;", 311.0f)
HOT_GROW_CASE(OptElementArg, "this.hs[0]?.Take(Null()); this.res = (this.hs[0]?.got ?? 0) + 1;", 3.0f)
HOT_GROW_CASE(OptField, "this.hf?.Take(2); this.hf.f += 1; this.res = this.hf.got * 100 + this.hf.f;", 211.0f)
HOT_GROW_CASE(SharedScript, "this.sf.Take(2); this.sf?.Take(3); this.res = this.sf.got;", 3.0f)
HOT_GROW_CASE(SharedScriptElement, "this.sbs[0].Take(2); this.sbs.back()?.Take(3); this.sbs[0].f += 1; this.res = this.sbs[0].got * 100 + this.sbs[0].f;", 311.0f)
// HOT-217: "lock()" of a weak pointer of a script class, and the "std.weak_ptr<Box>(sp)" call.
HOT_GROW_CASE(WeakLock, "std.weak_ptr<Box> w = this.sf; var l = w.lock(); l.Take(1); l?.Take(2); this.res = w.lock().got + this.sf.got * 10;", 22.0f)
HOT_GROW_CASE(WeakCall, "var w = std.weak_ptr<Box>(this.sf); var l = w.lock(); l.Take(4); this.res = this.sf.got;", 4.0f)

// HOT-210: an element as a "ref" argument, a member after a "?." call and an unknown field type.
HOT_GROW_CASE(RefArgSelf, "this.Bump(this.xs[0], Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgBare, "Bump(this.xs.back(), Grow()); this.res = this.xs[0] * 10 + this.xs.back();", 103.0f)
HOT_GROW_CASE(RefArgLocal, "var s = new St(); s.Ref(this.xs[0], Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgElement, "this.sts[0].Ref(this.xs[Idx()], Grow()); this.res = this.xs[0] * 10 + this.calls;", 121.0f)
HOT_GROW_CASE(RefArgFirstEffect, "this.Bump(this.xs[this.cur], Advance()); this.res = this.xs[0];", 12.0f)
// HOT-212: a nullable receiver, with and without "?.".
HOT_GROW_CASE(RefArgOptDot, "this.os.Ref(this.xs[0], this.Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgOptClassDot, "this.n.Ref(this.xs[0], this.Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgOptSafe, "this.n?.Ref(this.xs[0], this.Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgOptSafeLocal, "var o = this.os; o?.Ref(this.xs[0], this.Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgOptNull, "this.res = 5.0; this.os = null; this.os.Ref(this.xs[0], this.Grow()); this.res = 7.0;", 5.0f)
HOT_GROW_CASE(SafeTail, "this.res = (this.osts[0]?.Mk(GrowOsts()).f ?? 0);", 2.0f)
HOT_GROW_CASE(RefArgReceiver, "this.target = new Box(); this.target.R(this.xs[0], Swap()); this.res = this.old.got * 100 + this.target.got;", 100.0f)
HOT_GROW_CASE(RefArgReceiverChain, "this.target = new Box(); this.target.inner = new Box(); this.GetH().inner.R(this.xs[0], this.Log()); this.res = this.calls;", 12.0f)
HOT_GROW_CASE(RefArgStatic, "U.S(this.xs[0], this.Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(RefArgBareStatic, "St2(this.xs[0], this.Grow()); this.res = this.xs[0];", 12.0f)
HOT_GROW_CASE(HandleRefRoot, "this.boxes[0].Items().push_back(GrowBoxes()); this.res = this.boxes[0].items[0];", 2.0f)
HOT_GROW_CASE(UnknownShared, "this.hp.first.push_back(std.make_shared<Cell>()); this.hp.first.back().Take(GrowHp()); this.res = this.hp.first.back().got;", 2.0f)

#undef HOT_GROW_CASE

// HOT-210: a reference return into an element cannot be kept across the arguments.
const char* const kRefReturns = "    public ref std.vector<int> Vec() { return this.v; }\n"
    "    public std.vector<std.vector<int>> rows;\n"
    "    public ref std.vector<std.vector<int>> Rows() { return this.rows; }\n"
    "    public ref int First() { return this.v[0]; }\n";

hot::LoadResult load_ref_return(hot::Backend& backend, const std::string& body)
{
    std::string text = kGrowSource;
    text.replace(text.find("@BODY@"), 6, body);
    text.replace(text.find("    public Pt Mk("), 0, kRefReturns);
    return backend.load(hot::ScriptSource{"grow.hot", text}, 1);
}

TEST_P(BackendTests, GrowRefRootIsAnError)
{
    for (const char* body : {"this.sts[0].Vec().push_back(GrowSts());", "this.sts[0].Rows()[0].push_back(GrowSts());",
             "this.sts[0].Rows().at(0).push_back(GrowSts());", "this.Bump(this.sts[0].First(), Grow());",
             "this.Bump(this.sts[0].Rows()[0][0], Grow());"})
    {
        hot::LoadResult r = load_ref_return(*backend, body);
        EXPECT_FALSE(r) << body;
        EXPECT_NE(r.error.find("returns a reference into a container element"), std::string::npos) << body << r.error;
    }
}

TEST_P(BackendTests, GrowRefRootWithoutEffectCompiles)
{
    hot::LoadResult r = load_ref_return(*backend, "this.sts[0].Vec().push_back(1); this.Bump(this.sts[0].First(), 1);");
    EXPECT_TRUE(r) << r.error;
}

// HOT-206: an "await" in the target of a compound assignment does not go in a lambda.
TEST_P(BackendTests, GrowAwaitTargetCompiles)
{
    const hot::ScriptSource src = {"await.hot", R"(
using "Actor.h";
using <vector>;

class Boss : Actor {
    public std.vector<int> xs;
    public int Grow() { this.xs.push_back(1); return 2; }
    public async int Zero() { return 0; }
    public async int Run() {
        this.xs[await Zero()] /= Grow();
        this.xs[await Zero()] <<= Grow();
        checked { this.xs[await Zero()] += Grow(); }
        return this.xs[0];
    }
}
)"};
    hot::DefaultBackendOptions o;
    o.std_version = "c++20";
    hot::LoadResult r = hot::make_default_backend(o)->load(src, 1);
    ASSERT_TRUE(r) << r.error;
}

// HOT-206: the lambda form would make a conditional "await" run always.
TEST_P(BackendTests, GrowConditionalAwaitTargetFails)
{
    for (const char* index : {"c ? await Zero() : 0", "c && await Zero() == 0 ? 1 : 0"})
    {
        const std::string text = std::string(R"(
using "Actor.h";
using <vector>;

class Boss : Actor {
    public std.vector<int> xs;
    public int Grow() { this.xs.push_back(1); return 2; }
    public async int Zero() { return 0; }
    public async void Run(bool c) { this.xs[)") + index + "] /= Grow(); }\n}\n";
        hot::DefaultBackendOptions o;
        o.std_version = "c++20";
        hot::LoadResult r = hot::make_default_backend(o)->load(hot::ScriptSource{"cond.hot", text}, 1);
        EXPECT_FALSE(r) << index;
        EXPECT_NE(r.error.find("conditional 'await'"), std::string::npos) << r.error;
    }
}

// A module variable initializer is at namespace scope.
TEST_P(BackendTests, GrowModuleInitializer)
{
    const hot::ScriptSource src = {"init.hot", R"(
using "Actor.h";
using <vector>;

std.vector<int> g = std.vector<int>(3, 6);
int y = (g[0] /= g[1] / g[2]);

class Boss : Actor {
    public float res = 0.0;
    public override void Tick(float dt) { this.res = y; }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
}

// HOT-208: an "await" in the object or in an argument of a call on an element.
TEST_P(BackendTests, GrowAwaitCallCompiles)
{
    const hot::ScriptSource src = {"await.hot", R"(
using "Actor.h";
using <vector>;

class Boss : Actor {
    public std.vector<std.vector<int>> ls;
    public async int Zero() { return 0; }
    public int Zero2() { return 0; }
    public async void Run(bool c) {
        this.ls[await Zero()].push_back(1);
        this.ls[0].push_back(await Zero());
        this.ls[0].push_back(c ? await Zero() : 1);
        this.ls[await Zero()].push_back(this.ls.size());
        int i = 0;
        this.ls[i].push_back(await Zero() + 1);
        this.ls[i].push_back(c ? await Zero() : 0);
        if (c) this.ls[i].push_back(c && await Zero() == 0 ? 1 : 0);
        this.ls[Zero2()].push_back(await Zero());
        this.ls[await Zero()].push_back(await Zero());
    }
}
)"};
    hot::DefaultBackendOptions o;
    o.std_version = "c++20";
    hot::LoadResult r = hot::make_default_backend(o)->load(src, 1);
    ASSERT_TRUE(r) << r.error;
}

// A module variable initializer is at namespace scope.
TEST_P(BackendTests, GrowCallModuleInitializer)
{
    const hot::ScriptSource src = {"init.hot", R"(
using "Actor.h";
using <vector>;

std.vector<std.vector<int>> g = std.vector<std.vector<int>>(1, std.vector<int>(2, 7));
int k = 0;
int y = g[0].at(k++);

class Boss : Actor {
    public float res = 0.0;
    public override void Tick(float dt) { this.res = y; }
}
)"};
    hot::LoadResult r = backend->load(src, 1);
    ASSERT_TRUE(r) << r.error;
}
