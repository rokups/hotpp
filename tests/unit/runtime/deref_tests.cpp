// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hot::deref. The translator writes "a.b" as "hot::deref(a).b".
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

struct Item
{
    int m = 0;
    int get() const { return m; }
};

Item* make_ptr(Item& i)
{
    return &i;
}
Item make_value()
{
    return Item{7};
}

TEST(Deref, PointerGivesTheObject)
{
    Item i{3};
    Item* p = &i;
    EXPECT_EQ(hot::deref(p).m, 3);
    EXPECT_EQ(&hot::deref(p), &i);
}

TEST(Deref, ReferenceGivesTheSameObject)
{
    Item i{4};
    Item& r = i;
    EXPECT_EQ(hot::deref(r).m, 4);
    EXPECT_EQ(&hot::deref(r), &i);
}

TEST(Deref, ValueFromACallWorks)
{
    EXPECT_EQ(hot::deref(make_value()).m, 7);
    EXPECT_EQ(hot::deref(make_value()).get(), 7);
}

TEST(Deref, PointerFromACallWorks)
{
    Item i{5};
    EXPECT_EQ(hot::deref(make_ptr(i)).m, 5);
}

TEST(Deref, AssignmentThroughAPointer)
{
    Item i;
    Item* p = &i;
    hot::deref(p).m = 1;
    EXPECT_EQ(i.m, 1);
}

TEST(Deref, AssignmentThroughAReference)
{
    Item i;
    Item& r = i;
    hot::deref(r).m = 2;
    EXPECT_EQ(i.m, 2);
}

TEST(Deref, PointerLvalueUsesThePointerOverload)
{
    Item i{6};
    Item* p = &i;
    Item*& pr = p;
    const Item* cp = &i;
    static_assert(std::is_same_v<decltype(hot::deref(pr)), Item&>);
    static_assert(std::is_same_v<decltype(hot::deref(cp)), const Item&>);
    static_assert(std::is_same_v<decltype(hot::deref(make_ptr(i))), Item&>);
    EXPECT_EQ(hot::deref(pr).m, 6);
    EXPECT_EQ(hot::deref(cp).m, 6);
}

TEST(Deref, ValueKeepsItsCategory)
{
    Item i;
    const Item ci;
    static_assert(std::is_same_v<decltype(hot::deref(i)), Item&>);
    static_assert(std::is_same_v<decltype(hot::deref(ci)), const Item&>);
    static_assert(std::is_same_v<decltype(hot::deref(make_value())), Item>);
}

// A type that counts its live objects. It shows the lifetime of a temporary.
struct Counted
{
    static inline int live = 0;
    std::vector<int> list{1, 2, 3};
    int n = 9;
    Counted() { ++live; }
    Counted(const Counted& o)
        : list(o.list)
        , n(o.n)
    {
        ++live;
    }
    Counted(Counted&& o) noexcept
        : list(std::move(o.list))
        , n(o.n)
    {
        ++live;
    }
    ~Counted() { --live; }
};

Counted make_counted()
{
    return Counted{};
}

TEST(Deref, ForOverAMemberOfATemporaryKeepsTheTemporaryAlive)
{
    Counted::live = 0;
    int sum = 0;
    int live_in_body = 0;
    for (int a : hot::deref(make_counted()).list)
    {
        sum += a;
        live_in_body = Counted::live;
    }
    EXPECT_EQ(sum, 6);
    EXPECT_EQ(live_in_body, 1);
    EXPECT_EQ(Counted::live, 0);
}

TEST(Deref, ConstReferenceToAMemberOfATemporaryKeepsTheTemporaryAlive)
{
    Counted::live = 0;
    {
        const std::vector<int>& r = hot::deref(make_counted()).list;
        EXPECT_EQ(Counted::live, 1);
        EXPECT_EQ(r.size(), 3u);
        EXPECT_EQ(r[2], 3);
    }
    EXPECT_EQ(Counted::live, 0);
}

TEST(Deref, RvaluePointerStillGivesTheObject)
{
    Item i{8};
    EXPECT_EQ(hot::deref(make_ptr(i)).m, 8);
    EXPECT_EQ(&hot::deref(make_ptr(i)), &i);
}

