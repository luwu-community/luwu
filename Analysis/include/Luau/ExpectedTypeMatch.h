// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/NotNull.h"
#include "Luau/TypeFwd.h"

#include <utility>
#include <vector>

namespace Luau
{

struct TypeArena;

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): one way to fill in the generics of a function
struct TypeArgumentChoice
{
    std::vector<std::pair<TypeId, TypeId>> types;
    std::vector<std::pair<TypePackId, TypePackId>> packs;

    bool empty() const
    {
        return types.empty() && packs.empty();
    }
};

struct ExpectedTypeMatch
{
    // Each one makes the function return a member of the expected type. A function returning `Box<T>` has two for
    // `Box<A> | Box<B>`.
    std::vector<TypeArgumentChoice> choices;
    // Aliases that have to be expanded before the match is complete
    std::vector<TypeId> pending;
};

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): compares what `callee` returns with the type a call to it is
// expected to make, and finds the type arguments that follow from it. A generic in an invariant position has exactly one
// answer: `Box<{ T }>` is only a `Box<{ X }>` when `T` is `X`. `Box<T?>` has two answers for a `Box<string?>`: `string` and
// `string?`. The call's arguments choose any other generic because a function returning `T` can return any subtype of the
// expected type.
ExpectedTypeMatch matchExpectedType(NotNull<TypeArena> arena, const FunctionType& callee, TypeId expectedType);

// Whether two nominals come from the same declaration, whatever their type arguments
bool sameNominalExternTypeRoot(const ExternType* a, const ExternType* b);

// Luwu Traits (rfcs/classes/traits.md): the instantiation of the trait `generic` that `type` implements. When
// `Finder<T>` implements `Rule<T>`, `Finder<Call>` gives `Rule<Call>`. This also searches the traits that those traits
// need. Null when `type` doesn't implement `generic`.
const ExternType* implementedInstantiation(const ExternType* type, const ExternType* generic);

} // namespace Luau
