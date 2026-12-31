// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"
#include "lobject.h"

HeapInteger* luaZB_newheapinteger(lua_State* L, uint32_t capacity);
void luaZB_freeheapinteger(lua_State* L, HeapInteger* h, struct lua_Page* page);

HeapInteger* luaZB_heapinteger_add(lua_State* L, const HeapInteger* a, const HeapInteger* b);
HeapInteger* luaZB_heapinteger_sub(lua_State* L, const HeapInteger* a, const HeapInteger* b);
HeapInteger* luaZB_heapinteger_mul(lua_State* L, const HeapInteger* a, const HeapInteger* b);
HeapInteger* luaZB_heapinteger_div(lua_State* L, const HeapInteger* a, const HeapInteger* b);
HeapInteger* luaZB_heapinteger_mod(lua_State* L, const HeapInteger* a, const HeapInteger* b);
HeapInteger* luaZB_heapinteger_rem(lua_State* L, const HeapInteger* a, const HeapInteger* b);

void luaZB_heapinteger_pushstring(lua_State* L, const HeapInteger* h);
// Without `interruptible` it never calls the interrupt callback, which the bytecode loader needs. With it, the callback
// can move the stack and collect garbage, so `str` has to be reachable.
HeapInteger* luaZB_heapinteger_fromstring(lua_State* L, const char* str, const char** endptr, bool interruptible);
HeapInteger* luaZB_heapinteger_neg(lua_State* L, const HeapInteger* a);
int luaZB_heapinteger_cmp(const HeapInteger* a, const HeapInteger* b);
int luaZB_heapinteger_cmp_abs(const HeapInteger* a, const HeapInteger* b);
