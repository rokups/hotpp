// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hot::Iter, the run-time guard of a "foreach" loop, and hot::Elem, the guard of a "ref"
// local (foreach.h).
#include "hot/runtime/foreach.h"

#include <gtest/gtest.h>

#include <array>
#include <deque>
#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

static_assert(hot::detail::is_indexed<std::vector<int>>::value);
static_assert(hot::detail::is_indexed<int[3]>::value);
static_assert(hot::detail::is_indexed<const std::string>::value);
static_assert(!hot::detail::is_indexed<std::map<int, int>>::value);
static_assert(hot::detail::is_unique_keyed<std::map<int, int>>::value);
static_assert(hot::detail::is_unique_keyed<std::set<int>>::value);
static_assert(!hot::detail::is_unique_keyed<std::multimap<int, int>>::value);

template <class C> std::vector<int> walk(C& c)
{
    std::vector<int> out;
    for (auto i = hot::iter(c); i.next();)
        out.push_back(i.ref());
    return out;
}

TEST(Foreach, VectorWalksAndWritesElements)
{
    std::vector<int> xs{1, 2, 3};
    for (auto i = hot::iter(xs); i.next();)
        i.ref() *= 10;
    EXPECT_EQ(xs, (std::vector<int>{10, 20, 30}));
    EXPECT_EQ(walk(xs), (std::vector<int>{10, 20, 30}));
}

TEST(Foreach, VectorPushBackThrows)
{
    std::vector<int> xs{1, 2, 3};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(xs); i.next();)
                xs.push_back(i.ref());
        },
        hot::ContainerChanged);
}

TEST(Foreach, RefAfterPushBackThrows)
{
    std::vector<int> xs{1, 2, 3};
    auto i = hot::iter(xs);
    ASSERT_TRUE(i.next());
    xs.push_back(4);
    EXPECT_THROW(i.ref() = 2, hot::ContainerChanged);
}

TEST(Foreach, EraseClearAndAssignThrow)
{
    std::vector<int> xs{1, 2, 3};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(xs); i.next();)
                xs.erase(xs.begin());
        },
        hot::ContainerChanged);
    xs = {1, 2, 3};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(xs); i.next();)
                xs.clear();
        },
        hot::ContainerChanged);
    xs = {1, 2, 3};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(xs); i.next();)
                xs = std::vector<int>(4, 1);
        },
        hot::ContainerChanged);
}

TEST(Foreach, SameSizeMoveAssignIsSafe)
{
    // A move assignment gives a new buffer. The index walk reads the new elements.
    std::vector<int> xs{1, 2, 3};
    std::vector<int> seen;
    for (auto i = hot::iter(xs); i.next();)
    {
        seen.push_back(i.ref());
        xs = std::vector<int>{7, 8, 9};
    }
    EXPECT_EQ(seen, (std::vector<int>{1, 8, 9}));
}

TEST(Foreach, StringAndArray)
{
    std::string s = "ab";
    std::string out;
    for (auto i = hot::iter(s); i.next();)
        out += i.ref();
    EXPECT_EQ(out, "ab");
    EXPECT_THROW(
        {
            for (auto i = hot::iter(s); i.next();)
                s += 'c';
        },
        hot::ContainerChanged);
    int a[3] = {1, 2, 3};
    EXPECT_EQ(walk(a), (std::vector<int>{1, 2, 3}));
    std::array<int, 2> b{4, 5};
    EXPECT_EQ(walk(b), (std::vector<int>{4, 5}));
}

TEST(Foreach, MapWalksAndWritesValues)
{
    std::map<int, int> m{{1, 10}, {2, 20}};
    for (auto i = hot::iter(m); i.next();)
        i.ref().second += 1;
    EXPECT_EQ(m.at(1), 11);
    EXPECT_EQ(m.at(2), 21);
}

TEST(Foreach, MapInsertEraseThrows)
{
    std::map<int, int> m{{1, 10}, {2, 20}};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(m); i.next();)
                m[i.ref().first + 100] = 0;
        },
        hot::ContainerChanged);
    m = {{1, 10}, {2, 20}};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(m); i.next();)
                m.erase(i.ref().first);
        },
        hot::ContainerChanged);
}

