// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"

// Luwu runtime types library: the light userdata the `types` library gives the primitive type with `tag`. Anything
// that reports a value's type to Luwu code (`v.type`) gives these same values, so a comparison with `types.string`
// compares two pointers.
LUAI_FUNC const void* luaTY_primitivetype(int tag);

// The tag of the primitive type whose value in `types` is `value`, or -1 when it's no such value
LUAI_FUNC int luaTY_primitivetag(const void* value);

// Adds `value` to the `types` global as `name`, for a library whose values report a type of its own. Does nothing
// when `types` isn't open.
LUAI_FUNC void luaTY_addtype(lua_State* L, const char* name, const void* value);
