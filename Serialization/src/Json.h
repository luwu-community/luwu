// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

struct lua_State;

namespace Luau
{
namespace Serialization
{

// Luwu Serialization (rfcs/serialization.md): `Json.encode(value, options?)`, the JSON text of a value. Upvalues 1 and 2 are
// `collections.Vec` and `collections.VecDeque`, or nil without the collections library, and upvalue 3 is `Json`.
int jsonEncode(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): `Json.decode(text, options?)`, the value JSONC text holds. Upvalue 1 is the
// metatable of empty arrays, and upvalue 2 the error variant decoding raises (`Error.CannotBeParsed`), or nil without
// the result library.
int jsonDecode(lua_State* L);

} // namespace Serialization
} // namespace Luau
