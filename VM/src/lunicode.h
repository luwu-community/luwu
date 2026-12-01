// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"
#include "lcommon.h"

#include "Luau/Unicode.h"

#include <string>

// Luwu Unicode text handling: argument checks shared by the string and utf8 libraries.

// Checks that argument `arg` is a string of valid UTF-8, raising with the offset of the first invalid byte otherwise.
LUAI_FUNC const char* luaU_checkutf8(lua_State* L, int arg, size_t* length);

// The optional locale argument of string.lowercase, uppercase and casefold: "tr" and "az" or "lt".
LUAI_FUNC Luau::Unicode::CaseLocale luaU_optcaselocale(lua_State* L, int arg);

LUAI_FUNC void luaU_pushstdstring(lua_State* L, const std::string& text);
