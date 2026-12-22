// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Common.h"

struct lua_State;

namespace Luau
{
namespace RuntimeInliner
{

void setup(lua_State* L);
void disable(lua_State* L);

} // namespace RuntimeInliner
} // namespace Luau
