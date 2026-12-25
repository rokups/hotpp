// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The integer arithmetic of the script. The checks are always on. They do not depend on
// HOT_RUNTIME_CHECKS.
//
// Divide and modulo: the translator writes hot::div and hot::mod for "/" and "%", and
// hot::div_assign and hot::mod_assign for "/=" and "%=". A zero divisor throws
// hot::ArithmeticError. The case INT_MIN / -1 wraps: the quotient is INT_MIN and the remainder is 0.
//
// Shifts: the translator writes hot::shl and hot::shr for "<<" and ">>", and hot::shl_assign and
// hot::shr_assign for "<<=" and ">>=". A count that is negative or not less than the bit width of
// the promoted left operand wraps: the count is "n & (bits - 1)" of the promoted width. A left shift
// wraps: it keeps the low bits, also for a negative value and for a shift into the sign bit. A right
// shift of a negative value is an arithmetic shift.
//
// Checked operations: hot::checked_add, checked_sub, checked_mul, checked_div, checked_mod and
// checked_neg throw hot::OverflowException("integer overflow") when the result does not fit the type.
// The operands promote first, so "byte + byte" is an int. The "_assign" forms check the type of the
// target. The `checked` block uses them.
//
// The result type is the type of the C++ operator. A pair of types that are not both integral (a
// float, a class with an operator, a stream) gives the plain C++ operator.
//
// hot::float_to_int converts a float to an integer. It saturates, and NaN gives 0.
#pragma once
#include "hot/runtime/compat.h"
#include "hot/runtime/errors.h"
#include "hot/runtime/hidden.h"

