// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/ExpectedTypeMatch.h"

#include "Luau/DenseHash.h"
#include "Luau/Simplify.h"
#include "Luau/Type.h"
#include "Luau/TypeArena.h"
#include "Luau/TypePack.h"
#include "Luau/TypeUtils.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace Luau
{

bool sameNominalExternTypeRoot(const ExternType* a, const ExternType* b)
{
    return a->name == b->name && a->definitionModuleName == b->definitionModuleName && a->definitionLocation == b->definitionLocation;
}

const ExternType* implementedInstantiation(const ExternType* type, const ExternType* generic)
{
    std::vector<const ExternType*> queue{type};
    std::set<const ExternType*> seen{type};
    for (size_t i = 0; i < queue.size(); ++i)
    {
        for (TypeId implemented : queue[i]->implementedTraits)
        {
            const ExternType* trait = get<ExternType>(follow(implemented));
            if (!trait || !seen.insert(trait).second)
                continue;
            if (sameNominalExternTypeRoot(trait, generic))
                return trait;
            queue.push_back(trait);
        }
    }
    return nullptr;
}

namespace
{

// The ways to make one type match another. None means the types can't match. One empty choice means they may match and
// no type argument follows from it.
using Choices = std::vector<TypeArgumentChoice>;

const size_t kMaxChoices = 16;

// How many pairs of types one match looks into. Past that, the rest of the types may match and give no type arguments.
const size_t kMaxVisits = 10000;

struct Matcher
{
    NotNull<TypeArena> arena;
    DenseHashSet<const void*> ownGenerics{nullptr};
    std::vector<TypeId> pending;
    // The pairs being matched and how many pairs are around each
    std::map<std::pair<TypeId, TypeId>, size_t> active;
    // The results that don't depend on which pairs were active
    std::map<std::tuple<TypeId, TypeId, bool>, Choices> finished;
    // The outermost active pair that the pair being matched ran into again
    size_t outermostRepeat = std::numeric_limits<size_t>::max();
    size_t visits = 0;

    template<typename TID>
    static bool assign(std::vector<std::pair<TID, TID>>& assigned, TID generic, TID argument)
    {
        for (const auto& [other, previous] : assigned)
        {
            if (other == generic)
                return isSame(previous, argument);
        }

        assigned.emplace_back(generic, argument);
        return true;
    }

    static bool isSame(TypeId a, TypeId b)
    {
        return follow(a) == follow(b) || relate(a, b) == Relation::Coincident;
    }

    static bool isSame(TypePackId a, TypePackId b)
    {
        const auto [aHead, aTail] = flatten(a);
        const auto [bHead, bTail] = flatten(b);
        const auto sameType = [](TypeId left, TypeId right)
        {
            return isSame(left, right);
        };
        return aTail == bTail && std::equal(aHead.begin(), aHead.end(), bHead.begin(), bHead.end(), sameType);
    }

    // Keeps the pairs that agree on every generic both assign: `Pair<T, T>` can't be a `Pair<string, number>`
    static Choices both(const Choices& left, const Choices& right)
    {
        Choices result;
        for (const TypeArgumentChoice& a : left)
        {
            for (const TypeArgumentChoice& b : right)
            {
                TypeArgumentChoice merged = a;
                bool agrees = true;
                for (const auto& [generic, argument] : b.types)
                    agrees = agrees && assign(merged.types, generic, argument);
                for (const auto& [generic, argument] : b.packs)
                    agrees = agrees && assign(merged.packs, generic, argument);
                if (agrees)
                    result.push_back(std::move(merged));
            }
        }

        return result.size() > kMaxChoices ? Choices{{}} : result;
    }

    // `invariant` says whether the two types have to be equal, or `returned` can also be a subtype
    Choices match(TypeId returned, TypeId expected, bool invariant)
    {
        returned = follow(returned);
        expected = follow(expected);

        if (returned == expected)
            return {{}};

        if (get<GenericType>(returned) && ownGenerics.contains(returned))
        {
            TypeArgumentChoice choice;
            // A free type is still being inferred, and the argument has a part in that
            if (invariant && !get<FreeType>(expected))
                choice.types.emplace_back(returned, expected);
            return {choice};
        }

        if (is<PendingExpansionType>(returned) || is<PendingExpansionType>(expected))
        {
            if (containsGeneric(returned, NotNull{&ownGenerics}))
                pending.push_back(is<PendingExpansionType>(returned) ? returned : expected);
            return {{}};
        }

        const std::pair<TypeId, TypeId> pair{returned, expected};
        if (const auto repeated = active.find(pair); repeated != active.end())
        {
            outermostRepeat = std::min(outermostRepeat, repeated->second);
            return {{}};
        }

        const std::tuple<TypeId, TypeId, bool> key{returned, expected, invariant};
        if (const auto known = finished.find(key); known != finished.end())
            return known->second;

        if (++visits > kMaxVisits)
            return {{}};

        const size_t depth = active.size();
        const size_t repeatAround = std::exchange(outermostRepeat, std::numeric_limits<size_t>::max());
        active.emplace(pair, depth);
        Choices result = matchStructure(returned, expected, invariant);
        active.erase(pair);

        // A recursive type's inner pairs stop at the pairs around them. Another path can give them another result.
        if (outermostRepeat >= depth)
        {
            outermostRepeat = std::numeric_limits<size_t>::max();
            finished.emplace(key, result);
        }
        outermostRepeat = std::min(outermostRepeat, repeatAround);
        return result;
    }

    Choices matchStructure(TypeId returned, TypeId expected, bool invariant)
    {
        if (const UnionType* options = get<UnionType>(returned))
        {
            // `Ok<T> | Err<E>` gets `T` from one member of a `Result<A, B>` and `E` from the other
            Choices result{{}};
            std::vector<TypeId> bareGenerics;
            std::vector<TypeId> others;
            for (TypeId option : options)
            {
                if (ownGenerics.contains(follow(option)))
                {
                    bareGenerics.push_back(follow(option));
                    continue;
                }

                others.push_back(option);
                const Choices matched = match(option, expected, invariant);
                if (!matched.empty())
                    result = both(result, matched);
            }

            if (invariant && bareGenerics.size() == 1)
                result = both(result, matchRest(bareGenerics.front(), others, expected));
            return result;
        }

        if (const UnionType* options = get<UnionType>(expected))
        {
            Choices result;
            for (TypeId option : options)
            {
                Choices matched = match(returned, option, invariant);
                result.insert(result.end(), matched.begin(), matched.end());
            }
            return result.size() > kMaxChoices ? Choices{{}} : result;
        }

        if (const auto [from, to] = get2<ExternType, ExternType>(returned, expected); from && to)
            return matchNominals(from, to);
        if (const auto [from, to] = get2<TableType, TableType>(returned, expected); from && to)
            return matchTables(from, to, invariant);
        if (const auto [from, to] = get2<MetatableType, MetatableType>(returned, expected); from && to)
            return both(match(from->table, to->table, invariant), match(from->metatable, to->metatable, invariant));
        if (const auto [from, to] = get2<FunctionType, FunctionType>(returned, expected); from && to)
            return both(matchPacks(from->argTypes, to->argTypes, invariant), matchPacks(from->retTypes, to->retTypes, invariant));

        return relate(returned, expected) == Relation::Disjoint ? Choices{} : Choices{{}};
    }

    // Matches the `T` of a union `T | others` that has to equal `expected`. `T?` equals `string?` when `T` is `string` and
    // when it's `string?`: `T` covers the members that `others` leaves out, and may repeat the ones in `others`.
    Choices matchRest(TypeId generic, const std::vector<TypeId>& others, TypeId expected)
    {
        const UnionType* options = get<UnionType>(expected);
        if (!options)
            return {{}};

        std::vector<TypeId> rest;
        size_t covered = 0;
        for (TypeId option : options)
        {
            const auto isOption = [&](TypeId other)
            {
                return isSame(other, option);
            };
            if (std::any_of(others.begin(), others.end(), isOption))
                ++covered;
            else
                rest.push_back(option);
        }

        // `T | Box<U>` has a member that depends on another generic, and which one it equals isn't known here
        const bool isDecided = covered == others.size() && !rest.empty();
        if (!isDecided)
            return {{}};

        TypeArgumentChoice narrow;
        narrow.types.emplace_back(generic, rest.size() == 1 ? follow(rest.front()) : arena->addType(UnionType{rest}));
        TypeArgumentChoice whole;
        whole.types.emplace_back(generic, expected);
        return {narrow, whole};
    }

    Choices matchNominals(const ExternType* returned, const ExternType* expected)
    {
        if (!sameNominalExternTypeRoot(returned, expected))
        {
            returned = implementedInstantiation(returned, expected);
            if (!returned)
                return {};
        }

        Choices result{{}};
        const size_t types = std::min(returned->instantiatedTypeParams.size(), expected->instantiatedTypeParams.size());
        for (size_t i = 0; i < types; ++i)
            result = both(result, match(returned->instantiatedTypeParams[i], expected->instantiatedTypeParams[i], /* invariant */ true));

        const size_t packs = std::min(returned->instantiatedTypePackParams.size(), expected->instantiatedTypePackParams.size());
        for (size_t i = 0; i < packs; ++i)
            result = both(result, matchPacks(returned->instantiatedTypePackParams[i], expected->instantiatedTypePackParams[i], /* invariant */ true));

        return result;
    }

    Choices matchTables(const TableType* returned, const TableType* expected, bool invariant)
    {
        Choices result{{}};
        for (const auto& [name, property] : returned->props)
        {
            const auto found = expected->props.find(name);
            if (found == expected->props.end() || !property.readTy || !found->second.readTy)
                continue;

            const bool isWritable = property.writeTy && found->second.writeTy;
            result = both(result, match(*property.readTy, *found->second.readTy, invariant || isWritable));
        }

        if (returned->indexer && expected->indexer)
        {
            const bool isWritable = !returned->indexer->isReadOnly && !expected->indexer->isReadOnly;
            result = both(result, match(returned->indexer->indexType, expected->indexer->indexType, /* invariant */ true));
            result = both(result, match(returned->indexer->indexResultType, expected->indexer->indexResultType, invariant || isWritable));
        }

        return result;
    }

    Choices matchPacks(TypePackId returned, TypePackId expected, bool invariant)
    {
        const auto [returnedHead, returnedTail] = flatten(returned);
        const auto [expectedHead, expectedTail] = flatten(expected);

        Choices result{{}};
        for (size_t i = 0; i < returnedHead.size() && i < expectedHead.size(); ++i)
            result = both(result, match(returnedHead[i], expectedHead[i], invariant));

        const bool takesRest = invariant && returnedTail && ownGenerics.contains(follow(*returnedTail)) && returnedHead.size() <= expectedHead.size();
        if (takesRest)
        {
            std::vector<TypeId> rest{expectedHead.begin() + returnedHead.size(), expectedHead.end()};
            TypeArgumentChoice choice;
            choice.packs.emplace_back(follow(*returnedTail), arena->addTypePack(std::move(rest), expectedTail));
            result = both(result, {choice});
        }

        return result;
    }
};

} // namespace

ExpectedTypeMatch matchExpectedType(NotNull<TypeArena> arena, const FunctionType& callee, TypeId expectedType)
{
    const std::optional<TypeId> returned = first(callee.retTypes);
    if (!returned)
        return {};

    // Leaves out an enclosing class's generics: this call can't choose the `T` of the object it's a method of
    Matcher matcher{arena};
    for (TypeId generic : callee.generics)
        matcher.ownGenerics.insert(follow(generic));
    for (TypePackId generic : callee.genericPacks)
        matcher.ownGenerics.insert(follow(generic));

    if (matcher.ownGenerics.empty())
        return {};

    ExpectedTypeMatch result;
    result.choices = matcher.match(*returned, expectedType, /* invariant */ false);
    result.pending = std::move(matcher.pending);

    const auto isEmpty = [](const TypeArgumentChoice& choice)
    {
        return choice.empty();
    };
    result.choices.erase(std::remove_if(result.choices.begin(), result.choices.end(), isEmpty), result.choices.end());
    return result;
}

} // namespace Luau
