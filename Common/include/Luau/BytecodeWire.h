// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace Luau
{

// Readers of serialized bytecode. Each reads a value at `offset` and moves `offset` past it. They assume that the bytecode is
// valid and don't check for the end of the data.
template<typename T>
inline T read(const char* data, size_t& offset)
{
    T result;
    memcpy(&result, data + offset, sizeof(T));
    offset += sizeof(T);

    return result;
}

inline uint64_t readVarInt64(const char* data, size_t& offset)
{
    uint64_t result = 0;
    unsigned int shift = 0;

    uint8_t byte;

    do
    {
        byte = read<uint8_t>(data, offset);
        result |= uint64_t(byte & 127) << shift;
        shift += 7;
    } while (byte & 128);

    return result;
}

inline unsigned int readVarInt(const char* data, size_t& offset)
{
    return (unsigned int)(readVarInt64(data, offset));
}

} // namespace Luau
