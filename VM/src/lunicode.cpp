// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lunicode.h"

#include "lualib.h"

const char* luaU_checkutf8(lua_State* L, int arg, size_t* length)
{
    const char* text = luaL_checklstring(L, arg, length);
    size_t invalid = Luau::Unicode::findInvalidUtf8(text, *length);
    if (invalid != *length)
        luaL_error(L, "invalid UTF-8 at byte %d; use a buffer for binary data", int(invalid + 1));
    return text;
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
