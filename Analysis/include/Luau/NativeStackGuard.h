// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stdint.h>

namespace Luau
{

struct NativeStackGuard
{
    NativeStackGuard();

    // Returns true if we are not dangerously close to overrunning the C stack.
    bool isOk() const;

    // Returns true if at least `bytes` of the C stack are left, or if this platform can't tell.
    bool hasRemaining(uintptr_t bytes) const;

private:
    uintptr_t high;
    uintptr_t low;
};

} // namespace Luau

namespace Luau
{

uintptr_t getStackAddressSpaceSize();

}
