// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the lowering of the integer divide and modulo (hot::div, hot::mod and the compound
// forms), the shifts (hot::shl, hot::shr) and the cast from a float to an integer.
#include "lower.h"
#include "support/lowering_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace hotc;
using namespace lowering_test;

namespace
{

// Declares the locals "i" and "j" (int), "u" (uint), "l" (long), "f" (float) and "d" (double).
void add_numbers(Fixture& f)
{
    for (const char* n : {"i", "j", "u", "l", "f", "d"})
        f.param(n);
    f.cx.local_type["i"] = "int";
    f.cx.local_type["j"] = "int";
    f.cx.local_type["u"] = "uint";
    f.cx.local_type["l"] = "long";
    f.cx.local_type["f"] = "float";
    f.cx.local_type["d"] = "double";
}

} // namespace

TEST(ArithLowering, DoubleSuffixIsNotInteger)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("1d / i"), "1.0 / i");
    EXPECT_EQ(f.expr("1D / i"), "1.0 / i");
    EXPECT_EQ(f.expr("i / 2d"), "i / 2.0");
    EXPECT_EQ(f.expr("0xD / i"), "hot::div(0xD, i)");
}

TEST(ArithLowering, IntegerOperandsUseTheHelper)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("i / j"), "hot::div(i, j)");
    EXPECT_EQ(f.expr("i % j"), "hot::mod(i, j)");
    EXPECT_EQ(f.expr("u / i"), "hot::div(u, static_cast<int64_t>(i))"); // int with uint gives long
    EXPECT_EQ(f.expr("i / 0"), "hot::div(i, 0)");
    EXPECT_EQ(f.expr("i % 0"), "hot::mod(i, 0)");
    EXPECT_EQ(f.expr("i / -1"), "hot::div(i, -1)");
    EXPECT_EQ(f.expr("i % (-1)"), "hot::mod(i, (-1))");
    EXPECT_EQ(f.expr("i / 0x0"), "hot::div(i, 0x0)");
    EXPECT_EQ(f.expr("1 + i / j"), "1 + hot::div(i, j)");
    EXPECT_EQ(f.expr("(i + 1) / (j - 1)"), "hot::div((i + 1), (j - 1))");
    EXPECT_EQ(f.expr("this.fired / this.n"), "hot::div(__st->fired, __st->n)");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ArithLowering, FloatOperandsStayPlain)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("f / d"), "f / d");
    EXPECT_EQ(f.expr("f / 0"), "f / 0");
    EXPECT_EQ(f.expr("i / f"), "i / f");
    EXPECT_EQ(f.expr("f / i"), "f / i");
    EXPECT_EQ(f.expr("i / 2.0"), "i / 2.0"); // a real literal is double next to an integer
    EXPECT_EQ(f.expr("i / 2.0f"), "i / 2.0f");
    EXPECT_EQ(f.expr("1.5 / i"), "1.5 / i");
    EXPECT_EQ(f.expr("this.health / 2"), "__st->health / 2");
    EXPECT_EQ(f.expr("this.health / this.fired"), "__st->health / __st->fired");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ArithLowering, NonzeroLiteralDivisorStaysPlain)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("i / 2"), "i / 2");
    EXPECT_EQ(f.expr("i % 10"), "i % 10");
    EXPECT_EQ(f.expr("i / -2"), "i / -2");
    EXPECT_EQ(f.expr("i / 0x10"), "i / 0x10");
    EXPECT_EQ(f.expr("u / 3u"), "u / 3u");
    EXPECT_EQ(f.expr("i / (2)"), "i / (2)");
    EXPECT_EQ(f.expr("i / 1"), "i / 1");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ArithLowering, UnknownTypesUseTheHelper)
{
    Fixture f;
    add_numbers(f);
    f.param("k"); // a local without a known type
    EXPECT_EQ(f.expr("k / i"), "hot::div(k, i)");
    EXPECT_EQ(f.expr("k % 3"), "k % 3");
    EXPECT_EQ(f.expr("k / j"), "hot::div(k, j)");
    EXPECT_EQ(f.expr("k / f"), "k / f");
}

