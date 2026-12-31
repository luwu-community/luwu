// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>

// Luwu Serialization (rfcs/serialization.md): loading `.luwon` data files for `require`.

typedef struct lua_State lua_State;

#ifdef __cplusplus
extern "C"
{
#endif

// Pushes the value of a data file's source, evaluated without compiling or running anything, as `Luwon.decode` reads it
// without classes: a call reads as a `serialization.Tagged` once the library is open. Returns 0 on success. On failure,
// pushes an error message prefixed with the chunk's name and line ("settings.luwon:3: ...") and returns 1. Like
// `luau_load`, `chunkname` may start with '@' or '='.
int luwon_load(lua_State* L, const char* chunkname, const char* source, size_t size);

#ifdef __cplusplus
}
#endif
