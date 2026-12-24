// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// Can be used to reconfigure visibility/exports for public APIs
#ifndef LUARUNTIMEINLINER_API
#define LUARUNTIMEINLINER_API extern
#endif

typedef struct lua_State lua_State;

// Turns off runtime inlining, which replaces hot calls of small functions with their code. Every VM starts with it on. Call this before
// running anything: calls that were already inlined stay inlined.
//
// Only code compiled at optimization level 2 is inlined. Functions declared as globals never are.
//
// Errors, tracebacks, and breakpoints treat an inlined function like a called one. Three things differ:
// - lua_getinfo with "f" gives nil for an inlined function. Asking for a function that way stops later inlining of it.
// - lua_getlocal and lua_setlocal find nothing in an inlined function or in the function it was inlined into. lua_getargument finds
//   nothing in an inlined function.
// - A caller keeps using the environment an inlined function had: a later setfenv on that function has no effect there.
LUARUNTIMEINLINER_API void luau_disable_runtime_inlining(lua_State* L);
