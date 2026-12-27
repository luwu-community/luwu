// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lobject.h"

// Luwu runtime types library: each type `types` names has a key, the address of a byte standing for it, and a value,
// the pinned bodyless tag `types.<name>` (Luwu Tags, rfcs/tags.md). Anything that reports a value's type to
// Luwu code (`v.type`) gives these same values, so `v.type == types.string` compares two tags and
// `tostring(types.string)` is "types.string".

// The key of the primitive type with `tag`
LUAI_FUNC const void* luaTY_primitivetype(int tag);

// The tag of the primitive type with `key`, or -1 when it's no primitive type's key
LUAI_FUNC int luaTY_primitivetag(const void* key);

// Writes the value of the primitive type with `key` to `out`, making it the first time it's asked for
LUAI_FUNC void luaTY_settype(lua_State* L, TValue* out, const void* key);

// The key of the type whose value is `value`, or NULL when it's no type's value
LUAI_FUNC const void* luaTY_typekey(lua_State* L, const TValue* value);
