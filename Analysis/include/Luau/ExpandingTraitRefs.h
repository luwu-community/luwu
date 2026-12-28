// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"

#include <vector>

namespace Luau
{

// Luwu Traits (rfcs/classes/traits.md): an `implements`/`needs` entry whose type arguments would grow without end
struct ExpandingTraitRef
{
    // the class or trait that has the entry
    AstStatClass* owner = nullptr;
    const AstClassTraitRef* ref = nullptr;
    // a type parameter that gets wrapped deeper each time around
    AstName param;
};

// Luwu Traits (rfcs/classes/traits.md): the entries of a block's generic classes and traits that lead to ever larger types
std::vector<ExpandingTraitRef> findExpandingTraitRefs(const AstArray<AstStat*>& block);

} // namespace Luau
