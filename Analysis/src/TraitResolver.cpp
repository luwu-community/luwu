// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/TraitResolver.h"

#include "Luau/ApplyTypeFunction.h"
#include "Luau/ClassMemberNames.h"
#include "Luau/ConstraintGenerator.h"
#include "Luau/StringUtils.h"
#include "Luau/Type.h"
#include "Luau/TypePack.h"
#include "Luau/TypeUtils.h"

#include <algorithm>
#include <functional>
#include <set>

namespace Luau
{

bool belongsToTraitAlone(const std::string& name)
{
    const ClassMemberName* special = findClassMemberName(name.c_str());
    return special && special->traitAlone;
}

bool belongsToTraitAlone(const ExternType::TraitInfo& info, const std::string& name)
{
    return belongsToTraitAlone(name) || info.traitOnly.count(name) > 0;
}

AstClassTraitRef qualifierTraitRef(AstExpr* qualifier)
{
    AstClassTraitRef ref;
    ref.trait = qualifier;
    ref.location = qualifier->location;
    return ref;
}

// Luwu Traits (rfcs/classes/traits.md): whether a trait defines a member `name` that its own value reads (`own`)
static bool definesOwnMember(const AstStatClass* trait, const std::string& name)
{
    for (const AstClassMember& member : trait->members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        bool expected = prop ? prop->expectLocation.has_value() : method->expectLocation.has_value();
        const char* memberName = prop ? prop->name.value : method->functionName.value;
        uint8_t bits = prop ? classPlacementBits(*prop) : classPlacementBits(*method);

        if (!expected && name == memberName && (bits & AstClassInherit_Own))
            return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): "Traits 'A', 'B' and 'C' are codependent. ..." for traits that need each
// other, in the order the cycle goes. luaR_checkneedscycles words the runtime's error the same way.
static std::string codependentTraitsMessage(const std::vector<TypeId>& cycle)
{
    std::string names;
    for (size_t i = 0; i < cycle.size(); ++i)
    {
        if (i + 1 == cycle.size())
            names += " and ";
        else if (i > 0)
            names += ", ";

        // only traits are linked by `needs` (linkTraitNeeds)
        const ExternType* traitType = get<ExternType>(follow(cycle[i]));
        LUAU_ASSERT(traitType);
        names += "'" + traitType->name + "'";
    }

    return "Traits " + names +
           " are codependent. This is an unhealthy relationship; consider merging these traits or factoring out common members "
           "into a new trait";
}

TraitResolver::TraitResolver(
    NotNull<TypeArena> arena,
    NotNull<BuiltinTypes> builtinTypes,
    const DenseHashMap<AstLocal*, std::unique_ptr<ClassDeclRecord>>& classDeclRecords,
    NotNull<TraitConstraints> constraints
)
    : arena(arena)
    , builtinTypes(builtinTypes)
    , classDeclRecords(classDeclRecords)
    , constraints(constraints)
{
}

Property TraitResolver::instantiateTraitProperty(
    const ScopePtr& scope,
    Location location,
    TypeId trait,
    const TraitInstantiation& instantiation,
    const Property& prop
)
{
    Property result = prop;
    if (prop.isShared())
    {
        result.readTy = constraints->instantiateTraitMember(scope, location, trait, instantiation, *prop.readTy);
        result.writeTy = result.readTy;
        return result;
    }

    if (prop.readTy)
        result.readTy = constraints->instantiateTraitMember(scope, location, trait, instantiation, *prop.readTy);
    if (prop.writeTy)
        result.writeTy = constraints->instantiateTraitMember(scope, location, trait, instantiation, *prop.writeTy);
    return result;
}

// Luwu Traits (rfcs/classes/traits.md): the traits `trait` lists in `needs`, by template
static std::vector<TypeId> neededTemplates(TypeId trait)
{
    std::vector<TypeId> needed;
    if (const ExternType* traitType = get<ExternType>(trait))
    {
        for (TypeId listed : traitType->implementedTraits)
            needed.push_back(traitTemplateOf(listed));
    }
    return needed;
}

// Luwu Traits (rfcs/classes/traits.md): the traits on the shortest path of `needs` from `from` to `target`, both
// included; empty when there is none. A breadth-first search with a visited set, so cycles elsewhere in the graph end it.
static std::vector<TypeId> needsPath(TypeId from, TypeId target)
{
    // each trait reached, with the index of the trait it was reached from
    const size_t noParent = ~size_t(0);
    std::vector<std::pair<TypeId, size_t>> reached{{follow(from), noParent}};
    DenseHashSet<TypeId> visited{nullptr};
    visited.insert(follow(from));

    for (size_t i = 0; i < reached.size(); ++i)
    {
        TypeId current = reached[i].first;

        if (current == target)
        {
            std::vector<TypeId> path;
            for (size_t at = i; at != noParent; at = reached[at].second)
                path.push_back(reached[at].first);
            std::reverse(path.begin(), path.end());
            return path;
        }

        for (TypeId next : neededTemplates(current))
        {
            if (visited.contains(next))
                continue;

            visited.insert(next);
            reached.emplace_back(next, i);
        }
    }

    return {};
}

// Luwu Traits (rfcs/classes/traits.md): the strongly connected components of the `needs` graph reachable from `roots`, as
// the index of each trait's component. Two traits that need each other, directly or not, are in one component. Tarjan's
// algorithm, with an explicit stack in place of recursion.
static DenseHashMap<TypeId, size_t> needsComponents(const std::vector<TypeId>& roots)
{
    DenseHashMap<TypeId, size_t> componentOf{nullptr};
    DenseHashMap<TypeId, size_t> indexOf{nullptr};
    DenseHashMap<TypeId, size_t> lowLink{nullptr};
    // the traits found whose component isn't known yet (Tarjan's stack)
    std::vector<TypeId> stack;
    size_t nextIndex = 0;
    size_t nextComponent = 0;

    // a trait being searched, its needed traits and how many of them are done
    struct Frame
    {
        TypeId trait;
        std::vector<TypeId> needed;
        size_t next = 0;
    };

    auto enter = [&](std::vector<Frame>& frames, TypeId trait)
    {
        indexOf[trait] = nextIndex;
        lowLink[trait] = nextIndex;
        ++nextIndex;
        stack.push_back(trait);
        frames.push_back({trait, neededTemplates(trait), 0});
    };

    for (TypeId root : roots)
    {
        if (indexOf.contains(root))
            continue;

        std::vector<Frame> frames;
        enter(frames, root);

        while (!frames.empty())
        {
            Frame& frame = frames.back();
            if (frame.next < frame.needed.size())
            {
                TypeId needed = frame.needed[frame.next++];
                if (!indexOf.contains(needed))
                    enter(frames, needed);
                else if (!componentOf.contains(needed))
                    lowLink[frame.trait] = std::min(lowLink[frame.trait], indexOf[needed]);
                continue;
            }

            TypeId trait = frame.trait;
            frames.pop_back();
            if (!frames.empty())
                lowLink[frames.back().trait] = std::min(lowLink[frames.back().trait], lowLink[trait]);

            if (lowLink[trait] != indexOf[trait])
                continue;

            // `trait` is the first of its component on the stack
            while (!stack.empty())
            {
                TypeId member = stack.back();
                stack.pop_back();
                componentOf[member] = nextComponent;
                if (member == trait)
                    break;
            }
            ++nextComponent;
        }
    }

    return componentOf;
}

// Luwu Traits (rfcs/classes/traits.md): the instantiation of `neededTemplate` that `needing` lists, or nullptr when that has
// to be built. `needing` is a trait or an instantiation of one.
static TypeId listedInstantiation(const ExternType& needing, TypeId neededTemplate)
{
    for (size_t i = 0; i < needing.implementedTraits.size(); ++i)
    {
        TypeId listed = follow(needing.implementedTraits[i]);
        if (traitTemplateOf(listed) != neededTemplate)
            continue;

        // A trait in a cycle of `needs` can list a generic trait without instantiating it
        const ExternType* listedType = get<ExternType>(listed);
        if (!listedType || !listedType->genericTemplate)
            return nullptr;

        // Substitution gives up on a type that is too large. The instantiation then lists the same type as its template,
        // written in the generics of the template.
        const ExternType* needingTemplate = needing.genericTemplate ? get<ExternType>(follow(*needing.genericTemplate)) : nullptr;
        bool sameAsTemplate =
            needingTemplate && i < needingTemplate->implementedTraits.size() && follow(needingTemplate->implementedTraits[i]) == listed;
        return sameAsTemplate && listedType->hasUnresolvedGenerics ? nullptr : listed;
    }

    return nullptr;
}

std::vector<TypeId> TraitResolver::variantsOf(const AstStatClass& enumDecl, const ExternType& enumType) const
{
    std::vector<TypeId> variants;
    for (const AstClassNestedDeclaration& nested : enumDecl.nestedDeclarations)
    {
        if (!nested.classDecl || nested.classDecl->variantOf != &enumDecl)
            continue;

        const std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(nested.classDecl->name);
        const ExternType* variant = record ? get<ExternType>(follow((*record)->ty)) : nullptr;
        if (!variant)
            return {};

        // A variant with parameters of its own has a type for each choice of them, so the enum has no list of its variants
        auto isEnumParam = [&](TypeId param)
        {
            return std::find(enumType.instantiatedTypeParams.begin(), enumType.instantiatedTypeParams.end(), param) !=
                   enumType.instantiatedTypeParams.end();
        };
        auto isEnumPackParam = [&](TypePackId param)
        {
            return std::find(enumType.instantiatedTypePackParams.begin(), enumType.instantiatedTypePackParams.end(), param) !=
                   enumType.instantiatedTypePackParams.end();
        };
        if (!std::all_of(variant->instantiatedTypeParams.begin(), variant->instantiatedTypeParams.end(), isEnumParam) ||
            !std::all_of(variant->instantiatedTypePackParams.begin(), variant->instantiatedTypePackParams.end(), isEnumPackParam))
            return {};

        variants.push_back(follow((*record)->ty));
    }

    return variants;
}

void TraitResolver::linkTraitNeeds(const ScopePtr& scope, const std::vector<AstStatClass*>& traitDecls)
{
    // A trait of the block that was prototyped, and the trait each of its `needs` entries names (nullptr for none)
    struct BlockTrait
    {
        AstStatClass* decl;
        ClassDeclRecord* record;
        ExternType* type;
        std::vector<TypeId> needed;
    };

    std::vector<BlockTrait> traits;
    for (AstStatClass* trait : traitDecls)
    {
        const std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(trait->name);
        ExternType* traitType = record ? getMutable<ExternType>(follow((*record)->ty)) : nullptr;
        if (traitType)
            traits.push_back({trait, record->get(), traitType, {}});
    }

    for (BlockTrait& trait : traits)
    {
        if (trait.type->traitInfo && trait.type->traitInfo->isSealed)
            trait.type->traitInfo->variants = variantsOf(*trait.decl, *trait.type);
    }

    for (BlockTrait& trait : traits)
    {
        for (const AstClassTraitRef& ref : trait.decl->needs)
        {
            TypeId needed = constraints->resolveTraitRef(scope, ref);
            trait.needed.push_back(needed);
            if (!needed)
                continue;

            trait.type->implementedTraits.push_back(needed);

            if (trait.type->traitInfo && ref.typeArguments.size > 0)
                constraints->recordNeededTypeArguments(trait.decl, ref, needed, trait.type);
        }
    }

    // A trait lists a trait it needs with type arguments as an instantiation in its own generics (`Base<T>` for
    // `needs Base<T>`), so its own instantiations are subtypes of the needed trait's (`Mut<string>` of `Base<string>`). An
    // instantiation copies its template's list when it is made, so a needed trait's list is instantiated before the list
    // of a trait needing it. Traits from elsewhere were linked when their own block was.
    DenseHashMap<const ExternType*, AstStatClass*> declOf{nullptr};
    for (const BlockTrait& trait : traits)
        declOf[trait.type] = trait.decl;

    DenseHashSet<const ExternType*> needsInstantiated{nullptr};
    std::function<void(ExternType*)> instantiateNeeds = [&](ExternType* traitType)
    {
        AstStatClass** trait = traitType ? declOf.find(traitType) : nullptr;
        if (!trait || needsInstantiated.contains(traitType))
            return;

        needsInstantiated.insert(traitType);

        for (TypeId& needed : traitType->implementedTraits)
        {
            instantiateNeeds(getMutable<ExternType>(follow(needed)));

            std::vector<TypeId> copiedReferences;
            std::optional<std::vector<TypeId>> args = neededTraitTypeArguments(arena, *traitType, needed, {}, copiedReferences);
            if (args)
            {
                Location location = (*trait)->name->location;
                needed = constraints->instantiateImpliedTrait(scope, location, needed, std::move(*args), std::move(copiedReferences)).instantiated;
            }
        }
    };

    for (const BlockTrait& trait : traits)
        instantiateNeeds(trait.type);

    // A trait-typed value has the members of the traits it needs, metamethods included, which every implementing class
    // implements too. Each needed trait is visited once, however the `needs` graph branches or loops.
    for (const BlockTrait& blockTrait : traits)
    {
        AstStatClass* trait = blockTrait.decl;
        ExternType* traitType = blockTrait.type;
        if (!traitType->traitInfo || traitType->implementedTraits.empty())
            continue;

        const AstClassMemberIndex& traitMembers = blockTrait.record->members;

        TableType* traitMetatable = traitType->metatable ? getMutable<TableType>(follow(*traitType->metatable)) : nullptr;
        Location location = trait->name->location;

        // the needed trait each `inherit(traits)` copy came from
        std::map<Name, const ExternType*> copiedFrom;
        // each needed trait's instantiation in this trait's generics (`Base<T>` for `needs Base<T>`), by template
        DenseHashMap<const ExternType*, const ExternType*> instantiationOf{nullptr};

        // A trait's value implements each trait it needs that gives it everything (traitDescribesTraitValues)
        if (ExternType* traitValueType = declaringValueOf(traitType))
        {
            for (TypeId listed : traitType->implementedTraits)
            {
                const ExternType* neededType = get<ExternType>(follow(listed));
                if (neededType && traitDescribesTraitValues(neededType))
                    traitValueType->implementedTraits.push_back(listed);
            }
        }

        // `expect trait to implement own`: each trait this one needs directly may ask it to define a member as its own
        for (TypeId listed : traitType->implementedTraits)
        {
            const ExternType* neededType = get<ExternType>(traitTemplateOf(listed));
            if (!neededType || !neededType->traitInfo)
                continue;

            const ExternType::TraitInfo& neededInfo = *neededType->traitInfo;
            for (const auto& [name, optional] : neededInfo.expectations)
            {
                bool ownExpectation = neededInfo.expectedOf(name) == ExternType::TraitInfo::ExpectedOf::OwnOfTrait;
                if (!ownExpectation || definesOwnMember(trait, name))
                    continue;

                constraints->reportError(
                    location,
                    GenericError{format(
                        "Define 'own %s' in trait '%s': every trait that needs '%s' has to",
                        name.c_str(),
                        trait->name->name.value,
                        neededType->name.c_str()
                    )}
                );
            }
        }

        auto visitNeeded = [&](TypeId listed, const ExternType* needing) -> const ExternType*
        {
            TypeId neededTy = traitTemplateOf(listed);
            const ExternType* neededType = get<ExternType>(neededTy);

            const ExternType* const* found = instantiationOf.find(needing);
            const ExternType* needingInstantiation = found ? *found : nullptr;

            // `trait Mut<T> needs Base<T>`: Mut's copy of Base's `first(self): T?` returns Mut's `T`.
            // `needing` already lists the instantiation. Building it again would copy every trait it needs in turn.
            std::optional<TraitInstantiation> instantiation;
            if (TypeId listedHere = listedInstantiation(needingInstantiation ? *needingInstantiation : *needing, neededTy))
            {
                instantiation = TraitInstantiation{listedHere, neededType->instantiatedTypeParams, get<ExternType>(listedHere)->instantiatedTypeParams};
            }
            else
            {
                std::vector<TypeId> copiedReferences;
                std::optional<std::vector<TypeId>> args = neededTraitTypeArguments(
                    arena, *needing, neededTy, needingInstantiation ? needingInstantiation->instantiatedTypeParams : std::vector<TypeId>{}, copiedReferences
                );
                if (args)
                    instantiation = constraints->instantiateImpliedTrait(scope, location, neededTy, std::move(*args), std::move(copiedReferences));
            }

            if (instantiation)
                instantiationOf[neededType] = get<ExternType>(instantiation->instantiated);

            auto asSeenHere = [&](const Property& prop)
            {
                return instantiation ? instantiateTraitProperty(scope, location, neededTy, *instantiation, prop) : prop;
            };

            // `expect class to implement`: only an implementing class may provide the member, not this trait
            if (neededType->traitInfo)
            {
                for (const auto& [name, provider] : neededType->traitInfo->expectTargets)
                {
                    if (provider != ExternType::TraitInfo::Provider::Class)
                        continue;

                    std::optional<Location> declared = traitMembers.providedLocation(name);
                    if (!declared)
                        continue;

                    constraints->reportError(
                        *declared,
                        GenericError{format(
                            "Trait '%s' can't provide '%s': only classes implementing '%s' can",
                            trait->name->name.value,
                            name.c_str(),
                            neededType->name.c_str()
                        )}
                    );
                }
            }

            for (const auto& [name, prop] : neededType->props())
            {
                bool alone = neededType->traitInfo ? belongsToTraitAlone(*neededType->traitInfo, name) : belongsToTraitAlone(name);
                bool copyable = !alone && !traitType->props().count(name);
                if (copyable)
                {
                    traitType->props()[name] = asSeenHere(prop);
                    traitType->traitInfo->fromNeeds.insert(name);
                }
            }

            // `inherit(traits)`: this trait's value gets a copy of each member the needed trait gives the traits needing
            // it, unless it has the name itself, and is a `trait<Needed>`
            ExternType* traitValueType = declaringValueOf(traitType);
            const ExternType::TraitInfo* neededInfo = neededType->traitInfo ? &*neededType->traitInfo : nullptr;
            if (traitValueType && neededInfo && neededInfo->implementorTrait)
            {
                for (const auto& [name, prop] : neededInfo->forTraitsProps)
                {
                    auto provider = copiedFrom.find(name);
                    if (provider != copiedFrom.end() && provider->second != neededType)
                        constraints->reportError(
                            location,
                            GenericError{format(
                                "Trait '%s' gets '%s' from both '%s' and '%s'; define it in '%s' to choose",
                                trait->name->name.value,
                                name.c_str(),
                                provider->second->name.c_str(),
                                neededType->name.c_str(),
                                trait->name->name.value
                            )}
                        );

                    // the trait's own member of the name wins, an object field included
                    if (traitValueType->props().count(name) || traitMembers.providedLocation(name))
                        continue;

                    // the copy is this trait's own: implementing classes don't get it
                    traitValueType->props()[name] = asSeenHere(prop);
                    traitType->traitInfo->traitOnly.insert(name);
                    copiedFrom[name] = neededType;
                }

                traitValueType->implementedTraits.push_back(*neededInfo->implementorTrait);
            }

            const TableType* neededMetatable = neededType->metatable ? get<TableType>(follow(*neededType->metatable)) : nullptr;
            if (traitMetatable && neededMetatable)
            {
                for (const auto& [name, prop] : neededMetatable->props)
                {
                    if (traitMetatable->props.count(name))
                        continue;

                    traitMetatable->props[name] = asSeenHere(prop);
                    traitType->traitInfo->fromNeeds.insert(name);
                }
            }

            return neededType;
        };

        forEachNeededTrait({traitType}, NeededTraitOrder::DepthFirst, visitNeeded);
    }

    // Traits that need each other are always implemented together, so they should be one trait (the runtime raises too). An
    // entry closes a cycle when the trait it names is in the trait's component of the `needs` graph.
    std::vector<TypeId> roots;
    for (const BlockTrait& trait : traits)
        roots.push_back(follow(trait.record->ty));
    DenseHashMap<TypeId, size_t> componentOf = needsComponents(roots);

    for (const BlockTrait& trait : traits)
    {
        TypeId traitTy = follow(trait.record->ty);

        for (size_t i = 0; i < trait.needed.size(); ++i)
        {
            TypeId needed = trait.needed[i];
            const AstClassTraitRef& ref = trait.decl->needs.data[i];
            if (!needed)
                continue;

            if (needed == traitTy)
            {
                constraints->reportError(ref.trait->location, GenericError{format("Trait '%s' needs itself", trait.decl->name->name.value)});
                continue;
            }

            const size_t* neededComponent = componentOf.find(needed);
            const size_t* traitComponent = componentOf.find(traitTy);
            bool closesCycle = neededComponent && traitComponent && *neededComponent == *traitComponent;
            if (!closesCycle)
                continue;

            // this trait, then the traits from `needed` back around to it
            std::vector<TypeId> cycle = needsPath(needed, traitTy);
            if (cycle.empty())
                continue;

            cycle.pop_back();
            cycle.insert(cycle.begin(), traitTy);

            constraints->reportError(ref.trait->location, GenericError{codependentTraitsMessage(cycle)});
        }
    }
}

void TraitResolver::bindTraitImplementorConstructor(ClassDeclRecord* traitRecord, TypeId initSignature)
{
    const ExternType* traitType = get<ExternType>(follow(traitRecord->ty));
    const FunctionType* init = get<FunctionType>(follow(initSignature));
    if (!traitType || !traitType->traitInfo || !traitType->traitInfo->implementorClass || !init)
        return;

    std::optional<TypeId> call = classValueCallType(builtinTypes, *traitType->traitInfo->implementorClass);
    if (!call || !is<BlockedType>(follow(*call)))
        return;

    // `__init(self, ...)` becomes `(class, ...) -> Trait`, like a class's own constructor
    TypeId ctor = constructorFromSignature(*arena, builtinTypes, *init, /* replacesObject */ true, arena->addTypePack({traitRecord->ty}), {}, {});
    emplaceType<BoundType>(asMutable(follow(*call)), ctor);
}

TypeId TraitResolver::qualifiedMemberTrait(
    const ScopePtr& scope,
    AstStatClass* cls,
    ClassDeclRecord* record,
    AstExpr* qualifiedTrait,
    const char* name,
    const char* what
)
{
    TypeId trait = constraints->resolveTraitRef(scope, qualifierTraitRef(qualifiedTrait));
    const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
    const ExternType* classType = get<ExternType>(follow(record->ty));

    bool implemented = false;
    if (classType && traitType)
    {
        for (TypeId implementedTrait : classType->implementedTraits)
            implemented |= follow(implementedTrait) == trait;
    }

    if (!traitType)
    {
        const char* verb = cls->isTrait ? "needs" : "implements";
        constraints->reportError(qualifiedTrait->location, GenericError{format("'%s' is qualified with something that isn't a trait; qualify it with a trait '%s' %s", name, cls->declaredName(), verb)});
        return nullptr;
    }

    if (!implemented)
    {
        const char* traitName = traitType->name.c_str();
        constraints->reportError(
            qualifiedTrait->location,
            GenericError{format("'%s' %s of '%s', so it has to %s '%s'", cls->declaredName(), what, traitName, cls->isTrait ? "need" : "implement", traitName)}
        );
        return nullptr;
    }

    return trait;
}

void TraitResolver::checkScopedExpectations(const ScopePtr& scope, AstStatClass* cls, const std::vector<TypeId>& listed)
{
    // The scoped members `cls` declares. A trait declares `scoped function name` and `scoped name`. A class, or a trait
    // needing `Trait`, declares `function Trait.name` and `Trait.name = value` for `Trait`. They are collected when the first
    // scoped expectation is checked.
    std::optional<std::set<std::pair<TypeId, Name>>> qualified;
    std::set<Name> scoped;
    // the class's unqualified members, which never fill a trait's scoped member
    std::set<Name> unqualified;
    auto declares = [&](TypeId trait, const Name& name)
    {
        if (!qualified)
        {
            qualified.emplace();
            for (const AstClassMember& member : cls->members)
            {
                const AstClassMethod* method = member.get_if<AstClassMethod>();
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                const char* memberName = method ? method->functionName.value : prop->name.value;
                bool isScoped = method ? method->scopedLocation.has_value() : prop->scopedLocation.has_value();
                AstExpr* qualifiedTrait = method ? method->qualifiedTrait : prop->qualifiedTrait;

                // a class's `scoped` member is a syntax error that names the qualified spelling, so it isn't reported again
                if (isScoped)
                    scoped.insert(memberName);
                if (!isScoped && !qualifiedTrait)
                    unqualified.insert(memberName);
                if (TypeId qualifier = qualifiedTrait ? constraints->resolveTraitRef(scope, qualifierTraitRef(qualifiedTrait)) : nullptr)
                    qualified->emplace(qualifier, memberName);
            }
        }

        return scoped.count(name) > 0 || qualified->count({trait, name}) > 0;
    };

    const AstArray<AstClassTraitRef>& refs = cls->isTrait ? cls->needs : cls->implements;
    for (size_t i = 0; i < refs.size && i < listed.size(); ++i)
    {
        const AstClassTraitRef& ref = refs.data[i];
        TypeId trait = listed[i];
        const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
        if (!traitType || !traitType->traitInfo)
            continue;

        for (const auto& [name, optional] : traitType->traitInfo->scopedExpectations)
        {
            if (optional || declares(trait, name))
                continue;

            const char* traitName = traitType->name.c_str();
            const char* className = cls->declaredName();
            bool isField = traitType->traitInfo->scopedFields.count(name) > 0;
            if (cls->isTrait)
                constraints->reportError(
                    ref.location,
                    GenericError{format(
                        "'%s' needs '%s', so it has to declare 'scoped %s%s'", className, traitName, isField ? "" : "function ", name.c_str()
                    )}
                );
            else
            {
                const char* kind = isField ? "field" : "function";
                std::string written = isField ? format("'%s.%s = value'", traitName, name.c_str()) : format("'function %s.%s(...)'", traitName, name.c_str());
                std::string missing = format("Missing %s '%s.%s' required for '%s' to implement '%s'", kind, traitName, name.c_str(), className, traitName);
                std::string fix = unqualified.count(name) > 0
                                      ? format("The '%s' in '%s' is a separate %s: write %s instead", name.c_str(), className, kind, written.c_str())
                                      : format(isField ? "Give it a value with %s in the class body" : "Implement it with %s in the class body", written.c_str());
                constraints->reportError(ref.location, GenericError{missing + ". " + fix});
            }
        }
    }
}

// The checks mirror luaR_implementtraits's, which raise at runtime; each error underlines the `implements` entry of the
// trait it is about (for a trait implied through `needs`, the entry that implied it).
std::map<Name, TypeId> TraitResolver::implementTraits(
    const ScopePtr& scope,
    AstStatClass* cls,
    ClassDeclRecord* record,
    const std::vector<std::optional<TypeFun>>& implemented
)
{
    std::map<Name, TypeId> expectedFieldTypes;

    ExternType* classType = getMutable<ExternType>(follow(record->ty));
    if (!classType)
        return expectedFieldTypes;

    // Luwu Tags (rfcs/tags.md): a tag class's values are tags, whose type has the `tag` root as its parent
    const bool valuesAreTags = classType->parent && follow(*classType->parent) == builtinTypes->tagType;

    const std::string className = cls->declaredName();

    // The listed traits, then the traits without parameters they need, each once (the runtime's rule)
    std::vector<std::pair<TypeId, Location>> traits;
    DenseHashSet<TypeId> seen{nullptr};

    // A generic trait listed with type arguments (`implements Listable<string>`): the class implements that
    // instantiation, and what it gets from the trait has the arguments substituted for the trait's generics
    std::map<TypeId, TraitInstantiation> instantiations;

    for (size_t i = 0; i < cls->implements.size && i < implemented.size(); ++i)
    {
        const AstClassTraitRef& ref = cls->implements.data[i];
        TypeId trait = traitObjectType(implemented[i]);
        if (!trait || seen.contains(trait))
            continue;

        seen.insert(trait);
        traits.emplace_back(trait, ref.trait->location);

        if (std::optional<TraitInstantiation> instantiation = constraints->instantiateTraitRef(scope, ref, implemented[i]))
            instantiations.emplace(trait, std::move(*instantiation));
    }

    // `ty`, a type from `trait`'s declaration, as the class sees it
    auto instantiateMember = [&](TypeId trait, TypeId ty, Location location) -> TypeId
    {
        auto it = instantiations.find(trait);
        if (it == instantiations.end())
            return ty;

        return constraints->instantiateTraitMember(scope, location, trait, it->second, ty);
    };

    auto instantiateProperty = [&](TypeId trait, const Property& prop, Location location)
    {
        auto it = instantiations.find(trait);
        if (it == instantiations.end())
            return prop;

        return instantiateTraitProperty(scope, location, trait, it->second, prop);
    };

    // A member of `trait` as this class has it. One naming `Self` has the class for it (`self`), and the trait's arguments
    // for the trait's generics: a function generic over `Self` isn't generic in the class, and a field gets its template.
    auto instantiateWithSelf = [&](TypeId trait, const SelfSubstitution& self, const Property& prop, Location location)
    {
        if (self.params.empty())
            return instantiateProperty(trait, prop, location);

        TraitInstantiation instantiation;
        if (auto it = instantiations.find(trait); it != instantiations.end())
            instantiation = it->second;
        else
            instantiation.instantiated = trait;

        instantiation.params.insert(instantiation.params.end(), self.params.begin(), self.params.end());
        instantiation.args.insert(instantiation.args.end(), self.args.begin(), self.args.end());

        Property templated = prop;
        if (self.fieldTemplate)
        {
            templated.readTy = self.fieldTemplate;
            if (prop.writeTy)
                templated.writeTy = self.fieldTemplate;
        }

        return instantiateTraitProperty(scope, location, trait, instantiation, templated);
    };

    // A function of `trait` as this class has it
    auto instantiateMemberOf = [&](TypeId trait, const ExternType* traitType, const Name& name, const Property& prop, Location location)
    {
        SelfSubstitution self = selfFunctionSubstitution(*traitType->traitInfo, name, /* scoped */ false, record->ty);
        return instantiateWithSelf(trait, self, prop, location);
    };

    // the index in `traits` of each trait in it
    DenseHashMap<const ExternType*, size_t> entryOf{nullptr};
    std::vector<const ExternType*> listedTraits;
    for (size_t i = 0; i < traits.size(); ++i)
    {
        listedTraits.push_back(get<ExternType>(traits[i].first));
        entryOf[listedTraits.back()] = i;
    }

    auto addImplied = [&](TypeId listed, const ExternType* needing) -> const ExternType*
    {
        TypeId needed = traitTemplateOf(listed);
        const ExternType* neededType = get<ExternType>(needed);
        bool implied = neededType->traitInfo && !neededType->traitInfo->hasParameters;
        if (!implied)
            return nullptr;

        // the trait is reported on the entry that implied it
        auto [needingTrait, location] = traits[entryOf[needing]];
        entryOf[neededType] = traits.size();
        traits.emplace_back(needed, location);

        // `implements Mut<string>`, where `Mut<T>` needs `Base<T>`, implements `Base<string>`. A mismatch with a
        // listed `Base<...>` is reported by TypeChecker2, once the arguments are solved.
        auto needingInstantiation = instantiations.find(needingTrait);
        std::vector<TypeId> needingArguments =
            needingInstantiation != instantiations.end() ? needingInstantiation->second.args : std::vector<TypeId>{};
        std::vector<TypeId> copiedReferences;
        std::optional<std::vector<TypeId>> arguments = neededTraitTypeArguments(arena, *needing, needed, needingArguments, copiedReferences);
        if (arguments)
            instantiations.emplace(needed, constraints->instantiateImpliedTrait(scope, location, needed, std::move(*arguments), std::move(copiedReferences)));

        return neededType;
    };

    forEachNeededTrait(listedTraits, NeededTraitOrder::BreadthFirst, addImplied);


    auto fieldNamesOf = [](const ExternType* objectType) -> std::set<Name>*
    {
        ClassFieldUserData* data = dynamic_cast<ClassFieldUserData*>(objectType->userData.get());
        return data ? &data->fieldNames : nullptr;
    };

    ExternType* classValueType = declaringValueOf(classType);
    TableType* classMetatable = classType->metatable ? getMutable<TableType>(follow(*classType->metatable)) : nullptr;
    std::set<Name>* classFields = fieldNamesOf(classType);

    // What the class declares itself, before any trait adds to it, and which trait added each name since
    std::set<Name> own;
    for (const auto& [name, _] : classType->props())
        own.insert(name);
    if (classMetatable)
    {
        for (const auto& [name, _] : classMetatable->props)
            own.insert(name);
    }

    // The class's own member `name`, as it declares it
    auto ownProperty = [&](const Name& name) -> const Property*
    {
        if (auto it = classType->props().find(name); it != classType->props().end())
            return &it->second;
        if (classMetatable)
        {
            if (auto it = classMetatable->props.find(name); it != classMetatable->props.end())
                return &it->second;
        }
        return nullptr;
    };

    // the class's own statics, before any trait adds to its value
    std::set<Name> ownStatics;
    if (classValueType)
    {
        for (const auto& [name, _] : classValueType->props())
            ownStatics.insert(name);
    }

    // A class may define a function a trait also defines, replacing the trait's, but not change whether it is public:
    // that is part of what the trait promises about every class implementing it. A method is both on the class's value
    // and in its metatable, so it is met twice.
    std::set<Name> accessReported;

    const AstClassMemberIndex& members = record->members;

    // An error about the class's own member `name` goes on the trait it breaks and on the member itself
    auto reportOnMember = [&](const Name& name, Location traitLocation, const std::string& message)
    {
        constraints->reportError(traitLocation, GenericError{message});

        if (std::optional<Location> memberLocation = members.location(name))
            constraints->reportError(*memberLocation, GenericError{message});
    };

    // "'x' must be public for 'C' to implement 'T'"
    auto reportRequirement = [&](const Name& name, const char* requirement, const ExternType* traitType, Location location)
    {
        reportOnMember(
            name, location, format("'%s' must be %s for '%s' to implement '%s'", name.c_str(), requirement, className.c_str(), traitType->name.c_str())
        );
    };

    auto checkOverrideAccess = [&](
        const Name& name,
        const Property& traitProp,
        const Property* ownProp,
        const ExternType* traitType,
        Location location
    )
    {
        bool changesAccess = ownProp && ownProp->isPrivate != traitProp.isPrivate;
        if (!changesAccess || !accessReported.insert(name).second)
            return;

        reportRequirement(name, traitProp.isPrivate ? "private" : "public", traitType, location);
    };

    // Whether the class gives its own field `name` a value: a default, or the primary constructor parameter it restates
    auto ownFieldHasValue = [&](const Name& name)
    {
        const AstClassMemberIndex::Entry* entry = members.find(name);
        return entry && (entry->fieldHasDefault || entry->parameter);
    };

    // A class field that overrides a trait's keeps what the trait promises about it: whether it is public, whether it
    // is const, and its type, which TypeChecker2 compares (checkTraitFieldExpectations) and an unannotated initializer
    // is inferred against. The class also has to give it a value: otherwise it would keep a value the trait computes,
    // but lose a constant one (luaR_implementtraits refuses it too).
    auto checkFieldOverride = [&](const Name& name, const Property& traitProp, TypeId trait, const ExternType* traitType, Location location)
    {
        const Property* ownProp = ownProperty(name);
        checkOverrideAccess(name, traitProp, ownProp, traitType, location);

        bool changesConst = ownProp && ownProp->isConst != traitProp.isConst;
        if (changesConst && accessReported.insert(name).second)
            reportRequirement(name, traitProp.isConst ? "const" : "non-const", traitType, location);

        if (!ownFieldHasValue(name))
            reportOnMember(
                name,
                location,
                format(
                    "Class '%s' overrides '%s' of trait '%s', so it has to give '%s' a value",
                    className.c_str(),
                    name.c_str(),
                    traitType->name.c_str(),
                    name.c_str()
                )
            );

        if (traitProp.readTy)
            expectedFieldTypes.try_emplace(name, instantiateMember(trait, *traitProp.readTy, location));
    };

    // An expected `__init` asks for a constructor; the POD table constructor's `__init` doesn't count
    bool hasConstructor = members.hasConstructor;

    // Every trait that provides each name the class doesn't define itself
    std::map<Name, std::vector<const ExternType*>> providers;
    for (const auto& traitEntry : traits)
    {
        const ExternType* traitType = get<ExternType>(traitEntry.first);
        const ExternType::TraitInfo& info = *traitType->traitInfo;

        // A static (on the trait's value) is overridden by the class's own static, an instance member by its own member
        auto addProvider = [&](const Name& name, bool isStatic)
        {
            bool provided = !belongsToTraitAlone(info, name) && !info.expectations.count(name) && !info.fromNeeds.count(name);
            bool classDefines = isStatic ? ownStatics.count(name) > 0 : own.count(name) > 0;
            if (!provided || classDefines)
                return;

            std::vector<const ExternType*>& list = providers[name];
            if (std::find(list.begin(), list.end(), traitType) == list.end())
                list.push_back(traitType);
        };

        for (const auto& [name, _] : traitType->props())
            addProvider(name, /* isStatic */ false);

        const TableType* traitMetatable = traitType->metatable ? get<TableType>(follow(*traitType->metatable)) : nullptr;
        if (traitMetatable)
        {
            for (const auto& [name, _] : traitMetatable->props)
                addProvider(name, /* isStatic */ false);
        }

        if (const ExternType* traitValueType = declaringValueOf(traitType))
        {
            for (const auto& [name, _] : traitValueType->props())
            {
                if (!info.notOnClassValues.count(name))
                    addProvider(name, /* isStatic */ true);
            }
        }
        for (const auto& [name, _] : info.classesOnlyProps)
            addProvider(name, /* isStatic */ true);
    }

    // The trait whose member the class gets for each name: a trait's function overrides the function of a trait it
    // needs, so the provider that needs every other one wins (luaR_overridingtrait's rule). Absent when none does.
    std::map<Name, const ExternType*> winners;
    for (const auto& [name, list] : providers)
    {
        for (const ExternType* candidate : list)
        {
            bool needsAll = std::all_of(
                list.begin(),
                list.end(),
                [&](const ExternType* other)
                {
                    return other == candidate || isSubclass(candidate, other);
                }
            );

            if (needsAll)
            {
                winners[name] = candidate;
                break;
            }
        }
    }

    // For a name no provider wins, the first two providers neither of which needs the other, as the runtime reports them.
    // A name can be both a property and a metamethod of one trait, so each clash is reported once.
    std::map<Name, std::pair<const ExternType*, const ExternType*>> clashes;
    std::set<Name> clashReported;
    for (const auto& [name, list] : providers)
    {
        if (winners.count(name))
            continue;

        for (size_t i = 0; i < list.size() && !clashes.count(name); ++i)
        {
            for (size_t j = i + 1; j < list.size() && !clashes.count(name); ++j)
            {
                bool related = isSubclass(list[i], list[j]) || isSubclass(list[j], list[i]);
                if (!related)
                    clashes[name] = {list[i], list[j]};
            }
        }
    }

    // Luwu ok operators: whether the class or one of its traits declares a static `__ok` and none for objects
    bool getsStaticOk = ownStatics.count("__ok") && !own.count("__ok");
    for (const auto& [trait, _] : traits)
    {
        const ExternType* traitType = get<ExternType>(trait);
        const ExternType* traitValueType = traitType ? declaringValueOf(traitType) : nullptr;
        getsStaticOk |= traitValueType && traitValueType->props().count("__ok") && !traitType->props().count("__ok");
    }

    for (const auto& traitEntry : traits)
    {
        TypeId trait = traitEntry.first;
        // a named local rather than a structured binding: the lambdas below capture it (C++17)
        Location location = traitEntry.second;

        auto instantiation = instantiations.find(trait);
        TypeId implemented = instantiation != instantiations.end() ? instantiation->second.instantiated : trait;
        classType->implementedTraits.push_back(implemented);

        const ExternType* traitType = get<ExternType>(trait);
        const ExternType::TraitInfo& info = *traitType->traitInfo;
        std::set<Name>* traitFields = fieldNamesOf(traitType);

        // the class's value is a `class<Trait>`, and implements the trait itself when nothing in it needs an object
        if (classValueType && info.implementorClass)
            classValueType->implementedTraits.push_back(*info.implementorClass);
        if (classValueType && traitDescribesClassValues(traitType))
            classValueType->implementedTraits.push_back(implemented);

        auto isTraitField = [&](const Name& name)
        {
            return traitFields && traitFields->count(name) > 0;
        };

        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a field the trait
        // expects at a position has it in the class
        const ClassFieldUserData* traitPositions = getClassFieldUserData(trait);
        const ClassFieldUserData* classPositions = dynamic_cast<const ClassFieldUserData*>(classType->userData.get());
        for (size_t i = 0; traitPositions && traitPositions->positionalFields && i < traitPositions->positionalFields->size(); ++i)
        {
            const Name& name = (*traitPositions->positionalFields)[i];
            bool checked = !name.empty() && info.expectations.count(name) && own.count(name);
            if (!checked)
                continue;

            bool atPosition = classPositions && classPositions->positionalFields && i < classPositions->positionalFields->size() &&
                              (*classPositions->positionalFields)[i] == name;
            if (!atPosition)
                reportOnMember(
                    name, location, format("field '%s' must be at position %d to implement %s", name.c_str(), int(i + 1), traitType->name.c_str())
                );
        }

        // The positions of the fields the trait gives the class go where their placement puts them: its objects, its class
        // value or both
        auto givePositions = [&](const std::vector<Name>& traitList, ClassFieldUserData* target)
        {
            for (size_t i = 0; target && i < traitList.size(); ++i)
            {
                const Name& name = traitList[i];
                bool given = !name.empty() && !info.expectations.count(name) && !own.count(name) && !belongsToTraitAlone(info, name);
                if (!given)
                    continue;

                std::vector<Name>& list = target->positionalFields ? *target->positionalFields : target->positionalFields.emplace();
                if (list.size() <= i)
                    list.resize(i + 1);

                if (list[i].empty() || list[i] == name)
                    list[i] = name;
                else
                    constraints->reportError(
                        location,
                        GenericError{format(
                            "field '%s' can't have position %d in class '%s': field '%s' already has it",
                            name.c_str(),
                            int(i + 1),
                            className.c_str(),
                            list[i].c_str()
                        )}
                    );
            }
        };

        if (traitPositions && traitPositions->positionalFields)
            givePositions(*traitPositions->positionalFields, dynamic_cast<ClassFieldUserData*>(classType->userData.get()));
        if (traitPositions && classValueType)
            givePositions(traitPositions->classValuePositionalFields, dynamic_cast<ClassFieldUserData*>(classValueType->userData.get()));

        // Whether the trait's member `name` is added to the class, reporting a clash when it can't be
        auto provide = [&](const Name& name, const Property& traitProp)
        {
            // a trait's constructor and hooks belong to the trait alone, and a needed trait's members to that trait
            if (belongsToTraitAlone(info, name) || info.expectations.count(name) || info.fromNeeds.count(name))
                return false;

            // The class's own member overrides the trait's, a field as well as a function, unless the trait's is final
            if (own.count(name))
            {
                bool classDeclaresField = classFields && classFields->count(name);
                bool overridesField = isTraitField(name) && classDeclaresField;

                if (info.finals.count(name))
                    reportOnMember(name, location, format("'%s' is final in trait '%s' and can't be overridden", name.c_str(), traitType->name.c_str()));
                else if (isTraitField(name) != classDeclaresField)
                    reportOnMember(name, location, format("'%s' is already provided by trait '%s'", name.c_str(), traitType->name.c_str()));
                else if (overridesField)
                    checkFieldOverride(name, traitProp, trait, traitType, location);
                else
                    checkOverrideAccess(name, traitProp, ownProperty(name), traitType, location);

                return false;
            }

            if (auto winner = winners.find(name); winner != winners.end())
                return winner->second == traitType;

            // No provider needs every other one: reported once, on the entry of the second of the clashing pair
            auto clash = clashes.find(name);
            bool reportsHere = clash != clashes.end() && clash->second.second == traitType;
            if (!reportsHere || !clashReported.insert(name).second)
                return false;

            const ExternType* first = clash->second.first;

            // defining a final member in the class wouldn't settle the clash
            for (const ExternType* provider : {first, traitType})
            {
                if (provider->traitInfo->finals.count(name))
                {
                    constraints->reportError(
                        location, GenericError{format("'%s' is final in trait '%s' and can't be overridden", name.c_str(), provider->name.c_str())}
                    );
                    return false;
                }
            }

            std::string message = format(
                "Traits '%s' and '%s' both provide '%s' and neither needs the other; define '%s' in class '%s' to choose",
                first->name.c_str(),
                traitType->name.c_str(),
                name.c_str(),
                name.c_str(),
                className.c_str()
            );

            constraints->reportError(location, GenericError{std::move(message)});
            return false;
        };

        // Luwu ok operators: a trait with a final `__ok` for objects refuses a static one too (luaR_implementtraits)
        bool finalOk = info.finals.count("__ok") && !info.fromNeeds.count("__ok") && traitType->props().count("__ok");
        if (finalOk && getsStaticOk)
            reportOnMember("__ok", location, format("'__ok' is final in trait '%s' and can't be overridden", traitType->name.c_str()));

        // Luwu Tags (rfcs/tags.md): a tag class's values are tags: they read the trait's members for `tags` in place of the ones
        // for `objects`
        const std::set<Name>& notOnValues = valuesAreTags ? info.notOnTags : info.notOnObjects;

        for (const auto& [name, prop] : traitType->props())
        {
            if (notOnValues.count(name) || !provide(name, prop))
                continue;

            SelfSubstitution self = selfFieldSubstitution(info, name, record->ty);
            if (self.params.empty())
                self = selfFunctionSubstitution(info, name, /* scoped */ false, record->ty);
            classType->props()[name] = instantiateWithSelf(trait, self, prop, location);

            if (classFields && isTraitField(name))
                classFields->insert(name);
        }

        const ExternType* traitValueType = declaringValueOf(traitType);
        if (traitValueType && classValueType)
        {
            // the class value gets the trait value's members implementing classes' values read, and the ones only they read
            std::vector<std::pair<Name, Property>> classValueMembers;
            for (const auto& [name, prop] : traitValueType->props())
            {
                if (!info.notOnClassValues.count(name))
                    classValueMembers.emplace_back(name, prop);
            }
            for (const auto& [name, prop] : info.classesOnlyProps)
                classValueMembers.emplace_back(name, prop);

            for (const auto& [name, prop] : classValueMembers)
            {
                bool provided = !belongsToTraitAlone(info, name) && info.expectations.count(name) == 0;
                if (provided && ownStatics.count(name))
                {
                    // provide() met the members objects read, and reported a final one there
                    bool staticOnly = traitType->props().count(name) == 0;
                    auto own = classValueType->props().find(name);
                    if (staticOnly && info.finals.count(name))
                        reportOnMember(
                            name, location, format("'%s' is final in trait '%s' and can't be overridden", name.c_str(), traitType->name.c_str())
                        );
                    else
                        checkOverrideAccess(name, prop, own != classValueType->props().end() ? &own->second : nullptr, traitType, location);
                    continue;
                }

                // the winning provider's static (a method is on the value too; its winner is the same)
                auto winner = winners.find(name);
                bool isWinner = winner == winners.end() || winner->second == traitType;
                if (provided && isWinner && !classValueType->props().count(name))
                    classValueType->props()[name] = instantiateMemberOf(trait, traitType, name, prop, location);
            }
        }

        const TableType* traitMetatable = traitType->metatable ? get<TableType>(follow(*traitType->metatable)) : nullptr;
        if (traitMetatable && classMetatable)
        {
            for (const auto& [name, prop] : traitMetatable->props)
            {
                if (!notOnValues.count(name) && provide(name, prop))
                    classMetatable->props[name] = instantiateMemberOf(trait, traitType, name, prop, location);
            }
        }

        // the metamethods the trait gives class values, unless the class has its own
        TableType* classValueMetatable =
            classValueType && classValueType->metatable ? getMutable<TableType>(follow(*classValueType->metatable)) : nullptr;
        for (const auto& [name, prop] : info.classValueMetamethods)
        {
            if (classValueMetatable && !classValueMetatable->props.count(name))
                classValueMetatable->props[name] = instantiateMemberOf(trait, traitType, name, prop, location);
        }
    }

    // Every expectation has to be met by the finished class, by the class itself or by another trait
    for (const auto& [trait, location] : traits)
    {
        const ExternType* traitType = get<ExternType>(trait);

        for (const auto& [name, optional] : traitType->traitInfo->expectations)
        {
            using ExpectedOf = ExternType::TraitInfo::ExpectedOf;
            ExpectedOf expectedOf = traitType->traitInfo->expectedOf(name);

            // TypeChecker2 checks an `own` expectation, a member of the class's or a trait's value (checkTraitFieldExpectations)
            bool onObjects = expectedOf == ExpectedOf::ClassOrTrait || expectedOf == ExpectedOf::Class || expectedOf == ExpectedOf::Trait;
            if (!onObjects)
                continue;

            // `expect trait to implement`: only a trait that needs this one may provide the member
            if (expectedOf == ExpectedOf::Trait && (own.count(name) || ownStatics.count(name)))
            {
                reportOnMember(
                    name,
                    location,
                    format(
                        "Class '%s' can't provide '%s': only traits that need '%s' can",
                        className.c_str(),
                        name.c_str(),
                        traitType->name.c_str()
                    )
                );
                continue;
            }

            // An expected `__init` asks for a constructor, of any access (the trait may call a private one). Its
            // parameters are compared with the constructor's by TypeChecker2.
            if (name == "__init")
            {
                if (!hasConstructor)
                    constraints->reportError(
                        location,
                        GenericError{format("Missing constructor required for '%s' to implement '%s'", className.c_str(), traitType->name.c_str())}
                    );
                continue;
            }

            auto expectedProp = traitType->props().find(name);
            auto found = classType->props().find(name);
            bool inMetatable = classMetatable && classMetatable->props.count(name);

            if (found == classType->props().end() && !inMetatable)
            {
                // an optional function the class leaves out reads as nil, with the trait's `F?` type
                if (optional && expectedProp != traitType->props().end() && expectedProp->second.readTy)
                {
                    classType->props()[name] = instantiateProperty(trait, expectedProp->second, location);
                    continue;
                }

                // TypeChecker2 reports it, once the member's type is known (checkTraitFieldExpectations)
                continue;
            }

            if (found == classType->props().end() || expectedProp == traitType->props().end())
                continue;

            if (found->second.isPrivate != expectedProp->second.isPrivate)
                reportRequirement(name, expectedProp->second.isPrivate ? "private" : "public", traitType, location);
            else if (found->second.isConst != expectedProp->second.isConst)
                reportRequirement(name, expectedProp->second.isConst ? "const" : "non-const", traitType, location);
            // A field's type is compared with the trait's by TypeChecker2, once both are known. An unannotated field's
            // default is inferred against it, so `const kind = "Bolt"` fits `expect const kind: "Las" | "Bolt"`.
            std::set<Name>* traitFields = fieldNamesOf(traitType);
            if (traitFields && traitFields->count(name) && expectedProp->second.readTy)
                expectedFieldTypes.try_emplace(name, instantiateMember(trait, *expectedProp->second.readTy, location));
        }
    }

    return expectedFieldTypes;
}

} // namespace Luau
