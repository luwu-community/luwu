// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once
#include "Digits.h"

namespace Luau {
namespace BigInt {

void MulAbs(RWDigits& res, Digits a, Digits b, Interrupter& interrupter);

} // namespace BigInt
} // namespace Luau
