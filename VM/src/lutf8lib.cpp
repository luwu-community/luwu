// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lualib.h"

#include "lstate.h"
#include "lcommon.h"
#include "lstate.h"
#include "lunicode.h"

LUAU_FASTFLAG(DebugLuwuUnicodeText)

#define MAXUNICODE 0x10FFFF

#define iscont(p) ((*(p) & 0xC0) == 0x80)

// from strlib
// translate a relative string position: negative means back from end
static int u_posrelat(int pos, size_t len)
{
    if (pos >= 0)
        return pos;
    else if (0u - (size_t)pos > len)
        return 0;
    else
        return (int)len + pos + 1;
}

/*
** Decode one UTF-8 sequence, returning NULL if byte sequence is invalid.
*/
static const char* utf8_decode(const char* o, int* val)
{
    static const unsigned int limits[] = {0xFF, 0x7F, 0x7FF, 0xFFFF};
    const unsigned char* s = (const unsigned char*)o;
    unsigned int c = s[0];
    unsigned int res = 0; // final result
    if (c < 0x80)         // ascii?
        res = c;
    else
    {
        int count = 0; // to count number of continuation bytes
        while (c & 0x40)
        {                                   // still have continuation bytes?
            int cc = s[++count];            // read next byte
            if ((cc & 0xC0) != 0x80)        // not a continuation byte?
                return NULL;                // invalid byte sequence
            res = (res << 6) | (cc & 0x3F); // add lower 6 bits from cont. byte
            c <<= 1;                        // to test next bit
        }
        res |= ((c & 0x7F) << (count * 5)); // add first byte
        if (count > 3 || res > MAXUNICODE || res <= limits[count])
            return NULL; // invalid byte sequence
        if (unsigned(res - 0xD800) < 0x800)
            return NULL; // surrogate
        s += count;      // skip continuation bytes read
    }
    if (val)
        *val = res;
    return (const char*)s + 1; // +1 to include first byte
}

/*
** utf8len(s [, i [, j]]) --> number of characters that start in the
** range [i,j], or nil + current position if 's' is not well formed in
** that interval
*/
static int utflen(lua_State* L)
{
    int n = 0;
    size_t len;
    const char* s = luaL_checklstring(L, 1, &len);
    int posi = u_posrelat(luaL_optinteger(L, 2, 1), len);
    int posj = u_posrelat(luaL_optinteger(L, 3, -1), len);
    luaL_argcheck(L, 1 <= posi && --posi <= (int)len, 2, "initial position out of string");
    luaL_argcheck(L, --posj < (int)len, 3, "final position out of string");
    while (posi <= posj)
    {
        const char* s1 = utf8_decode(s + posi, NULL);
        if (s1 == NULL)
        {                                 // conversion error?
            lua_pushnil(L);               // return nil ...
            lua_pushinteger(L, posi + 1); // ... and current position
            return 2;
        }
        posi = (int)(s1 - s);
        n++;
    }
    lua_pushinteger(L, n);
    return 1;
}

/*
** codepoint(s, [i, [j]])  -> returns codepoints for all characters
** that start in the range [i,j]
*/
static int codepoint(lua_State* L)
{
    size_t len;
    const char* s = luaL_checklstring(L, 1, &len);
    int posi = u_posrelat(luaL_optinteger(L, 2, 1), len);
    int pose = u_posrelat(luaL_optinteger(L, 3, posi), len);
    int n;
    const char* se;
    luaL_argcheck(L, posi >= 1, 2, "out of range");
    luaL_argcheck(L, pose <= (int)len, 3, "out of range");
    if (posi > pose)
        return 0;               // empty interval; return no values
    if (pose - posi >= INT_MAX) // (int -> int) overflow?
        luaL_error(L, "string slice too long");
    n = (int)(pose - posi) + 1;
    luaL_checkstack(L, n, "string slice too long");
    n = 0;
    se = s + pose;
    for (s += posi - 1; s < se;)
    {
        int code;
        s = utf8_decode(s, &code);
        if (s == NULL)
            luaL_error(L, "invalid UTF-8 code");
        lua_pushinteger(L, code);
        n++;
    }
    return n;
}

// from Lua 5.3 lobject.h
#define UTF8BUFFSZ 8

// from Lua 5.3 lobject.c, copied verbatim + static
static int luaO_utf8esc(char* buff, unsigned long x)
{
    int n = 1; // number of bytes put in buffer (backwards)
    LUAU_ASSERT(x <= 0x10FFFF);
    if (x < 0x80) // ascii?
        buff[UTF8BUFFSZ - 1] = cast_to(char, x);
    else
    {                            // need continuation bytes
        unsigned int mfb = 0x3f; // maximum that fits in first byte
        do
        { // add continuation bytes
            buff[UTF8BUFFSZ - (n++)] = cast_to(char, 0x80 | (x & 0x3f));
            x >>= 6;   // remove added bits
            mfb >>= 1; // now there is one less bit available in first byte
        } while (x > mfb); // still needs continuation byte?
        buff[UTF8BUFFSZ - n] = cast_to(char, (~mfb << 1) | x); // add first byte
    }
    return n;
}

