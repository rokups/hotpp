// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The storage of a script object by value (HOT-159): "Value<C>" is the C++ "C foo;".
// InlineValue<S> holds the shell "S" in its own bytes: a local, an "async" frame, a container element.
// CellValue<S> holds a pointer to its own allocation: a field of a script class in hot mode.
// The state block moves at a reload, but the object must not move. Migration moves the pointer.
// A value object has the by-value mark (ShellBase::by_value) and no owner. Its count stays 0.
#pragma once
#include "hot/runtime/shell.h"

#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace hot
{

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
// The translator specializes it with "static S* build(void* mem)" for a class with a default constructor.
template <class S> struct value_default;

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
    ~InlineValue()
    {
        end_value_tasks(get());
        get()->~S();
    }

    S* get() noexcept { return std::launder(reinterpret_cast<S*>(bytes_)); }
    const S* get() const noexcept { return std::launder(reinterpret_cast<const S*>(bytes_)); }
    S* operator->() noexcept { return get(); }
    const S* operator->() const noexcept { return get(); }
    S& operator*() noexcept { return *get(); }
    const S& operator*() const noexcept { return *get(); }

private:
    alignas(S) unsigned char bytes_[sizeof(S)];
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
    ~CellValue() { reset(); }

    S* get() const noexcept { return p_; }
    S* operator->() const noexcept { return p_; }
    S& operator*() const noexcept { return *p_; }

private:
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

} // namespace hot