#include <climits>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace hot
{

namespace detail
{

template <class A, class B>
constexpr bool both_integral_v = std::is_integral<std::remove_cv_t<std::remove_reference_t<A>>>::value
    && std::is_integral<std::remove_cv_t<std::remove_reference_t<B>>>::value;

// The signed quotient and remainder of x and y in the type R. The divisor is not zero.
template <class R>
HOT_HIDDEN constexpr R wrap_div(R x, R y)
{
    if (std::is_signed<R>::value && y == static_cast<R>(-1))
    {
        using U = std::make_unsigned_t<R>;
        return static_cast<R>(static_cast<U>(U(0) - static_cast<U>(x))); // the negation wraps
    }
    return static_cast<R>(x / y);
}

template <class R>
HOT_HIDDEN constexpr R wrap_mod(R x, R y)
{
    if (std::is_signed<R>::value && y == static_cast<R>(-1))
        return R(0);
    return static_cast<R>(x % y);
}

// An integer type for the checked operations: not bool.
template <class T>
constexpr bool checked_int_v = std::is_integral<T>::value && !std::is_same<T, bool>::value;

// The count of a shift of the promoted type R. The count wraps to the width, also a negative count.
template <class R, class B>
HOT_HIDDEN constexpr unsigned shift_count(B b)
{
    return static_cast<unsigned>(static_cast<unsigned long long>(b) & (sizeof(R) * CHAR_BIT - 1));
}

// 2 to the power n as a floating point value. The value is exact for the range of the type.
template <class F>
HOT_HIDDEN constexpr F pow2(int n)
{
    F r = 1;
    for (int i = 0; i < n; ++i)
        r *= 2;
    return r;
}

// True when static_cast<To>(declval<From>()) is valid.
template <class From, class To, class = void>
constexpr bool can_static_cast_v = false;
template <class From, class To>
constexpr bool can_static_cast_v<From, To, std::void_t<decltype(static_cast<To>(std::declval<From>()))>> = true;

// True for a cast from a pointer to an integer type (not bool) that can hold the address.
template <class From, class To>
constexpr bool pointer_to_int_v = std::is_pointer<From>::value && std::is_integral<To>::value
    && !std::is_same<std::remove_cv_t<To>, bool>::value && sizeof(To) >= sizeof(From);

} // namespace detail

// "a / b" for two integral types.
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto div(A a, B b) -> decltype(a / b)
{
    using R = decltype(a / b);
    if (b == 0)
        throw ArithmeticError("integer divide by zero");
    return detail::wrap_div<R>(static_cast<R>(a), static_cast<R>(b));
}

// "a / b" for any other types.
template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto div(A&& a, B&& b) -> decltype(std::forward<A>(a) / std::forward<B>(b))
{
    return std::forward<A>(a) / std::forward<B>(b);
}

// "a % b" for two integral types.
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto mod(A a, B b) -> decltype(a % b)
{
    using R = decltype(a % b);
    if (b == 0)
        throw ArithmeticError("integer modulo by zero");
    return detail::wrap_mod<R>(static_cast<R>(a), static_cast<R>(b));
}

// "a % b" for any other types.
template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto mod(A&& a, B&& b) -> decltype(std::forward<A>(a) % std::forward<B>(b))
{
    return std::forward<A>(a) % std::forward<B>(b);
}

// "a /= b". The target "a" is a reference, so the caller evaluates it one time.
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr A& div_assign(A& a, B b)
{
    a = static_cast<A>(hot::div(a, b));
    return a;
}

template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr decltype(auto) div_assign(A& a, B&& b)
{
    return a /= std::forward<B>(b);
}

// "a %= b".
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr A& mod_assign(A& a, B b)
{
    a = static_cast<A>(hot::mod(a, b));
    return a;
}

template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr decltype(auto) mod_assign(A& a, B&& b)
{
    return a %= std::forward<B>(b);
}

namespace detail
{
// True when "a + b" gives a pointer: a class that converts to a number moves the literal too.
template <class A, class B, class = void> constexpr bool sum_is_pointer_v = false;
template <class A, class B>
constexpr bool sum_is_pointer_v<A, B, std::void_t<decltype(std::declval<A>() + std::declval<B>())>> =
    std::is_pointer_v<std::decay_t<decltype(std::declval<A>() + std::declval<B>())>>;
} // namespace detail

// "text" + v and v + "text" where hotc does not know the type of v. C++ moves the pointer of the
// literal for a number, so this is an error. Any other type keeps its own operator.
template <class A, class B> HOT_HIDDEN constexpr auto lit_add(A&& a, B&& b)
{
    using X = std::remove_cv_t<std::remove_reference_t<A>>;
    using Y = std::remove_cv_t<std::remove_reference_t<B>>;
    static_assert(!std::is_arithmetic_v<X> && !std::is_enum_v<X> && !std::is_arithmetic_v<Y> && !std::is_enum_v<Y>,
        "a string literal plus a number does not make text: write $\"abc{k}\"");
    static_assert(
        !detail::sum_is_pointer_v<A, B>, "a string literal plus a number does not make text: write $\"abc{k}\"");
    return std::forward<A>(a) + std::forward<B>(b);
}

// "a << b" for two integral types. The value keeps the low bits of the promoted type.
// MIGRATION-TEMP: remove after migration (name kept until the lowering stops calling it)
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto shl(A a, B b) -> decltype(a << b)
{
    using R = decltype(a << b);
    using U = std::make_unsigned_t<R>;
    return static_cast<R>(static_cast<U>(static_cast<U>(static_cast<R>(a)) << detail::shift_count<R>(b))); // the shift of an unsigned value wraps
}

// "a << b" for any other types.
template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto shl(A&& a, B&& b) -> decltype(std::forward<A>(a) << std::forward<B>(b))
{
    return std::forward<A>(a) << std::forward<B>(b);
}

// "a >> b" for two integral types. A negative value shifts with the sign.
// MIGRATION-TEMP: remove after migration (name kept until the lowering stops calling it)
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto shr(A a, B b) -> decltype(a >> b)
{
    using R = decltype(a >> b);
    return static_cast<R>(static_cast<R>(a) >> detail::shift_count<R>(b));
}

// "a >> b" for any other types.
template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr auto shr(A&& a, B&& b) -> decltype(std::forward<A>(a) >> std::forward<B>(b))
{
    return std::forward<A>(a) >> std::forward<B>(b);
}

// "a <<= b" and "a >>= b". The target "a" is a reference, so the caller evaluates it one time.
template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr A& shl_assign(A& a, B b)
{
    a = static_cast<A>(hot::shl(a, b));
    return a;
}

template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr decltype(auto) shl_assign(A& a, B&& b)
{
    return a <<= std::forward<B>(b);
}

template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr A& shr_assign(A& a, B b)
{
    a = static_cast<A>(hot::shr(a, b));
    return a;
}

template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0>
HOT_HIDDEN constexpr decltype(auto) shr_assign(A& a, B&& b)
{
    return a >>= std::forward<B>(b);
}

// The checked operations of the `checked` block. Each one throws OverflowException when the exact
// result does not fit its type. The operands promote first, as in C#: "byte + byte" is an int. The
// compiler builtin is the fast path. The portable code is for MSVC.
namespace detail
{

template <class T>
using bare_t = std::remove_cv_t<std::remove_reference_t<T>>;

template <class A, class B>
constexpr bool checked_pair_v = checked_int_v<bare_t<A>> && checked_int_v<bare_t<B>>;

// True when the value v of an integer type is in the range of the integer type To.
template <class To, class From>
HOT_HIDDEN constexpr bool fits(From v)
{
    using L = std::numeric_limits<To>;
    if (v < From(0))
        return std::is_signed<To>::value && static_cast<long long>(v) >= static_cast<long long>(L::min());
    return static_cast<unsigned long long>(v) <= static_cast<unsigned long long>(L::max());
}

// The value v as the type To. A value out of the range of To throws.
template <class To, class From>
HOT_HIDDEN constexpr To narrow_checked(From v)
{
    if constexpr (!std::is_same<To, From>::value)
        if (!fits<To>(v))
            throw OverflowException("integer overflow");
    return static_cast<To>(v);
}

#if (defined(__GNUC__) || defined(__clang__)) && !defined(HOT_NO_OVERFLOW_BUILTINS)
#define HOT_OVERFLOW_OP(name, builtin) \
    template <class T> \
    HOT_HIDDEN constexpr T name(T a, T b) \
    { \
        T r{}; \
        if (builtin(a, b, &r)) \
            throw OverflowException("integer overflow"); \
        return r; \
    }
HOT_OVERFLOW_OP(raw_checked_add, __builtin_add_overflow)
HOT_OVERFLOW_OP(raw_checked_sub, __builtin_sub_overflow)
HOT_OVERFLOW_OP(raw_checked_mul, __builtin_mul_overflow)
#undef HOT_OVERFLOW_OP
#else
template <class T>
HOT_HIDDEN constexpr T raw_checked_add(T a, T b)
{
    constexpr T lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    if (b > 0 ? a > hi - b : a < lo - b)
        throw OverflowException("integer overflow");
    return static_cast<T>(a + b);
}

template <class T>
HOT_HIDDEN constexpr T raw_checked_sub(T a, T b)
{
    constexpr T lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    if (b > 0 ? a < lo + b : a > hi + b)
        throw OverflowException("integer overflow");
    return static_cast<T>(a - b);
}

// The test divides, so the product is not computed before the check (no signed overflow, no promotion overflow).
template <class T>
HOT_HIDDEN constexpr T raw_checked_mul(T a, T b)
{
    constexpr T lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    bool bad = false;
    if (a > 0)
        bad = b > 0 ? a > hi / b : b < lo / a;
    else if (a < 0)
        bad = b > 0 ? a < lo / b : (b < 0 && a < hi / b);
    if (bad)
        throw OverflowException("integer overflow");
    return static_cast<T>(a * b);
}
#endif

} // namespace detail

// The "_assign" forms are "+=", "-=" and "*=". The target is a reference, so the caller evaluates it one
// time. The operation runs at the promoted type, then the result must fit the type of the target.
// Any other type (a float, a class with an operator, a string): the plain C++ operator.
#define HOT_CHECKED_OP(name, op) \
    template <class A, class B, std::enable_if_t<detail::checked_pair_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr auto name(A a, B b) \
    { \
        using R = decltype(a op b); \
        return detail::raw_##name<R>(static_cast<R>(a), static_cast<R>(b)); \
    } \
    template <class A, class B, std::enable_if_t<!detail::checked_pair_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr auto name(A&& a, B&& b) -> decltype(std::forward<A>(a) op std::forward<B>(b)) \
    { \
        return std::forward<A>(a) op std::forward<B>(b); \
    } \
    template <class A, class B, std::enable_if_t<detail::checked_pair_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr A& name##_assign(A& a, B b) \
    { \
        a = detail::narrow_checked<A>(hot::name(a, b)); \
        return a; \
    } \
    template <class A, class B, std::enable_if_t<!detail::checked_pair_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr decltype(auto) name##_assign(A& a, B&& b) \
    { \
        return a op##= std::forward<B>(b); \
    } \
    template <class A, class B, std::enable_if_t<detail::checked_pair_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr A name##_post_assign(A& a, B b) \
    { \
        const A old = a; \
        hot::name##_assign(a, b); \
        return old; \
    } \
    template <class A, class B, std::enable_if_t<!detail::checked_pair_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr A name##_post_assign(A& a, B&& b) \
    { \
        A old = a; \
        a op##= std::forward<B>(b); \
        return old; \
    }
HOT_CHECKED_OP(checked_add, +)
HOT_CHECKED_OP(checked_sub, -)
HOT_CHECKED_OP(checked_mul, *)
#undef HOT_CHECKED_OP

// "++a", "--a", "a++" and "a--" of the `checked` block on a target of unknown type. An integer target
// uses the checked "_assign" forms. Any other type (a float, an iterator) uses the plain C++ operator.
#define HOT_CHECKED_STEP(name, base, op) \
    template <class A, std::enable_if_t<detail::checked_pair_v<A, int>, int> = 0> \
    HOT_HIDDEN constexpr A& checked_##name(A& a) \
    { \
        return hot::checked_##base##_assign(a, 1); \
    } \
    template <class A, std::enable_if_t<!detail::checked_pair_v<A, int>, int> = 0> \
    HOT_HIDDEN constexpr decltype(auto) checked_##name(A& a) \
    { \
        return op a; \
    } \
    template <class A, std::enable_if_t<detail::checked_pair_v<A, int>, int> = 0> \
    HOT_HIDDEN constexpr A checked_post_##name(A& a) \
    { \
        return hot::checked_##base##_post_assign(a, 1); \
    } \
    template <class A, std::enable_if_t<!detail::checked_pair_v<A, int>, int> = 0> \
    HOT_HIDDEN constexpr auto checked_post_##name(A& a) \
    { \
        return a op; \
    }
HOT_CHECKED_STEP(inc, add, ++)
HOT_CHECKED_STEP(dec, sub, --)
#undef HOT_CHECKED_STEP

// "a / b" and "a % b" of the `checked` block. The case "min / -1" and "min % -1" of the promoted type
// throws OverflowException (hot::div and hot::mod wrap). A zero divisor throws ArithmeticError.
#define HOT_CHECKED_DIV(name, op, base) \
    template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr auto name(A a, B b) -> decltype(a op b) \
    { \
        using R = decltype(a op b); \
        if (std::is_signed<R>::value && static_cast<R>(b) == static_cast<R>(-1) \
            && static_cast<R>(a) == std::numeric_limits<R>::min()) \
            throw OverflowException("integer overflow"); \
        return hot::base(a, b); \
    } \
    template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr auto name(A&& a, B&& b) -> decltype(std::forward<A>(a) op std::forward<B>(b)) \
    { \
        return std::forward<A>(a) op std::forward<B>(b); \
    } \
    template <class A, class B, std::enable_if_t<detail::both_integral_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr A& name##_assign(A& a, B b) \
    { \
        a = detail::narrow_checked<A>(hot::name(a, b)); \
        return a; \
    } \
    template <class A, class B, std::enable_if_t<!detail::both_integral_v<A, B>, int> = 0> \
    HOT_HIDDEN constexpr decltype(auto) name##_assign(A& a, B&& b) \
    { \
        return a op##= std::forward<B>(b); \
    }
HOT_CHECKED_DIV(checked_div, /, div)
HOT_CHECKED_DIV(checked_mod, %, mod)
#undef HOT_CHECKED_DIV

// "-a". The operand promotes first: "-(short)-32768" is the int 32768. A uint gives a long, as in C#. The
// smallest int and long throw. A ulong has no negative, so only 0 passes.
template <class T, std::enable_if_t<detail::checked_int_v<T>, int> = 0>
HOT_HIDDEN constexpr auto checked_neg(T a)
{
    using P = decltype(+a);
    if constexpr (std::is_unsigned<P>::value && sizeof(P) < sizeof(std::int64_t))
    {
        return -static_cast<std::int64_t>(a);
    }
    else
    {
        if (std::is_signed<P>::value ? static_cast<P>(a) == std::numeric_limits<P>::min() : a != 0)
            throw OverflowException("integer overflow");
        return static_cast<P>(-static_cast<P>(a));
    }
}

template <class T, std::enable_if_t<!detail::checked_int_v<detail::bare_t<T>>, int> = 0>
HOT_HIDDEN constexpr auto checked_neg(T&& a) -> decltype(-std::forward<T>(a))
{
    return -std::forward<T>(a);
}

// "(To)f" for a floating point value f and an integer type To. A value out of the range of To gives
// the nearest limit of To. NaN gives 0. The fraction is cut off, as in the C++ cast. The cast of any
// other type (an integer, an enum, a class with a conversion operator, bool) is the static_cast. A
// pointer to an integer type that can hold the address is the reinterpret_cast. A type that these
// casts do not accept (an unrelated class, an integer to a pointer) does not compile. The argument
// is a copy, so a bit-field can be the argument.
template <class To, class From,
    std::enable_if_t<detail::can_static_cast_v<From, To> || detail::pointer_to_int_v<From, To>, int> = 0>
HOT_HIDDEN constexpr To float_to_int(From f)
{
    using F = From;
    if constexpr (detail::pointer_to_int_v<From, To>)
    {
        return reinterpret_cast<To>(f);
    }
    else if constexpr (std::is_floating_point<F>::value && std::is_integral<To>::value && !std::is_same<To, bool>::value)
    {
        using L = std::numeric_limits<To>;
        if (f != f)
            return To(0);
        const F top = detail::pow2<F>(L::digits); // the first value above the range
        if (f >= top)
            return L::max();
        if (L::is_signed)
        {
            if (f <= -top)
                return L::min();
        }
        else if (f <= F(-1))
        {
            return To(0);
        }
        return static_cast<To>(f);
    }
    else
    {
        return static_cast<To>(f);
    }
}

} // namespace hot
