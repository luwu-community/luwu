// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

struct lua_State;

namespace Luau
{
namespace Serialization
{

// Luwu Serialization (rfcs/serialization.md): `Json.encode(value, options?)` and `Jsonc.encode`, the JSON text of a
// value. Upvalues 1 and 2 are
// `collections.Vec` and `collections.VecDeque`, or nil without the collections library, upvalue 3 is `Json`, upvalue 4
// the writer class (pushJsonWriterClass), and upvalue 5 a table with weak keys that caches each class's fields.
int jsonEncode(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Json.decode(text)` and `Jsonc.decode(text)`, the value the text holds. Upvalue
// 1 is the metatable of empty arrays, upvalue 2 the error variant decoding raises (`Error.CannotBeParsed`), or nil without
// the result library, upvalue 3 true for `Json`, which reads plain JSON without comments or trailing commas, upvalue 4
// the format trait, and upvalue 5 the table of class plans Json.encode shares. `options.classes` lists the classes the
// decode builds from the maps they recognize.
int jsonDecode(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Json.serialize(self, options, out)`'s default, which writes the object's
// named fields as a JSON object. Json.encode writes them directly when a class doesn't write its own.
int jsonSerializeFields(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Json.config()`'s default, which renames and skips nothing
int jsonDefaultConfig(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Cls:Json:decode(value, options?)`'s default, which builds an object of the
// class from a decoded map (the default build of a decode's classes). Upvalue 1 is a table holding the format trait at
// index 1, and upvalue 2 the table of class plans.
int jsonDecodeObject(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): pushes the class of the writer objects a class's `Json.serialize` gets,
// which implements the trait `Writer` at `writertrait`
void pushJsonWriterClass(lua_State* L, int writertrait);

} // namespace Serialization
} // namespace Luau
