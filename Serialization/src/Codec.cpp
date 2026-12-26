// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Codec.h"

#include <string.h>

namespace Luau
{
namespace Serialization
{

CursorData* checkCursor(lua_State* L, int idx)
{
    CursorData* data = static_cast<CursorData*>(luaL_checknativeobject(L, idx, kNamespace, "Cursor"));
    if (!data->live)
        luaL_error(L, "this cursor is finished; a detect or deserialize function can only read while its decode runs");
    return data;
}

void raiseAtCursor(lua_State* L, CursorData* data, const std::string& message)
{
    int line = 1;
    const char* lineStart = data->text;
    for (const char* c = data->text; data->at && c < data->at; c++)
    {
        if (*c == '\n')
        {
            line++;
            lineStart = c + 1;
        }
    }
    int column = data->at ? int(data->at - lineStart) + 1 : 1;

    lua_getfieldslot(L, 1, CursorError);
    if (lua_isnil(L, -1))
    {
        lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
        lua_error(L);
    }
    lua_pushnil(L);
    lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
    lua_call(L, 2, 1);
    lua_error(L);
}

const char* cursorKindOf(lua_State* L, int idx)
{
    switch (lua_type(L, idx))
    {
    case LUA_TNIL:
    case LUA_TSYMNONE:
        return "null";
    case LUA_TBOOLEAN:
        return "boolean";
    case LUA_TNUMBER:
        return "number";
    case LUA_TSTRING:
        return "string";
    case LUA_TOBJECT:
        return "object";
    case LUA_TTABLE:
    {
        if (lua_objlen(L, idx) > 0)
            return "array";
        bool marked = false;
        if (lua_getmetatable(L, idx))
        {
            lua_rawgetfield(L, -1, kArrayField);
            marked = lua_toboolean(L, -1);
            lua_pop(L, 2);
        }
        return marked ? "array" : "map";
    }
    default:
        return lua_typename(L, lua_type(L, idx));
    }
}

static int cursorKind(lua_State* L)
{
    checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    lua_pushstring(L, cursorKindOf(L, -1));
    return 1;
}

static int cursorValue(lua_State* L)
{
    checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    return 1;
}

// Pushes the current value when it's of `type`, or raises
static void pushCurrentOf(lua_State* L, int type, const char* kind)
{
    CursorData* data = checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    if (lua_type(L, -1) != type)
        raiseAtCursor(L, data, std::string("expected a ") + kind + ", got a " + cursorKindOf(L, -1));
}

static int cursorString(lua_State* L)
{
    pushCurrentOf(L, LUA_TSTRING, "string");
    return 1;
}

static int cursorNumber(lua_State* L)
{
    pushCurrentOf(L, LUA_TNUMBER, "number");
    return 1;
}

static int cursorBoolean(lua_State* L)
{
    pushCurrentOf(L, LUA_TBOOLEAN, "boolean");
    return 1;
}

// The iterator `input:map()` and `input:array()` give: upvalue 1 is the cursor, 2 the table, 3 where the iteration is, and
// 4 whether it iterates an array. Each step makes the entry's value the cursor's current value, and the end makes it the
// table again.
static int cursorStep(lua_State* L)
{
    int cursor = lua_upvalueindex(1);
    int table = lua_upvalueindex(2);
    int iter = int(lua_tonumber(L, lua_upvalueindex(3)));
    bool array = lua_toboolean(L, lua_upvalueindex(4));

    if (array)
    {
        iter++;
        if (iter > lua_objlen(L, table))
        {
            lua_pushvalue(L, table);
            lua_setfieldslot(L, cursor, CursorCurrent);
            return 0;
        }
        lua_pushnumber(L, iter);
        lua_replace(L, lua_upvalueindex(3));
        lua_rawgeti(L, table, iter);
        lua_setfieldslot(L, cursor, CursorCurrent);
        lua_pushnumber(L, iter);
        return 1;
    }

    iter = lua_rawiter(L, table, iter);
    if (iter < 0)
    {
        lua_pushvalue(L, table);
        lua_setfieldslot(L, cursor, CursorCurrent);
        return 0;
    }
    lua_pushnumber(L, iter);
    lua_replace(L, lua_upvalueindex(3));
    lua_setfieldslot(L, cursor, CursorCurrent);
    return 1;
}

// `input:map()` and `input:array()`
static int cursorIterate(lua_State* L, bool array)
{
    CursorData* data = checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    int current = lua_gettop(L);
    bool fits = lua_istable(L, current) && (strcmp(cursorKindOf(L, current), array ? "array" : "map") == 0 || lua_objlen(L, current) == 0);
    if (!fits)
        raiseAtCursor(L, data, std::string("expected ") + (array ? "an array" : "a map") + ", got a " + cursorKindOf(L, current));

    lua_pushvalue(L, 1);
    lua_pushvalue(L, current);
    lua_pushnumber(L, 0);
    lua_pushboolean(L, array);
    lua_pushcclosure(L, cursorStep, array ? "array" : "map", 4);
    return 1;
}

static int cursorMap(lua_State* L)
{
    return cursorIterate(L, false);
}

static int cursorArray(lua_State* L)
{
    return cursorIterate(L, true);
}

// `input:object(Cls)`: the current value as a `Cls`, which it is already when the decode recognized it
static int cursorObject(lua_State* L)
{
    CursorData* data = checkCursor(L);
    luaL_checktype(L, 2, LUA_TCLASS);
    lua_settop(L, 2);
    lua_getfieldslot(L, 1, CursorCurrent);
    if (lua_classis(L, 3, 2))
        return 1;

    // `Cls:Format:deserialize(options, input)`, with the cursor at the same value, which may be any kind: the default
    // takes a map, and a class's own version may read a string or an array
    lua_getfieldslot(L, 1, CursorFormat);
    lua_getqualified(L, 2, -1, "deserialize");
    lua_pushvalue(L, 2);
    lua_getfieldslot(L, 1, CursorOptions);
    lua_pushvalue(L, 1);
    lua_call(L, 3, 1);
    if (!lua_classis(L, -1, 2))
        raiseAtCursor(L, data, std::string("deserialize of '") + lua_getclassname(L, 2) + "' must return a " + lua_getclassname(L, 2));
    return 1;
}

static int cursorFail(lua_State* L)
{
    CursorData* data = checkCursor(L);
    raiseAtCursor(L, data, luaL_checkstring(L, 2));
}

int codecDefaultConfig(lua_State* L)
{
    lua_newtable(L);
    return 1;
}

int codecDefaultDetect(lua_State* L)
{
    lua_pushboolean(L, 0);
    return 1;
}

int codecDeserializeFields(lua_State* L)
{
    // (Self, options, input)
    luaL_checktype(L, 1, LUA_TCLASS);
    CursorData* data = checkCursor(L, 3);
    lua_getfieldslot(L, 3, CursorCurrent);
    int value = lua_gettop(L);
    if (!lua_istable(L, value))
    {
        // raiseAtCursor reads the cursor at 1
        std::string message = std::string("expected a map for ") + lua_getclassname(L, 1) + ", got a " + cursorKindOf(L, value);
        lua_pushvalue(L, 3);
        lua_replace(L, 1);
        raiseAtCursor(L, data, message);
    }

    lua_getfieldslot(L, 3, CursorFormat);
    DecodeRefs refs{L, lua_ref(L, -1), lua_ref(L, lua_upvalueindex(1))};
    lua_pop(L, 1);
    FieldPlans plans(L, refs.trait, refs.cache, lua_toboolean(L, lua_upvalueindex(2)));
    if (!plans.pushPlan(1))
    {
        lua_pushstring(L, plans.problem.c_str());
        lua_error(L);
    }

    std::string unbuildable = defaultDeserializeProblem(L, 1, plans);
    if (!unbuildable.empty())
    {
        lua_pushstring(L, unbuildable.c_str());
        lua_error(L);
    }

    int plan = lua_gettop(L);
    lua_getref(L, refs.trait);
    DecodeCandidate candidate = makeCandidate(L, 1, plan, plan + 1);
    CandidateGuard guard{L, candidate};
    buildObject(L, candidate, value);
    return 1;
}

void pushCursorClass(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"current", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"options", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"format", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"error", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"kind", LUA_CLASSMEMBER_METHOD},
        {"value", LUA_CLASSMEMBER_METHOD},
        {"string", LUA_CLASSMEMBER_METHOD},
        {"number", LUA_CLASSMEMBER_METHOD},
        {"boolean", LUA_CLASSMEMBER_METHOD},
        {"map", LUA_CLASSMEMBER_METHOD},
        {"array", LUA_CLASSMEMBER_METHOD},
        {"object", LUA_CLASSMEMBER_METHOD},
        {"fail", LUA_CLASSMEMBER_METHOD},
    };

