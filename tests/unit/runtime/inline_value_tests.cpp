// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// HOT-159: the storage of a script object by value (inline_value.h) and the gates of the owner.
#include "hot/runtime/inline_value.h"
#include "hot/runtime/lambda.h"
#include "hot/runtime/task.h"

#include "engine/RefPtr.h"

#include <gtest/gtest.h>

#include <vector>
#include <memory>
#include <functional>

namespace
{

int g_destroyed = 0;
int g_refs_at_death = -1;
int g_ctor_runs = 0;

// A shell with a counted native base. The destructor records the count.
struct Counted_Shell final
    : RefBase
    , hot::ShellBase
{
    int hp = 0;
    ~Counted_Shell() override
    {
        g_refs_at_death = Refs();
        ++g_destroyed;
    }
};

hot::ShellBase* construct_counted(void* mem, const char*, const void*)
{
    return mem ? ::new (mem) Counted_Shell() : new Counted_Shell();
}

hot::ClassRecord make_counted_record()
{
    hot::ClassRecord r{};
    r.name = "Counted";
    r.generation = 1;
    r.construct = &construct_counted;
    return r;
}
hot::ClassRecord g_counted = make_counted_record();

// The form of a generated build function: construct_value, then the script constructor.
Counted_Shell* build_counted(void* mem, int hp)
{
    auto* s = hot::construct_value<Counted_Shell>(&g_counted, "", nullptr, mem);
    EXPECT_TRUE(s->by_value); // the mark is set before the script constructor runs
    s->hp = hp;
    ++g_ctor_runs;
    return s;
}

struct ValueTest : ::testing::Test
{
    void SetUp() override
    {
        g_destroyed = 0;
        g_refs_at_death = -1;
        g_ctor_runs = 0;
    }
};

// "x = new C(args)" (HOT-159): the builder keeps a copy of the arguments, so it reads the old object
// before it dies. The new object has the same address. A builder that throws leaves the storage empty.
template <class V> void check_rebuild(V& v)
{
    void* at = v.get();
    auto build = [k = hot::kept_value_args<int&>(v->hp)](void* m) { return build_counted(m, std::get<0>(k) + 1); };
    hot::rebuild_value(v, build);
    EXPECT_EQ(g_destroyed, 1);
    EXPECT_EQ(v->hp, 8);
    EXPECT_EQ(static_cast<void*>(v.get()), at);
    EXPECT_THROW(hot::rebuild_value(v, [](void*) -> Counted_Shell* { throw std::runtime_error("ctor"); }), std::runtime_error);
    EXPECT_EQ(g_destroyed, 2);
    EXPECT_EQ(v.get(), nullptr);
    EXPECT_THROW(hot::shell_of<Counted_Shell>(v, "Counted"), hot::NullReference);
    hot::rebuild_value(v, build); // an empty storage takes a new object
    EXPECT_EQ(v->hp, 8); // the builder kept the copy 7
}

TEST_F(ValueTest, RebuildInTheSameStorage)
{
    {
        hot::InlineValue<Counted_Shell> v([](void* m) { return build_counted(m, 7); });
        check_rebuild(v);
    }
    EXPECT_EQ(g_destroyed, 3);
    g_destroyed = 0;
    {
        hot::CellValue<Counted_Shell> c([](void* m) { return build_counted(m, 7); });
        check_rebuild(c);
        hot::CellValue<Counted_Shell> d([](void* m) { return build_counted(m, 1); });
        EXPECT_THROW(hot::rebuild_value(d, [](void*) -> Counted_Shell* { throw std::runtime_error("ctor"); }), std::runtime_error);
    } // the empty cell "d" destroys nothing
    EXPECT_EQ(g_destroyed, 4);
}

TEST_F(ValueTest, StackValueHasCountZeroAtDestruction)
{
    {
        hot::InlineValue<Counted_Shell> v([](void* m) { return build_counted(m, 7); });
        EXPECT_EQ(v->hp, 7);
        EXPECT_TRUE(v->by_value);
        EXPECT_EQ(v->creator, 0u); // no note: a value does not pin a generation
        EXPECT_EQ(static_cast<void*>(v.get()), static_cast<void*>(&v));
    }
    EXPECT_EQ(g_destroyed, 1);
    EXPECT_EQ(g_refs_at_death, 0);
}

TEST_F(ValueTest, HandleFromThisThrows)
{
    hot::InlineValue<Counted_Shell> v([](void* m) { return build_counted(m, 1); });
    EXPECT_THROW(hot::handle_from_this<RefPtr<Counted_Shell>>(v.get()), hot::ScriptError);
    EXPECT_EQ(v->Refs(), 0);
}

TEST_F(ValueTest, HoldThisGivesNull)
{
    hot::InlineValue<Counted_Shell> v([](void* m) { return build_counted(m, 1); });
    EXPECT_FALSE(hot::hold_this<RefPtr<Counted_Shell>>(v.get()));
    EXPECT_EQ(v->Refs(), 0);
}

TEST_F(ValueTest, HandleFromRawThrows)
{
    hot::InlineValue<Counted_Shell> v([](void* m) { return build_counted(m, 1); });
    EXPECT_THROW(hot::handle_from_raw<RefPtr<Counted_Shell>>(v.get()), hot::ScriptError);
    EXPECT_EQ(v->Refs(), 0);
}

// The shell of optimized AOT code has only ShellCore. It carries the mark too.
struct Core_Shell final
    : RefBase
    , hot::ShellCore
{
};

TEST_F(ValueTest, OptimizedShellKeepsTheGates)
{
    hot::InlineValue<Core_Shell> v(
        [](void* m)
        {
            auto* s = ::new (m) Core_Shell();
            s->by_value = true; // the form of the optimized build function
            return s;
        });
    EXPECT_TRUE(hot::is_by_value(v.get()));
    EXPECT_THROW(hot::handle_from_this<RefPtr<Core_Shell>>(v.get()), hot::ScriptError);
    EXPECT_THROW(hot::handle_from_raw<RefPtr<Core_Shell>>(v.get()), hot::ScriptError);
    EXPECT_FALSE(hot::hold_this<RefPtr<Core_Shell>>(v.get()));
    EXPECT_EQ(v->Refs(), 0);
}

int g_from_raw_calls = 0;

// A pointer to an incomplete class passes the gate: only a complete shell can be a value.
struct NotDefined;
TEST_F(ValueTest, HandleFromRawOfAnIncompleteClassCompiles)
{
    NotDefined* p = nullptr;
    EXPECT_EQ(hot::handle_from_raw<NotDefined*>(p), nullptr);
}

} // namespace

