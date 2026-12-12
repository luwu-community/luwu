// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lobject.h"

// Luwu runtime types library: each type `types` names has a key, the address of a byte standing for it, and a value,
// the pinned bodyless symbol `types.<name>` (Luwu Symbols, rfcs/symbols.md). Anything that reports a value's type to
// Luwu code (`v.type`) gives these same values, so `v.type == types.string` compares two symbols and
// `tostring(types.string)` is "types.string".

// The key of the primitive type with `tag`
LUAI_FUNC const void* luaTY_primitivetype(int tag);

// The tag of the primitive type with `key`, or -1 when it's no primitive type's key
LUAI_FUNC int luaTY_primitivetag(const void* key);

// Writes the value of the type with `key` to `out`. A primitive type's value is made the first time it's asked for,
// and any other type's by luaTY_addtype.
LUAI_FUNC void luaTY_settype(lua_State* L, TValue* out, const void* key);

// The key of the type whose value is `value`, or NULL when it's no type's value
LUAI_FUNC const void* luaTY_typekey(lua_State* L, const TValue* value);

// Makes the value of a type named `name` with `key`, for a library whose values report a type of its own, and adds it to
// the `types` global when that's open
LUAI_FUNC void luaTY_addtype(lua_State* L, const char* name, const void* key);