TEST(Deref, SharedPtrGivesThePointee)
{
    auto p = std::make_shared<Item>(Item{9});
    EXPECT_EQ(hot::deref(p).m, 9);
    EXPECT_EQ(&hot::deref(p), p.get());
    const auto cp = p;
    EXPECT_EQ(&hot::deref(cp), p.get());
}

TEST(Deref, SharedPtrTemporaryGivesThePointee)
{
    auto make = [] { return std::make_shared<Item>(Item{6}); };
    EXPECT_EQ(hot::deref(make()).m, 6);
    EXPECT_EQ(hot::deref(make()).get(), 6);
}

TEST(Deref, AssignmentThroughASharedPtr)
{
    auto p = std::make_shared<Item>();
    hot::deref(p).m = 12;
    EXPECT_EQ(p->m, 12);
}

// An array has no overload that works:"hot::deref(arr)" is deleted. The compiler
// rejects the call, so a test cannot show it. This check shows the same by SFINAE.
template <class T, class = void> struct CanDerefImpl : std::false_type
{
};
template <class T> struct CanDerefImpl<T, std::void_t<decltype(hot::deref(std::declval<T&>()))>> : std::true_type
{
};
template <class T> constexpr bool CanDeref = CanDerefImpl<T>::value;
static_assert(!CanDeref<Item[2]>);
static_assert(CanDeref<Item>);

} // namespace

