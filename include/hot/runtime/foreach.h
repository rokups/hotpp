// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The run-time guard of a "foreach" loop (doc/statements-errors.md, "Change of a container in a
// foreach"). The translator writes
//     for (auto __i = hot::iter(c); __i.next();) { auto& x = __i.ref(); ... }
// A change of the shape of the container during the loop gives hot::ContainerChanged. It never
// gives undefined behavior. The guard has three kinds:
//  - An indexed container (an array, std::vector, std::string, a span): the guard walks an index.
//    "next()" and "ref()" compare the address and the size with the values at the loop start.
//  - A container with unique keys (std::map, std::unordered_map, std::set): the guard keeps a copy
//    of the current key. "next()" and "ref()" find the key again. They do not use an old iterator.
//  - A temporary range (the result of a call): the body cannot name it, so the guard walks it
//    with a plain iterator.
// A named range of a different kind (std::list, std::multimap) is a compile error.
// "hot::iter_path(getter)" evaluates the range again at each step: the range is a checked path
// (an element of a container, a field behind a handle). "hot::iter_root(root, getter)" keeps a
// temporary root alive and does the same. "index()" and "item()" are the forms of
// "enumerate(c)".
//
// hot::Elem is the guard of a "ref" or "out" local that names a container element. The translator
// writes
//     auto __el0 = hot::elem<hot::Step::Index>(c, i);
//     auto& r = __el0.ref();
// and "__el0(r)" for each use of "r". See Elem.
#pragma once
#include "hot/runtime/container_ops.h"
#include "hot/runtime/deref.h"
#include "hot/runtime/errors.h"
#include "hot/runtime/hidden.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace hot
{
namespace detail
{

template <class C, class = void> struct has_size : std::false_type
{
};
template <class C> struct has_size<C, std::void_t<decltype(std::size(std::declval<C&>()))>> : std::true_type
{
};

template <class C> using begin_t = decltype(std::begin(std::declval<C&>()));

template <class C, class = void> struct is_indexed : std::false_type
{
};
template <class C>
struct is_indexed<C,
    std::void_t<decltype(std::size(std::declval<C&>())), decltype(std::declval<C&>()[std::size_t{}]),
        typename std::iterator_traits<begin_t<C>>::iterator_category>>
    : std::is_base_of<std::random_access_iterator_tag, typename std::iterator_traits<begin_t<C>>::iterator_category>
{
};

// A container with unique keys: "insert(value)" gives a pair (iterator, bool).
template <class C, class = void> struct is_unique_keyed : std::false_type
{
};
template <class C>
struct is_unique_keyed<C,
    std::void_t<typename C::key_type, decltype(std::declval<C&>().find(std::declval<const typename C::key_type&>())),
        decltype(std::declval<C&>().insert(std::declval<const typename C::value_type&>()).second)>> : std::true_type
{
};

template <class C, class = void> struct has_buckets : std::false_type
{
};
template <class C>
struct has_buckets<C, std::void_t<decltype(std::declval<const C&>().bucket_count())>> : std::true_type
{
};

template <class C, class V> HOT_HIDDEN const auto& key_of(const V& v)
{
    if constexpr (std::is_same_v<std::remove_cv_t<typename C::key_type>, std::remove_cv_t<V>>)
        return v;
    else
        return v.first;
}

template <class R> struct RefSource
{
    R& r;
    HOT_HIDDEN R& get() { return r; }
};
template <class V> struct OwnSource
{
    V v;
    HOT_HIDDEN V& get() { return v; }
};
template <class G> struct PathSource
{
    G g;
    HOT_HIDDEN decltype(auto) get() { return g(); }
};

template <class S> struct is_own : std::false_type
{
};
template <class V> struct is_own<OwnSource<V>> : std::true_type
{
};

template <class T> struct dependent_false : std::false_type
{
};

} // namespace detail

template <class S> class Iter
{
    using C = std::remove_reference_t<decltype(std::declval<S&>().get())>;
    using P = std::remove_const_t<C>;
    using It = detail::begin_t<C>;
    static constexpr bool kOwned = detail::is_own<S>::value;
    static constexpr bool kIndexed = detail::is_indexed<C>::value;
    static constexpr bool kKeyed = !kIndexed && detail::is_unique_keyed<P>::value;
    static constexpr bool kChecked = kIndexed || kKeyed; // the address and the size are compared
    static_assert(kOwned || kChecked,
        "foreach over this container needs an index or a unique key; copy the elements to a std.vector first");

    struct NoKey
    {
    };
    template <class Q, bool K> struct KeyOf
    {
        using type = NoKey;
    };
    template <class Q> struct KeyOf<Q, true>
    {
        using type = std::remove_cv_t<typename Q::key_type>;
    };
    using Key = typename KeyOf<P, kKeyed>::type;

public:
    HOT_HIDDEN explicit Iter(S s)
        : s_(std::move(s))
    {
        C& c = s_.get();
        addr_ = std::addressof(c);
        if constexpr (kChecked)
            size_ = std::size(c);
        if constexpr (kKeyed && detail::has_buckets<P>::value)
            buckets_ = c.bucket_count();
    }

    // Goes to the next element. False at the end.
    HOT_HIDDEN bool next()
    {
        C& c = checked();
        if (started_)
            ++n_;
        if constexpr (kIndexed)
        {
            started_ = true;
            return n_ < size_;
        }
        else if constexpr (kKeyed)
        {
            if (!started_)
            {
                it_ = std::begin(c);
            }
            else
            {
                it_ = c.find(*key_);
                if (it_ == std::end(c))
                    throw ContainerChanged();
                ++it_;
            }
            started_ = true;
            if (it_ == std::end(c))
                return false;
            key_.emplace(detail::key_of<P>(*it_));
            return true;
        }
        else
        {
            if (!started_)
                it_ = std::begin(c);
            else
                ++it_;
            started_ = true;
            return it_ != std::end(c);
        }
    }

    // The current element, after the same test as "next()".
    HOT_HIDDEN decltype(auto) ref()
    {
        C& c = checked();
        if constexpr (kIndexed)
            return c[n_];
        else if constexpr (kKeyed)
        {
            auto it = c.find(*key_);
            if (it == std::end(c))
                throw ContainerChanged();
            return *it;
        }
        else
            return *it_;
    }

    // The current element right after "next()", with no user code between: the copy of a "var"
    // loop. "next()" did the test. A keyed container does not find the key again.
    HOT_HIDDEN decltype(auto) current()
    {
        if constexpr (kKeyed)
            return *it_;
        else
            return ref();
    }

    // The index of the current element: the "i" of "foreach (var (i, x) in enumerate(c))".
    HOT_HIDDEN std::size_t index() const { return n_; }

    // The item of "enumerate(c)": the index and a reference to the element.
    HOT_HIDDEN auto item() { return std::pair<std::size_t, decltype(ref())>(n_, ref()); }

private:

    HOT_HIDDEN C& checked()
    {
        C& c = s_.get();
        if constexpr (kChecked)
        {
            if (std::addressof(c) != addr_ || std::size(c) != size_)
                throw ContainerChanged();
            if constexpr (kKeyed && detail::has_buckets<P>::value)
                if (c.bucket_count() != buckets_)
                    throw ContainerChanged();
        }
        return c;
    }

    S s_;
    const void* addr_ = nullptr;
    std::size_t size_ = 0;
    std::size_t buckets_ = 0;
    std::size_t n_ = 0; // the index of the current element
    bool started_ = false;
    std::conditional_t<kIndexed, char, It> it_{};
    std::conditional_t<kKeyed, std::optional<Key>, char> key_{};
};

// A range with a simple root (a local, a parameter, a field of "this"): it cannot move during the
// loop. An lvalue binds by reference. A temporary is kept in the guard.
template <class R> HOT_HIDDEN auto iter(R&& r)
{
    if constexpr (std::is_lvalue_reference_v<R>)
        return Iter<detail::RefSource<std::remove_reference_t<R>>>(
            detail::RefSource<std::remove_reference_t<R>>{r});
    else
        return Iter<detail::OwnSource<std::remove_cv_t<R>>>(detail::OwnSource<std::remove_cv_t<R>>{std::move(r)});
}

// A range with a call or a "new" at the root ("this.Make().items"). The source keeps the root
// value alive and evaluates the path from the root again at each step.
template <class V, class G> struct RootSource
{
    V v;
    G g;
    HOT_HIDDEN decltype(auto) get() { return g(v); }
};

template <class V, class G> HOT_HIDDEN auto iter_root(V&& root, G g)
{
    using R = decltype(g(root));
    if constexpr (std::is_lvalue_reference_v<R>)
        return Iter<RootSource<V, G>>(RootSource<V, G>{std::forward<V>(root), std::move(g)});
    else
        return Iter<detail::OwnSource<std::remove_cv_t<std::remove_reference_t<R>>>>(
            detail::OwnSource<std::remove_cv_t<std::remove_reference_t<R>>>{g(root)});
}

// A range that is a checked path: "get()" evaluates the path again at each step.
template <class G> HOT_HIDDEN auto iter_path(G g)
{
    using R = decltype(g());
    if constexpr (std::is_lvalue_reference_v<R>)
        return Iter<detail::PathSource<G>>(detail::PathSource<G>{std::move(g)});
    else
        return Iter<detail::OwnSource<std::remove_cv_t<std::remove_reference_t<R>>>>(
            detail::OwnSource<std::remove_cv_t<std::remove_reference_t<R>>>{g()});
}

// The step from a container to its element: "c[i]", "c.at(i)", "c.front()", "c.back()". "Same": the
// place is an element that another guard gives ("ref var q = r.x" of a "ref" local "r").
enum class Step
{
    Index,
    At,
    Front,
    Back,
    Same
};

namespace detail
{

template <class C, class = void> struct has_data : std::is_array<C>
{
};
template <class C> struct has_data<C, std::void_t<decltype(std::declval<C&>().data())>> : std::true_type
{
};
// True when the iteration gives the elements "E&" themselves, not pairs or values.
template <class C, class E, class = void> struct iterates : std::false_type
{
};
template <class C, class E>
struct iterates<C, E, std::void_t<decltype(*std::declval<begin_t<C>>())>>
    : std::is_same<decltype(*std::declval<begin_t<C>>()), E&>
{
};
// A view (std::string_view) gives the same "data()" when it is const. A std::array does not.
template <class K, class = void> struct is_view_key : std::false_type
{
};
template <class K>
struct is_view_key<K,
    std::enable_if_t<std::is_trivially_copyable_v<K>, std::void_t<decltype(std::declval<K&>().data())>>>
    : std::is_same<decltype(std::declval<K&>().data()), decltype(std::declval<const K&>().data())>
{
};
// A map with a view key: the view can name freed memory after an erase.
template <class C, bool = is_map_v<C>> struct has_view_key : std::false_type
{
};
template <class C> struct has_view_key<C, true> : is_view_key<typename C::key_type>
{
};

template <class C, bool Map> struct elem_key
{
    template <class K> using type = std::decay_t<K>;
};
template <class C> struct elem_key<C, true>
{
    template <class K> using type = std::remove_cv_t<typename C::key_type>;
};

template <Step W, class S> HOT_HIDDEN decltype(auto) elem_container(S& s)
{
    if constexpr (W == Step::Index || W == Step::Same)
        return s.get();
    else
        return hot::deref(s.get());
}

template <Step W, class C, class K> HOT_HIDDEN decltype(auto) elem_step(C&& c, const K& k)
{
    if constexpr (W == Step::Index)
        return hot::index(static_cast<C&&>(c), k);
    else if constexpr (W == Step::At)
        return hot::at(static_cast<C&&>(c), k);
    else if constexpr (W == Step::Front)
        return hot::front(static_cast<C&&>(c));
    else if constexpr (W == Step::Back)
        return hot::back(static_cast<C&&>(c));
    else if constexpr (std::is_lvalue_reference_v<C>)
        return static_cast<C>(c);
    else
        return remove_cvref_t<C>(static_cast<C&&>(c));
}

} // namespace detail

// The guard of a "ref" or "out" local. "ref()" gives the element. "operator()(r)" gives the target of
// the local "r" at each use. It reads the element again through the container, so it never reads
// freed memory. The local "r" binds to the element of the declaration. After a change of the
// container "r" can name freed memory. The guard takes only the address of "r", and no code reads
// through "r" itself.
//  - A map finds the key again. A missing key throws. Another change of the map keeps the element.
//  - A container with "data()" (std::vector, std::string, an array) compares the address and the size.
//  - Another container (std::deque, std::list) keeps the elements in place when it grows. When the
//    size or the element is different, the guard looks for the address of the element.
//  - A container with no "size()", a map with a view key, and an element that is a value or a proxy
//    have no guard. Then "ref()" is the plain step, and "operator()" gives "r".
template <Step W, class S, class K> class Elem
{
    using CR = decltype(detail::elem_container<W>(std::declval<S&>()));
    using C = std::remove_reference_t<CR>;
    static constexpr bool kViewKey = detail::has_view_key<std::remove_const_t<C>>::value;
    static constexpr bool kMap =
        (W == Step::Index || W == Step::At) && detail::is_map_v<std::remove_const_t<C>> && !kViewKey;
    using Key = typename detail::elem_key<C, kMap>::template type<K>;
    using R = decltype(detail::elem_step<W>(std::declval<CR>(), std::declval<const Key&>()));
    using E = std::remove_reference_t<R>;
    static constexpr bool kGuarded = std::is_lvalue_reference_v<CR> && std::is_lvalue_reference_v<R>
        && (W == Step::Same || kMap || (detail::has_size<C>::value && !kViewKey));
    static constexpr bool kScan = W != Step::Same && !detail::has_data<C>::value && detail::iterates<C, E>::value;

    static constexpr const char* kChanged = "container changed while a 'ref' is in use";

public:
    template <class A>
    HOT_HIDDEN Elem(S s, A&& key)
        : s_(std::move(s))
        , key_(std::forward<A>(key))
    {
        if constexpr (kGuarded)
        {
            CR c = detail::elem_container<W>(s_);
            first_ = std::addressof(detail::elem_step<W>(c, key_)); // the errors of the plain step
            addr_ = std::addressof(c);
            if constexpr (W != Step::Same && !kMap)
                size_ = std::size(c);
        }
    }

    HOT_HIDDEN decltype(auto) ref()
    {
        if constexpr (!kGuarded || W == Step::Same)
            return detail::elem_step<W>(detail::elem_container<W>(s_), key_);
        else
        {
            CR c = detail::elem_container<W>(s_);
            if (HOT_UNLIKELY(std::addressof(c) != addr_))
                throw ContainerChanged(kChanged);
            if constexpr (kMap)
            {
                auto it = c.find(key_);
                if (it == c.end())
                    throw ContainerChanged(kChanged);
                return (it->second);
            }
            else
            {
                const std::size_t size = std::size(c);
                if (size == size_)
                {
                    R e = detail::elem_step<W>(c, key_);
                    if (!kScan || std::addressof(e) == first_)
                        return static_cast<R>(e);
                }
                if constexpr (kScan)
                    for (auto& e : c)
                        if (std::addressof(e) == first_)
                        {
                            size_ = size;
                            return static_cast<R>(e);
                        }
                throw ContainerChanged(kChanged);
            }
        }
    }

    // A local that is not inside the element (a step through a raw pointer) stays as it is.
    template <class T> HOT_HIDDEN T& operator()(T& r)
    {
        if constexpr (kGuarded)
        {
            const std::uintptr_t at =
                reinterpret_cast<std::uintptr_t>(std::addressof(r)) - reinterpret_cast<std::uintptr_t>(first_);
            if (at < sizeof(E))
                return *reinterpret_cast<T*>(
                    reinterpret_cast<std::byte*>(const_cast<std::remove_cv_t<E>*>(std::addressof(ref()))) + at);
        }
        return r;
    }

private:
    S s_;
    Key key_;
    const void* first_ = nullptr; // the element at the declaration
    const void* addr_ = nullptr;
    std::size_t size_ = 0;
};

template <Step W, class C, class K = char> HOT_HIDDEN auto elem(C& c, K&& key = {})
{
    return Elem<W, detail::RefSource<C>, std::decay_t<K>>(detail::RefSource<C>{c}, std::forward<K>(key));
}
// The container is a path: each use evaluates it again.
template <Step W, class G, class K = char> HOT_HIDDEN auto elem_path(G g, K&& key = {})
{
    return Elem<W, detail::PathSource<G>, std::decay_t<K>>(detail::PathSource<G>{std::move(g)}, std::forward<K>(key));
}

} // namespace hot
