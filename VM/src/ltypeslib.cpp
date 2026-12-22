// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ltypeslib.h"

#include "lapi.h"
#include "lcommon.h"
#include "lgc.h"
#include "lstate.h"

#include "lualib.h"

#include "Luau/TypesLibraryNames.h"

#include <stdio.h>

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

// The registry tables of each type's value by its key, and of each key by its type's value
static const char* const kTypeValues = "types.values";
static const char* const kTypeKeys = "types.keys";

const void* luaTY_primitivetype(int tag)
{
    LUAU_ASSERT(unsigned(tag) < LUA_T_COUNT);
    return &kPrimitiveTypes[tag];
}

int luaTY_primitivetag(const void* key)
{
    for (const auto& type : kPrimitiveTypeNames)
    {
        if (key == luaTY_primitivetype(type.tag))
            return type.tag;
    }
    return -1;
}

// Pushes the registry table `name`, creating it the first time
static void pushregistrytable(lua_State* L, const char* name)
{
    if (lua_rawgetfield(L, LUA_REGISTRYINDEX, name) != LUA_TNIL)
        return;

    lua_pop(L, 1);
    lua_createtable(L, 0, 16);
    lua_pushvalue(L, -1);
    lua_rawsetfield(L, LUA_REGISTRYINDEX, name);
}

// Pushes the value of the type with `key`, or nil when it has none yet
static void pushtypevalue(lua_State* L, const void* key)
{
    pushregistrytable(L, kTypeValues);
    lua_pushlightuserdata(L, const_cast<void*>(key));
    lua_rawget(L, -2);
    lua_remove(L, -2);
}

// Pushes the value of the type named `name` with `key`, making it the first time
static void pushnewtype(lua_State* L, const char* name, const void* key)
{
    pushtypevalue(L, key);
    if (!lua_isnil(L, -1))
        return;
    lua_pop(L, 1);

    char tagname[64];
    snprintf(tagname, sizeof(tagname), "types.%s", name);
    lua_newtag(L, tagname);

    pushregistrytable(L, kTypeValues);
    lua_pushlightuserdata(L, const_cast<void*>(key));
    lua_pushvalue(L, -3);
    lua_rawset(L, -3);
    lua_pop(L, 1);

    pushregistrytable(L, kTypeKeys);
    lua_pushvalue(L, -2);
    lua_pushlightuserdata(L, const_cast<void*>(key));
    lua_rawset(L, -3);
    lua_pop(L, 1);
}

void luaTY_settype(lua_State* L, TValue* out, const void* key)
{
    luaL_checkstack(L, 5, "types");
    int tag = luaTY_primitivetag(key);
    if (tag >= 0)
    {
        for (const auto& type : kPrimitiveTypeNames)
        {
            if (type.tag == tag)
                pushnewtype(L, type.name, key);
        }
    }
    else
    {
        pushtypevalue(L, key);
    }

    // `out` may be the slot the value was pushed to
    TValue value;
    setobj(L, &value, L->top - 1);
    L->top--;
    setobj(L, out, &value);
}

const void* luaTY_typekey(lua_State* L, const TValue* value)
{
    if (!ttistag(value))
        return NULL;

    // `value` may be on the stack, which pushing can move
    TValue type;
    setobj(L, &type, value);
    luaL_checkstack(L, 3, "types");

    pushregistrytable(L, kTypeKeys);
    luaA_pushvalue(L, &type);
    lua_rawget(L, -2);
    const void* key = lua_tolightuserdata(L, -1);
    lua_pop(L, 2);
    return key;
}

void luaTY_addtype(lua_State* L, const char* name, const void* key)
{
    luaL_checkstack(L, 6, "types");
    pushnewtype(L, name, key);

    lua_getglobal(L, LUA_TYPESLIBNAME);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 2);
        return;
    }

    lua_setreadonly(L, -1, false);
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, name);
    lua_setreadonly(L, -1, true);
    lua_pop(L, 2);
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
    LuaOpeningBuiltins opening(L);

    lua_createtable(L, 0, int(sizeof(kPrimitiveTypeNames) / sizeof(kPrimitiveTypeNames[0])));
    for (const auto& type : kPrimitiveTypeNames)
    {
        pushnewtype(L, type.name, luaTY_primitivetype(type.tag));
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