TEST(ArithLowering, CompoundFormsPassTheTargetByReference)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("i /= j;"), "hot::div_assign(i, j);");
    EXPECT_EQ(f.body("i %= j;"), "hot::mod_assign(i, j);");
    EXPECT_EQ(f.body("i /= 0;"), "hot::div_assign(i, 0);");
    EXPECT_EQ(f.body("i /= 2;"), "i /= 2;");
    EXPECT_EQ(f.body("i %= 2;"), "i %= 2;");
    EXPECT_EQ(f.body("f /= j;"), "f /= j;");
    EXPECT_EQ(f.body("f /= 0;"), "f /= 0;");
    EXPECT_EQ(f.body("this.fired /= this.n;"), "hot::div_assign(__st->fired, __st->n);");
    EXPECT_EQ(f.body("this.health /= this.n;"), "__st->health /= __st->n;");
    EXPECT_EQ(f.body("var x = i / j;"), "auto x = hot::div(i, j);");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ArithLowering, PropertyTargets)
{
    Fixture f;
    add_numbers(f);
    ast::Property p;
    p.name = "Count";
    p.type = "int";
    p.has_get = true;
    p.has_set = true;
    f.cd.props.push_back(std::move(p));
    add_props(f);
    f.cx.local_type["i"] = "int";
    f.param("i");
    EXPECT_EQ(f.body("Count /= i;"), "Player__set_Count(__self, hot::div(Player__get_Count(__self), (i)));");
    EXPECT_EQ(f.body("Count %= i;"), "Player__set_Count(__self, hot::mod(Player__get_Count(__self), (i)));");
    EXPECT_EQ(f.body("Count /= 2;"), "Player__set_Count(__self, Player__get_Count(__self) / (2));");
    EXPECT_EQ(f.body("Hp /= i;"), "Player__set_Hp(__self, Player__get_Hp(__self) / (i));");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ShiftLowering, VariableCountUsesTheHelper)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("i << j"), "hot::shl(i, j)");
    EXPECT_EQ(f.expr("i >> j"), "hot::shr(i, j)");
    EXPECT_EQ(f.expr("u << i"), "hot::shl(u, i)");
    EXPECT_EQ(f.expr("1 << j"), "hot::shl(1, j)");
    EXPECT_EQ(f.expr("(i + 1) << j"), "hot::shl((i + 1), j)");
    EXPECT_EQ(f.expr("this.fired >> this.n"), "hot::shr(__st->fired, __st->n)");
    EXPECT_EQ(f.expr("1 + (i << j)"), "1 + (hot::shl(i, j))");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ShiftLowering, LiteralCountUsesTheHelper)
{
    // A count wraps to the width, so each integer shift calls the helper. The count can be any literal.
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("i << 0"), "hot::shl(i, 0)");
    EXPECT_EQ(f.expr("i << 3"), "hot::shl(i, 3)");
    EXPECT_EQ(f.expr("i >> 31"), "hot::shr(i, 31)");
    EXPECT_EQ(f.expr("i << 32"), "hot::shl(i, 32)");
    EXPECT_EQ(f.expr("i >> 33"), "hot::shr(i, 33)");
    EXPECT_EQ(f.expr("i << -1"), "hot::shl(i, -1)");
    EXPECT_EQ(f.expr("l << 64"), "hot::shl(l, 64)");
    EXPECT_EQ(f.expr("this.fired << 4"), "hot::shl(__st->fired, 4)");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ShiftLowering, LiteralShiftIsExact)
{
    // Rule 3 of the design: a shift of two literals has an exact value without a size.
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("1 << 24"), "16777216");
    EXPECT_EQ(f.expr("1 << 40"), "1099511627776");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ShiftLowering, UnknownAndNonIntegerOperands)
{
    Fixture f;
    add_numbers(f);
    f.param("k"); // a local without a known type
    EXPECT_EQ(f.expr("k << 3"), "hot::shl(k, 3)");
    EXPECT_EQ(f.expr("k >> i"), "hot::shr(k, i)");
    EXPECT_EQ(f.expr("f << 1"), "f << 1");
    EXPECT_EQ(f.expr("i << f"), "i << f");
    EXPECT_EQ(f.expr("k << std.endl"), "k << \x01" "std::endl"); // a stream manipulator is a function template
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ShiftLowering, CompoundFormsPassTheTargetByReference)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("i <<= j;"), "hot::shl_assign(i, j);");
    EXPECT_EQ(f.body("i >>= j;"), "hot::shr_assign(i, j);");
    EXPECT_EQ(f.body("i <<= 2;"), "hot::shl_assign(i, 2);");
    EXPECT_EQ(f.body("i >>= 40;"), "hot::shr_assign(i, 40);");
    EXPECT_EQ(f.body("l <<= 40;"), "hot::shl_assign(l, 40);");
    EXPECT_EQ(f.body("f <<= 1;"), "f <<= 1;");
    EXPECT_EQ(f.body("this.fired <<= this.n;"), "hot::shl_assign(__st->fired, __st->n);");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(ShiftLowering, PropertyTargets)
{
    Fixture f;
    add_numbers(f);
    ast::Property p;
    p.name = "Count";
    p.type = "int";
    p.has_get = true;
    p.has_set = true;
    f.cd.props.push_back(std::move(p));
    add_props(f);
    f.cx.local_type["i"] = "int";
    f.param("i");
    EXPECT_EQ(f.body("Count <<= i;"), "Player__set_Count(__self, hot::shl(Player__get_Count(__self), (i)));");
    EXPECT_EQ(f.body("Count >>= i;"), "Player__set_Count(__self, hot::shr(Player__get_Count(__self), (i)));");
    EXPECT_EQ(f.body("Count <<= 2;"), "Player__set_Count(__self, hot::shl(Player__get_Count(__self), (2)));");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(FloatToIntLowering, CastFromFloatUsesTheHelper)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("(int)f"), "hot::float_to_int<int32_t>(f)");
    EXPECT_EQ(f.expr("(int)d"), "hot::float_to_int<int32_t>(d)");
    EXPECT_EQ(f.expr("(uint)f"), "hot::float_to_int<uint32_t>(f)");
    EXPECT_EQ(f.expr("(long)d"), "hot::float_to_int<int64_t>(d)");
    EXPECT_EQ(f.expr("(int)3.9"), "hot::float_to_int<int32_t>(3.9f)");
    EXPECT_EQ(f.expr("(int)this.health"), "hot::float_to_int<int32_t>(__st->health)");
    EXPECT_EQ(f.expr("(int)f + 1"), "hot::float_to_int<int32_t>(f) + 1");
    EXPECT_EQ(f.expr("(int)(f * 2.0)"), "hot::float_to_int<int32_t>((f * 2.0f))");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(FloatToIntLowering, FunctionalCastsUseTheHelper)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("int(f)"), "hot::float_to_int<int32_t>(f)");
    EXPECT_EQ(f.expr("uint(d)"), "hot::float_to_int<uint32_t>(d)");
    EXPECT_EQ(f.expr("static_cast<int>(f)"), "hot::float_to_int<int32_t>(f)");
    EXPECT_EQ(f.expr("static_cast<long>(d)"), "hot::float_to_int<int64_t>(d)");
    EXPECT_EQ(f.expr("int(i)"), "int(i)");
    EXPECT_EQ(f.expr("static_cast<int>(i)"), "static_cast<int32_t>(i)");
    EXPECT_EQ(f.expr("static_cast<float>(i)"), "static_cast<float>(i)");
    EXPECT_EQ(f.expr("float(i)"), "float(i)");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(FloatToIntLowering, PointerCastUsesTheHelper)
{
    Fixture f;
    add_numbers(f);
    f.param("p"); // a local without a known type
    EXPECT_EQ(f.expr("(nuint)p"), "hot::float_to_int<uintptr_t>(p)");
}

