// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stdint.h>

namespace Luau
{

// The next number from a PCG32 random number generator, whose state it advances. `math.random` and the random padding in
// native code use it.
inline uint32_t pcg32Random(uint64_t& state)
{
    const uint64_t increment = 105;

    uint64_t oldstate = state;
    state = oldstate * 6364136223846793005ULL + increment;
    uint32_t xorshifted = uint32_t(((oldstate >> 18u) ^ oldstate) >> 27u);
    uint32_t rot = uint32_t(oldstate >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((-int32_t(rot)) & 31));
}

// The state of a generator seeded with `seed`
inline uint64_t pcg32Seed(uint64_t seed)
{
    uint64_t state = 0;
    pcg32Random(state);
    state += seed;
    pcg32Random(state);
    return state;
}

} // namespace Luau