    lua_pushcfunction(L, cursorKind, "kind");
    lua_pushcfunction(L, cursorValue, "value");
    lua_pushcfunction(L, cursorString, "string");
    lua_pushcfunction(L, cursorNumber, "number");
    lua_pushcfunction(L, cursorBoolean, "boolean");
    lua_pushcfunction(L, cursorMap, "map");
    lua_pushcfunction(L, cursorArray, "array");
    lua_pushcfunction(L, cursorObject, "object");
    lua_pushcfunction(L, cursorFail, "fail");
    lua_newclass(L, kNamespace, "Cursor", members, int(sizeof(members) / sizeof(members[0])), sizeof(CursorData));
}

// Raises `Error.CannotBeParsed(excerpt, "line L, column C: message")` for the text at `at`, or the message alone when the
// error variant at `variant` is nil
[[noreturn]] void raiseParseError(lua_State* L, int variant, std::string_view source, const char* at, const std::string& message)
{
    int line = 1;
    const char* lineStart = source.data();
    for (const char* c = source.data(); at && c < at; c++)
    {
        if (*c == '\n')
        {
            line++;
            lineStart = c + 1;
        }
    }
    int column = at ? int(at - lineStart) + 1 : 1;
    std::string excerpt = at ? excerptAt(at, source.data() + source.size()) : std::string();

    if (lua_isnil(L, variant))
    {
        lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
        lua_error(L);
    }

    lua_pushvalue(L, variant);
    if (excerpt.empty())
        lua_pushnil(L);
    else
        lua_pushlstring(L, excerpt.data(), excerpt.size());
    lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
    lua_call(L, 2, 1);
    lua_error(L);
}

} // namespace Serialization
} // namespace Luau