TEST(FloatToIntLowering, UnknownOperandUsesTheHelper)
{
    Fixture f;
    add_numbers(f);
    f.param("k"); // a local without a known type
    EXPECT_EQ(f.expr("(int)k"), "hot::float_to_int<int32_t>(k)");
}

TEST(FloatToIntLowering, OtherCastsStayPlain)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("(int)i"), "(int32_t)i");
    EXPECT_EQ(f.expr("(int)u"), "(int32_t)u");
    EXPECT_EQ(f.expr("(int)3"), "(int32_t)3");
    EXPECT_EQ(f.expr("(float)i"), "(float)i");
    EXPECT_EQ(f.expr("(float)d"), "(float)d");
    EXPECT_EQ(f.expr("(bool)f"), "(bool)f");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

// ---- the literal rules of the design (02-built-in-types.md)

TEST(LiteralRules, ContextGivesTheTypeOfARealLiteral)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("float x = 1.2;"), "float x = 1.2f;");
    EXPECT_EQ(f.body("double x = 1.2;"), "double x = 1.2;");
    EXPECT_EQ(f.body("float half = f * 0.5;"), "float half = f * 0.5f;"); // the operand f gives the type
    EXPECT_EQ(f.body("double half = d * 0.5;"), "double half = d * 0.5;");
    EXPECT_EQ(f.expr("i / 2.0"), "i / 2.0"); // an integer operand does not give a real literal a type
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, ContextGivesTheTypeOfAnIntegerLiteral)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("byte b = 200;"), "uint8_t b = 200;");
    EXPECT_EQ(f.body("ulong big = 1 << 40;"), "uint64_t big = uint64_t{1099511627776u};"); // exact: a literal has no size
    EXPECT_EQ(f.body("long big = 1 << 40;"), "int64_t big = int64_t{1099511627776};");
    EXPECT_EQ(f.body("float x = 3;"), "float x = 3;");
    EXPECT_EQ(f.body("double x = 3;"), "double x = 3;");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, ALiteralMustFit)
{
    Fixture f;
    add_numbers(f);
    f.body("byte bad = 300;");
    f.body("uint neg = -1;");
    f.body("int whole = 1.5;");
    f.body("int big = 3000000000;");
    f.body("long ok = 3000000000;");
    f.body("int small = -2147483648;");
    const auto errors = f.errors();
    ASSERT_EQ(errors.size(), 4u);
    EXPECT_NE(errors[0].find("'300' is out of range for the type uint8_t"), std::string::npos) << errors[0];
    EXPECT_NE(errors[1].find("is negative"), std::string::npos) << errors[1];
    EXPECT_NE(errors[2].find("has a fraction"), std::string::npos) << errors[2];
    EXPECT_NE(errors[3].find("'3000000000' is out of range for the type int32_t"), std::string::npos) << errors[3];
}

