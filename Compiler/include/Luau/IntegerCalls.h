// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"
#include "Luau/IntegerBuiltins.h"

namespace Luau
{

// Luwu Integers (rfcs/integers.md): the calls in a module that -O2 code can run as bit builtins
struct IntegerCalls
{
    // Calls to a bit function of the `integer` library, also through a local that holds the function
    DenseHashMap<AstExprCall*, const IntegerBitBuiltin*> functions{nullptr};
    // Calls to a bit method whose receiver is proven to be an integer. They return one value.
    DenseHashSet<AstExprCall*> methods{nullptr};
};

// Luwu Integers (rfcs/integers.md): finds the bit builtin calls the way the compiler does, for lints that report the others.
// Constant folding adds the strings it makes to `names`, the module's names.
IntegerCalls findIntegerCalls(AstStatBlock* root, AstNameTable& names);

} // namespace Luau
