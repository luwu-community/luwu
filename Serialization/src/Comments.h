// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Location.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

// Luwu Serialization (rfcs/serialization.md): comments in nested text formats. Decoding JSONC or Luwon gives each table
// that has comments a metatable holding them, so they go wherever the table goes and encoding writes them back, in either
// format. The metatable has no metamethods, so the table behaves like any other:
//
//     {
//         __comments = true,
//         fields = { [key] = { above = { string }, after = string? } },   -- positional items under their index
//         header = { string }?,  -- only on the table a text returns: the comments above its value
//         source = string?,      -- only on the table a Luwon text returns: the text, which encoding edits
//     }
//
// A comment's text keeps the delimiters the text wrote it with (`-- x`, `// x`, `/* x */`), so it round-trips as written.
// A format writing a comment from another format, or one code set without a delimiter, writes it in its own syntax.

namespace Luau
{
namespace Serialization
{

struct LuwonComment
{
    // The comment's text, its delimiters included
    std::string text;
    // Unset for a comment set by code rather than read from a text
    std::optional<Location> location;
};

// The comments that belong to an item of a table
struct LuwonComments
{
    // The ones on lines of their own right above the item
    std::vector<LuwonComment> above;
    // The one after the item on its last line
    std::optional<LuwonComment> after;
};

// Pushes the comment metatable of the table at `idx` and returns true. Returns false with nothing pushed otherwise, and
// sets `foreign` when the table has a metatable that isn't one.
bool pushCommentMetatable(lua_State* L, int idx, bool& foreign);

// Gives the table at `idx` a comment metatable unless it has one, and pushes it. Returns false with nothing pushed when
// the table has another metatable.
bool pushOwnCommentMetatable(lua_State* L, int idx);

// Pushes a new comment metatable marked shared, which several tables written alike can have: pushOwnCommentMetatable
// gives a table that has it a copy before anything changes it
void pushSharedCommentMetatable(lua_State* L);

// Pushes `{ above = { string }, after = string? }`
void pushCommentInfo(lua_State* L, const LuwonComments& comments);

// Reads `{ above = { string }?, after = string? }` at `idx`, its texts as they are. Returns false when its shape is wrong.
bool readCommentInfo(lua_State* L, int idx, LuwonComments& out);

// A comment as Luwon writes it: `--` and `--[[ ]]` as they are, `//` and `/* */` as those, and a text without a delimiter
// as a line comment. nullopt for a text that wouldn't be one whole comment.
std::optional<std::string> luwonCommentText(std::string_view text);

// A comment as JSONC writes it: `//` and `/* */` as they are, `--` and `--[[ ]]` as those, and a text without a delimiter
// as a line comment. With `block`, every comment is a `/* */` one, for a line other text follows. nullopt for a text
// that wouldn't be one whole comment.
std::optional<std::string> jsoncCommentText(std::string_view text, bool block);

// `Fmt.comments(t, key)`: a copy of the comments of `t[key]`, or nil
int codecComments(lua_State* L);

// `Fmt.setcomments(t, key, { above = { string }?, after = string? })`: replaces the comments of `t[key]`
int codecSetComments(lua_State* L);

} // namespace Serialization
} // namespace Luau