TEST(LiteralRules, LiteralArithmeticIsExact)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("var a = 1 / 2;"), "auto a = 0;"); // integer division drops the fraction
    EXPECT_EQ(f.body("var b = 1.0 / 2;"), "auto b = 0.5;");
    EXPECT_EQ(f.body("var c = 2 * 3 + 4;"), "auto c = 10;");
    EXPECT_EQ(f.body("var d1 = 7 % 3 - 10;"), "auto d1 = -9;");
    EXPECT_EQ(f.body("var e = 0xFF & 0x0F;"), "auto e = 15;");
    EXPECT_EQ(f.body("var g = 1 << 40;"), "auto g = 1099511627776;");
    EXPECT_EQ(f.body("long h = 3000000000 + 3000000000;"), "int64_t h = int64_t{6000000000};");
    EXPECT_EQ(f.body("var m = -9223372036854775807 - 1;"), "auto m = INT64_MIN;");
    EXPECT_EQ(f.body("var z = 1 / 0;"), "auto z = hot::div(1, 0);"); // no value: the expression stays
    EXPECT_EQ(f.body("var n = i * 2 + 3 * 4;"), "auto n = i * 2 + 12;");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, FoldingKeepsTheSuffixes)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("var m = 1L << 3;"), "auto m = int64_t{8};");
    EXPECT_EQ(f.body("var u1 = 1ul + 1;"), "auto u1 = uint64_t{2u};");
    EXPECT_EQ(f.body("var h = 0.5f * 2;"), "auto h = 1.0f;");
    EXPECT_EQ(f.body("var k = 0.5f * 2d;"), "auto k = 1.0;"); // double is wider than float
    EXPECT_EQ(f.body("var n = 2u * 3;"), "auto n = 6u;");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, LiteralShiftIsExactUpToUlong)
{
    // Rule 3: the result of a literal shift is exact. It is a long, or a ulong when it does not fit a long.
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("var x = 1 << 62;"), "auto x = 4611686018427387904;");
    EXPECT_EQ(f.body("var y = 1 << 63;"), "auto y = 9223372036854775808u;");
    EXPECT_EQ(f.body("ulong z = 1 << 63;"), "uint64_t z = uint64_t{9223372036854775808u};");
    EXPECT_EQ(f.body("var w = 3 << 61;"), "auto w = 6917529027641081856;");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

