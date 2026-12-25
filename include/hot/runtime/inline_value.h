// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The storage of a script object by value (HOT-159): "Value<C>" is the C++ "C foo;".
// InlineValue<S> holds the shell "S" in its own bytes: a local, an "async" frame, a container element.
// CellValue<S> holds a pointer to its own allocation: a field of a script class in hot mode.
// The state block moves at a reload, but the object must not move. Migration moves the pointer.
// A value object has the by-value mark (ShellCore::by_value) and no owner. Its count stays 0.
// "x = new C(args)" rebuilds the object in the same storage (rebuild_value). After a failed
// rebuild the storage is empty: get() gives null, so a use throws NullReference.
#pragma once
#include "hot/runtime/shell.h"

#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

namespace hot
{

// The object of a value storage. An empty storage (a rebuild threw) throws NullReference.
template <class S> HOT_HIDDEN S& value_object(S* p)
{
    if (HOT_UNLIKELY(!p))
        detail::throw_null_reference("the value object is empty: its constructor threw");
    return *p;
}

// Builds the shell "S" of a value object in "mem" and sets the mark. The generated build
// function calls it in place of construct_shell, then runs the script constructor chain. On an
// exception it calls "s->~S()" (not "delete") and throws again. "note" is false: a value has no
// handle control block, and a long-lived field must not keep an old generation loaded.
template <class S>
HOT_NODEBUG inline S* construct_value(const ClassRecord* rec, const char* key, const void* args, void* mem)
{
    auto* s = static_cast<S*>(construct_shell(rec, key, args, false, mem));
    s->by_value = true;
    return s;
}

// The default constructor of a value of "S", for "Value<C> x;" and for a sized container.
// This template is for a native class. The translator specializes it for a script class with a default
// constructor. A shell is never valid here: "S()" does not run the script constructor.
template <class S> struct value_default
{
    static S* build(void* mem)
    {
        static_assert(!std::is_abstract_v<S>, "hot: Value<T>: T is an abstract class");
        static_assert(std::is_abstract_v<S> || (std::is_default_constructible_v<S> && !std::is_base_of_v<ShellCore, S>),
            "hot: Value<T>: T has no constructor without arguments");
        if constexpr (std::is_default_constructible_v<S>) // else the assert is the only error
            return ::new (mem) S();
        else
            return nullptr;
    }
};

// A script object in the bytes of this object. Copy and move are errors: the object has a fixed address.
template <class S> class InlineValue
{
public:
    // "build(void* mem)" makes the object in "mem" and gives "S*" (a generated build function).
    template <class F, std::enable_if_t<std::is_invocable_r_v<S*, F&&, void*>, int> = 0>
    explicit InlineValue(F&& build)
    {
        std::forward<F>(build)(static_cast<void*>(bytes_));
    }
    InlineValue() { value_default<S>::build(static_cast<void*>(bytes_)); }
    InlineValue(const InlineValue&) = delete;
    InlineValue& operator=(const InlineValue&) = delete;
    // The blank value of a field (field_blank in state.h): an empty storage.
    static constexpr bool __hot_can_blank() { return true; }
    static void __hot_blank(void* mem) { ::new (mem) InlineValue(Empty{}); }
    ~InlineValue()
    {
        if (empty_)
            return;
        end_value_tasks(object());
        object()->~S();
    }

    // The old object dies (its tasks end), then "build" makes the new object in the same bytes.
    template <class F> void rebuild(F&& build)
    {
        if (!empty_)
        {
            empty_ = true;
            end_value_tasks(object());
            object()->~S();
        }
        std::forward<F>(build)(static_cast<void*>(bytes_));
        empty_ = false;
    }

    S* get() noexcept { return HOT_UNLIKELY(empty_) ? nullptr : object(); }
    const S* get() const noexcept { return HOT_UNLIKELY(empty_) ? nullptr : std::launder(reinterpret_cast<const S*>(bytes_)); }
    S* operator->() noexcept { return get(); }
    const S* operator->() const noexcept { return get(); }
    S& operator*() noexcept { return *get(); }
    // "v[i]": the "operator[]" of the class.
    template <class I> auto operator[](const I& i) const -> decltype(std::declval<S&>()[i])
    {
        return const_cast<S&>(value_object(get()))[i];
    }
    const S& operator*() const noexcept { return *get(); }

private:
    struct Empty
    {
    };
    explicit InlineValue(Empty)
        : empty_(true)
    {
    }
    S* object() noexcept { return std::launder(reinterpret_cast<S*>(bytes_)); }

    alignas(S) unsigned char bytes_[sizeof(S)];
    bool empty_ = false; // true after a rebuild that threw, and in a blank field
};

// A script object in its own allocation. The move gives the pointer to the new cell, so the
// object keeps its address. A moved-from cell is empty.
template <class S> class CellValue
{
public:
    template <class F, std::enable_if_t<std::is_invocable_r_v<S*, F&&, void*>, int> = 0>
    explicit CellValue(F&& build)
    {
        void* mem = std::allocator<S>().allocate(1);
        try
        {
            p_ = std::forward<F>(build)(mem);
        }
        catch (...)
        {
            std::allocator<S>().deallocate(static_cast<S*>(mem), 1);
            throw;
        }
    }
    CellValue()
        : CellValue([](void* mem) { return value_default<S>::build(mem); })
    {
    }
    CellValue(CellValue&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    CellValue& operator=(CellValue&& o) noexcept
    {
        if (this != &o)
        {
            reset();
            p_ = std::exchange(o.p_, nullptr);
        }
        return *this;
    }
    CellValue(const CellValue&) = delete;
    CellValue& operator=(const CellValue&) = delete;
    // The blank value of a field (field_blank in state.h): an empty cell.
    static constexpr bool __hot_can_blank() { return true; }
    static void __hot_blank(void* mem) { ::new (mem) CellValue(nullptr); }
    ~CellValue() { reset(); }

    // As InlineValue::rebuild. The cell keeps its allocation, so the object keeps its address.
    template <class F> void rebuild(F&& build)
    {
        S* mem = std::exchange(p_, nullptr);
        if (mem)
        {
            end_value_tasks(mem);
            mem->~S();
        }
        else
            mem = std::allocator<S>().allocate(1);
        try
        {
            p_ = std::forward<F>(build)(static_cast<void*>(mem));
        }
        catch (...)
        {
            std::allocator<S>().deallocate(mem, 1);
            throw;
        }
    }

    S* get() const noexcept { return p_; }
    S* operator->() const noexcept { return p_; }
    S& operator*() const noexcept { return *p_; }
    // "v[i]": the "operator[]" of the class.
    template <class I> auto operator[](const I& i) const -> decltype(std::declval<S&>()[i])
    {
        return const_cast<S&>(value_object(get()))[i];
    }

private:
    explicit CellValue(std::nullptr_t) {}
    void reset() noexcept
    {
        if (S* p = std::exchange(p_, nullptr))
        {
            end_value_tasks(p);
            p->~S();
            std::allocator<S>().deallocate(p, 1);
        }
    }
    S* p_ = nullptr;
};

// An argument of "x = new C(args)" as the builder keeps it: a copy, so it may read the old object.
// A value object ("in Value<C>") stays a reference: the translator rejects such a constructor.
// shortcut: an argument that cannot be copied stays a reference too, and it dangles if it is in the old object; copy it when a case shows
template <class A>
using kept_value_arg = std::conditional_t<std::is_lvalue_reference_v<A>
        && (std::is_base_of_v<ShellCore, std::decay_t<A>> || !std::is_copy_constructible_v<std::decay_t<A>>),
    A, std::decay_t<A>>;

template <class... A> std::tuple<kept_value_arg<A>...> kept_value_args(A&&... a)
{
    return std::tuple<kept_value_arg<A>...>(std::forward<A>(a)...);
}

// An argument of "x = new T(args)" of a native class: a copy that lives to the end of the full
// expression. The translator does not wrap a plain local or another field of "this".
// shortcut: an argument that cannot be copied stays a reference, and it dangles if it is in the old
// object; change this when a case shows
template <class A> HOT_HIDDEN kept_value_arg<A> kept_value(A&& a)
{
    return std::forward<A>(a);
}

// The builder of a value of a native class "T". It has references to the arguments: use it at once.
template <class T, class... A> HOT_HIDDEN auto native_value(A&&... a)
{
    static_assert(!std::is_abstract_v<T>, "hot: Value<T>: T is an abstract class");
    static_assert(std::is_abstract_v<T> || std::is_constructible_v<T, A...>,
        "hot: Value<T>: no constructor takes these arguments");
    return [&a...](void* mem) -> T* {
        if constexpr (std::is_constructible_v<T, A...>)
            return ::new (mem) T(std::forward<A>(a)...);
        else
            return nullptr;
    };
}

// A member of the native base: "hot::deref(x).Refs()" reads the object.
template <class S> HOT_HIDDEN S& deref(InlineValue<S>& v)
{
    return value_object(v.get());
}
template <class S> HOT_HIDDEN const S& deref(const InlineValue<S>& v)
{
    return value_object(v.get());
}
template <class S> HOT_HIDDEN S& deref(const CellValue<S>& v)
{
    return value_object(v.get());
}
template <class S> HOT_HIDDEN S& deref(CellValue<S>& v)
{
    return value_object(v.get());
}

// The operators of a script class on a value object: "a + b" calls the operator of the class on the
// objects. A storage with no such operator does not match (SFINAE). "a[i]" is a member of the storage.
namespace detail
{
template <class X> struct is_value_storage : std::false_type
{
};
template <class S> struct is_value_storage<InlineValue<S>> : std::true_type
{
};
template <class S> struct is_value_storage<CellValue<S>> : std::true_type
{
};
template <class S> HOT_HIDDEN S& unstore(const InlineValue<S>& v)
{
    return const_cast<S&>(value_object(v.get()));
}
template <class S> HOT_HIDDEN S& unstore(const CellValue<S>& v)
{
    return value_object(v.get());
}
template <class X, std::enable_if_t<!is_value_storage<X>::value, int> = 0> HOT_HIDDEN const X& unstore(const X& x)
{
    return x;
}
} // namespace detail

#define HOT_STORAGE_BINARY_OP(OP)                                                                            \
    template <class A, class B,                                                                              \
        std::enable_if_t<detail::is_value_storage<A>::value || detail::is_value_storage<B>::value, int> = 0>  \
    HOT_HIDDEN auto operator OP(const A& a, const B& b)->decltype(detail::unstore(a) OP detail::unstore(b))   \
    {                                                                                                        \
        return detail::unstore(a) OP detail::unstore(b);                                                      \
    }
HOT_STORAGE_BINARY_OP(+)
HOT_STORAGE_BINARY_OP(-)
HOT_STORAGE_BINARY_OP(*)
HOT_STORAGE_BINARY_OP(/)
HOT_STORAGE_BINARY_OP(%)
HOT_STORAGE_BINARY_OP(&)
HOT_STORAGE_BINARY_OP(|)
HOT_STORAGE_BINARY_OP(^)
HOT_STORAGE_BINARY_OP(<<)
HOT_STORAGE_BINARY_OP(>>)
HOT_STORAGE_BINARY_OP(==)
HOT_STORAGE_BINARY_OP(!=)
HOT_STORAGE_BINARY_OP(<)
HOT_STORAGE_BINARY_OP(>)
HOT_STORAGE_BINARY_OP(<=)
HOT_STORAGE_BINARY_OP(>=)
#undef HOT_STORAGE_BINARY_OP

#define HOT_STORAGE_UNARY_OP(OP)                                                                             \
    template <class A, std::enable_if_t<detail::is_value_storage<A>::value, int> = 0>                        \
    HOT_HIDDEN auto operator OP(const A& a)->decltype(OP detail::unstore(a))                                 \
    {                                                                                                        \
        return OP detail::unstore(a);                                                                        \
    }
HOT_STORAGE_UNARY_OP(+)
HOT_STORAGE_UNARY_OP(-)
HOT_STORAGE_UNARY_OP(!)
HOT_STORAGE_UNARY_OP(~)
#undef HOT_STORAGE_UNARY_OP

// "x = new C(args)" on a value object: "build" (C__value_kept) has the arguments already.
template <class V, class F> HOT_HIDDEN void rebuild_value(V& v, F&& build)
{
    v.rebuild(std::forward<F>(build));
}

} // namespace hot
