// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "luaruntimeinliner.h"

#include "Luau/RuntimeInliner.h"

void luau_disable_runtime_inlining(lua_State* L)
{
    Luau::RuntimeInliner::disable(L);
}
