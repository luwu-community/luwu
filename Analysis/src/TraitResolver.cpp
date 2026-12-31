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

// allow(generic-error): the class or the trait has to change its design, so there is no quick fix that needs the names
GenericError finalMemberError(const std::string& name, const ExternType* trait)
{
    return GenericError{format(kFinalMemberErrorFormat, name.c_str(), trait->name.c_str())};
}

AstClassTraitRef qualifierTraitRef(AstExpr* qualifier)
{
    AstClassTraitRef ref;
    ref.trait = qualifier;
    ref.location = qualifier->location;
    return ref;
}

// Luwu Traits (rfcs/classes/traits.md): where a trait provides a member `name` that one of `readers` reads: a member with a
// value, or a parameter's field
static std::optional<Location> providedMemberLocation(const AstStatClass* trait, const std::string& name, Placement readers)
{
    for (const AstClassMember& member : trait->members)
    {
        const AstClassMemberModifiers& modifiers = member.modifiers();
        bool provides = !modifiers.expectLocation && !modifiers.scopedLocation && !modifiers.qualifiedTrait;
        if (provides && name == member.name().value && modifiers.placement.isPlacedOn(readers))
            return member.nameLocation();
    }

    if (trait->primaryConstructor && readers.isPlacedOn(PlacementWord::Objects | PlacementWord::Tags))
    {
        for (AstLocal* param : trait->primaryConstructor->args)
        {
            if (name == param->name.value)
                return param->location;
        }
    }

    return std::nullopt;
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
        // Luwu Tags (rfcs/tags.md): the values of a variant's `with` body are that variant's
        bool isVariant = nested.classDecl && nested.classDecl->variantOf == &enumDecl && !nested.classDecl->tagStatement.isBody;
        if (!isVariant)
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
        if (trait.type->traitInfo && trait.type->traitInfo->isEnum)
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

            for (const ExternType::Member& member : neededType->traitInfo->members)
            {
                bool expected = member.hasModifiers(ExternType::Member::Expected) && !member.hasModifiers(ExternType::Member::Scoped);
                bool ownExpectation = expected && member.expectedOf() == ExternType::Member::ExpectedOf::OwnOfTrait;
                if (!ownExpectation || providedMemberLocation(trait, member.name, PlacementWord::Own))
                    continue;

                constraints->reportError(
                    location,
                    GenericError{format(
                        "Define 'own %s' in trait '%s': every trait that needs '%s' has to",
                        member.name.c_str(),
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
                for (const ExternType::Member& member : neededType->traitInfo->members)
                {
                    bool classOnly = member.expectTarget == AstClassExpectTarget::Class && !member.hasModifiers(ExternType::Member::Scoped);
                    if (!classOnly)
                        continue;

                    std::optional<Location> declared = providedMemberLocation(trait, member.name, member.placement);
                    if (!declared)
                        continue;

                    constraints->reportError(
                        *declared,
                        GenericError{format(
                            "Trait '%s' can't provide '%s': only classes implementing '%s' can",
                            trait->name->name.value,
                            member.name.c_str(),
                            neededType->name.c_str()
                        )}
                    );
                }
            }

            for (const auto& [name, prop] : neededType->props())
            {
                bool copyable = !belongsToTraitAlone(name) && !traitType->props().count(name);
                if (copyable)
                    traitType->props()[name] = asSeenHere(prop);
            }

            // `inherit(traits)`: this trait's value gets a copy of each member the needed trait gives the traits needing
            // it, unless it has the name itself, and is a `trait<Needed>`
            ExternType* traitValueType = declaringValueOf(traitType);
            const ExternType::TraitInfo* neededInfo = neededType->traitInfo ? &*neededType->traitInfo : nullptr;
            if (traitValueType && neededInfo && neededInfo->implementorTrait)
            {
                for (const ExternType::Member& member : neededInfo->members)
                {
                    if (!member.isCopiedToTraits())
                        continue;

                    const Name& name = member.name;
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
                    traitValueType->props()[name] = asSeenHere(member.asReadOnTraits());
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
                const char* memberName = member.name().value;
                bool isScoped = member.modifiers().scopedLocation.has_value();
                AstExpr* qualifiedTrait = member.modifiers().qualifiedTrait;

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

        for (const ExternType::Member& member : traitType->traitInfo->members)
        {
            const Name& name = member.name;
            bool required = member.hasModifiers(ExternType::Member::Scoped | ExternType::Member::Expected) &&
                            !member.hasModifiers(ExternType::Member::Optional);
            if (!required || declares(trait, name))
                continue;

            const char* traitName = traitType->name.c_str();
            const char* className = cls->declaredName();
            bool isField = member.isField();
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

// Whether the class's value, or the constructor of a tag that holds a value, reads the trait's member by its name
static bool isReadOnValueOf(const AstStatClass& cls, const ExternType::Member& member)
{
    return cls.tagKind == AstTagKind::OneValue ? member.isReadOnTagConstructors() : member.isReadOnClassValues();
}

// Luwu Tags (rfcs/tags.md): `Stop` of `tag Stop` stands for the tag and for its class value. It has what the traits give class
// values (`classValueType`) under every name they don't give tags. `own` are the names that don't come from a trait.
static void addClassValueMembers(ExternType& tagType, const ExternType& classValueType, const std::set<Name>& own)
{
    for (const auto& [name, prop] : classValueType.props())
    {
        if (!own.count(name))
            tagType.props().try_emplace(name, prop);
    }

    TableType* metatable = tagType.metatable ? getMutable<TableType>(follow(*tagType.metatable)) : nullptr;
    const TableType* valueMetatable = classValueType.metatable ? get<TableType>(follow(*classValueType.metatable)) : nullptr;
    if (metatable && valueMetatable)
    {
        for (const auto& [name, prop] : valueMetatable->props)
        {
            if (name != "__call")
                metatable->props.try_emplace(name, prop);
        }
    }

    const std::vector<TypeId>& traits = classValueType.implementedTraits;
    tagType.implementedTraits.insert(tagType.implementedTraits.end(), traits.begin(), traits.end());
}

// The checks mirror luaR_implementtraits's, which raise at runtime; each error underlines the `implements` entry of the
// trait it is about (for a trait implied through `needs`, the entry that implied it).
TraitFieldTypes TraitResolver::implementTraits(
    const ScopePtr& scope,
    AstStatClass* cls,
    ClassDeclRecord* record,
    const std::vector<std::optional<TypeFun>>& implemented
)
{
    TraitFieldTypes expectedFieldTypes;

    ExternType* classType = getMutable<ExternType>(follow(record->ty));
    if (!classType)
        return expectedFieldTypes;

    // Luwu Tags (rfcs/tags.md): a tag's type has the `tag` root as its parent. Tags read a
    // trait's members for `tags` in place of the ones for `objects`.
    const PlacementWord valueReaders = cls->instanceWord();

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

    // A member of `trait` as this class has it. `prop` is the member as the class's reader of it sees it in the trait.
    auto instantiateMemberOf = [&](TypeId trait, const ExternType::Member& member, const Property& prop, Location location)
    {
        SelfSubstitution self = selfSubstitution(*get<ExternType>(trait)->traitInfo, &member, record->ty);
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

        // metamethods the class defines for its class value are in the metatable, which also holds the `__call` that constructs
        const TableType* metatable = classValueType->metatable ? get<TableType>(follow(*classValueType->metatable)) : nullptr;
        if (metatable)
        {
            for (const auto& [name, _] : metatable->props)
            {
                if (name != "__call")
                    ownStatics.insert(name);
            }
        }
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
            expectedFieldTypes.onObjects.try_emplace(name, instantiateMember(trait, *traitProp.readTy, location));
    };

    // Whether the trait gives the class the member under its name: a trait's constructor and hooks belong to the trait alone
    auto isProvidedToClass = [](const ExternType::Member& member)
    {
        bool provided = !member.hasModifiers(ExternType::Member::Expected) && !member.hasModifiers(ExternType::Member::Scoped);
        return provided && !belongsToTraitAlone(member.name);
    };

    // An expected `__init` asks for a constructor; the POD table constructor's `__init` doesn't count
    bool hasConstructor = members.hasConstructor;

    // A member the class gets, by its name and whether it's static. One trait's static and another's object member may share a
    // name.
    using ProvidedName = std::pair<Name, bool>;

    // Every trait that provides each member the class doesn't define itself
    std::map<ProvidedName, std::vector<const ExternType*>> providers;
    for (const auto& traitEntry : traits)
    {
        const ExternType* traitType = get<ExternType>(traitEntry.first);
        for (const ExternType::Member& member : traitType->traitInfo->members)
        {
            if (!isProvidedToClass(member))
                continue;

            // A static (on the trait's value) is overridden by the class's own static, an instance member by its own member
            if (member.isPlacedOn(valueReaders) && !own.count(member.name))
                providers[{member.name, /* static */ false}].push_back(traitType);
            if (isReadOnValueOf(*cls, member) && !ownStatics.count(member.name))
                providers[{member.name, /* static */ true}].push_back(traitType);
        }
    }

    // The trait whose member the class gets for each name: a trait's function overrides the function of a trait it
    // needs, so the provider that needs every other one wins (luaR_overridingtrait's rule). Absent when none does.
    std::map<ProvidedName, const ExternType*> winners;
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
    std::map<ProvidedName, std::pair<const ExternType*, const ExternType*>> clashes;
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

        // the class's value is a `class<Trait>`, and implements the trait itself when nothing in it needs an object
        if (classValueType && info.implementorClass)
            classValueType->implementedTraits.push_back(*info.implementorClass);
        if (classValueType && traitDescribesClassValues(traitType))
            classValueType->implementedTraits.push_back(implemented);

        // Whether the trait expects the member `name` that one of `readers` reads
        auto isExpected = [&](const Name& name, Placement readers)
        {
            const ExternType::Member* member = info.find(name, readers);
            return member && member->hasModifiers(ExternType::Member::Expected);
        };

        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a field the trait
        // expects at a position has it in the class
        const ClassFieldUserData* traitPositions = getClassFieldUserData(trait);
        const ClassFieldUserData* classPositions = dynamic_cast<const ClassFieldUserData*>(classType->userData.get());
        for (size_t i = 0; traitPositions && traitPositions->positionalFields && i < traitPositions->positionalFields->size(); ++i)
        {
            const Name& name = (*traitPositions->positionalFields)[i];
            bool checked = !name.empty() && isExpected(name, PlacementWord::Objects) && own.count(name);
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
        auto givePositions = [&](const std::vector<Name>& traitList, ClassFieldUserData* target, Placement readers)
        {
            for (size_t i = 0; target && i < traitList.size(); ++i)
            {
                const Name& name = traitList[i];
                bool given = !name.empty() && !isExpected(name, readers) && !own.count(name) && !belongsToTraitAlone(name);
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
            givePositions(*traitPositions->positionalFields, dynamic_cast<ClassFieldUserData*>(classType->userData.get()), PlacementWord::Objects);
        if (traitPositions && classValueType)
            givePositions(
                traitPositions->classValuePositionalFields, dynamic_cast<ClassFieldUserData*>(classValueType->userData.get()), kStaticPlacement
            );

        // Whether the class gets `provided` from this trait, reporting a clash when it can't choose a trait to get it from
        auto winsOrReports = [&](const ProvidedName& provided)
        {
            if (auto winner = winners.find(provided); winner != winners.end())
                return winner->second == traitType;

            // No provider needs every other one: reported once, on the entry of the second of the clashing pair
            const Name& name = provided.first;
            auto clash = clashes.find(provided);
            bool reportsHere = clash != clashes.end() && clash->second.second == traitType;
            if (!reportsHere || !clashReported.insert(name).second)
                return false;

            const ExternType* first = clash->second.first;

            // defining a final member in the class wouldn't settle the clash
            for (const ExternType* provider : {first, traitType})
            {
                const ExternType::Member* clashing =
                    provider->traitInfo->find(name, provided.second ? Placement(PlacementWord::Classes) : Placement(PlacementWord::Objects));
                if (clashing && clashing->hasModifiers(ExternType::Member::Final))
                {
                    constraints->reportError(location, finalMemberError(name, provider));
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
        const ExternType::Member* objectsOk = info.find("__ok", PlacementWord::Objects);
        if (getsStaticOk && objectsOk && objectsOk->hasModifiers(ExternType::Member::Final))
            reportOnMember("__ok", location, finalMemberError("__ok", traitType).message);

        // The type the class's objects or tags get for the trait's member `name`, or nullopt after reporting a clash when they
        // can't have it. `onObjectType` is the trait's member for objects, whose name one for tags may share.
        auto provide = [&](const Name& name, const Property& onObjectType) -> std::optional<Property>
        {
            // a member the trait has from a trait it needs is that trait's
            const ExternType::Member* member = info.find(name, valueReaders);
            if (!member || !isProvidedToClass(*member))
                return std::nullopt;

            const Property& traitProp = info.isOnObjectType(*member) ? onObjectType : member->prop;

            // The class's own member overrides the trait's, a field as well as a function, unless the trait's is final
            if (own.count(name))
            {
                bool classDeclaresField = classFields && classFields->count(name);
                bool overridesField = member->isObjectField() && classDeclaresField;

                if (member->hasModifiers(ExternType::Member::Final))
                    reportOnMember(name, location, finalMemberError(name, traitType).message);
                else if (member->isObjectField() != classDeclaresField)
                    reportOnMember(name, location, format("'%s' is already provided by trait '%s'", name.c_str(), traitType->name.c_str()));
                else if (overridesField)
                    checkFieldOverride(name, traitProp, trait, traitType, location);
                else
                    checkOverrideAccess(name, traitProp, ownProperty(name), traitType, location);

                return std::nullopt;
            }

            if (!winsOrReports({name, /* static */ false}))
                return std::nullopt;

            if (classFields && member->isObjectField())
                classFields->insert(name);

            return instantiateMemberOf(trait, *member, traitProp, location);
        };

        for (const auto& [name, prop] : traitType->props())
        {
            if (std::optional<Property> provided = provide(name, prop))
                classType->props()[name] = std::move(*provided);
        }

        const ExternType* traitValueType = declaringValueOf(traitType);
        if (traitValueType && classValueType)
        {
            for (const ExternType::Member& member : info.members)
            {
                if (!isProvidedToClass(member) || !isReadOnValueOf(*cls, member))
                    continue;

                const Name& name = member.name;
                auto onTraitValue = traitValueType->props().find(name);
                bool readOnTraitValue = member.isPlacedOn(PlacementWord::Own) && onTraitValue != traitValueType->props().end();
                const Property& prop = readOnTraitValue ? onTraitValue->second : member.prop;

                if (ownStatics.count(name))
                {
                    // provide() met the members objects or tags read, and reported a final one there
                    bool staticOnly = !member.isPlacedOn(valueReaders);
                    auto own = classValueType->props().find(name);
                    if (staticOnly && member.hasModifiers(ExternType::Member::Final))
                        reportOnMember(name, location, finalMemberError(name, traitType).message);
                    else
                        checkOverrideAccess(name, prop, own != classValueType->props().end() ? &own->second : nullptr, traitType, location);
                    continue;
                }

                // the first provider's static stands in when none wins, so reads of it aren't errors too
                bool isWinner = winsOrReports({name, /* static */ true}) || !winners.count({name, /* static */ true});
                if (isWinner && !classValueType->props().count(name))
                    classValueType->props()[name] = instantiateMemberOf(trait, member, prop, location);
            }
        }

        const TableType* traitMetatable = traitType->metatable ? get<TableType>(follow(*traitType->metatable)) : nullptr;
        if (traitMetatable && classMetatable)
        {
            for (const auto& [name, prop] : traitMetatable->props)
            {
                if (std::optional<Property> provided = provide(name, prop))
                    classMetatable->props[name] = std::move(*provided);
            }
        }

        // the metamethods the trait gives class values, unless the class has its own
        TableType* classValueMetatable =
            classValueType && classValueType->metatable ? getMutable<TableType>(follow(*classValueType->metatable)) : nullptr;
        for (const ExternType::Member& member : info.members)
        {
            bool isOperator = member.kind == ExternType::Member::Kind::Metamethod && member.isPlacedOn(PlacementWord::Classes);
            if (isOperator && classValueMetatable && !classValueMetatable->props.count(member.name))
                classValueMetatable->props[member.name] = instantiateMemberOf(trait, member, Property::readonly(*member.prop.readTy), location);
        }
    }

    if (cls->tagKind == AstTagKind::Bodyless && classValueType)
        addClassValueMembers(*classType, *classValueType, ownStatics);

    // Every expectation has to be met by the finished class, by the class itself or by another trait
    for (const auto& [trait, location] : traits)
    {
        const ExternType* traitType = get<ExternType>(trait);
        const ExternType::TraitInfo& info = *traitType->traitInfo;

        for (const ExternType::Member& member : info.members)
        {
            // TypeChecker2 checks an `own` expectation, a member of the class's or a trait's value (checkTraitFieldExpectations)
            bool expected = member.hasModifiers(ExternType::Member::Expected) && !member.hasModifiers(ExternType::Member::Scoped);
            if (!expected || member.placement.isTraitAlone() || !member.isExpectedOf(valueReaders))
                continue;

            const Name& name = member.name;
            bool onObjects = member.isPlacedOn(valueReaders);

            // `expect trait to implement`: only a trait that needs this one may provide the member
            bool classProvides = (onObjects && own.count(name)) || (member.isPlacedOn(PlacementWord::Classes) && ownStatics.count(name));
            if (member.expectedOf() == ExternType::Member::ExpectedOf::Trait && classProvides)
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

            // TypeChecker2 doesn't compare the types of a field and a function (checkTraitFieldExpectations)
            std::optional<bool> providedAsField = isProvidedAsField(*cls, *classType, member);
            if (providedAsField && *providedAsField != member.isField())
            {
                reportRequirement(name, member.isField() ? "a field" : "a function", traitType, location);
                continue;
            }

            // The checker infers an unannotated field's default against the trait's type: `const kind = "Bolt"` fits
            // `expect const kind: "Las" | "Bolt"`. TypeChecker2 compares the two types once both are known.
            if (member.isField() && member.prop.readTy)
            {
                std::map<Name, TypeId>& fieldTypes = onObjects ? expectedFieldTypes.onObjects : expectedFieldTypes.onClassValue;
                fieldTypes.try_emplace(name, instantiateMember(trait, *member.prop.readTy, location));
            }

            // TypeChecker2 checks a static one
            if (!onObjects)
                continue;

            auto onObjectType = traitType->props().find(name);
            const Property* expectedProp = &member.prop;
            if (info.isOnObjectType(member))
                expectedProp = onObjectType != traitType->props().end() ? &onObjectType->second : nullptr;
            auto found = classType->props().find(name);
            bool inMetatable = classMetatable && classMetatable->props.count(name);

            if (found == classType->props().end() && !inMetatable)
            {
                // an optional function the class leaves out reads as nil, with the trait's `F?` type
                if (member.hasModifiers(ExternType::Member::Optional) && expectedProp && expectedProp->readTy)
                {
                    classType->props()[name] = instantiateProperty(trait, *expectedProp, location);
                    continue;
                }

                // TypeChecker2 reports it, once the member's type is known (checkTraitFieldExpectations)
                continue;
            }

            if (found == classType->props().end() || !expectedProp)
                continue;

            if (found->second.isPrivate != expectedProp->isPrivate)
                reportRequirement(name, expectedProp->isPrivate ? "private" : "public", traitType, location);
            else if (found->second.isConst != expectedProp->isConst)
                reportRequirement(name, expectedProp->isConst ? "const" : "non-const", traitType, location);
        }
    }

    return expectedFieldTypes;
}

std::optional<bool> isProvidedAsField(const AstStatClass& cls, const ExternType& classType, const ExternType::Member& expected)
{
    for (const AstClassMember& member : cls.members)
    {
        const AstClassMemberModifiers& modifiers = member.modifiers();
        bool provides = !modifiers.expectLocation && !modifiers.qualifiedTrait && modifiers.placement.isPlacedOn(expected.placement);
        if (provides && expected.name == member.name().value)
            return member.get_if<AstClassProperty>() != nullptr;
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class is a field that holds the class
    for (const AstClassNestedDeclaration& nested : cls.nestedDeclarations)
    {
        if (nested.classDecl && nested.placement.isPlacedOn(expected.placement) && expected.name == nested.classDecl->memberName())
            return true;
    }

    if (cls.primaryConstructor && expected.isPlacedOn(PlacementWord::Objects | PlacementWord::Tags))
    {
        for (const AstLocal* parameter : cls.primaryConstructor->args)
        {
            if (expected.name == parameter->name.value)
                return true;
        }
    }

    for (TypeId trait : classType.implementedTraits)
    {
        const ExternType* traitType = get<ExternType>(follow(trait));
        const ExternType::Member* provided = traitType && traitType->traitInfo ? traitType->traitInfo->find(expected.name, expected.placement) : nullptr;
        if (provided && !provided->hasModifiers(ExternType::Member::Expected))
            return provided->isField();
    }

    return std::nullopt;
}

} // namespace Luau
