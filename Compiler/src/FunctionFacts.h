// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"

#include <vector>

namespace Luau
{
namespace Compile
{

// The functions to compile, in an order where every function comes after the functions it creates. For example,
// `function foo() return function() end end` gives [0] = the anonymous function and [1] = foo. Sets
// `hasNativeFunction` when one of them has the `@native` attribute.
void gatherFunctions(AstNode* root, std::vector<AstExprFunction*>& functions, bool& hasNativeFunction);

// Whether the code reads the globals `getfenv` and `setfenv`, which disable some optimizations
void findFenvUses(AstNode* root, bool& getfenvUsed, bool& setfenvUsed);

} // namespace Compile
} // namespace Luau
