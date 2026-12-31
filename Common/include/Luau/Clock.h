// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

namespace Luau
{

// The time on the system's most precise steady clock. It counts ticks of `getClockPeriod()` seconds.
double getClockTimestamp();
double getClockPeriod();

} // namespace Luau
