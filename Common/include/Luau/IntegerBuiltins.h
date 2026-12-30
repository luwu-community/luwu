// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Bytecode.h"

#include <string.h>

namespace Luau
{

// Luwu Integers (rfcs/integers.md): a bit function of the `integer` library that's a builtin, both as `integer.name(i, ...)`
// and as the method `i:name(...)`. The compiler makes a method call with `minArgs` to `maxArgs` arguments after the
// receiver try the builtin first; it only runs for an integer receiver.
struct IntegerBitBuiltin
{
    const char* name;
    LuauBuiltinFunction bfid;
    int minArgs;
    int maxArgs;
};

inline constexpr IntegerBitBuiltin kIntegerBitBuiltins[] = {
    {"band", LBF_INTEGER_BAND, 1, 2},
    {"bor", LBF_INTEGER_BOR, 1, 2},
    {"bxor", LBF_INTEGER_BXOR, 1, 2},
    {"bnot", LBF_INTEGER_BNOT, 0, 0},
    {"lshift", LBF_INTEGER_LSHIFT, 1, 1},
    {"rshift", LBF_INTEGER_RSHIFT, 1, 1},
    {"lrotate", LBF_INTEGER_LROTATE, 1, 1},
    {"rrotate", LBF_INTEGER_RROTATE, 1, 1},
    {"btest", LBF_INTEGER_BTEST, 1, 2},
    {"extract", LBF_INTEGER_EXTRACT, 1, 2},
    {"countlz", LBF_INTEGER_COUNTLZ, 0, 0},
    {"countrz", LBF_INTEGER_COUNTRZ, 0, 0},
    {"popcount", LBF_INTEGER_POPCOUNT, 0, 0},
    {"bswap", LBF_INTEGER_BSWAP, 0, 0},
};

inline const IntegerBitBuiltin* findIntegerBitBuiltin(const char* name)
{
    for (const IntegerBitBuiltin& builtin : kIntegerBitBuiltins)
    {
        if (strcmp(name, builtin.name) == 0)
            return &builtin;
    }
    return nullptr;
}

// The bit function with the builtin id `bfid`, or null when that's another builtin
inline const IntegerBitBuiltin* findIntegerBitBuiltin(int bfid)
{
    for (const IntegerBitBuiltin& builtin : kIntegerBitBuiltins)
    {
        if (bfid == builtin.bfid)
            return &builtin;
    }
    return nullptr;
}

} // namespace Luau