template <> struct hot::weak_ref_traits<Counted_Shell>
{
    using weak_type = WeakRef<Counted_Shell>;
    using strong_type = RefPtr<Counted_Shell>;
    static strong_type from_raw(Counted_Shell* p)
    {
        ++g_from_raw_calls;
        return strong_type(p);
    }
    static weak_type to_weak(const strong_type& s) { return weak_type(s); }
    static strong_type lock(const weak_type& w) { return w.Lock(); }
};

namespace
{

TEST_F(ValueTest, OwnerCapStaysUntracked)
{
    g_from_raw_calls = 0;
    hot::InlineValue<Counted_Shell> v([](void* m) { return build_counted(m, 1); });
    const auto cap = hot::owner_cap(v.get());
    EXPECT_FALSE(cap.tracked);
    EXPECT_EQ(cap.raw, v.get());
    EXPECT_EQ(g_from_raw_calls, 0);
    EXPECT_EQ(v->Refs(), 0);
}

TEST_F(ValueTest, CellMoveKeepsTheObjectAddress)
{
    {
        hot::CellValue<Counted_Shell> a([](void* m) { return build_counted(m, 3); });
        Counted_Shell* p = a.get();
        hot::CellValue<Counted_Shell> b(std::move(a));
        EXPECT_EQ(b.get(), p);
        EXPECT_EQ(a.get(), nullptr);
        EXPECT_EQ(b->hp, 3);
        EXPECT_TRUE(b->by_value);
        EXPECT_EQ(g_destroyed, 0);
    }
    EXPECT_EQ(g_destroyed, 1);
    EXPECT_EQ(g_refs_at_death, 0);
}

} // namespace

// The default constructor of the class: the translator specializes value_default.
template <> struct hot::value_default<Counted_Shell>
{
    static Counted_Shell* build(void* mem) { return build_counted(mem, 5); }
};

