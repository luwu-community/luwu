// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lobject.h"
#include "ltm.h"
#include "lnumutils.h"

// Luwu Integers (rfcs/integers.md): integers of every mode. An integer that fits in 64 bits is stored inline
// (LUA_TINTEGER) with its mode in `extra[0]`. A sized integer holds its value sign- or zero-extended to 64 bits, so a
// `u64` past INT64_MAX holds its bits. A dynamically-sized integer that doesn't fit is a bigint (LUA_THEAPINTEGER).
// Every result that fits in 64 bits is stored inline, so equal integers always have the same representation.

#define integermode(o) (IntegerMode((o)->extra[0]))

// Whether `o` is `integer.dynamic.min` or `integer.dynamic.max`. The limits are bigints without digits, so the inline
// fast paths in the interpreter and native code reject them by their tag.
inline bool luaZ_islimit(const TValue* o)
{
    return ttype(o) == LUA_THEAPINTEGER && ((const HeapInteger*)o->value.gc)->isLimit;
}

// A new `integer.dynamic.min` (`negative`) or `integer.dynamic.max`. The integer library makes one of each per state.
LUAI_FUNC HeapInteger* luaZ_newlimit(lua_State* L, bool negative);
// Raises an error about passing the limit `o` where only a finite integer works, as `what` ("write the digits of")
LUAI_FUNC l_noret luaZ_limiterror(lua_State* L, const TValue* o, const char* what);

// The most bits a shift, field or power of a dynamically-sized integer may reach, so a typo can't ask for gigabytes
static const uint64_t kMaxDynamicBits = uint64_t(1) << 32;

// What converting a value to an integer of some mode gave
enum IntegerConversion
{
    IntegerConversion_Ok,
    // the value is above the mode's largest value
    IntegerConversion_Overflow,
    // the value is below the mode's smallest value
    IntegerConversion_Underflow,
};

// Bitwise operations for luaZ_bitwise
enum IntegerBitwise
{
    IntegerBitwise_And,
    IntegerBitwise_Or,
    IntegerBitwise_Xor,
};

// The suffix of `mode` ("u8", ...), and "int" for a dynamically-sized integer
LUAI_FUNC const char* luaZ_modename(IntegerMode mode);
// The width of `mode` in bits, or 0 for a dynamically-sized integer
LUAI_FUNC int luaZ_modewidth(IntegerMode mode);

// An integer operator (`op` is TM_ADD to TM_UNM) on two integers, which raises for integers of different modes.
// `rc` is ignored for TM_UNM.
LUAI_FUNC void luaZ_arith(lua_State* L, StkId ra, const TValue* rb, const TValue* rc, TMS op);
// `<` and `<=` where `l` or `r` is an integer: raises Error.InvalidComparison unless both have one mode
LUAI_FUNC int luaZ_lessthan(lua_State* L, const TValue* l, const TValue* r);
LUAI_FUNC int luaZ_lessequal(lua_State* L, const TValue* l, const TValue* r);
// -1, 0 or 1 as `a` is below, equal to or above `b`, which has the same mode. `integer.dynamic.min` is below every other
// `int` and `integer.dynamic.max` above.
LUAI_FUNC int luaZ_compare(const TValue* a, const TValue* b);
// -1, 0 or 1 as `o` is negative, zero or positive
LUAI_FUNC int luaZ_sign(const TValue* o);

LUAI_FUNC int luaZ_equal(const TValue* a, const TValue* b);
LUAI_FUNC int luaZ_equalkey(const TKey* a, const TValue* b);
LUAI_FUNC unsigned luaZ_hash(const TValue* o);

// `value` wrapped to `mode`; a dynamically-sized `value` is taken as signed
LUAI_FUNC void luaZ_setint(TValue* res, int64_t value, IntegerMode mode);
// `value` as an unsigned 64-bit integer in `mode`, wrapped for a sized mode and a bigint past INT64_MAX for a dynamic one
LUAI_FUNC void luaZ_setunsigned(lua_State* L, TValue* res, uint64_t value, IntegerMode mode);
// The integer `o` in `mode`, unless it's out of the mode's range
LUAI_FUNC IntegerConversion luaZ_convert(lua_State* L, TValue* res, const TValue* o, IntegerMode mode);
// The whole number `n` (not NaN) as an integer in `mode`, unless it's out of the mode's range
LUAI_FUNC IntegerConversion luaZ_fromnumber(lua_State* L, TValue* res, double n, IntegerMode mode);
// The dynamically-sized integer whose decimal digits are `digits`, with an optional leading minus. Returns false when
// `digits` isn't a decimal integer. An `interruptible` call can run the interrupt callback, which moves the stack and
// collects garbage, so `res` can't be on the stack and `digits` has to be reachable.
LUAI_FUNC bool luaZ_fromdecimal(lua_State* L, TValue* res, const char* digits, bool interruptible);
// The number nearest to `o`; returns whether it's exactly `o`. Past the range of a number it's an infinity, and the
// limits of `int` are exactly the infinities.
LUAI_FUNC bool luaZ_tonumber(const TValue* o, double* n);

