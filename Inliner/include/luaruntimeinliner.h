// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// Can be used to reconfigure visibility/exports for public APIs
#ifndef LUARUNTIMEINLINER_API
#define LUARUNTIMEINLINER_API extern
#endif

typedef struct lua_State lua_State;

// Lets the VM replace hot calls of small functions with their code. Call it before running anything. Functions declared as globals are
// never inlined.
//
// Errors, tracebacks, and breakpoints treat an inlined function like a called one. Three things differ:
// - lua_getinfo with "f" gives the function that the code was inlined into.
// - lua_getlocal and lua_setlocal find nothing in an inlined function or in the function it was inlined into. lua_getargument finds
//   nothing in an inlined function.
// - A caller keeps using the environment an inlined function had: a later setfenv on that function has no effect there.
LUARUNTIMEINLINER_API void luau_enable_runtime_inlining(lua_State* L);

LUARUNTIMEINLINER_API void luau_disable_runtime_inlining(lua_State* L);
