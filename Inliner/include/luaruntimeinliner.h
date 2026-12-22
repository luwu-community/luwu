// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// Can be used to reconfigure visibility/exports for public APIs
#ifndef LUARUNTIMEINLINER_API
#define LUARUNTIMEINLINER_API extern
#endif

typedef struct lua_State lua_State;

LUARUNTIMEINLINER_API void luau_enable_runtime_inlining(lua_State* L);

LUARUNTIMEINLINER_API void luau_disable_runtime_inlining(lua_State* L);