namespace
{

TEST(AsPtr, HandleGivesThePointer)
{
    auto h = std::make_shared<Item>(Item{8});
    Item* p = hot::as_ptr(h);
    EXPECT_EQ(p, h.get());
    const std::shared_ptr<Item> c = h;
    static_assert(std::is_same_v<decltype(hot::as_ptr(c)), Item*>);
}

TEST(AsPtr, NullHandleGivesNullptr)
{
    std::shared_ptr<Item> h;
    EXPECT_EQ(hot::as_ptr(h), nullptr);
}

TEST(AsPtr, RawPointerPassesThrough)
{
    Item i;
    Item* p = &i;
    EXPECT_EQ(hot::as_ptr(p), &i);
}

// A value lvalue goes to a native "T*" or "const T*" parameter: the address of the lvalue.
TEST(AsPtr, ValueLvalueGivesTheAddress)
{
    Item i;
    EXPECT_EQ(hot::as_ptr(i), &i);
    static_assert(std::is_same_v<decltype(hot::as_ptr(i)), Item*>);
    const Item c;
    static_assert(std::is_same_v<decltype(hot::as_ptr(c)), const Item*>);
    EXPECT_EQ(hot::as_ptr(c), &c);
    int n = 4;
    EXPECT_EQ(hot::as_ptr(n), &n);
    std::vector<Item> v(2);
    EXPECT_EQ(hot::as_ptr(v[1]), &v[1]);
}

struct DerivedItem : Item
{
    int extra = 0;
};

// The cast "(T*)h" of a handle gives the raw pointer. A null handle gives nullptr.
TEST(CastPtr, HandleGivesTheRawPointer)
{
    auto h = std::make_shared<DerivedItem>();
    EXPECT_EQ(hot::cast_ptr<Item*>(h), static_cast<Item*>(h.get()));
    EXPECT_EQ(hot::cast_ptr<DerivedItem*>(h), h.get());
    std::shared_ptr<DerivedItem> n;
    EXPECT_NO_THROW(EXPECT_EQ(hot::cast_ptr<Item*>(n), nullptr));
    EXPECT_NO_THROW(EXPECT_EQ(hot::cast_ptr<DerivedItem*>(n), nullptr));
}

// A handle with only "Get()" (the rbfx SharedPtr form). The translator writes "h.Get()" for the
// option [raw_pointer("Get")], so "cast_ptr" gets the raw pointer.
template <class T> struct GetOnlyHandle
{
    T* p = nullptr;
    T* Get() const { return p; }
};

TEST(CastPtr, RawPointerOfAHandleWithOnlyGetIsNullSafe)
{
    DerivedItem d;
    GetOnlyHandle<DerivedItem> h{&d};
    EXPECT_EQ(hot::cast_ptr<Item*>(h.Get()), static_cast<Item*>(&d));
    GetOnlyHandle<DerivedItem> n;
    EXPECT_NO_THROW(EXPECT_EQ(hot::cast_ptr<Item*>(n.Get()), nullptr));
    static_assert(std::is_same_v<decltype(hot::cast_ptr<Item*>(h.Get())), Item*>);
    Item* q = &d;
    static_assert(std::is_same_v<decltype(hot::cast_ptr<Item*>(q)), Item*>);
}

TEST(AsRef, HandleGivesTheObject)
{
    auto h = std::make_shared<Item>(Item{9});
    EXPECT_EQ(&hot::as_ref(h), h.get());
    static_assert(std::is_same_v<decltype(hot::as_ref(h)), Item&>);
}

TEST(AsRef, NullHandleThrows)
{
    std::shared_ptr<Item> h;
    EXPECT_THROW(hot::as_ref(h), hot::NullReference);
}

// ---- hot::nonnull: the checked unwrap
TEST(NonNull, PointerThrowsOnNull)
{
    Item* p = nullptr;
    EXPECT_THROW(hot::nonnull(p), hot::NullReference);
}

TEST(NonNull, PointerReturnsTheSamePointer)
{
    Item i;
    Item* p = &i;
    EXPECT_EQ(hot::nonnull(p), &i);
    static_assert(std::is_same_v<decltype(hot::nonnull(p)), Item*>);
}

TEST(NonNull, HandleThrowsOnNull)
{
    std::shared_ptr<Item> h;
    EXPECT_THROW(hot::nonnull(h), hot::NullReference);
    EXPECT_THROW(hot::nonnull(std::shared_ptr<Item>()), hot::NullReference);
}

TEST(NonNull, HandleReturnsAReferenceForAnLvalue)
{
    auto h = std::make_shared<Item>(Item{4});
    auto& r = hot::nonnull(h);
    EXPECT_EQ(&r, &h);
    static_assert(std::is_same_v<decltype(hot::nonnull(h)), std::shared_ptr<Item>&>);
}

TEST(NonNull, HandleReturnsAValueForAnRvalue)
{
    auto h = hot::nonnull(std::make_shared<Item>(Item{6}));
    EXPECT_EQ(h->m, 6);
    static_assert(std::is_same_v<decltype(hot::nonnull(std::make_shared<Item>())), std::shared_ptr<Item>>);
}

TEST(NonNull, OptionalThrowsWhenEmpty)
{
    std::optional<int> o;
    EXPECT_THROW(hot::nonnull(o), hot::NullReference);
    EXPECT_THROW(hot::nonnull(std::optional<int>()), hot::NullReference);
}

TEST(NonNull, OptionalGivesTheValue)
{
    std::optional<int> o = 5;
    EXPECT_EQ(&hot::nonnull(o), &*o);
    EXPECT_EQ(hot::nonnull(std::optional<int>(8)), 8);
    static_assert(std::is_same_v<decltype(hot::nonnull(o)), int&>);
}

TEST(NonNull, ThrowsWithRuntimeChecksOff)
{
    // The test is not under HOT_RUNTIME_CHECKS: the script asks for it. The message names the unwrap.
    Item* p = nullptr;
    try
    {
        hot::nonnull(p);
        FAIL() << "no exception";
    }
    catch (const hot::NullReference& e)
    {
        EXPECT_NE(std::string(e.what()).find("checked unwrap"), std::string::npos);
    }
}

// ---- hot::nonnull(x, msg): the explicit non-null assertion "x!"
template <class F> std::string null_message(F&& f)
{
    try
    {
        f();
    }
    catch (const hot::NullReference& e)
    {
        return e.what();
    }
    return "no exception";
}

TEST(NonNullMsg, PointerThrowsWithTheMessage)
{
    Item* p = nullptr;
    EXPECT_EQ(null_message([&] { hot::nonnull(p, "a.hot:3: 'p' is null"); }), "a.hot:3: 'p' is null");
}

TEST(NonNullMsg, PointerPassesThrough)
{
    Item i;
    Item* p = &i;
    EXPECT_EQ(hot::nonnull(p, "m"), &i);
    static_assert(std::is_same_v<decltype(hot::nonnull(p, "m")), Item*>);
}

TEST(NonNullMsg, HandleThrowsWithTheMessage)
{
    std::shared_ptr<Item> h;
    EXPECT_EQ(null_message([&] { hot::nonnull(h, "msg h"); }), "msg h");
    EXPECT_EQ(null_message([&] { hot::nonnull(std::shared_ptr<Item>(), "msg r"); }), "msg r");
}

TEST(NonNullMsg, HandlePassesThrough)
{
    auto h = std::make_shared<Item>(Item{4});
    EXPECT_EQ(&hot::nonnull(h, "m"), &h);
    static_assert(std::is_same_v<decltype(hot::nonnull(h, "m")), std::shared_ptr<Item>&>);
    auto v = hot::nonnull(std::make_shared<Item>(Item{6}), "m");
    EXPECT_EQ(v->m, 6);
    static_assert(std::is_same_v<decltype(hot::nonnull(std::make_shared<Item>(), "m")), std::shared_ptr<Item>>);
}

TEST(NonNullMsg, OptionalThrowsWithTheMessage)
{
    std::optional<int> o;
    EXPECT_EQ(null_message([&] { hot::nonnull(o, "msg o"); }), "msg o");
    EXPECT_EQ(null_message([&] { hot::nonnull(std::optional<int>(), "msg r"); }), "msg r");
    const std::optional<int> c;
    EXPECT_EQ(null_message([&] { hot::nonnull(c, "msg c"); }), "msg c");
}

TEST(NonNullMsg, OptionalPassesThrough)
{
    std::optional<int> o = 5;
    EXPECT_EQ(&hot::nonnull(o, "m"), &*o);
    EXPECT_EQ(hot::nonnull(std::optional<int>(8), "m"), 8);
    static_assert(std::is_same_v<decltype(hot::nonnull(o, "m")), int&>);
}

TEST(CastPtr, SameTypeKeepsNull)
{
    Item i;
    Item* p = &i;
    EXPECT_EQ(hot::cast_ptr<Item*>(p), &i);
    Item* n = nullptr;
    EXPECT_NO_THROW(EXPECT_EQ(hot::cast_ptr<Item*>(n), nullptr));
}

TEST(CastPtr, OtherTypeIsTheCCast)
{
    Item i;
    const Item* c = &i;
    EXPECT_EQ(hot::cast_ptr<Item*>(c), &i);
    const Item* n = nullptr;
    EXPECT_EQ(hot::cast_ptr<Item*>(n), nullptr);
    EXPECT_EQ(hot::cast_ptr<void*>(&i), static_cast<void*>(&i));
}

// ---- hot::safe_access: "a?.b" and "a?.f(x)" in an expression
struct Node
{
    int v = 3;
    Node* next = nullptr;
    std::shared_ptr<Node> owner;
};

TEST(SafeAccess, ValueMemberBecomesAnOptional)
{
    Node n;
    Node* p = &n;
    auto r = hot::safe_access(p, [&](auto&& s) { return hot::deref(s).v; });
    static_assert(std::is_same_v<decltype(r), std::optional<int>>);
    ASSERT_TRUE(r);
    EXPECT_EQ(*r, 3);
    Node* null = nullptr;
    EXPECT_FALSE(hot::safe_access(null, [&](auto&& s) { return hot::deref(s).v; }));
}

// "a?.b" on the optional of a handle tests both levels: an empty optional and a null handle give null.
TEST(SafeAccess, OptionalOfAHandleTestsBothLevels)
{
    const auto get = [](auto&& s) { return hot::deref(hot::nonnull(s)).v; };
    std::optional<std::shared_ptr<Node>> o = std::make_shared<Node>();
    ASSERT_TRUE(hot::safe_access(o, get));
    EXPECT_EQ(*hot::safe_access(o, get), 3);
    o = std::shared_ptr<Node>();
    EXPECT_FALSE(hot::safe_access(o, get));
    o.reset();
    EXPECT_FALSE(hot::safe_access(o, get));
}

TEST(SafeAccess, PointerMemberKeepsItsType)
{
    Node a, b;
    a.next = &b;
    Node* p = &a;
    auto r = hot::safe_access(p, [&](auto&& s) { return hot::deref(s).next; });
    static_assert(std::is_same_v<decltype(r), Node*>);
    EXPECT_EQ(r, &b);
    Node* null = nullptr;
    EXPECT_EQ(hot::safe_access(null, [&](auto&& s) { return hot::deref(s).next; }), nullptr);
}

TEST(SafeAccess, HandleReceiverAndHandleMember)
{
    auto a = std::make_shared<Node>();
    a->owner = std::make_shared<Node>();
    auto r = hot::safe_access(a, [&](auto&& s) { return hot::deref(s).owner; });
    static_assert(std::is_same_v<decltype(r), std::shared_ptr<Node>>);
    EXPECT_EQ(r, a->owner);
    std::shared_ptr<Node> none;
    EXPECT_EQ(hot::safe_access(none, [&](auto&& s) { return hot::deref(s).owner; }), nullptr);
}

TEST(SafeAccess, ChainOfTwoSafeAccesses)
{
    Node a, b;
    a.next = &b;
    b.v = 9;
    auto get_v = [&](auto&& s) { return hot::deref(s).v; };
    auto get_next = [&](auto&& s) { return hot::deref(s).next; };
    Node* p = &a;
    auto r = hot::safe_access(hot::safe_access(p, get_next), get_v);
    ASSERT_TRUE(r);
    EXPECT_EQ(*r, 9);
    Node* null = nullptr;
    EXPECT_FALSE(hot::safe_access(hot::safe_access(null, get_next), get_v));
    Node c;
    Node* q = &c; // c.next is null
    EXPECT_FALSE(hot::safe_access(hot::safe_access(q, get_next), get_v));
}

TEST(SafeAccess, VoidCallRunsOnlyWhenNotNull)
{
    Node n;
    Node* p = &n;
    int calls = 0;
    hot::safe_access(p, [&](auto&&) { ++calls; });
    Node* null = nullptr;
    hot::safe_access(null, [&](auto&&) { ++calls; });
    EXPECT_EQ(calls, 1);
}

TEST(SafeAccess, OptionalReceiver)
{
    std::optional<Node> o = Node{};
    auto r = hot::safe_access(o, [&](auto&& s) { return hot::deref(s).v; });
    ASSERT_TRUE(r);
    std::optional<Node> e;
    EXPECT_FALSE(hot::safe_access(e, [&](auto&& s) { return hot::deref(s).v; }));
}

TEST(SafeAccess, ReceiverIsReadOnce)
{
    int reads = 0;
    Node n;
    auto make = [&]() -> Node* { ++reads; return &n; };
    auto r = hot::safe_access(make(), [&](auto&& s) { return hot::deref(s).v; });
    EXPECT_TRUE(r);
    EXPECT_EQ(reads, 1);
}

// std::unique_ptr has a contract: an empty one throws before the member access (design 03).
TEST(Deref, UniquePtrGivesTheObjectAndTestsNull)
{
    struct Box
    {
        int n = 4;
    };
    auto u = std::make_unique<Box>();
    EXPECT_EQ(hot::deref(u).n, 4);
    hot::deref(u).n = 5;
    EXPECT_EQ(u->n, 5);
    EXPECT_EQ(hot::star(u).n, 5);
    EXPECT_EQ(hot::deref(std::make_unique<Box>()).n, 4);
    std::unique_ptr<Box> empty;
    EXPECT_THROW(hot::deref(empty), hot::NullReference);
    EXPECT_THROW(hot::star(empty), hot::NullReference);
    EXPECT_THROW(hot::deref(std::unique_ptr<Box>()), hot::NullReference);
}

} // namespace
