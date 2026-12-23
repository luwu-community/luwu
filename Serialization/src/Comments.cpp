// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Comments.h"

#include "Luau/LuwonNotation.h"

#include "lua.h"
#include "lualib.h"

namespace Luau
{
namespace Serialization
{

// The field that marks a metatable as a comment metatable
static const char* const kCommentsField = "__comments";
// The field that marks a comment metatable several tables share
static const char* const kSharedField = "shared";

void pushSharedCommentMetatable(lua_State* L)
{
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, 1);
    lua_rawsetfield(L, -2, kCommentsField);
    lua_pushboolean(L, 1);
    lua_rawsetfield(L, -2, kSharedField);
}

bool pushCommentMetatable(lua_State* L, int idx, bool& foreign)
{
    foreign = false;
    if (!lua_getmetatable(L, idx))
        return false;

    lua_rawgetfield(L, -1, kCommentsField);
    bool comments = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    if (comments)
        return true;

    lua_pop(L, 1);
    foreign = true;
    return false;
}

// Pushes a copy of the table at `idx`, nested tables included, so changing what `comments` returns changes nothing until
// `setcomments`
static void pushCopy(lua_State* L, int idx);

bool pushOwnCommentMetatable(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    bool foreign = false;
    if (pushCommentMetatable(L, idx, foreign))
    {
        // A metatable decoding shares between tables written alike is copied before one of them changes it
        bool shared = lua_rawgetfield(L, -1, kSharedField) != LUA_TNIL;
        lua_pop(L, 1);
        if (!shared)
            return true;

        pushCopy(L, -1);
        lua_remove(L, -2);
        lua_pushnil(L);
        lua_rawsetfield(L, -2, kSharedField);
        lua_pushvalue(L, -1);
        lua_setmetatable(L, idx);
        return true;
    }
    if (foreign)
        return false;

    lua_createtable(L, 0, 2);
    lua_pushboolean(L, 1);
    lua_rawsetfield(L, -2, kCommentsField);
    lua_pushvalue(L, -1);
    lua_setmetatable(L, idx);
    return true;
}

void pushCommentInfo(lua_State* L, const LuwonComments& comments)
{
    lua_createtable(L, 0, 2);
    lua_createtable(L, int(comments.above.size()), 0);
    for (size_t i = 0; i < comments.above.size(); i++)
    {
        lua_pushlstring(L, comments.above[i].text.data(), comments.above[i].text.size());
        lua_rawseti(L, -2, int(i + 1));
    }
    lua_rawsetfield(L, -2, "above");

    if (comments.after)
    {
        lua_pushlstring(L, comments.after->text.data(), comments.after->text.size());
        lua_rawsetfield(L, -2, "after");
    }
}

bool readCommentInfo(lua_State* L, int idx, LuwonComments& out)
{
    idx = lua_absindex(L, idx);
    if (!lua_istable(L, idx))
        return false;

    lua_rawgetfield(L, idx, "above");
    bool aboveOk = lua_isnil(L, -1) || lua_istable(L, -1);
    if (lua_istable(L, -1))
    {
        int length = lua_objlen(L, -1);
        for (int i = 1; i <= length && aboveOk; i++)
        {
            lua_rawgeti(L, -1, i);
            size_t size = 0;
            const char* text = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &size) : nullptr;
            if (text)
                out.above.push_back({std::string(text, size), std::nullopt});
            aboveOk = text != nullptr;
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_rawgetfield(L, idx, "after");
    bool afterOk = lua_isnil(L, -1) || lua_type(L, -1) == LUA_TSTRING;
    if (lua_type(L, -1) == LUA_TSTRING)
    {
        size_t size = 0;
        const char* text = lua_tolstring(L, -1, &size);
        out.after = LuwonComment{std::string(text, size), std::nullopt};
    }
    lua_pop(L, 1);
    return aboveOk && afterOk;
}

static bool startsWith(std::string_view text, std::string_view prefix)
{
    return text.substr(0, prefix.size()) == prefix;
}

static bool hasLineBreak(std::string_view text)
{
    return text.find_first_of("\r\n") != std::string_view::npos;
}

// How many `=` a Luwon long bracket opening `text` has, or -1 when `text` doesn't start with one (`--[==[`)
static int longBracketLevel(std::string_view text)
{
    if (!startsWith(text, "--["))
        return -1;
    size_t i = 3;
    while (i < text.size() && text[i] == '=')
        i++;
    return i < text.size() && text[i] == '[' ? int(i - 3) : -1;
}

// What a comment says, without its delimiters, and whether it's a block comment. nullopt for a `/*` or `--[[` comment
// that doesn't close at its end.
struct CommentBody
{
    std::string_view body;
    bool block;
    // the text had no delimiters
    bool plain;
};

static std::optional<CommentBody> bodyOf(std::string_view text)
{
    if (startsWith(text, "/*"))
    {
        bool closes = text.size() >= 4 && text.substr(text.size() - 2) == "*/";
        if (!closes)
            return std::nullopt;
        return CommentBody{text.substr(2, text.size() - 4), true, false};
    }

    int level = longBracketLevel(text);
    if (level >= 0)
    {
        std::string closer = "]" + std::string(size_t(level), '=') + "]";
        size_t open = size_t(level) + 4;
        bool closes = text.size() >= open + closer.size() && text.substr(text.size() - closer.size()) == closer;
        if (!closes)
            return std::nullopt;
        return CommentBody{text.substr(open, text.size() - open - closer.size()), true, false};
    }

    if (startsWith(text, "--") || startsWith(text, "//"))
        return CommentBody{text.substr(2), false, false};
    return CommentBody{text, false, true};
}

// luwonCommentText's conversion, before the check that the result is one whole comment
static std::optional<std::string> convertToLuwon(std::string_view text)
{
    if (startsWith(text, "--"))
        return std::string(text);

    std::optional<CommentBody> comment = bodyOf(text);
    if (!comment)
        return std::nullopt;

    if (!comment->block)
    {
        if (hasLineBreak(comment->body))
            return std::nullopt;
        std::string separator = comment->plain ? " " : "";
        return "--" + separator + std::string(comment->body);
    }

    std::string level;
    while (comment->body.find("]" + level + "]") != std::string_view::npos)
        level += "=";
    return "--[" + level + "[" + std::string(comment->body) + "]" + level + "]";
}

std::optional<std::string> luwonCommentText(std::string_view text)
{
    std::optional<std::string> written = convertToLuwon(text);
    if (!written || !isWholeLuwonComment(*written))
        return std::nullopt;
    return written;
}

std::optional<std::string> jsoncCommentText(std::string_view text, bool block)
{
    std::optional<CommentBody> comment = bodyOf(text);
    if (!comment)
        return std::nullopt;

    std::string separator = comment->plain ? " " : "";
    if (comment->block || block)
    {
        if (comment->body.find("*/") != std::string_view::npos)
            return std::nullopt;
        // `// x` becomes `/* x */`, with the space before the text after it too
        bool spaced = !comment->block && !comment->plain && !comment->body.empty() && comment->body.front() == ' ';
        std::string closer = spaced ? " " : separator;
        return "/*" + separator + std::string(comment->body) + closer + "*/";
    }

    if (hasLineBreak(comment->body))
        return std::nullopt;
    return "//" + separator + std::string(comment->body);
}

// Pushes a copy of the table at `idx`, nested tables included, so changing what `comments` returns changes nothing until
// `setcomments`
static void pushCopy(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    lua_createtable(L, 0, 2);
    for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
    {
        if (lua_istable(L, -1))
        {
            pushCopy(L, -1);
            lua_remove(L, -2);
        }
        lua_rawset(L, -3);
    }
}

// Builds `{ above = { string }, after = string? }` from what `setcomments` was given. Each line of an `above` text that
// isn't a block comment becomes a comment of its own. Returns false when its shape is wrong.
static bool pushNewCommentInfo(lua_State* L, int given)
{
    LuwonComments comments;
    if (!readCommentInfo(L, given, comments))
        return false;

    LuwonComments split;
    for (const LuwonComment& comment : comments.above)
    {
        bool block = startsWith(comment.text, "/*") || longBracketLevel(comment.text) >= 0;
        size_t start = 0;
        while (start <= comment.text.size())
        {
            size_t end = block ? std::string::npos : comment.text.find('\n', start);
            if (end == std::string::npos)
                end = comment.text.size();
            split.above.push_back({comment.text.substr(start, end - start), std::nullopt});
            start = end + 1;
        }
    }
    split.after = comments.after;
    if (split.after && hasLineBreak(split.after->text))
        return false;

    pushCommentInfo(L, split);
    return true;
}

int codecComments(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 2);

    bool foreign = false;
    if (!pushCommentMetatable(L, 1, foreign))
    {
        lua_pushnil(L);
        return 1;
    }

    if (lua_rawgetfield(L, -1, "fields") != LUA_TTABLE)
    {
        lua_pushnil(L);
        return 1;
    }
    lua_pushvalue(L, 2);
    if (lua_rawget(L, -2) == LUA_TTABLE)
        pushCopy(L, -1);
    else
        lua_pushnil(L);
    return 1;
}

int codecSetComments(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);

    int keyType = lua_type(L, 2);
    bool validKey = keyType == LUA_TSTRING || keyType == LUA_TBOOLEAN || (keyType == LUA_TNUMBER && lua_tonumber(L, 2) == lua_tonumber(L, 2));
    if (!validKey)
        luaL_argerror(L, 2, "a key with comments must be a string, a number other than NaN, or a boolean");

    if (!pushOwnCommentMetatable(L, 1))
        luaL_error(L, "setcomments: can't store comments on a table that has a metatable");
    int metatable = lua_gettop(L);

    if (lua_rawgetfield(L, metatable, "fields") != LUA_TTABLE)
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, metatable, "fields");
    }
    int fields = lua_gettop(L);

    if (!pushNewCommentInfo(L, 3))
        luaL_argerror(L, 3, "comments must be { above = { string }?, after = string? } with no line break in 'after'");

    lua_pushvalue(L, 2);
    lua_insert(L, -2);
    lua_rawset(L, fields);
    return 0;
}

} // namespace Serialization
} // namespace Luau