TEST(Foreach, MapEraseCurrentAndInsertSameSizeThrows)
{
    // The size does not change. The key of the current element is gone: no old iterator is used.
    std::map<int, int> m{{1, 10}, {2, 20}};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(m); i.next();)
            {
                const int k = i.ref().first;
                m.erase(k);
                m[k + 100] = 0;
            }
        },
        hot::ContainerChanged);
}

TEST(Foreach, UnorderedMapRehashThrows)
{
    std::unordered_map<int, int> m{{1, 10}};
    EXPECT_THROW(
        {
            for (auto i = hot::iter(m); i.next();)
            {
                m.erase(i.ref().first);
                m.rehash(m.bucket_count() * 8 + 64);
                m[5] = 1;
            }
        },
        hot::ContainerChanged);
}

TEST(Foreach, SetWalks)
{
    std::set<int> s{3, 1, 2};
    std::vector<int> out;
    for (auto i = hot::iter(s); i.next();)
        out.push_back(i.ref());
    EXPECT_EQ(out, (std::vector<int>{1, 2, 3}));
}

TEST(Foreach, TemporaryListIsKept)
{
    std::vector<int> out;
    for (auto i = hot::iter(std::list<int>{1, 2}); i.next();)
        out.push_back(i.ref());
    EXPECT_EQ(out, (std::vector<int>{1, 2}));
}

TEST(Foreach, PathIsEvaluatedAtEachStep)
{
    std::vector<std::vector<int>> rows{{1, 2}, {3}};
    int steps = 0;
    EXPECT_THROW(
        {
            for (auto i = hot::iter_path([&]() -> decltype(auto) { return (rows[0]); }); i.next();)
            {
                ++steps;
                rows.push_back({}); // the outer buffer moves: the old address of rows[0] is not used
            }
        },
        hot::ContainerChanged);
    EXPECT_EQ(steps, 1);
}

TEST(Foreach, EnumerateGivesIndexAndElement)
{
    std::vector<int> xs{5, 6};
    std::vector<std::size_t> idx;
    for (auto i = hot::iter(xs); i.next();)
    {
        idx.push_back(i.index());
        i.item().second += 1;
    }
    EXPECT_EQ(idx, (std::vector<std::size_t>{0, 1}));
    EXPECT_EQ(xs, (std::vector<int>{6, 7}));
    EXPECT_THROW(
        {
            for (auto i = hot::iter(xs); i.next();)
                xs.push_back(0);
        },
        hot::ContainerChanged);
}

TEST(Foreach, Text)
{
    EXPECT_STREQ(hot::ContainerChanged().what(), "container changed during foreach");
    EXPECT_TRUE((std::is_base_of_v<hot::ScriptError, hot::ContainerChanged>));
}

struct Pair
{
    int x = 1, y = 2;
};
struct Empty
{
};
// Its operator& gives no address.
struct Odd
{
    int v = 3;
    void operator&() const = delete;
};
// An index operator with no "size()".
struct NoSize
{
    int v[3] = {1, 2, 3};
    int& operator[](std::size_t i) { return v[i]; }
};

TEST(Elem, ReadsAndWritesTheElement)
{
    std::vector<Pair> xs(3);
    std::size_t i = 1;
    auto g = hot::elem<hot::Step::Index>(xs, i);
    auto& r = g.ref().y;
    i = 0; // the index runs one time
    g(r) = 9;
    EXPECT_EQ(xs[1].y, 9);
    const auto& c = g.ref().x;
    static_assert(std::is_same_v<decltype(g(c)), const int&>);
    EXPECT_EQ(g(c), 1);
}

TEST(Elem, ReallocationWithTheSameSizeGivesTheNewElement)
{
    std::vector<Pair> xs(3);
    auto g = hot::elem<hot::Step::Index>(xs, 2);
    auto& r = g.ref().y;
    xs.reserve(1000);
    g(r) = 7;
    EXPECT_EQ(xs[2].y, 7);
    xs = std::vector<Pair>(3); // another buffer
    EXPECT_EQ(g(r), 2);
}

