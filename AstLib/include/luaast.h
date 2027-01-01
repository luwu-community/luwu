// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"

// Luwu ast library: parses Luwu source into syntax tree nodes that Luwu code can read and query.

#define LUA_ASTLIBNAME "ast"

// Opens the `ast` library as a global and returns 1, with the library table pushed. It needs the class, collections and
// result libraries, so call it after luaL_openlibs and before luaL_sandbox. Does nothing and returns 0 unless
// DebugLuwuAstLibrary is on.
LUALIB_API int luaopen_ast(lua_State* L);
