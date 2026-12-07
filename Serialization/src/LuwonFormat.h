// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

struct lua_State;

namespace Luau
{
namespace Serialization
{

// The upvalues `Luwon.decode` and `Cls:Luwon:decode` share (pushLuwonFormat)
enum LuwonDecodeUpvalue
{
    // the error variant decoding raises (`Error.CannotBeParsed`), or nil without the result library
    LuwonParseError = 1,
    // a table holding the format trait at index 1
    LuwonTraitBox,
    // the format's table of class plans
    LuwonPlans,
    // the `serialization.Cursor` class
    LuwonCursorClass,
    // the `serialization.Tagged` class
    LuwonTaggedClass,
};

// Luwu Serialization (rfcs/serialization.md): `Luwon.decode(text, options?)`, the value a data file returns, read without
// running it. A call builds the class in `options.classes` whose tag it names, or a `serialization.Tagged`. Tables that have
// comments carry them in their metatable, and the returned table also carries the text. Its upvalues are
// LuwonDecodeUpvalue's.
int luwonDecode(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Cls:Luwon:decode(text, options?)`, the object of `Cls` a data file returns.
// The same upvalues as luwonDecode.
int luwonDecodeAs(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Luwon.encode(value, options?)`, a data file returning `value`. A table
// decoded from a file is written back into that file's text, keeping its comments, consts and layout. Its upvalues are
// EncodeUpvalue's (TreeWriter.h).
int luwonEncode(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Luwon.comments(t, key)`, `Luwon.setcomments(t, key, comments)` and
// `Luwon.source(t)`
int luwonComments(lua_State* L);
int luwonSetComments(lua_State* L);
int luwonSource(lua_State* L);

// Pushes `serialization.Tagged`, the class of a call no class was given for, and keeps it in the registry for `require`.
// Its `__tostring` calls the function a table at `box` holds at index 1 once the library fills it in: `Luwon.encode`.
void pushTaggedClass(lua_State* L, int box);

} // namespace Serialization
} // namespace Luau
