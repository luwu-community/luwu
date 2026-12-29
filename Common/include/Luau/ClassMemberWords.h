// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Placement.h"

#include <string.h>

// Luwu class reflection (rfcs/classes): the words of `member:is(...)` that the VM and Analysis both check

namespace Luau
{

// Whether no member can be both `a` and `b`, two words of member:is
static inline bool classMemberWordsContradict(const char* a, const char* b)
{
    static const char* const kContradictions[][2] = {
        {"public", "private"},
        {"field", "function"},
        {"variant", "associated"},
        // only a field is described as const, and a nested declaration is a field
        {"function", "const"},
        {"function", "nested"},
        {"function", "variant"},
        {"function", "associated"},
        // an expected member says once who may provide it
        {"expect", "class to implement"},
        {"expect", "trait to implement"},
        {"class to implement", "trait to implement"},
    };
    for (const auto& pair : kContradictions)
    {
        if ((strcmp(a, pair[0]) == 0 && strcmp(b, pair[1]) == 0) || (strcmp(a, pair[1]) == 0 && strcmp(b, pair[0]) == 0))
            return true;
    }

    Placement placementa = parsePlacement(a);
    Placement placementb = parsePlacement(b);
    // `own` and `static` differ in a trait but a member of a class is both
    if (!placementa.empty() && !placementb.empty())
        return placementa.in(/* inTrait= */ false) != placementb.in(/* inTrait= */ false);

    // a variant is always an `own` member of its trait
    return (!placementa.empty() && placementa != kOwnPlacement && strcmp(b, "variant") == 0) ||
           (!placementb.empty() && placementb != kOwnPlacement && strcmp(a, "variant") == 0);
}

} // namespace Luau
