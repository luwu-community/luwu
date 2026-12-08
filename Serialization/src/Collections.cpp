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

    return true;
}

// The pair at `idx`, if it's a `.(key, value)` bundle with a key a table can hold, marked in the table `seen`. Returns
// false when `seen` has the key already.
bool markPairKey(lua_State* L, int idx, int seen)
{
    int top = lua_gettop(L);
    bool pair = lua_unpackbundle(L, idx) == 2;
    // nil and NaN keys are the constructor's to refuse
    bool tableKey = pair && !lua_isnil(L, top + 1) && lua_rawequal(L, top + 1, top + 1);
    if (!tableKey)
    {
        lua_settop(L, top);
        return true;
    }

    lua_pushvalue(L, top + 1);
    bool repeated = lua_rawget(L, seen) != LUA_TNIL;
    lua_settop(L, top + 1);
    lua_pushboolean(L, true);
    lua_rawset(L, seen);
    lua_settop(L, top);
    return !repeated;
}

// A data file can't write a key twice, in a table or in an OrderedMap's pairs: `OrderedMap { .(1, "a"), .(1, "b") }`
// is refused. Code calling the constructor keeps the last value.
bool pairKeysUnique(lua_State* L, int base, int count, std::string& problem)
{
    lua_newtable(L);
    int seen = lua_gettop(L);
    bool list = count == 1 && lua_istable(L, base + 1);
    int items = list ? lua_objlen(L, base + 1) : count;
    for (int i = 1; i <= items; i++)
    {
        if (list)
            lua_rawgeti(L, base + 1, i);
        else
            lua_pushvalue(L, base + i);
        bool unique = markPairKey(L, lua_gettop(L), seen);
        lua_pop(L, 1);
        if (!unique)
        {
            lua_settop(L, seen - 1);
            problem = "pair " + std::to_string(i) + " of this OrderedMap repeats a key an earlier pair has";
            return false;
        }
    }
    lua_settop(L, seen - 1);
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

// The collection whose class is called `name` in `collections`, or None
Collection collectionNamed(std::string_view name)
{
    for (const CollectionNames& names : kCollections)
    {
        if (name == names.name)
            return names.collection;
    }
    return Collection::None;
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
    for (const LuwonCollection& written : luwonCollections())
    {
        if (name == written.constructor)
            return collectionNamed(written.name);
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

bool pushElementType(lua_State* L, int idx)
{
    lua_getfield(L, idx, "type");
    // with the result library open, the type is an option
    if (lua_getpayload(L, -1) != LUA_TNONE)
    {
        lua_remove(L, -2);
        return true;
    }
    bool typed = !lua_isnil(L, -1) && !lua_issymnone(L, -1);
    if (!typed)
        lua_pop(L, 1);
    return typed;
}

bool elementTypeImplied(lua_State* L, int idx, int type)
{
    idx = lua_absindex(L, idx);
    type = lua_absindex(L, type);
    int top = lua_gettop(L);
    // `collections.Vec(first).type`
    pushCollectionClass(L, Collection::Vec);
    lua_getfield(L, idx, "at");
    lua_pushvalue(L, idx);
    lua_pushinteger(L, 1);
    lua_call(L, 2, 1);
    bool implied = lua_pcall(L, 1, 1, 0) == LUA_OK && pushElementType(L, -1) && lua_rawequal(L, -1, type);
    lua_settop(L, top);
    return implied;
}

bool buildCollectionFromCall(lua_State* L, std::string_view name, int base, int count, std::string& problem)
{
    // `collections.Vec.of` is `of` read off `collections.Vec`
    std::string_view path = name.substr(strlen("collections."));
    size_t dot = path.find('.');
    Collection collection = collectionNamed(path.substr(0, dot));
    bool pairs = collection == Collection::OrderedMap && dot == std::string_view::npos;
    if (pairs && !pairKeysUnique(L, base, count, problem))
        return false;
    if (!pushConstructor(L, collection, problem))
        return false;
    if (dot != std::string_view::npos)
    {
        std::string member(path.substr(dot + 1));
        lua_getfield(L, -1, member.c_str());
        lua_remove(L, -2);
    }
    lua_insert(L, base + 1);
    return callForOne(L, count, problem);
}

bool pushCollectionFromRecord(lua_State* L, Collection collection, int record, std::string& problem)
{
    record = lua_absindex(L, record);
    int top = lua_gettop(L);
    bool sequence = collection == Collection::Vec || collection == Collection::VecDeque;
    if (sequence)
    {
        // `Vec.from(elements, type)`
        lua_rawgetfield(L, record, "elements");
        if (!lua_istable(L, -1))
        {
            lua_settop(L, top);
            problem = std::string("a ") + collectionName(collection) + "'s elements are an array";
            return false;
        }
        lua_rawgetfield(L, record, "type");
        if (!pushConstructor(L, collection, problem))
        {
            lua_settop(L, top);
            return false;
        }
        lua_getfield(L, -1, "from");
        lua_remove(L, -2);
        lua_insert(L, top + 1);
        if (!callForOne(L, 2, problem))
        {
            lua_settop(L, top);
            return false;
        }
        return true;
    }

    lua_rawgetfield(L, record, "value");
    int data = top + 1;
    bool fits = collection == Collection::Text ? lua_type(L, data) == LUA_TSTRING : lua_istable(L, data);
    if (!fits)
    {
        lua_settop(L, top);
        problem = collection == Collection::Text ? "a Text's value is a string" : kPairsProblem;
        return false;
    }

    if (collection == Collection::Text)
    {
        if (!pushConstructor(L, collection, problem))
        {
            lua_settop(L, top);
            return false;
        }
        lua_insert(L, data);
        if (!callForOne(L, 1, problem))
        {
            lua_settop(L, top);
            return false;
        }
        return true;
    }

    // an OrderedMap's pairs become the bundles its constructor takes, in order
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
    lua_replace(L, data);
    lua_settop(L, data);
    return true;
}

} // namespace Serialization
} // namespace Luau
