// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

struct lua_State;

namespace Luau
{
namespace Serialization
{

// The upvalues `Json.decode` and `Cls:Json:decode` share (pushJsonFormat)
enum JsonDecodeUpvalue
{
    // the metatable of empty arrays
    DecodeArrayMeta = 1,
    // the error variant decoding raises (`Error.CannotBeParsed`), or nil without the result library
    DecodeParseError,
    // true for `Json`: it reads plain JSON without comments or trailing commas
    DecodeStrict,
    // a table holding the format trait at index 1
    DecodeTraitBox,
    // the format's table of class plans
    DecodePlans,
    // the `serialization.Cursor` class
    DecodeCursorClass,
};

// Luwu Serialization (rfcs/serialization.md): `Json.decode(text, options?)` and `Jsonc.decode`, the value the text holds,
// with the classes in `options.classes` built from what they recognize. Its upvalues are JsonDecodeUpvalue's.
int jsonDecode(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Cls:Json:decode(text, options?)`, the object of `Cls` the text holds. The
// same upvalues as jsonDecode.
int jsonDecodeAs(lua_State* L);

} // namespace Serialization
} // namespace Luau
