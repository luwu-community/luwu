// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>

// Luwu Serialization (rfcs/serialization.md): checking that text is UTF-8. JSON and Luwon text are UTF-8 (RFC 8259 and
// Luwon's own rule), so decoding refuses text that isn't, JSON refuses to write a string that isn't, and Luwon writes the
// bytes that aren't part of a character as escapes.

namespace Luau
{
namespace Serialization
{

// The length of the UTF-8 character at `text` (1 to 4), or 0 when the bytes there aren't one: a stray continuation byte,
// a truncated or overlong sequence, a surrogate, or a codepoint past U+10FFFF
size_t utf8CharacterLength(const unsigned char* text, size_t available);

// findInvalidUtf8 past the first `from` bytes, which are ASCII
size_t findInvalidUtf8From(const char* text, size_t from, size_t length);

// The offset of the first byte of `text` that isn't part of a UTF-8 character, or `length` when it's all UTF-8. Most
// strings are short ASCII, which is checked here without a call.
inline size_t findInvalidUtf8(const char* text, size_t length)
{
    size_t i = 0;
    while (i < length && i < 16 && (unsigned char)text[i] < 0x80)
        i++;
    return i == length ? length : findInvalidUtf8From(text, i, length);
}

} // namespace Serialization
} // namespace Luau