TEST(Elem, AChangeOfTheSizeThrows)
{
    std::vector<int> xs{1, 2, 3};
    auto g = hot::elem<hot::Step::Index>(xs, 0);
    auto f = hot::elem<hot::Step::Front>(xs);
    auto b = hot::elem<hot::Step::Back>(xs);
    auto a = hot::elem<hot::Step::At>(xs, 1);
    auto &r = g.ref(), &q = f.ref(), &s = b.ref(), &t = a.ref();
    EXPECT_EQ(g(r) + f(q) + b(s) + a(t), 1 + 1 + 3 + 2);
    xs.clear();
    xs.shrink_to_fit();
    EXPECT_THROW(g(r) = 1, hot::ContainerChanged);
    EXPECT_THROW(f(q) = 1, hot::ContainerChanged);
    EXPECT_THROW(b(s) = 1, hot::ContainerChanged);
    EXPECT_THROW(a(t) = 1, hot::ContainerChanged);
    try
    {
        g(r) = 1;
    }
    catch (const hot::ScriptError& e)
    {
        EXPECT_STREQ(e.what(), "container changed while a 'ref' is in use");
    }
}

TEST(Elem, TheStepHasItsOwnErrors)
{
    std::vector<int> xs;
    std::map<std::string, int> m;
    EXPECT_THROW(hot::elem<hot::Step::Index>(xs, 0), hot::IndexOutOfRange);
    EXPECT_THROW(hot::elem<hot::Step::Front>(xs), hot::IndexOutOfRange);
    EXPECT_THROW(hot::elem<hot::Step::Index>(m, "a"), hot::KeyNotFound);
    EXPECT_THROW(hot::elem<hot::Step::At>(m, "a"), hot::KeyNotFound);
    EXPECT_TRUE(m.empty());
}

template <class M> void map_case()
{
    M m;
    m["a"] = 1;
    auto g = hot::elem<hot::Step::Index>(m, "a");
    auto& r = g.ref();
    for (int i = 0; i < 1000; ++i)
        m[std::to_string(i)] = i; // a map keeps its elements in place
    g(r) = 5;
    EXPECT_EQ(m["a"], 5);
    m.erase("a");
    EXPECT_THROW(g(r) = 6, hot::ContainerChanged);
}
TEST(Elem, MapFindsTheKeyAgain)
{
    map_case<std::map<std::string, int>>();
    map_case<std::unordered_map<std::string, int>>();
}

// Growth keeps the elements of a deque and a list in place, so it is a correct script.
TEST(Elem, DequeAndListKeepTheElement)
{
    std::deque<int> d{1, 2, 3};
    auto g = hot::elem<hot::Step::Index>(d, 1);
    auto& r = g.ref();
    std::list<int> l{4, 5};
    auto f = hot::elem<hot::Step::Front>(l);
    auto b = hot::elem<hot::Step::Back>(l);
    auto &q = f.ref(), &s = b.ref();
    for (int i = 0; i < 1000; ++i)
    {
        d.push_front(0);
        d.push_back(0);
        l.push_front(0);
        l.push_back(0);
    }
    g(r) = 20;
    f(q) = 40;
    b(s) = 50;
    EXPECT_EQ(d[1001], 20);
    EXPECT_EQ(*std::next(l.begin(), 1000), 40);
    EXPECT_EQ(*std::next(l.begin(), 1001), 50);
    d.clear();
    d.shrink_to_fit();
    l.erase(std::next(l.begin(), 1000));
    EXPECT_THROW(g(r) = 1, hot::ContainerChanged);
    EXPECT_THROW(f(q) = 1, hot::ContainerChanged);
    EXPECT_EQ(b(s), 50);
}

TEST(Elem, NestedElement)
{
    std::vector<std::vector<Pair>> rows(2, std::vector<Pair>(2));
    auto g = hot::elem<hot::Step::Index>(rows, 1);
    auto h = hot::elem_path<hot::Step::Index>([&]() -> decltype(auto) { return (g.ref()); }, 1);
    auto& r = h.ref();
    auto s = hot::elem_path<hot::Step::Same>([&]() -> decltype(auto) { return (h(r)); });
    auto& q = s.ref().y;
    s(q) = 8;
    EXPECT_EQ(rows[1][1].y, 8);
    rows[1].reserve(100);
    s(q) = 9;
    EXPECT_EQ(rows[1][1].y, 9);
    rows.push_back({});
    EXPECT_THROW(h(r).x = 1, hot::ContainerChanged);
    EXPECT_THROW(s(q) = 1, hot::ContainerChanged);
}

