// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "LuwonFormat.h"

#include "Codec.h"
#include "Comments.h"
#include "LuwonReader.h"
#include "TreeWriter.h"
#include "ValueBuilder.h"

#include "Luau/Common.h"

#include "luwon.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <optional>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

LUAU_FASTFLAG(LuwuNonePrimitive)

// Luwu Serialization (rfcs/serialization.md): `serialization.Luwon`, Luwu's data notation as a format. Decoding reads a
// data file once with LuwonReader, without running it, into the builder JSON decodes through, so classes are built inside
// out by the same recognizer. Encoding writes through TreeWriter, comments and consts included. Comments.h says how tables
// carry their comments.

namespace Luau
{
namespace Serialization
{

// The registry key of `serialization.Tagged`, which `luwon_load` builds unknown calls with
static const char* const kTaggedClassKey = "serialization_tagged";

namespace
{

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

// Pushes the value of a data file's text, or sets `problem` and where the text holds it and returns false with the stack
// as it was. `recognizer`, which may be null, builds the classes of a decode. With `keepComments`, the tables carry their
// comments and the root table what encoding needs to write the file back.
bool pushLuwon(
    lua_State* L,
    std::string_view source,
    ClassRecognizer* recognizer,
    int tagged,
    bool keepComments,
    std::string& problem,
    const char*& problemAt
)
{
    int top = lua_gettop(L);
    LuaValueBuilder builder(L, 0, recognizer, keepComments, tagged);
    builder.startLuwon();
    LuwonReader<LuaValueBuilder> reader(builder, source);
    if (!reader.read())
    {
        problem = std::move(reader.problem);
        problemAt = reader.problemAt;
        lua_settop(L, top);
        return false;
    }
    builder.finishLuwon();
    return true;
}

// Decodes the text at 1 with the options at 2 and returns 1 with the value pushed. With a class at `rootcls`, the text
// holds an object of it.
int decodeText(lua_State* L, int rootcls)
{
    size_t size = 0;
    const char* data = nullptr;
    if (lua_isbuffer(L, 1))
        data = static_cast<const char*>(lua_tobuffer(L, 1, &size));
    else
        data = luaL_checklstring(L, 1, &size);
    std::string_view source(data, size);

    if (!lua_isnoneornil(L, 2))
        luaL_checktype(L, 2, LUA_TTABLE);
    lua_settop(L, std::max(rootcls, 2));
    int classes = 0;
    if (!lua_isnil(L, 2) && lua_getfield(L, 2, "classes") != LUA_TNIL)
    {
        luaL_checktype(L, -1, LUA_TTABLE);
        classes = lua_gettop(L);
    }

    std::string problem;
    const char* problemAt = nullptr;
    {
        pushBoxedTrait(L, LuwonTraitBox);
        DecodeRefs refs{L, lua_ref(L, -1), lua_ref(L, lua_upvalueindex(LuwonPlans))};
        lua_pop(L, 1);
        FieldPlans plans(L, refs.trait, refs.cache, /* namesClasses= */ true);
        ClassRecognizer recognizer(
            L,
            plans,
            refs.trait,
            2,
            lua_upvalueindex(LuwonCursorClass),
            lua_upvalueindex(LuwonParseError),
            data,
            /* mapTags= */ false
        );
        bool loaded = (classes == 0 || recognizer.load(classes)) && (rootcls == 0 || recognizer.add(rootcls));
        if (!loaded)
        {
            lua_pushstring(L, recognizer.problem.c_str());
            lua_error(L);
        }

        ClassRecognizer* known = recognizer.empty() ? nullptr : &recognizer;
        bool pushed = pushLuwon(L, source, known, lua_upvalueindex(LuwonTaggedClass), /* keepComments= */ true, problem, problemAt);
        if (pushed && rootcls != 0 && !recognizer.coerceRoot(lua_gettop(L), rootcls))
        {
            problem = recognizer.problem;
            problemAt = data;
        }

        if (problem.empty())
            return 1;
    }

    raiseParseError(L, lua_upvalueindex(LuwonParseError), source, problemAt, problem);
}

} // namespace

int luwonDecode(lua_State* L)
{
    return decodeText(L, 0);
}

int luwonDecodeAs(lua_State* L)
{
    // (Self, text, options?): move Self after the text and options
    luaL_checktype(L, 1, LUA_TCLASS);
    lua_settop(L, 3);
    lua_pushvalue(L, 1);
    lua_remove(L, 1);
    return decodeText(L, 3);
}

int luwonEncode(lua_State* L)
{
    luaL_checkany(L, 1);
    if (lua_isnoneornil(L, 2))
    {
        lua_settop(L, 1);
        lua_newtable(L);
    }
    else
    {
        luaL_checktype(L, 2, LUA_TTABLE);
    }
    lua_settop(L, 2);

    WriteOptions options;
    options.syntax = TreeSyntax::Luwon;
    options.statement = true;
    // `consts = false` writes a shared value in full in each place
    lua_getfield(L, 2, "consts");
    options.consts = lua_isnil(L, -1) || lua_toboolean(L, -1);
    lua_pop(L, 1);

    std::string problem;
    {
        TreeWriteResult written = writeTree(L, 1, 2, options);
        if (written.problem.empty())
        {
            lua_pushlstring(L, written.text.data(), written.text.size());
            return 1;
        }
        problem = std::move(written.problem);
    }
    lua_pushlstring(L, problem.data(), problem.size());
    lua_error(L);
}

// `Tagged(name, args)`
static int taggedInit(lua_State* L)
{
    luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    lua_settop(L, 3);
    lua_setfieldslot(L, 1, 2);
    lua_setfieldslot(L, 1, 1);
    return 0;
}

// A Tagged as the call it holds, through `Luwon.encode` in the box at upvalue 1
static int taggedToString(lua_State* L)
{
    lua_settop(L, 1);
    lua_rawgeti(L, lua_upvalueindex(1), 1);
    if (!lua_isfunction(L, -1))
        luaL_error(L, "serialization.Tagged can't be written before the serialization library is open");
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);

