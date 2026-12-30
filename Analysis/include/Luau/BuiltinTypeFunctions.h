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
    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): the type of `<-container`. Not bound to a type name.
    TypeFunction popFunc;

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

    TypeFunction objectFunc;
    // Luwu Integers (rfcs/integers.md): `integer<T>` when `T` isn't known yet where it's written
    TypeFunction integerFunc;
    TypeFunction classFunc;
    // Luwu Tags (rfcs/tags.md): `typevalue<T>` is the type of the value that describes T at runtime, what a
    // container of T holds in `v.type`
    TypeFunction typevalueFunc;

    TypeFunction weakoptionalFunc;
    // Luwu: `unlessnever<refined, fallback, tests...>` is `refined`, or `fallback` when `refined` is uninhabited
    // because tests on one property contradict each other (one of `tests` is uninhabited). See applyRefinements.
    TypeFunction unlessneverFunc;
    // Luwu try expressions: `raises<F>` is what calling F can raise: the error hints of F (each overload's, for an
    // intersection) joined with weakunknown, or weakunknown alone. `try f()` types its error with it.
    TypeFunction raisesFunc;
    // Luwu Traits (rfcs/classes/traits.md): `qualified<V, "name">` types `obj:[expr].name` and `obj:[expr]:name()`, where
    // `expr` has type V: the member of the trait V is the value of, or `unknown` when V isn't a trait
    TypeFunction qualifiedFunc;
    // Luwu ok operators: `okpart<T>` is T without the members whose `__ok` is `false`, and `notokpart<T>` is the members
    // whose `__ok` can be `false` (`false`, `boolean` or a function)
    TypeFunction okpartFunc;
    TypeFunction notokpartFunc;

    // Luwu: `oneof<A, B, ...>`, the union of its arguments where each table member has the others' fields as `nil`
    TypeFunction oneofFunc;

    void addToScope(NotNull<TypeArena> arena, NotNull<Scope> scope) const;
};

const BuiltinTypeFunctions& builtinTypeFunctions_DEPRECATED();

// Luwu Classes (rfcs/classes): the object type of a class or trait value (what `object<C>` gives), or nullopt for any other type
std::optional<TypeId> objectTypeOfClassValue(NotNull<BuiltinTypes> builtinTypes, TypeId classValue);

// Luwu Traits (rfcs/classes/traits.md): the object type of a qualified read's receiver when it's a class or an object of
// one, and not a trait or an object typed as one: the class a scoped function's `Self` is
std::optional<TypeId> selfClassOfReceiver(NotNull<BuiltinTypes> builtinTypes, TypeId receiver);

// Luwu Traits (rfcs/classes/traits.md): the trait whose value has type `traitValue`, or nullptr when it's no trait's value
const ExternType* traitOfValue(TypeId traitValue);

// Luwu Traits (rfcs/classes/traits.md): the type of the function or field `name` scoped to the trait whose value has type
// `traitValue` (`scoped function name`, `scoped name = value`)
std::optional<TypeId> scopedMemberOf(TypeId traitValue, const std::string& name);

} // namespace Luau
