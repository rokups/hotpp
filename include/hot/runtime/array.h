// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// hot::Array<T>: the counted heap array of a script type "T[]".
// The value is one pointer to a block: an atomic count, the length and the elements.
// The value has no vtable, no deleter pointer and no control block: a field value must not point
// into the code of a module that a reload unloads (see holds_no_code in state.h).
// A default constructed Array is null. Each use of a null Array throws hot::NullReference.
// A copy shares the block. The last release destroys the elements and frees the block.
// "==" on two arrays compares the identity of the block.
// hot::length(x) gives the length of each array form and of a span.
#pragma once
#include "hot/runtime/errors.h"
#include "hot/runtime/span.h"
#include "hot/runtime/state.h"

#include <atomic>
#include <climits>
#include <cstddef>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

namespace hot
{
namespace detail
{
struct ArrayBlock
{
    std::atomic<int> count;
    int length;
};
template <class T>
constexpr std::size_t array_align = alignof(ArrayBlock) > alignof(T) ? alignof(ArrayBlock) : alignof(T);
// The offset of the first element: the header size rounded up to the alignment of T.
template <class T>
constexpr std::size_t array_offset = (sizeof(ArrayBlock) + alignof(T) - 1) / alignof(T) * alignof(T);
} // namespace detail

template <class T> class Array
{
public:
    constexpr Array() noexcept = default;
    constexpr Array(std::nullptr_t) noexcept {}
    Array(const Array& o) noexcept : block_(o.block_)
    {
        if (block_)
            block_->count.fetch_add(1, std::memory_order_relaxed);
    }
    constexpr Array(Array&& o) noexcept : block_(o.block_) { o.block_ = nullptr; }
    Array& operator=(Array o) noexcept
    {
        std::swap(block_, o.block_);
        return *this;
    }
    ~Array() { release(); }

    // The elements are default initialized: a number has no value set.
    static Array make(int n)
    {
        if (n < 0)
            throw Overflow("negative array length");
        void* mem = ::operator new(detail::array_offset<T> + sizeof(T) * static_cast<std::size_t>(n),
            std::align_val_t(detail::array_align<T>));
        Array a;
        a.block_ = new (mem) detail::ArrayBlock{{1}, n};
        T* p = a.raw(a.block_);
        int i = 0;
        try
        {
            for (; i < n; ++i)
                new (p + i) T;
        }
        catch (...)
        {
            while (i > 0)
                p[--i].~T();
            ::operator delete(mem, std::align_val_t(detail::array_align<T>));
            a.block_ = nullptr;
            throw;
        }
        return a;
    }

    T* data() const { return raw(check()); }
    std::size_t size() const { return static_cast<std::size_t>(check()->length); }
    T* begin() const { return data(); }
    T* end() const { return data() + size(); }
    T& operator[](std::size_t i) const
    {
        if (i >= size())
            detail::throw_index_out_of_range(i, size());
        return data()[i];
    }
    // For hot::at.
    T& at(std::size_t i) const { return (*this)[i]; }

    explicit constexpr operator bool() const noexcept { return block_ != nullptr; }
    friend constexpr bool operator==(const Array& a, const Array& b) noexcept { return a.block_ == b.block_; }
    friend constexpr bool operator!=(const Array& a, const Array& b) noexcept { return a.block_ != b.block_; }
    friend constexpr bool operator==(const Array& a, std::nullptr_t) noexcept { return !a.block_; }
    friend constexpr bool operator!=(const Array& a, std::nullptr_t) noexcept { return a.block_ != nullptr; }
    friend constexpr bool operator==(std::nullptr_t, const Array& a) noexcept { return !a.block_; }
    friend constexpr bool operator!=(std::nullptr_t, const Array& a) noexcept { return a.block_ != nullptr; }

private:
    detail::ArrayBlock* check() const
    {
        if (!block_)
            detail::throw_null_reference("array");
        return block_;
    }
    static T* raw(detail::ArrayBlock* b)
    {
        return reinterpret_cast<T*>(reinterpret_cast<unsigned char*>(b) + detail::array_offset<T>);
    }
    void release()
    {
        if (!block_ || block_->count.fetch_sub(1, std::memory_order_acq_rel) != 1)
            return;
        T* p = raw(block_);
        for (int i = block_->length; i > 0;)
            p[--i].~T();
        ::operator delete(static_cast<void*>(block_), std::align_val_t(detail::array_align<T>));
    }

    detail::ArrayBlock* block_ = nullptr;
};

template <class T> Array<T> new_array(int n)
{
    return Array<T>::make(n);
}

// The array of a script type holds code only when its elements do.
template <class T> struct holds_no_code<Array<T>> : holds_no_code<T>
{
};

namespace detail
{
template <class C, class = void> struct has_length_member : std::false_type
{
};
template <class C> struct has_length_member<C, std::void_t<decltype(std::declval<const C&>().Length)>> : std::true_type
{
};
} // namespace detail

// The length of a C array, std::array, hot::Array, hot::span or std::span: an int.
template <class C> constexpr int length(const C& x)
{
    if constexpr (detail::has_length_member<C>::value)
        return static_cast<int>(x.Length);
    else
        return static_cast<int>(std::size(x));
}

} // namespace hot