    // `return <call>\n` is written as the call. A text with declarations or consts above its `return` is written whole.
    size_t length = 0;
    const char* text = lua_tolstring(L, -1, &length);
    size_t prefix = strncmp(text, "return ", 7) == 0 ? 7 : 0;
    lua_pushlstring(L, text + prefix, length - prefix - 1);
    return 1;
}

void pushTaggedClass(lua_State* L, int box)
{
    const lua_ClassMember members[] = {
        {"name", LUA_CLASSMEMBER_FIELD},
        {"args", LUA_CLASSMEMBER_FIELD},
        {"__init", LUA_CLASSMEMBER_METHOD},
        {"__tostring", LUA_CLASSMEMBER_METHOD},
    };

    box = lua_absindex(L, box);
    lua_pushcfunction(L, taggedInit, "__init");
    lua_pushvalue(L, box);
    lua_pushcclosure(L, taggedToString, "__tostring", 1);
    lua_newclass(L, kNamespace, "Tagged", members, int(sizeof(members) / sizeof(members[0])), 0);

    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kTaggedClassKey);
}

} // namespace Serialization
} // namespace Luau

int luwon_load(lua_State* L, const char* chunkname, const char* source, size_t size)
{
    using namespace Luau::Serialization;

    std::string_view text(source, size);
    std::string name = chunkname[0] == '@' || chunkname[0] == '=' ? chunkname + 1 : chunkname;
    int top = lua_gettop(L);

    std::string message;
    {
        lua_getfield(L, LUA_REGISTRYINDEX, kTaggedClassKey);
        int tagged = lua_type(L, -1) == LUA_TCLASS ? lua_gettop(L) : 0;

        std::string problem;
        const char* problemAt = nullptr;
        if (pushLuwon(L, text, nullptr, tagged, /* keepComments= */ false, problem, problemAt))
        {
            // the value goes where the Tagged class was
            lua_replace(L, top + 1);
            return 0;
        }

        int line = 1;
        for (const char* c = text.data(); problemAt && c < problemAt; c++)
            line += *c == '\n';
        message = name + ":" + std::to_string(line) + ": " + problem;
    }

    lua_settop(L, top);
    lua_pushlstring(L, message.data(), message.size());
    return 1;
}
