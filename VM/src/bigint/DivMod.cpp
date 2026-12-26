// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "DivMod.h"
#include "Cmp.h"

namespace Luau {
namespace BigInt {

// Division works on 32-bit halves of the limbs, so every product and every two-digit dividend fits in 64 bits.
// Half 0 is the low half of limb 0 and half 1 is its high half.
static uint64_t getHalf(const uint64_t* limbs, size_t index) {
    return (limbs[index / 2] >> (index % 2 * 32)) & 0xffffffff;
}

static void setHalf(uint64_t* limbs, size_t index, uint64_t value) {
    uint32_t shift = index % 2 * 32;
    limbs[index / 2] = (limbs[index / 2] & ~(uint64_t(0xffffffff) << shift)) | ((value & 0xffffffff) << shift);
}

// How many halves the normalized, nonzero `digits` takes
static size_t countHalves(Digits digits) {
    LUAU_ASSERT(digits.len > 0 && digits[digits.len - 1] != 0);
    size_t halves = size_t(digits.len) * 2;
    return getHalf(digits.ptr, halves - 1) == 0 ? halves - 1 : halves;
}

// Divides by a single half, which long division does without estimating a digit
static void divideByHalf(RWDigits* q, RWDigits* rem, Digits n, uint64_t divisor, Interrupter& interrupter) {
    uint64_t remainder = 0;
    for (size_t i = countHalves(n); i-- > 0; ) {
        uint64_t dividend = (remainder << 32) | getHalf(n.ptr, i);
        if (q)
            setHalf(q->ptr, i, dividend / divisor);
        remainder = dividend % divisor;
        interrupter.spend(1);
    }

    rem->ptr[0] = remainder;
    rem->len = remainder != 0 ? 1 : 0;
}

// Subtracts `digit * divisor` from the halves of `value` that start at `position`, and returns the digit that leaves
// the difference positive: `digit`, or one less when it was too large.
static uint64_t subtractProduct(uint64_t* value, size_t position, const uint64_t* divisor, size_t divisorHalves, uint64_t digit) {
    uint64_t borrow = 0;
    for (size_t i = 0; i < divisorHalves; i++) {
        uint64_t product = digit * getHalf(divisor, i) + borrow;
        uint64_t current = getHalf(value, position + i);
        uint64_t low = product & 0xffffffff;
        setHalf(value, position + i, current - low);
        borrow = (product >> 32) + (current < low ? 1 : 0);
    }

    uint64_t top = getHalf(value, position + divisorHalves);
    setHalf(value, position + divisorHalves, top - borrow);
    if (top >= borrow)
        return digit;

    uint64_t carry = 0;
    for (size_t i = 0; i < divisorHalves; i++) {
        uint64_t sum = getHalf(value, position + i) + getHalf(divisor, i) + carry;
        setHalf(value, position + i, sum);
        carry = sum >> 32;
    }
    setHalf(value, position + divisorHalves, getHalf(value, position + divisorHalves) + carry);
    return digit - 1;
}

// Performs division and modulo operations simultaneously on absolute values (n / d).
// Stores quotient in `q` (if not null) and remainder in `rem` (which initially starts as a copy of `n`).
// This is Knuth's long division (The Art of Computer Programming, volume 2, 4.3.1, algorithm D): each step estimates one
// 32-bit digit of the quotient from the top digits, so it takes O((n.len - d.len + 1) * d.len) time.
//
// `scratch` needs a capacity of at least n.len + d.len + 1.
//
// NOTE: `q` will be automatically cleared to zero and normalized internally, so callers
// do not need to pre-clear the quotient buffer before calling this function.
void DivModAbs(RWDigits* q, RWDigits* rem, Digits n, Digits d, RWDigits scratch, Interrupter& interrupter) {
    if (d.len == 0) {
        // Handled by caller (luaG_runerror)
        return;
    }
    
    int cmp = CmpAbs(n, d);
    
    // Fast path: if numerator is smaller than denominator (1/2 etc.), quotient is 0 and remainder is n.
    if (cmp < 0) {
        if (q) q->len = 0;
        // rem is already a copy of n
        return;
    }
    
    // Fast path: if they are exactly equal, quotient is 1 and remainder is 0.
    if (cmp == 0) {
        if (q) {
            q->ptr[0] = 1;
            q->len = 1;
        }
        rem->len = 0;
        return;
    }
    
    if (q) {
        q->len = n.len - d.len + 1;
        LUAU_ASSERT(q->len <= q->cap);
        for (uint32_t i = 0; i < q->len; i++) q->ptr[i] = 0;
    }

    size_t divisorHalves = countHalves(d);
    if (divisorHalves == 1) {
        divideByHalf(q, rem, n, d[0], interrupter);
        if (q) normalize(*q);
        return;
    }

    // Shift both numbers left until the divisor's top half has its top bit set. An estimated digit is then at most 2 too
    // large. The dividend gets one more limb for the bits shifted out.
    LUAU_ASSERT(scratch.cap >= size_t(n.len) + d.len + 1);
    uint64_t* dividend = scratch.ptr;
    uint64_t* divisor = scratch.ptr + n.len + 1;
    int shift = 0;
    while (((getHalf(d.ptr, divisorHalves - 1) << shift) & 0x80000000) == 0) shift++;

    // shifting a limb by 64 is undefined, so the bits from the limb below move in two steps
    for (uint32_t i = 0; i <= n.len; i++) {
        uint64_t high = i < n.len ? n[i] << shift : 0;
        uint64_t low = i > 0 ? n[i - 1] >> 1 >> (63 - shift) : 0;
        dividend[i] = high | low;
    }
    for (uint32_t i = 0; i < d.len; i++) {
        uint64_t low = i > 0 ? d[i - 1] >> 1 >> (63 - shift) : 0;
        divisor[i] = (d[i] << shift) | low;
    }

    uint64_t top = getHalf(divisor, divisorHalves - 1);
    uint64_t second = getHalf(divisor, divisorHalves - 2);
    for (size_t position = countHalves(n) - divisorHalves + 1; position-- > 0; ) {
        uint64_t leading = (getHalf(dividend, position + divisorHalves) << 32) | getHalf(dividend, position + divisorHalves - 1);
        uint64_t next = getHalf(dividend, position + divisorHalves - 2);
        uint64_t digit = leading / top;
        uint64_t left = leading % top;
        // the divisor's second digit corrects the estimate, until `left` takes more than 32 bits and it can't be too large
        while (left <= 0xffffffff && (digit > 0xffffffff || digit * second > ((left << 32) | next))) {
            digit--;
            left += top;
        }

        digit = subtractProduct(dividend, position, divisor, divisorHalves, digit);
        if (q) setHalf(q->ptr, position, digit);
        interrupter.spend(d.len);
    }

    // what's left of the dividend is the remainder, shifted
    rem->len = d.len;
    LUAU_ASSERT(rem->len <= rem->cap);
    for (uint32_t i = 0; i < d.len; i++) {
        rem->ptr[i] = (dividend[i] >> shift) | (dividend[i + 1] << 1 << (63 - shift));
    }
    normalize(*rem);
    if (q) normalize(*q);
}

} // namespace BigInt
} // namespace Luau