// A shift of a long literal keeps the low 64 bits, as C# does: "1L << 63" is long.MinValue.
TEST(LiteralRules, SignedLongShiftWrapsToTwosComplement)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("long a = 1L << 63;"), "int64_t a = INT64_MIN;");
    EXPECT_EQ(f.body("long b = 3L << 62;"), "int64_t b = -int64_t{4611686018427387904};");
    EXPECT_EQ(f.body("long c = 1L << 62;"), "int64_t c = int64_t{4611686018427387904};");
    EXPECT_EQ(f.body("ulong d = 1UL << 63;"), "uint64_t d = uint64_t{9223372036854775808u};");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, LiteralShiftThatDoesNotFitIsAnError)
{
    Fixture f;
    add_numbers(f);
    f.body("var a = 1 << 64;");
    f.body("var b = 3 << 63;");
    f.body("long c = 1 << 63;");
    const auto errors = f.errors();
    ASSERT_EQ(errors.size(), 3u);
    EXPECT_NE(errors[0].find("does not fit the type ulong"), std::string::npos) << errors[0];
    EXPECT_NE(errors[1].find("does not fit the type ulong"), std::string::npos) << errors[1];
    EXPECT_NE(errors[2].find("is out of range for the type int64_t"), std::string::npos) << errors[2];
}

TEST(LiteralRules, NoContextGivesTheDefaultType)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("var a = 1;"), "auto a = 1;");
    EXPECT_EQ(f.body("var b = 3000000000;"), "auto b = 3000000000;"); // long
    EXPECT_EQ(f.body("var c = 1.5;"), "auto c = 1.5;");               // double
    EXPECT_EQ(f.body("var d1 = 0xFFFFFFFF;"), "auto d1 = int64_t{0xFFFFFFFF};"); // long, not uint
    EXPECT_EQ(f.body("var e = 5u;"), "auto e = 5u;");                  // uint
    EXPECT_EQ(f.body("var g = 1_000;"), "auto g = 1000;");
    EXPECT_EQ(f.body("f = 0xFFFFFFFF;"), "f = 0xFFFFFFFF;");           // a context that the translator knows: no change
    f.param("k"); // a local without a known type: the legacy float literal stays
    EXPECT_EQ(f.expr("k + 1.5"), "k + 1.5f");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, SuffixGivesTheType)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("var a = 1l;"), "auto a = int64_t{1};");
    EXPECT_EQ(f.body("var b = 1L;"), "auto b = int64_t{1};");
    EXPECT_EQ(f.body("var c = 1ul;"), "auto c = uint64_t{1u};");
    EXPECT_EQ(f.body("var d1 = 1f;"), "auto d1 = 1.0f;");
    EXPECT_EQ(f.body("var e = 1d;"), "auto e = 1.0;");
    EXPECT_EQ(f.expr("1l << j"), "hot::shl(int64_t{1}, j)");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(LiteralRules, TypedValuesKeepTheConversionTable)
{
    // Rule 6: the literal rules do not reach a typed value. A double for a float still warns.
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("float x = d;"), "float x = d;");
    ASSERT_EQ(f.diag.warnings.size(), 1u);
    EXPECT_NE(f.diag.warnings[0].msg.find("implicit conversion from 'double' to 'float'"), std::string::npos);
}

TEST(LiteralRules, ANewLiteralTypeWarns)
{
    // MIGRATION-TEMP: remove after migration (the warning of a new result type)
    Fixture f;
    add_numbers(f);
    f.body("var a = 1.5;");
    f.body("var b = 0xFFFFFFFF;");
    f.body("float ok = 1.5;");
    f.body("double ok2 = 1.5;");
    f.body("var ok3 = 1.5d;");
    ASSERT_EQ(f.diag.warnings.size(), 2u);
    EXPECT_NE(f.diag.warnings[0].msg.find("the type of '1.5' is double now"), std::string::npos) << f.diag.warnings[0].msg;
    EXPECT_NE(f.diag.warnings[1].msg.find("the type of '0xFFFFFFFF' is long now"), std::string::npos)
        << f.diag.warnings[1].msg;
}

// ---- int with uint gives long

TEST(IntWithUint, TheResultIsLong)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("i + u"), "static_cast<int64_t>(i) + u");
    EXPECT_EQ(f.expr("u - i"), "u - static_cast<int64_t>(i)");
    EXPECT_EQ(f.expr("i * u"), "static_cast<int64_t>(i) * u");
    EXPECT_EQ(f.expr("i < u"), "static_cast<int64_t>(i) < u");
    EXPECT_EQ(f.expr("u == i"), "u == static_cast<int64_t>(i)");
    EXPECT_EQ(f.expr("i & u"), "static_cast<int64_t>(i) & u");
    EXPECT_EQ(f.expr("i + 1u"), "static_cast<int64_t>(i) + 1u");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(IntWithUint, OtherPairsStayPlain)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.expr("i + j"), "i + j");
    EXPECT_EQ(f.expr("u + 1"), "u + 1");
    EXPECT_EQ(f.expr("i + 1"), "i + 1");
    EXPECT_EQ(f.expr("l + u"), "l + u");
    EXPECT_EQ(f.expr("u << i"), "hot::shl(u, i)"); // a shift takes the type of the left operand
    EXPECT_EQ(f.expr("f + u"), "f + u");
    EXPECT_EQ(f.diag.warnings.size(), 0u);
}

