// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Utf8.h"

#include <stdint.h>
#include <string.h>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace Luau
{
namespace Serialization
{

size_t utf8CharacterLength(const unsigned char* text, size_t available)
{
    unsigned char lead = text[0];
    if (lead < 0x80)
        return 1;

    // the range the second byte must be in, which rules out overlong forms, surrogates and codepoints past U+10FFFF
    size_t length = 0;
    unsigned char low = 0x80;
    unsigned char high = 0xbf;
    if (lead >= 0xc2 && lead <= 0xdf)
        length = 2;
    else if (lead == 0xe0)
        length = 3, low = 0xa0;
    else if (lead >= 0xe1 && lead <= 0xec)
        length = 3;
    else if (lead == 0xed)
        length = 3, high = 0x9f;
    else if (lead >= 0xee && lead <= 0xef)
        length = 3;
    else if (lead == 0xf0)
        length = 4, low = 0x90;
    else if (lead >= 0xf1 && lead <= 0xf3)
        length = 4;
    else if (lead == 0xf4)
        length = 4, high = 0x8f;
    else
        return 0;

    if (available < length || text[1] < low || text[1] > high)
        return 0;
    for (size_t i = 2; i < length; i++)
    {
        if ((text[i] & 0xc0) != 0x80)
            return 0;
    }
    return length;
}

size_t findInvalidUtf8From(const char* text, size_t from, size_t length)
{
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(text);
    size_t i = from;
    while (i < length)
    {
        // runs of ASCII are skipped many bytes at a time
#if defined(__SSE2__) || defined(_M_X64)
        while (i + 16 <= length && _mm_movemask_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + i))) == 0)
            i += 16;
#endif
        while (i + 8 <= length)
        {
            uint64_t word;
            memcpy(&word, bytes + i, 8);
            if (word & 0x8080808080808080ull)
                break;
            i += 8;
        }
        while (i < length && bytes[i] < 0x80)
            i++;
        if (i == length)
            break;

        size_t character = utf8CharacterLength(bytes + i, length - i);
        if (character == 0)
            return i;
        i += character;
    }
    return length;
}

} // namespace Serialization
} // namespace Luau
