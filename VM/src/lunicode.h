// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"
#include "lcommon.h"

#include "Luau/Unicode.h"

#include <string>

// Luwu Unicode text handling: argument checks shared by the string and utf8 libraries.

// Checks that argument `arg` is a string of valid UTF-8, raising with the offset of the first invalid byte otherwise.
// When `ascii` isn't NULL, it's set to whether the string is all ASCII.
LUAI_FUNC const char* luaU_checkutf8(lua_State* L, int arg, size_t* length, bool* ascii = NULL);

// Like luaL_checklstring, also setting `ascii` to whether the string is all ASCII. Invalid UTF-8 is accepted.
LUAI_FUNC const char* luaU_checktext(lua_State* L, int arg, size_t* length, bool* ascii);

// The string's LUAU_TEXT_* state, scanned once and cached in the string. It never raises or allocates.
LUAI_FUNC uint8_t luaU_textstate(struct TString* ts);

// Records that the string at the top of the stack is all ASCII, so the next Unicode function skips the scan.
LUAI_FUNC void luaU_markascii(lua_State* L);

// Pushes bytes `first` to `last` of argument 1, a string of `length` bytes, for text with one unit per byte. Positions
// are 1-based and inclusive, `first` is at least 1 and not past `last`, and both may be past the end.
LUAI_FUNC void luaU_pushbytesub(lua_State* L, const char* text, size_t length, int first, int last);

// The optional locale argument of string.lowercase, uppercase and casefold: "tr" and "az" or "lt".
LUAI_FUNC Luau::Unicode::CaseLocale luaU_optcaselocale(lua_State* L, int arg);

LUAI_FUNC void luaU_pushstdstring(lua_State* L, const std::string& text);

// Raises that `function` needs tables a build with LUWU_NO_FULL_UNICODE leaves out (Luau::Unicode::kFullUnicode)
LUAI_FUNC l_noret luaU_nofullunicode(lua_State* L, const char* function);