TEST(IntWithUint, EachExpressionWarns)
{
    // MIGRATION-TEMP: remove after migration (the warning of a new result type)
    Fixture f;
    add_numbers(f);
    f.expr("i + u");
    ASSERT_EQ(f.diag.warnings.size(), 1u);
    EXPECT_NE(f.diag.warnings[0].msg.find("the type of 'i + u' is long now: int with uint gives long"), std::string::npos)
        << f.diag.warnings[0].msg;
}

// ---- the checked block

TEST(CheckedBlock, ArithmeticUsesTheCheckedHelpers)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("checked { var r = i + j * 2; }"), "{ auto r = hot::checked_add(i, hot::checked_mul(j, 2)); }");
    EXPECT_EQ(f.body("checked { i = i - j; }"), "{ i = hot::checked_sub(i, j); }");
    EXPECT_EQ(f.body("checked { i = -j; }"), "{ i = hot::checked_neg(j); }");
    EXPECT_EQ(f.body("checked { i += j; i -= 1; i *= j; }"),
        "{ hot::checked_add_assign(i, j); hot::checked_sub_assign(i, 1); hot::checked_mul_assign(i, j); }");
    EXPECT_EQ(f.body("checked { var q = i / j; }"), "{ auto q = hot::checked_div(i, j); }");
    EXPECT_EQ(f.body("checked { i = i % j; i /= j; i %= j; }"),
        "{ i = hot::checked_mod(i, j); hot::checked_div_assign(i, j); hot::checked_mod_assign(i, j); }");
    EXPECT_EQ(f.body("var q = i / j;"), "auto q = hot::div(i, j);"); // outside the block the case wraps
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(CheckedBlock, FloatsAndLiteralsStayPlain)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("checked { var r = f + d; var s = -f; var t = 2 + 3; var v = f * 2; }"),
        "{ auto r = f + d; auto s = -f; auto t = 5; auto v = f * 2; }");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(CheckedBlock, TheBlockEndsTheScope)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("checked { i = i + j; } i = i + j;"), "{ i = hot::checked_add(i, j); } i = i + j;");
    EXPECT_EQ(f.body("checked { { i = i + j; } }"), "{ { i = hot::checked_add(i, j); } }");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(CheckedBlock, IncrementAndDecrementUseTheHelpers)
{
    Fixture f;
    add_numbers(f);
    EXPECT_EQ(f.body("checked { i++; --j; }"), "{ hot::checked_add_assign(i, 1); hot::checked_sub_assign(j, 1); }");
    EXPECT_EQ(f.body("checked { var a = i++; var b = ++i; var c = j--; }"),
        "{ auto a = hot::checked_add_post_assign(i, 1); auto b = hot::checked_add_assign(i, 1);"
        " auto c = hot::checked_sub_post_assign(j, 1); }");
    EXPECT_EQ(f.body("checked { f++; }"), "{ f++; }"); // a float does not overflow
    EXPECT_EQ(f.body("i++;"), "i++;");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(CheckedBlock, UnknownTypeIncrementUsesTheStepHelpers)
{
    Fixture f;
    f.param("it");
    EXPECT_EQ(f.body("checked { it++; --it; var a = it++; }"),
        "{ hot::checked_inc(it); hot::checked_dec(it); auto a = hot::checked_post_inc(it); }");
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}

TEST(CheckedBlock, LambdaBodyKeepsTheContext)
{
    Fixture f;
    add_numbers(f);
    const std::string out = f.body("checked { var g = () => { i++; return i + j; }; }");
    EXPECT_NE(out.find("hot::checked_add_assign(i, 1)"), std::string::npos) << out;
    EXPECT_NE(out.find("hot::checked_add(i, j)"), std::string::npos) << out;
    EXPECT_EQ(f.diag.items.size(), 0u) << f.errors()[0];
}