// lighter replacement for pushutfchar; doesn't push any string onto the stack
static int buffutfchar(lua_State* L, int arg, char* buff, const char** charstr)
{
    int code = luaL_checkinteger(L, arg);
    luaL_argcheck(L, 0 <= code && code <= MAXUNICODE, arg, "value out of range");
    int l = luaO_utf8esc(buff, cast_to(long, code));
    *charstr = buff + UTF8BUFFSZ - l;
    return l;
}

/*
** utfchar(n1, n2, ...)  -> char(n1)..char(n2)...
**
** This version avoids the need to make more invasive upgrades elsewhere (like
** implementing the %U escape in lua_pushfstring) and avoids pushing string
** objects for each codepoint in the multi-argument case. -Jovanni
*/
static int utfchar(lua_State* L)
{
    char buff[UTF8BUFFSZ];
    const char* charstr;

    int n = lua_gettop(L); // number of arguments
    if (n == 1)
    { // optimize common case of single char
        int l = buffutfchar(L, 1, buff, &charstr);
        lua_pushlstring(L, charstr, l);
    }
    else
    {
        luaL_Strbuf b;
        luaL_buffinit(L, &b);
        for (int i = 1; i <= n; i++)
        {
            int l = buffutfchar(L, i, buff, &charstr);
            luaL_addlstring(&b, charstr, l);
        }
        luaL_pushresult(&b);
    }
    return 1;
}

/*
** offset(s, n, [i])  -> index where n-th character counting from
**   position 'i' starts; 0 means character at 'i'.
*/
static int byteoffset(lua_State* L)
{
    size_t len;
    const char* s = luaL_checklstring(L, 1, &len);
    int n = luaL_checkinteger(L, 2);
    int posi = (n >= 0) ? 1 : (int)len + 1;
    posi = u_posrelat(luaL_optinteger(L, 3, posi), len);
    luaL_argcheck(L, 1 <= posi && --posi <= (int)len, 3, "position out of range");
    if (n == 0)
    {
        // find beginning of current byte sequence
        while (posi > 0 && iscont(s + posi))
            posi--;
    }
    else
    {
        if (iscont(s + posi))
            luaL_error(L, "initial position is a continuation byte");
        if (n < 0)
        {
            while (n < 0 && posi > 0)
            { // move back
                do
                { // find beginning of previous character
                    posi--;
                } while (posi > 0 && iscont(s + posi));
                n++;
            }
        }
        else
        {
            n--; // do not move for 1st character
            while (n > 0 && posi < (int)len)
            {
                do
                { // find beginning of next character
                    posi++;
                } while (iscont(s + posi)); // (cannot pass final '\0')
                n--;
            }
        }
    }
    if (n == 0) // did it find given character?
        lua_pushinteger(L, posi + 1);
    else // no such character
        lua_pushnil(L);
    return 1;
}

static int iter_aux(lua_State* L)
{
    size_t len;
    const char* s = luaL_checklstring(L, 1, &len);
    int n = lua_tointeger(L, 2) - 1;
    if (n < 0) // first iteration?
        n = 0; // start from here
    else if (n < (int)len)
    {
        n++; // skip current byte
        while (iscont(s + n))
            n++; // and its continuations
    }
    if (n >= (int)len)
        return 0; // no more codepoints
    else
    {
        int code;
        const char* next = utf8_decode(s + n, &code);
        if (next == NULL || iscont(next))
            luaL_error(L, "invalid UTF-8 code");
        lua_pushinteger(L, n + 1);
        lua_pushinteger(L, code);
        return 2;
    }
}

static int iter_codes(lua_State* L)
{
    luaL_checkstring(L, 1);
    lua_pushcfunction(L, iter_aux, NULL);
    lua_pushvalue(L, 1);
    lua_pushinteger(L, 0);
    return 3;
}

// pattern to match a single UTF-8 character
#define UTF8PATT "[\0-\x7F\xC2-\xF4][\x80-\xBF]*"

// Luwu Unicode text handling: grapheme clusters, normalization and codepoint slicing.

// The iterator utf8.graphemes returns. Its upvalues are the text and the byte offset of the next cluster, read and
// written directly: going through lua_upvalueindex and lua_replace cost a quarter of a loop over short strings.
static int graphemes_aux(lua_State* L)
{
    Closure* cl = curr_func(L);
    TString* ts = tsvalue(&cl->c.upvals[0]);
    const char* text = getstr(ts);
    size_t length = ts->len;
    // strings are shorter than INT_MAX, and int converts to and from double in one instruction
    size_t start = size_t(int(nvalue(&cl->c.upvals[1])));
    if (start >= length)
        return 0;

    // in ASCII text, every byte but a carriage return is a cluster of its own
    bool asciiByte = ts->textstate == LUAU_TEXT_ASCII && text[start] != '\r';
    size_t end = asciiByte ? start + 1 : Luau::Unicode::nextGraphemeBoundary(text, length, start);
    setnvalue(&cl->c.upvals[1], double(int(end)));

    lua_pushinteger(L, int(start + 1));
    lua_pushlstring(L, text + start, end - start);
    return 2;
}

