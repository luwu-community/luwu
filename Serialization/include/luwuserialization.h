// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"

// Luwu Serialization (rfcs/serialization.md): the `serialization` library, written against the public C API like any
// embedder's formats. luaopen_require opens it, so every runtime that can require modules can read data files.

#define LUA_SERIALIZATIONLIBNAME "serialization"

// Opens the `serialization` library as a global and returns 1, with the library table pushed. Call it after
// luaL_openlibs and before luaL_sandbox. Does nothing and returns 0 unless DebugLuwuSerialization is on.
LUALIB_API int luaopen_serialization(lua_State* L);