namespace
{

TEST_F(ValueTest, VectorSizedConstruction)
{
    {
        std::vector<hot::InlineValue<Counted_Shell>> v(3);
        ASSERT_EQ(v.size(), 3u);
        EXPECT_EQ(v[2]->hp, 5);
        EXPECT_EQ(g_ctor_runs, 3);
    }
    EXPECT_EQ(g_destroyed, 3);
    EXPECT_EQ(g_refs_at_death, 0);
}

TEST_F(ValueTest, DefaultCell)
{
    {
        hot::CellValue<Counted_Shell> c;
        EXPECT_EQ(c->hp, 5);
    }
    EXPECT_EQ(g_destroyed, 1);
}

#if defined(HOT_HAS_TASK)
uint32_t g_live = 1;
std::function<void()> g_slot;
int g_ran = 0;

struct SlotGate
{
    bool await_ready() const noexcept { return false; }
    template <class P> void await_suspend(std::coroutine_handle<P> h) const
    {
        g_slot = [h] { hot::detail::resume_frame(h); };
    }
    void await_resume() const noexcept {}
};

// The form of a generated async method with an intrusive hold: hold_this gives null for a value.
hot::Task<int> counted_method_co(hot::detail::TaskOriginData, Counted_Shell* self, [[maybe_unused]] RefPtr<Counted_Shell> hold)
{
    co_await SlotGate{};
    ++g_ran;
    co_return self->hp;
}

// A field of a script class is a CellValue: the reset of the field ends the task of the object.
TEST_F(ValueTest, CellResetEndsTheTasksOfTheObject)
{
    g_ran = 0;
    auto cell = std::make_unique<hot::CellValue<Counted_Shell>>([](void* m) { return build_counted(m, 4); });
    Counted_Shell* self = cell->get();
    hot::Task<int> t = counted_method_co(hot::detail::TaskOriginData{0, &g_live, "Counted::method"}, self,
        hot::hold_this<RefPtr<Counted_Shell>>(self));
    t.resume();
    EXPECT_TRUE(self->has_tasks);
    cell.reset();
    EXPECT_EQ(g_destroyed, 1);
    g_slot();
    ASSERT_TRUE(t.done());
    EXPECT_THROW(t.result(), hot::TaskCancelled);
    EXPECT_EQ(g_ran, 0);
}
#endif

// A native counted class. It is not a shell. It deletes itself when the count goes to 0.
struct Native
{
    int refs = 0;
    int hp;
    int destroyed_before; // the number of destroyed objects when this object starts
    explicit Native(int h = 5)
        : hp(h)
        , destroyed_before(g_destroyed)
    {
        if (h < 0)
            throw std::runtime_error("ctor");
    }
    ~Native()
    {
        g_refs_at_death = refs;
        ++g_destroyed;
    }
    void AddRef() { ++refs; }
    void Release()
    {
        if (--refs == 0)
            delete this;
    }
};

TEST_F(ValueTest, NativeLocalHasCountZeroAtDestruction)
{
    {
        hot::InlineValue<Native> v(hot::native_value<Native>(7));
        EXPECT_EQ(v->hp, 7);
        EXPECT_EQ(static_cast<void*>(v.get()), static_cast<void*>(&v));
        EXPECT_EQ(v->refs, 0); // no owner: a "Release" to 0 would delete the value object
    }
    EXPECT_EQ(g_destroyed, 1);
    EXPECT_EQ(g_refs_at_death, 0);
}

TEST_F(ValueTest, NativeCellMoveKeepsTheObjectAddress)
{
    {
        hot::CellValue<Native> a(hot::native_value<Native>(3));
        Native* p = a.get();
        hot::CellValue<Native> b(std::move(a));
        EXPECT_EQ(b.get(), p);
        EXPECT_EQ(a.get(), nullptr);
        EXPECT_EQ(g_destroyed, 0);
    }
    EXPECT_EQ(g_destroyed, 1);
}

template <class V> void check_native_rebuild(V& v)
{
    void* at = v.get();
    hot::rebuild_value(v, hot::native_value<Native>(hot::kept_value(v->hp))); // reads the old object first
    EXPECT_EQ(v->hp, 7);
    EXPECT_EQ(v->destroyed_before, 1);
    EXPECT_EQ(static_cast<void*>(v.get()), at);
    EXPECT_THROW(hot::rebuild_value(v, hot::native_value<Native>(-1)), std::runtime_error);
    EXPECT_EQ(g_destroyed, 2);
    EXPECT_EQ(v.get(), nullptr);
    hot::rebuild_value(v, hot::native_value<Native>(9));
    EXPECT_EQ(v->hp, 9);
}

TEST_F(ValueTest, NativeRebuildInTheSameStorage)
{
    {
        hot::InlineValue<Native> v(hot::native_value<Native>(7));
        check_native_rebuild(v);
    }
    EXPECT_EQ(g_destroyed, 3);
    g_destroyed = 0;
    {
        hot::CellValue<Native> c(hot::native_value<Native>(7));
        check_native_rebuild(c);
    }
    EXPECT_EQ(g_destroyed, 3);
}

TEST_F(ValueTest, NativeDefaultConstruction)
{
    {
        std::vector<hot::InlineValue<Native>> v(3);
        hot::CellValue<Native> c;
        ASSERT_EQ(v.size(), 3u);
        EXPECT_EQ(v[2]->hp, 5);
        EXPECT_EQ(c->hp, 5);
    }
    EXPECT_EQ(g_destroyed, 4);
    EXPECT_EQ(g_refs_at_death, 0);
}

} // namespace
