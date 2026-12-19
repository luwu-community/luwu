// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lunicode.h"

#include "lualib.h"

#include "lapi.h"
#include "lstate.h"

// The string's LUAU_TEXT_* state, scanning it the first time.
static uint8_t textstate(TString* ts)
{
    if (ts->textstate != LUAU_TEXT_UNKNOWN)
        return ts->textstate;

    const char* text = getstr(ts);
    size_t length = ts->len;
    size_t nonAscii = Luau::Unicode::findNonAscii(text, length);
    uint8_t state = LUAU_TEXT_ASCII;
    if (nonAscii != length)
    {
        bool valid = Luau::Unicode::findInvalidUtf8(text + nonAscii, length - nonAscii) == length - nonAscii;
        state = valid ? LUAU_TEXT_UTF8 : LUAU_TEXT_INVALID;
    }
    ts->textstate = state;
    return state;
}

uint8_t luaU_textstate(TString* ts)
{
    return textstate(ts);
}

// Argument `arg` as a string; luaL_checklstring converts a number to one in place.
static TString* checkstring(lua_State* L, int arg, size_t* length)
{
    luaL_checklstring(L, arg, length);
    return tsvalue(luaA_toobject(L, arg));
}

const char* luaU_checkutf8(lua_State* L, int arg, size_t* length, bool* ascii)
{
    TString* ts = checkstring(L, arg, length);
    uint8_t state = textstate(ts);
    if (state == LUAU_TEXT_INVALID)
    {
        size_t invalid = Luau::Unicode::findInvalidUtf8(getstr(ts), *length);
        luaL_error(L, "invalid UTF-8 at byte %d; use a buffer for binary data", int(invalid + 1));
    }

    if (ascii)
        *ascii = state == LUAU_TEXT_ASCII;
    return getstr(ts);
}

const char* luaU_checktext(lua_State* L, int arg, size_t* length, bool* ascii)
{
    TString* ts = checkstring(L, arg, length);
    *ascii = textstate(ts) == LUAU_TEXT_ASCII;
    return getstr(ts);
}

void luaU_markascii(lua_State* L)
{
    tsvalue(luaA_toobject(L, -1))->textstate = LUAU_TEXT_ASCII;
}

void luaU_pushbytesub(lua_State* L, const char* text, size_t length, int first, int last)
{
    size_t start = size_t(first) <= length ? size_t(first) - 1 : length;
    size_t end = size_t(last) < length ? size_t(last) : length;
    if (start == 0 && end == length)
        lua_settop(L, 1);
    else
        lua_pushlstring(L, text + start, end - start);
}

Luau::Unicode::CaseLocale luaU_optcaselocale(lua_State* L, int arg)
{
    static const char* const names[] = {"tr", "az", "lt", NULL};
    if (lua_isnoneornil(L, arg))
        return Luau::Unicode::CaseLocale::Default;

    switch (luaL_checkoption(L, arg, NULL, names))
    {
    case 0:
    case 1:
        return Luau::Unicode::CaseLocale::Turkic;
    default:
        return Luau::Unicode::CaseLocale::Lithuanian;
    }
}

void luaU_pushstdstring(lua_State* L, const std::string& text)
{
    lua_pushlstring(L, text.data(), text.size());
}

l_noret luaU_nofullunicode(lua_State* L, const char* function)
{
    luaL_error(L, "%s needs Unicode tables that this build of Luwu leaves out (it was built with LUWU_NO_FULL_UNICODE)", function);
}