// An iterator over the extended grapheme clusters of the text, giving each one's byte offset and the cluster.
static int utf8_graphemes(lua_State* L)
{
    size_t length;
    luaU_checkutf8(L, 1, &length);
    lua_settop(L, 1);
    lua_pushinteger(L, 0);
    lua_pushcclosure(L, graphemes_aux, NULL, 2);
    return 1;
}

static int utf8_normalize(lua_State* L)
{
    static const char* const forms[] = {"nfc", "nfd", "nfkc", "nfkd", NULL};

    size_t length;
    bool ascii;
    const char* text = luaU_checkutf8(L, 1, &length, &ascii);
    Luau::Unicode::NormalizationForm form = Luau::Unicode::NormalizationForm(luaL_checkoption(L, 2, "nfc", forms));

    // text that's already normalized is returned as it is, so normalize(s) == s is a cheap check. ASCII is in every
    // form.
    if (ascii)
    {
        lua_settop(L, 1);
        return 1;
    }
    if (!Luau::Unicode::kFullUnicode)
        luaU_nofullunicode(L, "utf8.normalize");
    if (Luau::Unicode::isNormalized(text, length, form))
    {
        lua_settop(L, 1);
        return 1;
    }

    std::string result;
    Luau::Unicode::normalize(result, text, length, form);
    luaU_pushstdstring(L, result);
    return 1;
}

// The byte offset of the codepoint after the one at offset `pos`. An invalid sequence counts as one codepoint.
static size_t nextcodepoint(const char* text, size_t length, size_t pos)
{
    Luau::Unicode::decodeUtf8(text, length, pos);
    return pos;
}

static int countcodepoints(const char* text, size_t length)
{
    int count = 0;
    for (size_t pos = 0; pos < length; count++)
        pos = nextcodepoint(text, length, pos);
    return count;
}

// Like string.sub, counting codepoints instead of bytes.
static int utf8_sub(lua_State* L)
{
    size_t length;
    bool ascii;
    const char* text = luaU_checktext(L, 1, &length, &ascii);
    int first = luaL_checkinteger(L, 2);
    int last = luaL_optinteger(L, 3, -1);

    // negative positions count from the end, which needs the length first
    if (first < 0 || last < 0)
    {
        int count = ascii ? int(length) : countcodepoints(text, length);
        first = u_posrelat(first, count);
        last = u_posrelat(last, count);
    }
    if (first < 1)
        first = 1;
    if (first > last)
    {
        lua_pushliteral(L, "");
        return 1;
    }

    if (ascii)
    {
        luaU_pushbytesub(L, text, length, first, last);
        return 1;
    }

    size_t start = length;
    size_t end = length;
    size_t pos = 0;
    for (int index = 1; pos < length; index++)
    {
        if (index == first)
            start = pos;
        pos = nextcodepoint(text, length, pos);
        if (index == last)
        {
            end = pos;
            break;
        }
    }

    lua_pushlstring(L, text + start, end - start);
    return 1;
}

// Reverses the extended grapheme clusters of the text, so accents stay on their letters and emoji stay whole.
static int utf8_reverse(lua_State* L)
{
    size_t length;
    const char* text = luaU_checkutf8(L, 1, &length);

    luaL_Strbuf b;
    char* out = luaL_buffinitsize(L, &b, length);
    size_t pos = 0;
    while (pos < length)
    {
        size_t end = Luau::Unicode::nextGraphemeBoundary(text, length, pos);
        memcpy(out + length - end, text + pos, end - pos);
        pos = end;
    }
    luaL_pushresultsize(&b, length);
    return 1;
}

static const luaL_Reg unicodefuncs[] = {
    {"graphemes", utf8_graphemes},
    {"normalize", utf8_normalize},
    {"sub", utf8_sub},
    {"reverse", utf8_reverse},
    {NULL, NULL},
};

static const luaL_Reg funcs[] = {
    {"offset", byteoffset},
    {"codepoint", codepoint},
    {"char", utfchar},
    {"len", utflen},
    {"codes", iter_codes},
    {NULL, NULL},
};

int luaopen_utf8(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    luaL_register(L, LUA_UTF8LIBNAME, funcs);

    lua_pushlstring(L, UTF8PATT, sizeof(UTF8PATT) / sizeof(char) - 1);
    lua_setfield(L, -2, "charpattern");

    if (FFlag::DebugLuwuUnicodeText)
    {
        luaL_register(L, NULL, unicodefuncs);
        lua_pushstring(L, Luau::Unicode::version());
        lua_setfield(L, -2, "unicodeversion");
    }

    return 1;
}
