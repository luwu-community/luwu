// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ltypeslib.h"

#include "lcommon.h"

#include "lualib.h"

#include "Luau/TypesLibraryNames.h"

// One byte per type tag, so each primitive type has a distinct address to give as its value
static const char kPrimitiveTypes[LUA_T_COUNT] = {};

// The names `types` gives the primitive types. A light userdata is `lightuserdata`, apart from a full userdata. `nil` is a
// keyword, so code reads its type as `types["nil"]`.
static const struct
{
    const char* name;
    lua_Type tag;
} kPrimitiveTypeNames[] = {
    {"nil", LUA_TNIL},
    {"boolean", LUA_TBOOLEAN},
    {"lightuserdata", LUA_TLIGHTUSERDATA},
    {"number", LUA_TNUMBER},
    {"vector", LUA_TVECTOR},
    {"string", LUA_TSTRING},
    {"table", LUA_TTABLE},
    {"function", LUA_TFUNCTION},
    {"userdata", LUA_TUSERDATA},
    {"thread", LUA_TTHREAD},
    {"buffer", LUA_TBUFFER},
    {"class", LUA_TCLASS},
};

const void* luaTY_primitivetype(int tag)
{
    LUAU_ASSERT(unsigned(tag) < LUA_T_COUNT);
    return &kPrimitiveTypes[tag];
}

int luaTY_primitivetag(const void* value)
{
    for (const auto& type : kPrimitiveTypeNames)
    {
        if (value == luaTY_primitivetype(type.tag))
            return type.tag;
    }
    return -1;
}

void luaTY_addtype(lua_State* L, const char* name, const void* value)
{
    lua_getglobal(L, LUA_TYPESLIBNAME);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }

    lua_setreadonly(L, -1, false);
    lua_pushlightuserdata(L, const_cast<void*>(value));
    lua_setfield(L, -2, name);
    lua_setreadonly(L, -1, true);
    lua_pop(L, 1);
}

// `types.unionof` and the other names of the type function library raise instead of giving nil
static int typesindex(lua_State* L)
{
    const char* name = lua_tostring(L, 2);
    if (name && Luau::isTypeFunctionTypesName(name))
        luaL_error(L, "'types.%s' only exists in type functions, not at runtime", name);
    return 0;
}

int luaopen_types(lua_State* L)
{
    lua_createtable(L, 0, int(sizeof(kPrimitiveTypeNames) / sizeof(kPrimitiveTypeNames[0])));
    for (const auto& type : kPrimitiveTypeNames)
    {
        lua_pushlightuserdata(L, const_cast<void*>(luaTY_primitivetype(type.tag)));
        lua_setfield(L, -2, type.name);
    }

    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, typesindex, "__index");
    lua_setfield(L, -2, "__index");
    lua_pushliteral(L, "The metatable is locked");
    lua_setfield(L, -2, "__metatable");
    lua_setreadonly(L, -1, true);
    lua_setmetatable(L, -2);

    lua_setreadonly(L, -1, true);
    lua_pushvalue(L, -1);
    lua_setglobal(L, LUA_TYPESLIBNAME);
    return 1;
}