// The bits of an inline integer
LUAI_FUNC uint64_t luaZ_bits(const TValue* o);
// The number of bits of `o`'s absolute value: 0 for zero
LUAI_FUNC uint64_t luaZ_bitlength(const TValue* o);
// 2 to the power `exponent` as a dynamically-sized integer
LUAI_FUNC void luaZ_powerof2(lua_State* L, TValue* res, uint64_t exponent);
// `a op b` on integers of one mode; a dynamically-sized integer acts as if it had infinitely many sign bits
LUAI_FUNC void luaZ_bitwise(lua_State* L, TValue* res, const TValue* a, const TValue* b, IntegerBitwise op);

// Pushes `o` in decimal, without its suffix. The limits of `int` are "-inf" and "inf".
LUAI_FUNC void luaZ_pushstring(lua_State* L, const TValue* o);
// Pushes the literal that reads back as `o`, which `%q` writes: its digits and suffix (`300u16`, `-5int`), or
// `integer.dynamic.max` and `integer.dynamic.min` for the limits
LUAI_FUNC void luaZ_pushliteral(lua_State* L, const TValue* o);
// Pushes the integer the string at stack `idx` writes: any string `integer.cast` reads, or the name of a limit. Raises
// what `integer.cast` raises for any other string.
LUAI_FUNC void luaZ_pushparsedliteral(lua_State* L, int idx);
// Writes an inline `o` in decimal to `buf`, which holds at least LUAI_MAXINT2STR characters, and returns the end
LUAI_FUNC char* luaZ_formatinline(const TValue* o, char* buf);
// Pushes the digits of `o` in base 2^`bitsperdigit` (1, 3 or 4). A sized integer writes the bits of its width; a
// dynamically-sized one writes a minus and its absolute value.
LUAI_FUNC void luaZ_pushpow2digits(lua_State* L, const TValue* o, int bitsperdigit, bool upper);

// Luwu Integers (rfcs/integers.md): `rb op rc` (TM_ADD, TM_SUB or TM_MUL) for two inline integers of one mode, the
// interpreter's fast path. Returns false when the result needs the slow path: other operands, or an `int` result past
// 64 bits.
template<TMS op>
LUAU_FORCEINLINE bool luaZ_fastarith(TValue* ra, const TValue* rb, const TValue* rc)
{
    static_assert(op == TM_ADD || op == TM_SUB || op == TM_MUL, "only operators that can't raise");

    bool sameMode = ttype(rb) == LUA_TINTEGER && ttype(rc) == LUA_TINTEGER && rb->extra[0] == rc->extra[0];
    if (!sameMode)
        return false;

    IntegerMode mode = integermode(rb);
    if (mode == IntegerMode_Dynamic)
    {
        int64_t result = 0;
        bool overflow = false;
        if (op == TM_ADD)
            overflow = luau_add_overflow(rb->value.l, rc->value.l, &result);
        else if (op == TM_SUB)
            overflow = luau_sub_overflow(rb->value.l, rc->value.l, &result);
        else
            overflow = luau_mul_overflow(rb->value.l, rc->value.l, &result);

        if (overflow)
            return false;
        setintegersmi(ra, result, IntegerMode_Dynamic);
        return true;
    }

    uint64_t x = uint64_t(rb->value.l);
    uint64_t y = uint64_t(rc->value.l);
    uint64_t result = op == TM_ADD ? x + y : (op == TM_SUB ? x - y : x * y);
    setintegersmi(ra, wrapIntegerToMode(int64_t(result), mode), mode);
    return true;
}

// The number of zero bits below the lowest set bit of nonzero `o`'s absolute value
LUAI_FUNC uint64_t luaZ_trailingzeros(const TValue* o);

// A count (an exponent, a shift) that isn't negative as 64 bits. A bigint count becomes a count past every width with the
// same parity, which is all a power of 0, 1 or -1 needs.
LUAI_FUNC uint64_t luaZ_count(const TValue* o);
// Writes `base ^ exponent` to `ra`: a sized result wraps, and an `int` grows
LUAI_FUNC void luaZ_pow(lua_State* L, StkId ra, const TValue* base, uint64_t exponent);

// Pushes the `integer.Mode` object of `mode`; the integer library has to be open
LUAI_FUNC void luaZ_pushmode(lua_State* L, IntegerMode mode);
// `integer.dynamic.min` (`negative`) or `integer.dynamic.max`; the integer library has to be open
LUAI_FUNC const TValue* luaZ_limit(lua_State* L, bool negative);
// The mode of `o` when it's an `integer.Mode` object, or -1; the integer library has to be open for any to match
LUAI_FUNC int luaZ_modeof(lua_State* L, const TValue* o);
// The mode of the `integer.Mode` object at stack `idx`, or -1 when it isn't one
LUAI_FUNC int luaZ_tomode(lua_State* L, int idx);
// The mode of the `integer.Mode` object at stack `idx`, raising when it isn't one
LUAI_FUNC IntegerMode luaZ_checkmode(lua_State* L, int idx);
