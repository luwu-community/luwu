// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Collections.h"

#include "Luau/LuwonSyntax.h"

#include "lua.h"
#include "lualib.h"

#include <string.h>

namespace Luau
{
namespace Serialization
{

namespace
{

struct CollectionNames
{
    Collection collection;
    const char* name;
    const char* tag;
};

const char* const kPairsProblem = "an OrderedMap's value is an array of [key, value] pairs";

const CollectionNames kCollections[] = {
    {Collection::Vec, "Vec", "vec"},
    {Collection::VecDeque, "VecDeque", "vecdeque"},
    {Collection::OrderedMap, "OrderedMap", "orderedmap"},
    {Collection::Text, "Text", "text"},
};

const CollectionNames* namesOf(Collection collection)
{
    for (const CollectionNames& names : kCollections)
    {
        if (names.collection == collection)
            return &names;
    }
    return nullptr;
}

// Calls the function below its `args` arguments, leaving one result, or sets `problem` to the error and returns false
bool callForOne(lua_State* L, int args, std::string& problem)
{
    if (lua_pcall(L, args, 1, 0) == LUA_OK)
        return true;
    problem = lua_isstring(L, -1) ? lua_tostring(L, -1) : "the collection couldn't be built";
    lua_pop(L, 1);
    return false;
}

// Pushes the function collectionConstructor names, or sets `problem` and pushes nothing
bool pushConstructor(lua_State* L, Collection collection, std::string& problem)
{
    pushCollectionClass(L, collection);
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        problem = std::string("collections.") + collectionName(collection) + " isn't available in this runtime";
        return false;
    }

    bool sequence = collection == Collection::Vec || collection == Collection::VecDeque;
    if (sequence)
    {
        lua_getfield(L, -1, "from");
        lua_remove(L, -2);
    }
    return true;
}

} // namespace

const char* collectionName(Collection collection)
{
    const CollectionNames* names = namesOf(collection);
    return names ? names->name : "";
}

const char* collectionTag(Collection collection)
{
    const CollectionNames* names = namesOf(collection);
    return names ? names->tag : "";
}

const char* collectionConstructor(Collection collection)
{
    for (const LuwonCollection& written : luwonCollections())
    {
        if (strcmp(written.name, collectionName(collection)) == 0)
            return written.constructor;
    }
    return "";
}

Collection collectionTagged(std::string_view tag)
{
    for (const CollectionNames& names : kCollections)
    {
        if (tag == names.tag)
            return names.collection;
    }
    return Collection::None;
}

Collection collectionCalled(std::string_view name)
{
    for (const CollectionNames& names : kCollections)
    {
        if (name == collectionConstructor(names.collection))
            return names.collection;
    }
    return Collection::None;
}

void pushCollectionClass(lua_State* L, Collection collection)
{
    if (lua_getglobal(L, "collections") != LUA_TTABLE)
    {
        lua_pop(L, 1);
        lua_pushnil(L);
        return;
    }
    lua_getfield(L, -1, collectionName(collection));
    lua_remove(L, -2);
}

void pushCollectionData(lua_State* L, int idx, Collection collection, CollectionData layout)
{
    idx = lua_absindex(L, idx);
    if (collection == Collection::Text)
    {
        size_t length = 0;
        const char* text = luaL_tolstring(L, idx, &length);
        lua_pushlstring(L, text, length);
        lua_remove(L, -2);
        return;
    }

    luaL_callmeta(L, idx, "__len");
    int length = int(lua_tonumber(L, -1));
    lua_pop(L, 1);
    bool map = collection == Collection::OrderedMap && layout == CollectionData::Plain;
    lua_createtable(L, map ? 0 : length, map ? length : 0);
    int data = lua_gettop(L);
    lua_getfield(L, idx, "at");
    int at = lua_gettop(L);
    for (int i = 1; i <= length; i++)
    {
        lua_pushvalue(L, at);
        lua_pushvalue(L, idx);
        lua_pushinteger(L, i);
        if (collection != Collection::OrderedMap)
        {
            lua_call(L, 2, 1);
            lua_rawseti(L, data, i);
            continue;
        }

        // an OrderedMap's `at` gives the key and the value
        lua_call(L, 2, 2);
        switch (layout)
        {
        case CollectionData::Plain:
            lua_rawset(L, data);
            break;
        case CollectionData::Pairs:
            lua_createtable(L, 2, 0);
            lua_insert(L, -3);
            lua_rawseti(L, -3, 2);
            lua_rawseti(L, -2, 1);
            lua_rawseti(L, data, i);
            break;
        case CollectionData::Bundles:
            lua_packbundle(L, 2);
            lua_rawseti(L, data, i);
            break;
        }
    }
    lua_settop(L, data);
}

bool buildCollectionFromCall(lua_State* L, Collection collection, int base, int count, std::string& problem)
{
    if (!pushConstructor(L, collection, problem))
        return false;
    lua_insert(L, base + 1);
    if (!callForOne(L, count, problem))
        return false;
    return true;
}

bool pushCollectionFromData(lua_State* L, Collection collection, int data, std::string& problem)
{
    data = lua_absindex(L, data);
    int top = lua_gettop(L);
    bool fits = collection == Collection::Text ? lua_type(L, data) == LUA_TSTRING : lua_istable(L, data);
    if (!fits)
    {
        problem = collection == Collection::Text ? "a Text's value is a string"
                  : collection == Collection::OrderedMap
                      ? kPairsProblem
                      : std::string("a ") + collectionName(collection) + "'s value is an array of its items";
        return false;
    }

    if (collection != Collection::OrderedMap)
    {
        if (!pushConstructor(L, collection, problem))
            return false;
        lua_pushvalue(L, data);
        return callForOne(L, 1, problem);
    }

    // the pairs become the bundles OrderedMap's constructor takes, in order
    int length = lua_objlen(L, data);
    lua_createtable(L, length, 0);
    int bundles = lua_gettop(L);
    for (int i = 1; i <= length; i++)
    {
        lua_rawgeti(L, data, i);
        bool pair = lua_istable(L, -1) && lua_objlen(L, -1) == 2;
        if (!pair)
        {
            lua_settop(L, top);
            problem = kPairsProblem;
            return false;
        }
        lua_rawgeti(L, -1, 1);
        lua_rawgeti(L, -2, 2);
        lua_packbundle(L, 2);
        lua_rawseti(L, bundles, i);
        lua_settop(L, bundles);
    }

    if (!pushConstructor(L, collection, problem))
    {
        lua_settop(L, top);
        return false;
    }
    lua_insert(L, bundles);
    if (!callForOne(L, 1, problem))
    {
        lua_settop(L, top);
        return false;
    }
    return true;
}

} // namespace Serialization
} // namespace Luau