TEST(Elem, OtherElementsAndContainers)
{
    std::vector<Empty> e(2);
    auto ge = hot::elem<hot::Step::Index>(e, 1);
    EXPECT_EQ(std::addressof(ge(ge.ref())), e.data() + 1);
    std::vector<Odd> o(2);
    auto go = hot::elem<hot::Step::Index>(o, 1);
    auto& ro = go.ref();
    EXPECT_EQ(go(ro).v, 3);
    int plain[3] = {1, 2, 3};
    auto gp = hot::elem<hot::Step::Index>(plain, 2);
    auto& rp = gp.ref();
    gp(rp) = 4;
    EXPECT_EQ(plain[2], 4);
    const std::array<int, 2> a{5, 6};
    auto ga = hot::elem<hot::Step::Index>(a, 1);
    EXPECT_EQ(ga(ga.ref()), 6);
    std::string text = "ab";
    auto gt = hot::elem<hot::Step::Index>(text, 1);
    auto& rt = gt.ref();
    gt(rt) = 'c';
    EXPECT_EQ(text, "ac");
    // No guard: a proxy element, and a container with no size.
    std::vector<bool> bits{true, false};
    auto gb = hot::elem<hot::Step::Index>(bits, 0);
    const auto& rb = gb.ref();
    EXPECT_TRUE(gb(rb));
    NoSize n;
    auto gn = hot::elem<hot::Step::Index>(n, 1);
    auto& rn = gn.ref();
    gn(rn) = 7;
    EXPECT_EQ(n.v[1], 7);
}

// The iteration of a native container can give pairs or values: then the guard compares the size only.
struct Registry
{
    std::vector<std::pair<std::string, int>> v;
    std::size_t size() const { return v.size(); }
    auto begin() { return v.begin(); }
    auto end() { return v.end(); }
    int& operator[](std::size_t i) { return v[i].second; }
};
struct ByValue
{
    struct It
    {
        int* p;
        int operator*() const { return *p; }
        It& operator++() { return ++p, *this; }
        bool operator!=(const It& o) const { return p != o.p; }
    };
    std::vector<int> v;
    std::size_t size() const { return v.size(); }
    It begin() { return {v.data()}; }
    It end() { return {v.data() + v.size()}; }
    int& operator[](std::size_t i) { return v[i]; }
};
TEST(Elem, IterationOfPairsOrValues)
{
    Registry r{{{"a", 1}}};
    auto gr = hot::elem<hot::Step::Index>(r, 0);
    auto& x = gr.ref();
    r.v.reserve(100);
    gr(x) = 2;
    EXPECT_EQ(r.v[0].second, 2);
    r.v.clear();
    EXPECT_THROW(gr(x) = 1, hot::ContainerChanged);
    ByValue p{{1}};
    auto gp = hot::elem<hot::Step::Index>(p, 0);
    auto& y = gp.ref();
    p.v.reserve(100);
    gp(y) = 3;
    EXPECT_EQ(p.v[0], 3);
    p.v.clear();
    EXPECT_THROW(gp(y) = 1, hot::ContainerChanged);
}

// The guard has no copy of the text of a view key, so such a map has no guard.
TEST(Elem, MapWithAViewKeyHasNoGuard)
{
    const std::string name = "a key that is longer than the small buffer";
    std::map<std::string_view, int> m{{name, 1}, {"b", 2}};
    auto g = hot::elem<hot::Step::Index>(m, std::string(name)); // the text of this key is a temporary
    auto& r = g.ref();
    m.erase("b");
    g(r) = 5;
    EXPECT_EQ(m[name], 5);
    std::map<std::array<int, 2>, int> owned{{{1, 2}, 3}}; // an array is not a view
    auto go = hot::elem<hot::Step::Index>(owned, std::array<int, 2>{1, 2});
    auto& ro = go.ref();
    owned.clear();
    EXPECT_THROW(go(ro) = 1, hot::ContainerChanged);
}

// A place behind a raw pointer in the element is not a part of the element: it stays.
TEST(Elem, ATargetOutsideTheElementStays)
{
    int far = 1;
    std::vector<int*> xs{&far};
    auto g = hot::elem<hot::Step::Index>(xs, 0);
    auto& r = *g.ref();
    xs.clear();
    g(r) = 2;
    EXPECT_EQ(far, 2);
}

} // namespace
