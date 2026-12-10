// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Bytecode.h"

#include <string.h>

namespace Luau
{

// Luwu collections: a `Vec` or `VecDeque` method that a method call on any receiver tries as a builtin first. The
// compiler emits the builtin's FASTCALL for `x:name(...)` with exactly `params` arguments, and the builtin runs only
// when `x` is an object of the builtin class. A builtin class's members can't be replaced, so the receiver's class
// proves which method runs.
struct CollectionMethod
{
    const char* name;
    LuauBuiltinFunction bfid;
    // The arguments after the receiver
    int params;
    // The results the method gives
    int results;
};

inline const CollectionMethod* findCollectionMethod(const char* name)
{
    static const CollectionMethod kMethods[] = {
        {"push", LBF_VEC_PUSH, 1, 0},
        {"pop", LBF_VEC_POP, 0, 1},
        {"at", LBF_COLLECTION_AT, 1, 1},
        {"get", LBF_COLLECTION_GET, 1, 1},
        {"set", LBF_COLLECTION_SET, 2, 0},
        {"pushback", LBF_VECDEQUE_PUSHBACK, 1, 0},
        {"pushfront", LBF_VECDEQUE_PUSHFRONT, 1, 0},
        {"popback", LBF_VECDEQUE_POPBACK, 0, 1},
        {"popfront", LBF_VECDEQUE_POPFRONT, 0, 1},
        {"front", LBF_COLLECTION_FRONT, 0, 1},
        {"back", LBF_COLLECTION_BACK, 0, 1},
    };

    for (const CollectionMethod& method : kMethods)
    {
        if (strcmp(name, method.name) == 0)
            return &method;
    }
    return nullptr;
}

} // namespace Luau
