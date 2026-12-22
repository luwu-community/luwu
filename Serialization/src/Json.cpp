// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Json.h"

#include "Codec.h"
#include "Comments.h"
#include "Utf8.h"
#include "ValueBuilder.h"

#include "Luau/JsoncReader.h"
#include "Luau/StringUtils.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <string.h>
#include <string>
#include <vector>

// Luwu Serialization (rfcs/serialization.md): decoding `serialization.Json` and `Jsonc`. Decoding reads JSONC (JSON with
// `//` and `/* */` comments and trailing commas) straight onto the Lua stack, so each table is built at its final size.
// Writing is TreeWriter's.

namespace Luau
{
namespace Serialization
{

namespace
{

// Puts the comments above the text's value on the metatable of the value at `idx`, when it's a table
static void setHeader(lua_State* L, int idx, const std::vector<std::string>& header)
{
    if (header.empty() || !lua_istable(L, idx) || !pushOwnCommentMetatable(L, idx))
        return;

    lua_createtable(L, int(header.size()), 0);
    for (size_t i = 0; i < header.size(); i++)
    {
        lua_pushlstring(L, header[i].data(), header[i].size());
        lua_rawseti(L, -2, int(i + 1));
    }
    lua_rawsetfield(L, -2, "header");
    lua_pop(L, 1);
}

// Decodes the text at 1 with the options at 2 and returns 1 with the value pushed. With a class at `rootcls`, the text
// holds an object of it, which is built from the top value when nothing recognized it.
static int decodeText(lua_State* L, int rootcls)
{
    size_t size = 0;
    const char* text = nullptr;
    if (lua_isbuffer(L, 1))
        text = static_cast<const char*>(lua_tobuffer(L, 1, &size));
    else
        text = luaL_checklstring(L, 1, &size);

    if (!lua_isnoneornil(L, 2))
        luaL_checktype(L, 2, LUA_TTABLE);
    lua_settop(L, std::max(rootcls, 2));
    int classes = 0;
    if (!lua_isnil(L, 2) && lua_getfield(L, 2, "classes") != LUA_TNIL)
    {
        luaL_checktype(L, -1, LUA_TTABLE);
        classes = lua_gettop(L);
    }

    {
        pushBoxedTrait(L, DecodeTraitBox);
        DecodeRefs refs{L, lua_ref(L, -1), lua_ref(L, lua_upvalueindex(DecodePlans))};
        lua_pop(L, 1);
        FieldPlans plans(L, refs.trait, refs.cache, /* namesClasses= */ false);
        ClassRecognizer recognizer(
            L,
            plans,
            refs.trait,
            2,
            lua_upvalueindex(DecodeCursorClass),
            lua_upvalueindex(DecodeParseError),
            text,
            /* mapTags= */ true
        );
        bool loaded = (classes == 0 || recognizer.load(classes)) && (rootcls == 0 || recognizer.add(rootcls));
        if (!loaded)
        {
            lua_pushstring(L, recognizer.problem.c_str());
            lua_error(L);
        }
        int base = lua_gettop(L);

        // JSON text is UTF-8 (RFC 8259)
        size_t invalid = findInvalidUtf8(text, size);
        if (invalid != size)
        {
            std::string message = format(
                "byte 0x%02x isn't part of a UTF-8 character; JSON text must be UTF-8",
                unsigned((unsigned char)text[invalid])
            );
            raiseParseError(L, lua_upvalueindex(DecodeParseError), std::string_view(text, size), text + invalid, message);
        }

        bool strict = lua_toboolean(L, lua_upvalueindex(DecodeStrict));
        LuaValueBuilder builder(L, lua_upvalueindex(DecodeArrayMeta), recognizer.empty() ? nullptr : &recognizer, !strict);
        JsoncReader<LuaValueBuilder> reader(builder, text, size, strict);
        builder.position = [&reader]
        {
            return reader.position();
        };
        if (reader.read())
        {
            setHeader(L, base + 1, builder.header);
            if (rootcls != 0 && !recognizer.coerceRoot(base + 1, rootcls))
            {
                lua_pushstring(L, recognizer.problem.c_str());
                lua_error(L);
            }
            return 1;
        }

        int line = 0;
        int column = 0;
        reader.problemPosition(line, column);
        std::string excerpt = excerptAt(reader.problemAt, text + size);

        lua_settop(L, base);
        lua_pushvalue(L, lua_upvalueindex(DecodeParseError));
        if (excerpt.empty())
            lua_pushnil(L);
        else
            lua_pushlstring(L, excerpt.data(), excerpt.size());
        lua_pushfstring(L, "line %d, column %d: %s", line, column, reader.problem);
    }

    // `Error.CannotBeParsed(excerpt, message)`, or the message when the result library isn't open
    if (lua_isnil(L, -3))
        lua_error(L);

    lua_call(L, 2, 1);
    lua_error(L);
}

} // namespace

int jsonDecode(lua_State* L)
{
    return decodeText(L, 0);
}

int jsonDecodeAs(lua_State* L)
{
    // (Self, text, options?): move Self after the text and options
    luaL_checktype(L, 1, LUA_TCLASS);
    lua_settop(L, 3);
    lua_pushvalue(L, 1);
    lua_remove(L, 1);
    return decodeText(L, 3);
}

} // namespace Serialization
} // namespace Luau
