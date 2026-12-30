// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lua.h"
#include "lualib.h"

#include "lstate.h"
#include "lcommon.h"
#include "lbuffer.h"
#include "lapi.h"
#include "ldebug.h"
#include "ldo.h"
#include "linteger.h"
#include "lnumutils.h"
#include "lstate.h"

#if defined(LUAU_BIG_ENDIAN)
#include <endian.h>
#endif

LUAU_FASTFLAGVARIABLE(LuwuBufferIsFrozen)
LUAU_FASTFLAGVARIABLE(DebugLuwuBufferBatched)
LUAU_FASTFLAGVARIABLE(DebugLuwuBufferComparison)
LUAU_FASTFLAG(DebugLuwuIntegers)

#include <string.h>

// while C API returns 'size_t' for binary compatibility in case of future extensions,
// in the current implementation, length and offset are limited to 31 bits
// because offset is limited to an integer, a single 64bit comparison can be used and will not overflow
#define isoutofbounds(offset, len, accessize) (uint64_t(unsigned(offset)) + (accessize) > uint64_t(len))

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): a batch accesses `count` values of `accessize` bytes
// each, starting at `offset` and stepping by `accessize` after every value; the same 31 bit limit on offset and
// count keeps this 64bit comparison overflow free
#define isoutofboundsbatch(offset, len, count, accessize) \
    (uint64_t(unsigned(offset)) + uint64_t(unsigned(count)) * uint64_t(accessize) > uint64_t(len))

static_assert(MAX_BUFFER_SIZE <= INT_MAX, "current implementation can't handle a larger limit");

#if defined(LUAU_BIG_ENDIAN)
template<typename T>
inline T buffer_swapbe(T v)
{
    if (sizeof(T) == 8)
        return htole64(v);
    else if (sizeof(T) == 4)
        return htole32(v);
    else if (sizeof(T) == 2)
        return htole16(v);
    else
        return v;
}
#endif

// Luwu structured runtime errors: raises an OutOfRange for reading or writing `size` bytes at `offset` of a buffer of `len`
// bytes. The bit functions pass all three in bits. The error is about the offset, or about the size when no offset can fit it.
static l_noret raiseoutofbounds(
    lua_State* L,
    double offset,
    double len,
    double size
)
{
    bool validoffset = offset >= 0 && offset <= len;
    bool validsize = size >= 0 && size <= len;
    const char* message = "buffer access out of bounds";
    if (validoffset && !validsize)
        luaG_raiseoutofrange(L, LUWU_ERRORAT_CALLER, size, 0, len - offset, luaG_errortext(L, "%s", message));

    luaG_raiseoutofrange(L, LUWU_ERRORAT_CALLER, offset, 0, validsize ? len - size : len, luaG_errortext(L, "%s", message));
}

// Luwu structured runtime errors: raises an OutOfRange for a count of bits that a number can't hold
static l_noret raisebitcount(lua_State* L, int bitcount)
{
    luaG_raiseoutofrange(L, LUWU_ERRORAT_CALLER, bitcount, 0, 32, luaG_errortext(L, "bit count is out of range of [0; 32]"));
}

static int buffer_create(lua_State* L)
{
    int size = luaL_checkinteger(L, 1);

    luaL_argcheck(L, size >= 0, 1, "size");

    lua_newbuffer(L, size);
    return 1;
}

static int buffer_fromstring(lua_State* L)
{
    size_t len = 0;
    const char* val = luaL_checklstring(L, 1, &len);

    void* data = lua_newbuffer(L, len);
    memcpy(data, val, len);
    return 1;
}

static int buffer_tostring(lua_State* L)
{
    size_t len = 0;
    void* data = luaL_checkbuffer(L, 1, &len);

    lua_pushlstring(L, (char*)data, len);
    return 1;
}

template<typename T>
static int buffer_readinteger(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffer(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);

    if (isoutofbounds(offset, len, sizeof(T)))
        raiseoutofbounds(L, offset, double(len), sizeof(T));

    T val;
    memcpy(&val, (char*)buf + offset, sizeof(T));

#if defined(LUAU_BIG_ENDIAN)
    val = buffer_swapbe(val);
#endif

    lua_pushnumber(L, double(val));
    return 1;
}

