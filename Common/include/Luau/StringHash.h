// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

// Luwu: the string hash LuwuFastStringHash selects, shared by the VM (luaS_hash in lstring.cpp) and the compiler
// (BytecodeBuilder::getStringHash), so both compute the same value.
//
// Strings of up to kShortStringHash bytes keep Lua 5.1's hash, which upstream also uses for them: it takes a byte per
// step, which is quick for a few bytes, and it spreads short keys well. Its byte loads also don't wait on byte stores
// that just wrote the string, as concatenation and number formatting do, where 4- and 8-byte loads would.
//
// Longer strings take 16 bytes per step, mixed like wyhash and rapidhash: a 64x64->128-bit multiply whose two halves are
// xored together. Every byte goes into the hash. The string table and tables index a bucket with the hash's low bits,
// and the final multiply mixes every input bit into them. Upstream takes 12 bytes per step and then a byte per step for
// the last 31 or fewer, so a string of 17 to 63 bytes costs it up to 31 dependent steps.
//
// The seed is a constant, so a string's hash and the order `pairs` visits string keys in are the same in every run. An
// attacker who can choose many keys can still make them collide (HashDoS), as with upstream's hash: a per-process seed
// would stop that, at the cost of deterministic iteration order.

namespace Luau
{

namespace StringHashDetail
{

// wyhash's default secret
const uint64_t kSecret0 = 0x2d358dccaa6c78a5ull;
const uint64_t kSecret1 = 0x8bb84b93962eacc9ull;
const uint64_t kSecret2 = 0x4b33a62ed433d4a3ull;

// The low and high halves of `a * b` as a 128-bit product, xored together
inline uint64_t mix(uint64_t a, uint64_t b)
{
#if defined(__SIZEOF_INT128__)
    __uint128_t product = (__uint128_t)a * b;
    return uint64_t(product) ^ uint64_t(product >> 64);
#elif defined(_MSC_VER) && defined(_M_X64)
    uint64_t high = 0;
    uint64_t low = _umul128(a, b, &high);
    return low ^ high;
#else
    uint64_t alow = a & 0xffffffff, ahigh = a >> 32;
    uint64_t blow = b & 0xffffffff, bhigh = b >> 32;
    uint64_t lowlow = alow * blow, lowhigh = alow * bhigh, highlow = ahigh * blow, highhigh = ahigh * bhigh;
    uint64_t middle = (lowlow >> 32) + (lowhigh & 0xffffffff) + (highlow & 0xffffffff);
    uint64_t low = (lowlow & 0xffffffff) | (middle << 32);
    uint64_t high = highhigh + (lowhigh >> 32) + (highlow >> 32) + (middle >> 32);
    return low ^ high;
#endif
}

inline uint64_t read64(const char* p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

} // namespace StringHashDetail

// Strings up to this long keep Lua 5.1's hash
const size_t kShortStringHash = 16;

inline uint32_t fastStringHash(const char* str, size_t len)
{
    using namespace StringHashDetail;

    if (len <= kShortStringHash)
    {
        // Lua 5.1's hash, which luaS_hash also computes for strings under 32 bytes
        uint32_t h = uint32_t(len);
        for (size_t i = len; i > 0; --i)
            h ^= (h << 5) + (h >> 2) + uint8_t(str[i - 1]);
        return h;
    }

    uint64_t seed = kSecret0;
    const char* p = str;
    size_t left = len;
    while (left > 16)
    {
        seed = mix(read64(p) ^ kSecret1, read64(p + 8) ^ seed);
        p += 16;
        left -= 16;
    }

    // the last 16 bytes, which may overlap ones the loop took
    uint64_t a = read64(p + left - 16);
    uint64_t b = read64(p + left - 8);
    uint64_t hash = mix(mix(a ^ kSecret1, b ^ seed) ^ kSecret2 ^ uint64_t(len), seed ^ kSecret1);
    return uint32_t(hash) ^ uint32_t(hash >> 32);
}

} // namespace Luau
