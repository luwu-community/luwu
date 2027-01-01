// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Luwu Integers (rfcs/integers.md): integer literal parsing shared by the parser and the VM's `integer` library. The VM
// builds as C++11, so this header must too.
namespace Luau
{

enum class ParseIntResult
{
    Ok,
    Malformed,
    Overflow
};

// Parses all of `str` as an integer in `base` (2, 10 or 16). Base 10 takes a sign and gives a signed 64-bit value. Bases
// 2 and 16 give the full unsigned 64-bit bit pattern; hexadecimal keeps its `0x` prefix, binary has it removed.
inline ParseIntResult parseInt(const char* str, int base, int64_t& outResult)
{
    // A bare "-" or "+" or empty string is malformed.
    if (str[0] == '\0')
        return ParseIntResult::Malformed;

    if ((str[0] == '-' || str[0] == '+') && str[1] == '\0')
        return ParseIntResult::Malformed;

    if (base == 2 && str[0] == '0' && (str[1] == 'b' || str[1] == 'B'))
        return ParseIntResult::Malformed;

    char* end = nullptr;

    if (base == 10)
    {
        bool isNegative = false;
        const char* p = str;
        if (*p == '-')
        {
            isNegative = true;
            p++;
        }
        else if (*p == '+')
        {
            p++;
        }

        while (*p == '0')
            p++;

        // "-0" and "+0" properly collapse to positive zero here
        if (*p == '\0')
        {
            outResult = 0;
            return ParseIntResult::Ok;
        }

        unsigned long long u = strtoull(p, &end, 10);

        if (end == p || *end != '\0')
            return ParseIntResult::Malformed;

        if ((u == ULLONG_MAX) && (errno == ERANGE))
        {
            // 'errno' might have been set before we called 'strtoull', but we don't want the overhead of resetting a TLS variable on each call
            // so we only reset it when we get a result that might be an out-of-range error and parse again to make sure
            errno = 0;
            u = strtoull(p, &end, 10);

            if (errno == ERANGE)
                return ParseIntResult::Overflow;
        }

        if (!isNegative && u <= (uint64_t)INT64_MAX)
        {
            outResult = (int64_t)u;
            return ParseIntResult::Ok;
        }
        else if (isNegative && u <= (uint64_t)INT64_MAX + 1)
        {
            outResult = (int64_t)(0ULL - u);
            return ParseIntResult::Ok;
        }
        else
        {
            return ParseIntResult::Overflow;
        }
    }
    else
    {
        // hex and binary literals represent bit patterns covering the full uint64 range
        unsigned long long u = strtoull(str, &end, base);

        if (end == str || *end != '\0')
            return ParseIntResult::Malformed;

        if ((u == ULLONG_MAX) && (errno == ERANGE))
        {
            errno = 0;
            u = strtoull(str, &end, base);

            if (errno == ERANGE)
                return ParseIntResult::Overflow;
        }

        outResult = (int64_t)u;
        return ParseIntResult::Ok;
    }
}

// Parses all of `digits` as an unsigned integer in `base` (2, 8, 10 or 16), with no sign or prefix. A literal's sign is a
// separate unary minus, so this reads the full unsigned 64-bit range.
inline ParseIntResult parseIntegerMagnitude(const char* digits, int base, uint64_t& outResult)
{
    if (digits[0] == '\0')
        return ParseIntResult::Malformed;

    uint64_t value = 0;
    bool overflow = false;

    for (const char* p = digits; *p; ++p)
    {
        int digit = -1;
        if (*p >= '0' && *p <= '9')
            digit = *p - '0';
        else if (*p >= 'a' && *p <= 'f')
            digit = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F')
            digit = *p - 'A' + 10;

        if (digit < 0 || digit >= base)
            return ParseIntResult::Malformed;

        bool fits = value <= (UINT64_MAX - uint64_t(digit)) / uint64_t(base);
        if (fits)
            value = value * uint64_t(base) + uint64_t(digit);
        else
            overflow = true;
    }

    if (overflow)
        return ParseIntResult::Overflow;

    outResult = value;
    return ParseIntResult::Ok;
}

// An exponent can add at most this many zeros to an integer's digits, because a typo could otherwise ask for gigabytes
static const size_t kMaxExponentZeros = 100000;

enum class DecimalIntegerResult
{
    Ok,
    Malformed,
    // the value has a nonzero digit after its point
    Fraction,
    // the exponent adds more than kMaxExponentZeros
    TooLarge,
};

// A whole decimal number written with a point or an exponent, like `1.4e3`, as the digits of its value
struct DecimalInteger
{
    // the digits before and after the point
    const char* whole;
    size_t wholelen;
    const char* fraction;
    size_t fractionlen;
    // how many digits the value has
    size_t length;

    // Writes the `length` digits of the value to `out`. The caller adds any terminator.
    void write(char* out) const
    {
        for (size_t i = 0; i < length; i++)
        {
            if (i < wholelen)
                out[i] = whole[i];
            else if (i - wholelen < fractionlen)
                out[i] = fraction[i - wholelen];
            else
                out[i] = '0';
        }
    }
};

// Reads the digits of all of `text`, an unsigned decimal number like `42`, `1.5e3`, or `.25`. No float is involved.
inline DecimalIntegerResult parseDecimalInteger(const char* text, DecimalInteger& out)
{
    const char* const kDigits = "0123456789";

    out.whole = text;
    out.wholelen = strspn(text, kDigits);
    const char* p = text + out.wholelen;

    out.fraction = p;
    out.fractionlen = 0;
    if (*p == '.')
    {
        out.fraction = p + 1;
        out.fractionlen = strspn(out.fraction, kDigits);
        p = out.fraction + out.fractionlen;
    }

    size_t digitcount = out.wholelen + out.fractionlen;
    if (digitcount == 0)
        return DecimalIntegerResult::Malformed;

    // past this the exponent's exact value doesn't matter
    const long long kSaturated = 1000000000000LL;
    long long exponent = 0;
    if (*p == 'e' || *p == 'E')
    {
        p++;
        bool negative = *p == '-';
        if (*p == '-' || *p == '+')
            p++;

        if (strspn(p, kDigits) == 0)
            return DecimalIntegerResult::Malformed;

        for (; *p >= '0' && *p <= '9'; p++)
        {
            if (exponent < kSaturated)
                exponent = exponent * 10 + (*p - '0');
        }

        if (negative)
            exponent = -exponent;
    }

    if (*p != '\0')
        return DecimalIntegerResult::Malformed;

    size_t significant = digitcount;
    while (significant > 0)
    {
        size_t i = significant - 1;
        char digit = i < out.wholelen ? out.whole[i] : out.fraction[i - out.wholelen];
        if (digit != '0')
            break;
        significant--;
    }

    // zero has one digit however large its exponent is
    if (significant == 0)
    {
        out.whole = "0";
        out.wholelen = 1;
        out.fractionlen = 0;
        out.length = 1;
        return DecimalIntegerResult::Ok;
    }

    long long length = static_cast<long long>(out.wholelen) + exponent;
    if (length < static_cast<long long>(significant))
        return DecimalIntegerResult::Fraction;
    if (length > static_cast<long long>(digitcount + kMaxExponentZeros))
        return DecimalIntegerResult::TooLarge;

    out.length = static_cast<size_t>(length);
    return DecimalIntegerResult::Ok;
}

} // namespace Luau