template<typename T>
static int buffer_writeinteger(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    int value = luaL_checkunsigned(L, 3);

    if (isoutofbounds(offset, len, sizeof(T)))
        raiseoutofbounds(L, offset, double(len), sizeof(T));

    T val = T(value);

#if defined(LUAU_BIG_ENDIAN)
    val = buffer_swapbe(val);
#endif

    memcpy((char*)buf + offset, &val, sizeof(T));
    return 0;
}


template<typename T, typename StorageType>
static int buffer_readfp(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffer(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);

    if (isoutofbounds(offset, len, sizeof(T)))
        raiseoutofbounds(L, offset, double(len), sizeof(T));

    T val;

#if defined(LUAU_BIG_ENDIAN)
    static_assert(sizeof(T) == sizeof(StorageType), "type size must match to reinterpret data");
    StorageType tmp;
    memcpy(&tmp, (char*)buf + offset, sizeof(tmp));
    tmp = buffer_swapbe(tmp);

    memcpy(&val, &tmp, sizeof(tmp));
#else
    memcpy(&val, (char*)buf + offset, sizeof(T));
#endif

    lua_pushnumber(L, double(val));
    return 1;
}

template<typename T, typename StorageType>
static int buffer_writefp(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    double value = luaL_checknumber(L, 3);

    if (isoutofbounds(offset, len, sizeof(T)))
        raiseoutofbounds(L, offset, double(len), sizeof(T));

    T val = T(value);

#if defined(LUAU_BIG_ENDIAN)
    static_assert(sizeof(T) == sizeof(StorageType), "type size must match to reinterpret data");
    StorageType tmp;
    memcpy(&tmp, &val, sizeof(tmp));
    tmp = buffer_swapbe(tmp);

    memcpy((char*)buf + offset, &tmp, sizeof(tmp));
#else
    memcpy((char*)buf + offset, &val, sizeof(T));
#endif

    return 0;
}

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): unpack* reads `count` values, returning them all as
// return values; the whole batch is bounds checked before the first value is read so that a batch that runs off
// the end of the buffer never returns partial data
//
// unpack reserves the stack space for every return value before pushing any of them, this both avoids growing the
// stack per value and lets us fail before returning a partial batch
static void buffer_reserveretvals(lua_State* L, int count)
{
    if (!lua_checkstack(L, count))
        luaL_error(L, "too many values to unpack");
}

