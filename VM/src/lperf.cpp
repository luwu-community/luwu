// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lua.h"

#include "Luau/Clock.h"

// allow(similar-code): TimeTrace's getClock counts from its first call. This counts from the system clock's start.
double lua_clock()
{
    static double period = Luau::getClockPeriod();

    return Luau::getClockTimestamp() * period;
}
