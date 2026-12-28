// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/TypeFunction.h"

namespace Luau
{

// Luwu Negation Types: the table or function type that `ty` is, or holds through unions, intersections, and negations.
// A value can't be tested for those types at runtime. Follows the same rule as `types.negationof`.
std::optional<TypeId> findNonNegatableType(TypeId ty);

// Luwu Negation Types: whether `ty` is a `~T` with no answer, such as `~{ x: number }`. The annotation gets an error.
// The mismatches that type would cause are left out.
bool isInvalidNegation(TypeId ty);

// Luwu Negation Types: whether `ty` is a `~T` whose `T` leads back to it, as in `type T = ~T`.
bool negatesItself(TypeId ty);

// Luwu Negation Types: the first generic in `ty` that isn't one of `allowed`, found through the same types.
std::optional<TypeId> findNegatedGeneric(TypeId ty, const std::vector<GenericTypeDefinition>& allowed);

struct BuiltinTypeFunctions
{
    BuiltinTypeFunctions();
    BuiltinTypeFunctions(const BuiltinTypeFunctions&) = delete;
    void operator=(const BuiltinTypeFunctions&) = delete;

    TypeFunction userFunc;

    TypeFunction notFunc;
    TypeFunction lenFunc;
    TypeFunction unmFunc;

    TypeFunction addFunc;
    TypeFunction subFunc;
    TypeFunction mulFunc;
    TypeFunction divFunc;
    TypeFunction idivFunc;
    TypeFunction powFunc;
    TypeFunction modFunc;

    TypeFunction concatFunc;

    TypeFunction andFunc;
    TypeFunction orFunc;

    TypeFunction ltFunc;
    TypeFunction leFunc;

    // Luwu Negation Types: `negate<T>` is `~T`. Users can't name it.
    TypeFunction negateFunc;

    TypeFunction refineFunc;
    TypeFunction singletonFunc;
    TypeFunction unionFunc;
    TypeFunction intersectFunc;

    TypeFunction keyofFunc;
    TypeFunction rawkeyofFunc;
    TypeFunction indexFunc;
    TypeFunction rawgetFunc;

    TypeFunction setmetatableFunc;
    TypeFunction getmetatableFunc;

    TypeFunction objectofFunc;
    TypeFunction classFunc;

    TypeFunction weakoptionalFunc;
    // Luwu: `unlessnever<refined, fallback, tests...>` is `refined`, or `fallback` when `refined` is uninhabited
    // because tests on one property contradict each other (one of `tests` is uninhabited). See applyRefinements.
    TypeFunction unlessneverFunc;

    void addToScope(NotNull<TypeArena> arena, NotNull<Scope> scope) const;
};

const BuiltinTypeFunctions& builtinTypeFunctions_DEPRECATED();

} // namespace Luau