template<typename T>
static int buffer_unpackinteger(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffer(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    int count = luaL_checkinteger(L, 3);

    luaL_argcheck(L, count >= 1, 3, "count");

    if (isoutofboundsbatch(offset, len, count, sizeof(T)))
        luaL_error(L, "buffer access out of bounds");

    buffer_reserveretvals(L, count);

    char* data = (char*)buf + offset;

    for (int i = 0; i < count; i++)
    {
        T val;
        memcpy(&val, data + size_t(i) * sizeof(T), sizeof(T));

#if defined(LUAU_BIG_ENDIAN)
        val = buffer_swapbe(val);
#endif

        lua_pushnumber(L, double(val));
    }

    return count;
}

template<typename T, typename StorageType>
static int buffer_unpackfp(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffer(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    int count = luaL_checkinteger(L, 3);

    luaL_argcheck(L, count >= 1, 3, "count");

    if (isoutofboundsbatch(offset, len, count, sizeof(T)))
        luaL_error(L, "buffer access out of bounds");

    buffer_reserveretvals(L, count);

    char* data = (char*)buf + offset;

    for (int i = 0; i < count; i++)
    {
        T val;

#if defined(LUAU_BIG_ENDIAN)
        static_assert(sizeof(T) == sizeof(StorageType), "type size must match to reinterpret data");
        StorageType tmp;
        memcpy(&tmp, data + size_t(i) * sizeof(T), sizeof(tmp));
        tmp = buffer_swapbe(tmp);

        memcpy(&val, &tmp, sizeof(tmp));
#else
        memcpy(&val, data + size_t(i) * sizeof(T), sizeof(T));
#endif

        lua_pushnumber(L, double(val));
    }

    return count;
}

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): pack* takes the values to write as trailing arguments,
// so the batch size is implied by the argument count (zero values is a valid empty batch); just like with unpack,
// nothing is written unless the whole batch fits
//
// note: every value is type checked before the first write happens, this way an argument that isn't a number -
// which would raise an error halfway through the batch - can't leave a partially packed buffer behind either, and
// a frozen (externally managed, immutable) buffer is rejected before anything is written
template<typename T>
static int buffer_packinteger(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    // the batch size is implied by the trailing values, which start at argument #3
    int count = lua_gettop(L) - 2;

    if (isoutofboundsbatch(offset, len, count, sizeof(T)))
        luaL_error(L, "buffer access out of bounds");

    for (int i = 0; i < count; i++)
    {
        luaL_checkunsigned(L, 3 + i);
    }

    char* data = (char*)buf + offset;

    for (int i = 0; i < count; i++)
    {
        T val = T(luaL_checkunsigned(L, 3 + i));

#if defined(LUAU_BIG_ENDIAN)
        val = buffer_swapbe(val);
#endif

        memcpy(data + size_t(i) * sizeof(T), &val, sizeof(T));
    }

    return 0;
}

template<typename T, typename StorageType>
static int buffer_packfp(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    // the batch size is implied by the trailing values, which start at argument #3
    int count = lua_gettop(L) - 2;

    if (isoutofboundsbatch(offset, len, count, sizeof(T)))
        luaL_error(L, "buffer access out of bounds");

    for (int i = 0; i < count; i++)
    {
        luaL_checknumber(L, 3 + i);
    }

    char* data = (char*)buf + offset;

    for (int i = 0; i < count; i++)
    {
        T val = T(luaL_checknumber(L, 3 + i));

#if defined(LUAU_BIG_ENDIAN)
        static_assert(sizeof(T) == sizeof(StorageType), "type size must match to reinterpret data");
        StorageType tmp;
        memcpy(&tmp, &val, sizeof(tmp));
        tmp = buffer_swapbe(tmp);

        memcpy(data + size_t(i) * sizeof(T), &tmp, sizeof(tmp));
#else
        memcpy(data + size_t(i) * sizeof(T), &val, sizeof(T));
#endif
    }

    return 0;
}

static int buffer_readstring(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffer(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    int size = luaL_checkinteger(L, 3);

    luaL_argcheck(L, size >= 0, 3, "size");

    if (isoutofbounds(offset, len, unsigned(size)))
        raiseoutofbounds(L, offset, double(len), size);

    lua_pushlstring(L, (char*)buf + offset, size);
    return 1;
}

static int buffer_writestring(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    size_t size = 0;
    const char* val = luaL_checklstring(L, 3, &size);
    int count = luaL_optinteger(L, 4, int(size));

    luaL_argcheck(L, count >= 0, 4, "count");

    if (size_t(count) > size)
        luaG_raiseoutofrange(L, LUWU_ERRORAT_CALLER, count, 0, double(size), luaG_errortext(L, "string length overflow"));

    // string size can't exceed INT_MAX at this point
    if (isoutofbounds(offset, len, unsigned(count)))
        raiseoutofbounds(L, offset, double(len), count);

    memcpy((char*)buf + offset, val, count);
    return 0;
}

static int buffer_isfrozen(lua_State* L)
{
    size_t len = 0;
    luaL_checkbuffer(L, 1, &len);

    lua_pushboolean(L, lua_getbuffermode(L, 1) == LUA_BHOST_IMMUTABLE);
    return 1;
}

static int buffer_len(lua_State* L)
{
    size_t len = 0;
    luaL_checkbuffer(L, 1, &len);

    lua_pushnumber(L, double(unsigned(len)));
    return 1;
}

// Luwu: the bytes from `offset` to the end of a buffer of `len` bytes, or -1 when `offset` is outside the buffer, which
// the callers' size check rejects. Upstream computes int(len) - offset, which overflows for an offset near INT_MIN.
static int remainingbytes(size_t len, int offset)
{
    return offset >= 0 && unsigned(offset) <= len ? int(len) - offset : -1;
}

static int buffer_copy(lua_State* L)
{
    size_t tlen = 0;
    void* tbuf = luaL_checkbuffermutable(L, 1, &tlen);
    int toffset = luaL_checkinteger(L, 2);

    size_t slen = 0;
    void* sbuf = luaL_checkbuffer(L, 3, &slen);
    int soffset = luaL_optinteger(L, 4, 0);

    int size = luaL_optinteger(L, 5, remainingbytes(slen, soffset));

    if (size < 0)
        raiseoutofbounds(L, soffset, double(slen), size);

    if (isoutofbounds(soffset, slen, unsigned(size)))
        raiseoutofbounds(L, soffset, double(slen), size);

    if (isoutofbounds(toffset, tlen, unsigned(size)))
        raiseoutofbounds(L, toffset, double(tlen), size);

    memmove((char*)tbuf + toffset, (char*)sbuf + soffset, size);
    return 0;
}

// Luwu buffer.order (rfcs/buffer-comparison.md):
static int buffer_order(lua_State* L)
{
    size_t b1len = 0;
    void* b1buf = luaL_checkbuffer(L, 1, &b1len);

    size_t b2len = 0;
    void* b2buf = luaL_checkbuffer(L, 2, &b2len);

    int b1offset = luaL_optinteger(L, 3, 0);
    int b2offset = luaL_optinteger(L, 4, 0);

    int mincount = (int(b1len) - b1offset) < (int(b2len) - b2offset) 
        ? (int(b1len) - b1offset) : (int(b2len) - b2offset);

    int count = luaL_optinteger(L, 5, mincount);

    if (count < 0)
        luaL_error(L, "buffer access out of bounds");

    if (isoutofbounds(b1offset, b1len, unsigned(count)))
        luaL_error(L, "buffer access out of bounds");

    if (isoutofbounds(b2offset, b2len, unsigned(count)))
        luaL_error(L, "buffer access out of bounds");

    int res = memcmp((char*)b1buf + b1offset, (char*)b2buf + b2offset, count);
    if (res < 0) {
        lua_pushliteral(L, "less");
    } else if (res > 0) {
        lua_pushliteral(L, "greater");
    } else {
        lua_pushliteral(L, "same");
    }

    return 1;
}

// Luwu buffer.equals (rfcs/buffer-comparison.md):
static int buffer_equals(lua_State* L)
{
    size_t b1len = 0;
    void* b1buf = luaL_checkbuffer(L, 1, &b1len);

    size_t b2len = 0;
    void* b2buf = luaL_checkbuffer(L, 2, &b2len);

    if (lua_gettop(L) == 2) {
        lua_pushboolean(L, b1len == b2len && memcmp(b1buf, b2buf, b1len) == 0);
        return 1;
    }

    int b1offset = luaL_checkinteger(L, 3);
    int b2offset = luaL_checkinteger(L, 4);
    int count = luaL_checkinteger(L, 5);

    if (count < 0)
        luaL_error(L, "buffer access out of bounds");

    if (isoutofbounds(b1offset, b1len, unsigned(count)))
        luaL_error(L, "buffer access out of bounds");

    if (isoutofbounds(b2offset, b2len, unsigned(count)))
        luaL_error(L, "buffer access out of bounds");


    int res = memcmp((char*)b1buf + b1offset, (char*)b2buf + b2offset, count);
    if (res == 0) {
        lua_pushboolean(L, 1);
    } else {
        lua_pushboolean(L, 0);
    }

    return 1;
}

static int buffer_fill(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    unsigned value = luaL_checkunsigned(L, 3);
    int size = luaL_optinteger(L, 4, remainingbytes(len, offset));

    if (size < 0)
        raiseoutofbounds(L, offset, double(len), size);

    if (isoutofbounds(offset, len, unsigned(size)))
        raiseoutofbounds(L, offset, double(len), size);

    memset((char*)buf + offset, value & 0xff, size);
    return 0;
}

static int buffer_readbits(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffer(L, 1, &len);
    int64_t bitoffset = luai_num2int64(luaL_checknumber(L, 2));
    int bitcount = luaL_checkinteger(L, 3);

    if (bitoffset < 0)
        raiseoutofbounds(L, double(bitoffset), double(len) * 8, bitcount);

    if (unsigned(bitcount) > 32)
        raisebitcount(L, bitcount);

    if (uint64_t(bitoffset + bitcount) > uint64_t(len) * 8)
        raiseoutofbounds(L, double(bitoffset), double(len) * 8, bitcount);

    unsigned startbyte = unsigned(bitoffset / 8);
    unsigned endbyte = unsigned((bitoffset + bitcount + 7) / 8);

    uint64_t data = 0;

#if defined(LUAU_BIG_ENDIAN)
    for (int i = int(endbyte) - 1; i >= int(startbyte); i--)
        data = (data << 8) + uint8_t(((char*)buf)[i]);
#else
    memcpy(&data, (char*)buf + startbyte, endbyte - startbyte);
#endif

    uint64_t subbyteoffset = bitoffset & 0x7;
    uint64_t mask = (1ull << bitcount) - 1;

    lua_pushunsigned(L, unsigned((data >> subbyteoffset) & mask));
    return 1;
}

static int buffer_writebits(lua_State* L)
{
    size_t len = 0;
    void* buf = luaL_checkbuffermutable(L, 1, &len);
    int64_t bitoffset = luai_num2int64(luaL_checknumber(L, 2));
    int bitcount = luaL_checkinteger(L, 3);
    unsigned value = luaL_checkunsigned(L, 4);

    if (bitoffset < 0)
        raiseoutofbounds(L, double(bitoffset), double(len) * 8, bitcount);

    if (unsigned(bitcount) > 32)
        raisebitcount(L, bitcount);

    if (uint64_t(bitoffset + bitcount) > uint64_t(len) * 8)
        raiseoutofbounds(L, double(bitoffset), double(len) * 8, bitcount);

    unsigned startbyte = unsigned(bitoffset / 8);
    unsigned endbyte = unsigned((bitoffset + bitcount + 7) / 8);

    uint64_t data = 0;

#if defined(LUAU_BIG_ENDIAN)
    for (int i = int(endbyte) - 1; i >= int(startbyte); i--)
        data = data * 256 + uint8_t(((char*)buf)[i]);
#else
    memcpy(&data, (char*)buf + startbyte, endbyte - startbyte);
#endif

    uint64_t subbyteoffset = bitoffset & 0x7;
    uint64_t mask = ((1ull << bitcount) - 1) << subbyteoffset;

    data = (data & ~mask) | ((uint64_t(value) << subbyteoffset) & mask);

#if defined(LUAU_BIG_ENDIAN)
    for (int i = int(startbyte); i < int(endbyte); i++)
    {
        ((char*)buf)[i] = data & 0xff;
        data >>= 8;
    }
#else
    memcpy((char*)buf + startbyte, &data, endbyte - startbyte);
#endif
    return 0;
}

static const luaL_Reg bufferlib[] = {
    {"create", buffer_create},
    {"fromstring", buffer_fromstring},
    {"tostring", buffer_tostring},
    {"readi8", buffer_readinteger<int8_t>},
    {"readu8", buffer_readinteger<uint8_t>},
    {"readi16", buffer_readinteger<int16_t>},
    {"readu16", buffer_readinteger<uint16_t>},
    {"readi32", buffer_readinteger<int32_t>},
    {"readu32", buffer_readinteger<uint32_t>},
    {"readf32", buffer_readfp<float, uint32_t>},
    {"readf64", buffer_readfp<double, uint64_t>},
    {"writei8", buffer_writeinteger<int8_t>},
    {"writeu8", buffer_writeinteger<uint8_t>},
    {"writei16", buffer_writeinteger<int16_t>},
    {"writeu16", buffer_writeinteger<uint16_t>},
    {"writei32", buffer_writeinteger<int32_t>},
    {"writeu32", buffer_writeinteger<uint32_t>},
    {"writef32", buffer_writefp<float, uint32_t>},
    {"writef64", buffer_writefp<double, uint64_t>},
    {"readstring", buffer_readstring},
    {"writestring", buffer_writestring},
    {"len", buffer_len},
    {"copy", buffer_copy},
    {"fill", buffer_fill},
    {"readbits", buffer_readbits},
    {"writebits", buffer_writebits},
    {NULL, NULL},
};

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): registered separately because the whole feature lives
// behind DebugLuwuBufferBatched; the suffix says how many bytes each value occupies (u8/i8=1, u16/i16=2, u32/i32/f32=4,
// f64=8), which is also the step taken between consecutive values of the batch
static const luaL_Reg bufferlib_batched[] = {
    {"unpacki8", buffer_unpackinteger<int8_t>},
    {"unpacku8", buffer_unpackinteger<uint8_t>},
    {"unpacki16", buffer_unpackinteger<int16_t>},
    {"unpacku16", buffer_unpackinteger<uint16_t>},
    {"unpacki32", buffer_unpackinteger<int32_t>},
    {"unpacku32", buffer_unpackinteger<uint32_t>},
    {"unpackf32", buffer_unpackfp<float, uint32_t>},
    {"unpackf64", buffer_unpackfp<double, uint64_t>},
    {"packi8", buffer_packinteger<int8_t>},
    {"packu8", buffer_packinteger<uint8_t>},
    {"packi16", buffer_packinteger<int16_t>},
    {"packu16", buffer_packinteger<uint16_t>},
    {"packi32", buffer_packinteger<int32_t>},
    {"packu32", buffer_packinteger<uint32_t>},
    {"packf32", buffer_packfp<float, uint32_t>},
    {"packf64", buffer_packfp<double, uint64_t>},
    {NULL, NULL},
};

// Luwu Integers (rfcs/integers.md): the width in bytes of the sized mode at `arg`. A dynamically-sized integer has none.
static size_t checkintegerbytes(lua_State* L, int arg, IntegerMode mode)
{
    int width = luaZ_modewidth(mode);
    if (width == 0)
        luaL_argerrorL(L, arg, "a dynamically-sized integer has no fixed width; cast it to a sized mode first");
    return size_t(width / 8);
}

// Luwu Integers (rfcs/integers.md): `buffer.readinteger(b, offset, mode)`, little-endian in as many bytes as the mode
// takes
static int buffer_readintegerofmode(lua_State* L)
{
    size_t len = 0;
    const unsigned char* data = (const unsigned char*)luaL_checkbuffer(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    IntegerMode mode = luaZ_checkmode(L, 3);
    size_t bytes = checkintegerbytes(L, 3, mode);

    if (isoutofbounds(offset, len, bytes))
        raiseoutofbounds(L, offset, double(len), double(bytes));

    uint64_t bits = 0;
    for (size_t i = 0; i < bytes; i++)
        bits |= uint64_t(data[offset + i]) << (8 * i);

    luaZ_setint(L->top, int64_t(bits), mode);
    incr_top(L);
    return 1;
}

// Luwu Integers (rfcs/integers.md): `buffer.writeinteger(b, offset, value)`, in as many bytes as the value's mode takes
static int buffer_writeintegerofmode(lua_State* L)
{
    size_t len = 0;
    unsigned char* data = (unsigned char*)luaL_checkbuffermutable(L, 1, &len);
    int offset = luaL_checkinteger(L, 2);
    const TValue* value = luaA_toobject(L, 3);
    if (!value || !ttisinteger(value))
        luaL_typeerrorL(L, 3, "integer");
    size_t bytes = checkintegerbytes(L, 3, integermode(value));

    if (isoutofbounds(offset, len, bytes))
        raiseoutofbounds(L, offset, double(len), double(bytes));

    uint64_t bits = luaZ_bits(value);
    for (size_t i = 0; i < bytes; i++)
        data[offset + i] = (unsigned char)(bits >> (8 * i));
    return 0;
}

int luaopen_buffer(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    luaL_register(L, LUA_BUFFERLIBNAME, bufferlib);

    if (FFlag::DebugLuwuBufferBatched)
        luaL_register(L, NULL, bufferlib_batched);

    if (FFlag::LuwuBufferIsFrozen)
    {
        lua_pushcfunction(L, buffer_isfrozen, "isfrozen");
        lua_setfield(L, -2, "isfrozen");
    }

    if (FFlag::DebugLuwuBufferComparison)
    {
        lua_pushcfunction(L, buffer_order, "order");
        lua_setfield(L, -2, "order");

        lua_pushcfunction(L, buffer_equals, "equals");
        lua_setfield(L, -2, "equals");
    }

    if (FFlag::DebugLuwuIntegers)
    {
        lua_pushcfunction(L, buffer_readintegerofmode, "readinteger");
        lua_setfield(L, -2, "readinteger");
        lua_pushcfunction(L, buffer_writeintegerofmode, "writeinteger");
        lua_setfield(L, -2, "writeinteger");
    }

    return 1;
}
