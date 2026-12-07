// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Collections.h"

#include "Luau/LuwonSyntax.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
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

// How many elements one `push` call takes while a typed sequence is built
constexpr int kPushBatch = 64;

// Pushes a Vec or VecDeque of the type at `type` (0 for none) holding the array at `elements`. Without a type, `from`
// gives the elements' type, as it does in Luwu.
bool pushSequence(lua_State* L, Collection collection, int type, int elements, std::string& problem)
{
    int top = lua_gettop(L);
    if (!lua_istable(L, elements))
    {
        problem = std::string("a ") + collectionName(collection) + "'s elements are an array";
        return false;
    }
    if (!pushConstructor(L, collection, problem))
        return false;
    int cls = lua_gettop(L);

    if (type == 0)
    {
        lua_getfield(L, cls, "from");
        lua_pushvalue(L, elements);
        bool built = callForOne(L, 1, problem);
        lua_remove(L, cls);
        return built;
    }

    lua_getfield(L, cls, "of");
    lua_pushvalue(L, type);
    if (!callForOne(L, 1, problem))
    {
        lua_settop(L, top);
        return false;
    }
    int sequence = lua_gettop(L);
    lua_getfield(L, sequence, collection == Collection::Vec ? "push" : "pushback");
    int push = lua_gettop(L);
    int length = lua_objlen(L, elements);
    for (int first = 1; first <= length; first += kPushBatch)
    {
        int last = std::min(length, first + kPushBatch - 1);
        lua_pushvalue(L, push);
        lua_pushvalue(L, sequence);
        for (int i = first; i <= last; i++)
            lua_rawgeti(L, elements, i);
        if (lua_pcall(L, last - first + 2, 0, 0) != LUA_OK)
        {
            problem = lua_isstring(L, -1) ? lua_tostring(L, -1) : "the collection couldn't be built";
            lua_settop(L, top);
            return false;
        }
    }
    lua_settop(L, sequence);
    lua_replace(L, cls);
    return true;
}

// Pushes a Vec or VecDeque from the record at `record`: its optional `type` and its `elements`
bool pushSequenceFromRecord(lua_State* L, Collection collection, int record, std::string& problem)
{
    int top = lua_gettop(L);
    bool hasType = lua_rawgetfield(L, record, "type") != LUA_TNIL;
    int type = hasType ? lua_gettop(L) : 0;
    if (!hasType)
        lua_pop(L, 1);
    lua_rawgetfield(L, record, "elements");
    int elements = lua_gettop(L);
    if (!pushSequence(L, collection, type, elements, problem))
    {
        lua_settop(L, top);
        return false;
    }
    lua_replace(L, top + 1);
    lua_settop(L, top + 1);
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

bool buildCollectionFromCall(lua_State* L, Collection collection, int base, int count, std::string& problem)
{
    bool sequence = collection == Collection::Vec || collection == Collection::VecDeque;
    if (sequence)
    {
        bool record = count == 1 && lua_istable(L, base + 1);
        if (!record)
        {
            problem = std::string(collectionConstructor(collection)) + " takes a table of its 'elements' and its element 'type'";
            return false;
        }
        if (!pushSequenceFromRecord(L, collection, base + 1, problem))
            return false;
        lua_replace(L, base + 1);
        lua_settop(L, base + 1);
        return true;
    }

    if (!pushConstructor(L, collection, problem))
        return false;
    lua_insert(L, base + 1);
    return callForOne(L, count, problem);
}

bool pushCollectionFromRecord(lua_State* L, Collection collection, int record, std::string& problem)
{
    record = lua_absindex(L, record);
    if (collection == Collection::Vec || collection == Collection::VecDeque)
        return pushSequenceFromRecord(L, collection, record, problem);

    int top = lua_gettop(L);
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
