// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Error.h"
#include "Luau/Module.h"
#include "Luau/NotNull.h"

namespace Luau
{

class AstExprGlobDestructure;
struct BuiltinTypes;

// Luwu Destructuring (rfcs/destructuring.md): the type checkers' error for a `.{ * }`. It lists the names `valueType` has.
// Report it at the pattern's location: GlobDestructure::replacement() replaces the code there.
GlobDestructure globDestructureError(const AstExprGlobDestructure* glob, TypeId valueType, NotNull<BuiltinTypes> builtinTypes, const Module& module);

} // namespace Luau
