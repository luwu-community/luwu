// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/TraitResolver.h"

#include "Luau/ApplyTypeFunction.h"
#include "Luau/ClassMemberNames.h"
#include "Luau/ConstraintGenerator.h"
#include "Luau/StringUtils.h"
#include "Luau/Type.h"
#include "Luau/TypePack.h"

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

ExternType* classValueTypeOf(const ExternType* objectType)
{
    if (!objectType->relation)
        return nullptr;

    const Klass* klass = get_if<Klass>(&*objectType->relation);
    return klass ? getMutable<ExternType>(follow(klass->ty)) : nullptr;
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

// Luwu Traits (rfcs/classes/traits.md): where a class or trait declares a member `name` it provides, rather than expects
static std::optional<Location> providedMemberLocation(const AstStatClass* decl, const std::string& name)
{
    for (const AstClassMember& member : decl->members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        if (prop && !prop->expectLocation && !prop->qualifiedTrait && name == prop->name.value)
            return prop->nameLocation;

        const AstClassMethod* method = member.get_if<AstClassMethod>();
        if (method && !method->expectLocation && !method->qualifiedTrait && name == method->functionName.value)
            return method->nameLocation;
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

void TraitResolver::linkTraitNeeds(
    const ScopePtr& scope,
    const AstArray<AstStat*>& statements,
    bool fileBlockLinksDeclarations
)
{
    // A trait statement, or a `declare trait` or `trait type` (Luwu Declare Statements, rfcs/declare-statements.md),
    // which the file's own block links, like it prototypes it.
    auto traitOf = [&](AstStat* stat) -> AstStatClass*
    {
        AstStatClass* trait = stat->as<AstStatClass>();
        if (AstStatDeclareClass* declared = stat->as<AstStatDeclareClass>())
        {
            trait = fileBlockLinksDeclarations ? nullptr : declared->shape;
        }

        return trait && trait->isTrait ? trait : nullptr;
    };

    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        if (!trait || trait->needs.size == 0)
            continue;

        const std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(trait->name);
        ExternType* traitType = record ? getMutable<ExternType>(follow((*record)->ty)) : nullptr;
        if (!traitType)
            continue;

        for (const AstClassTraitRef& ref : trait->needs)
        {
            TypeId needed = constraints->resolveTraitRef(scope, ref);
            if (!needed)
                continue;

            traitType->implementedTraits.push_back(needed);

            if (traitType->traitInfo && ref.typeArguments.size > 0)
                constraints->recordNeededTypeArguments(trait, ref, needed, traitType);
        }
    }

    // A trait lists a trait it needs with type arguments as an instantiation in its own generics (`Base<T>` for
    // `needs Base<T>`), so its own instantiations are subtypes of the needed trait's (`Mut<string>` of `Base<string>`). An
    // instantiation copies its template's list when it is made, so a needed trait's list is instantiated before the list
    // of a trait needing it. Traits from elsewhere were linked when their own block was.
    DenseHashMap<const ExternType*, AstStatClass*> traitDecls{nullptr};
    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        const std::unique_ptr<ClassDeclRecord>* record = trait ? classDeclRecords.find(trait->name) : nullptr;
        if (const ExternType* traitType = record ? get<ExternType>(follow((*record)->ty)) : nullptr)
            traitDecls[traitType] = trait;
    }

    DenseHashSet<const ExternType*> needsInstantiated{nullptr};
    std::function<void(ExternType*)> instantiateNeeds = [&](ExternType* traitType)
    {
        AstStatClass** trait = traitType ? traitDecls.find(traitType) : nullptr;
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

    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        const std::unique_ptr<ClassDeclRecord>* record = trait ? classDeclRecords.find(trait->name) : nullptr;
        if (record)
            instantiateNeeds(getMutable<ExternType>(follow((*record)->ty)));
    }

    // A trait-typed value has the members of the traits it needs, metamethods included, which every implementing class
    // implements too. Each needed trait is visited once, however the `needs` graph branches or loops.
    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        const std::unique_ptr<ClassDeclRecord>* record = trait ? classDeclRecords.find(trait->name) : nullptr;
        ExternType* traitType = record ? getMutable<ExternType>(follow((*record)->ty)) : nullptr;
        if (!traitType || !traitType->traitInfo || traitType->implementedTraits.empty())
            continue;

        TableType* traitMetatable = traitType->metatable ? getMutable<TableType>(follow(*traitType->metatable)) : nullptr;
        Location location = trait->name->location;

        // A needed trait, with the type arguments its `needs` entry gives it, in this trait's generics (`needs Base<T>`)
        struct Needed
        {
            TypeId ty;
            std::optional<std::vector<TypeId>> args;
            std::vector<TypeId> copiedReferences;
        };

        std::vector<Needed> pending;
        DenseHashSet<const ExternType*> visited{nullptr};
        visited.insert(traitType);
        // the needed trait each `inherit(traits)` copy came from
        std::map<Name, const ExternType*> copiedFrom;

        // `from`'s needs. `fromArgs` are `from`'s own type arguments in this trait's generics, substituted into its entries.
        auto pushNeeds = [&](const ExternType* from, const std::optional<std::vector<TypeId>>& fromArgs)
        {
            for (TypeId listed : from->implementedTraits)
            {
                TypeId neededTy = traitTemplateOf(listed);
                const ExternType* neededType = get<ExternType>(neededTy);
                if (!neededType || visited.contains(neededType))
                    continue;

                visited.insert(neededType);

                Needed needed{neededTy, std::nullopt, {}};
                needed.args = neededTraitTypeArguments(arena, *from, neededTy, fromArgs.value_or(std::vector<TypeId>{}), needed.copiedReferences);
                pending.push_back(std::move(needed));
            }
        };

        pushNeeds(traitType, std::nullopt);

        // A trait's value implements each trait it needs that gives it everything (traitDescribesTraitValues)
        if (ExternType* traitValueType = classValueTypeOf(traitType))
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
                auto target = neededInfo.expectTargets.find(name);
                bool ownExpectation = neededInfo.traitOnly.count(name) && !neededInfo.forTraitsExpectations.count(name) &&
                                      target != neededInfo.expectTargets.end() && target->second == ExternType::TraitInfo::Provider::Trait;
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

        while (!pending.empty())
        {
            Needed needed = std::move(pending.back());
            pending.pop_back();

            const ExternType* neededType = get<ExternType>(needed.ty);
            LUAU_ASSERT(neededType);

            // `trait Mut<T> needs Base<T>`: Mut's copy of Base's `first(self): T?` returns Mut's `T`
            std::optional<TraitInstantiation> instantiation;
            if (needed.args)
                instantiation = constraints->instantiateImpliedTrait(scope, location, needed.ty, *needed.args, std::move(needed.copiedReferences));

            auto asSeenHere = [&](const Property& prop)
            {
                return instantiation ? instantiateTraitProperty(scope, location, needed.ty, *instantiation, prop) : prop;
            };

            // `expect class to implement`: only an implementing class may provide the member, not this trait
            if (neededType->traitInfo)
            {
                for (const auto& [name, provider] : neededType->traitInfo->expectTargets)
                {
                    std::optional<Location> declared = providedMemberLocation(trait, name);
                    if (provider != ExternType::TraitInfo::Provider::Class || !declared)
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
            ExternType* traitValueType = classValueTypeOf(traitType);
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

                    if (traitValueType->props().count(name))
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

            pushNeeds(neededType, needed.args);
        }
    }

    // Traits that need each other are always implemented together, so they should be one trait (the runtime raises too).
    // The traits on the shortest path of `needs` from `from` to `target`, both included; empty when there is none. A
    // breadth-first search with a visited set, so cycles elsewhere in the graph end it.
    auto needsPath = [](TypeId from, TypeId target)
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

            const ExternType* currentType = get<ExternType>(current);
            if (!currentType)
                continue;

            for (TypeId listed : currentType->implementedTraits)
            {
                TypeId next = traitTemplateOf(listed);
                if (visited.contains(next))
                    continue;

                visited.insert(next);
                reached.emplace_back(next, i);
            }
        }

        return std::vector<TypeId>{};
    };

    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        if (!trait || trait->needs.size == 0)
            continue;

        const std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(trait->name);
        if (!record)
            continue;

        TypeId traitTy = follow((*record)->ty);

        for (const AstClassTraitRef& ref : trait->needs)
        {
            TypeId needed = constraints->resolveTraitRef(scope, ref);
            if (!needed)
                continue;

            if (needed == traitTy)
            {
                constraints->reportError(ref.trait->location, GenericError{format("Trait '%s' needs itself", trait->name->name.value)});
                continue;
            }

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

    const ExternType* implementor = get<ExternType>(follow(*traitType->traitInfo->implementorClass));
    const TableType* metatable = implementor && implementor->metatable ? get<TableType>(follow(*implementor->metatable)) : nullptr;
    auto call = metatable ? metatable->props.find("__call") : TableType::Props::const_iterator{};
    bool callIsBlocked = metatable && call != metatable->props.end() && call->second.readTy && is<BlockedType>(follow(*call->second.readTy));
    if (!callIsBlocked)
        return;

    // `__init(self, ...)` becomes `(class, ...) -> Trait`, like a class's own constructor
    auto [argHead, argTail] = flatten(init->argTypes);
    std::vector<TypeId> ctorArgs{builtinTypes->unknownType};
    if (argHead.size() > 1)
        ctorArgs.insert(ctorArgs.end(), argHead.begin() + 1, argHead.end());

    TypePackId ctorArgsPack = argTail ? arena->addTypePack(std::move(ctorArgs), *argTail) : arena->addTypePack(std::move(ctorArgs));
    TypeId ctor = arena->addType(FunctionType{ctorArgsPack, arena->addTypePack({traitRecord->ty}), /* defn */ std::nullopt, /* hasSelf */ true});

    if (FunctionType* ctorFtv = getMutable<FunctionType>(ctor))
        ctorFtv->argNames = init->argNames;

    emplaceType<BoundType>(asMutable(follow(*call->second.readTy)), ctor);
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
        constraints->reportError(qualifiedTrait->location, GenericError{format("'%s' is qualified with something that isn't a trait; qualify it with a trait '%s' %s", name, cls->name->name.value, verb)});
        return nullptr;
    }

    if (!implemented)
    {
        const char* traitName = traitType->name.c_str();
        constraints->reportError(
            qualifiedTrait->location,
            GenericError{format("'%s' %s of '%s', so it has to %s '%s'", cls->name->name.value, what, traitName, cls->isTrait ? "need" : "implement", traitName)}
        );
        return nullptr;
    }

    return trait;
}

void TraitResolver::checkScopedExpectations(const ScopePtr& scope, AstStatClass* cls)
{
    // whether `cls` declares the scoped member `name` for `trait`: `scoped function name` or `scoped name` in a trait, or
    // its version `function Trait.name` or `Trait.name = value` in a class or a trait that needs `trait`
    auto declares = [&](TypeId trait, const Name& name)
    {
        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* method = member.get_if<AstClassMethod>();
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            AstName memberName = method ? method->functionName : prop->name;
            if (memberName != name.c_str())
                continue;

            bool scoped = method ? method->scopedLocation.has_value() : prop->scopedLocation.has_value();
            AstExpr* qualifiedTrait = method ? method->qualifiedTrait : prop->qualifiedTrait;
            if (cls->isTrait && scoped)
                return true;
            if (qualifiedTrait && constraints->resolveTraitRef(scope, qualifierTraitRef(qualifiedTrait)) == trait)
                return true;
        }

        return false;
    };

    const AstArray<AstClassTraitRef>& refs = cls->isTrait ? cls->needs : cls->implements;
    for (const AstClassTraitRef& ref : refs)
    {
        TypeId trait = constraints->resolveTraitRef(scope, ref);
        const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
        if (!traitType || !traitType->traitInfo)
            continue;

        for (const auto& [name, optional] : traitType->traitInfo->scopedExpectations)
        {
            if (optional || declares(trait, name))
                continue;

            const char* traitName = traitType->name.c_str();
            const char* className = cls->name->name.value;
            bool isField = traitType->traitInfo->scopedFields.count(name) > 0;
            if (cls->isTrait)
                constraints->reportError(
                    ref.location,
                    GenericError{format(
                        "'%s' needs '%s', so it has to declare 'scoped %s%s'", className, traitName, isField ? "" : "function ", name.c_str()
                    )}
                );
            else
                constraints->reportError(
                    ref.location,
                    GenericError{format(
                        "Missing %s '%s.%s' required for '%s' to implement '%s'", isField ? "field" : "function", traitName, name.c_str(), className, traitName
                    )}
                );
        }
    }
}

// The checks mirror luaR_implementtraits's, which raise at runtime; each error underlines the `implements` entry of the
// trait it is about (for a trait implied through `needs`, the entry that implied it).
std::map<Name, TypeId> TraitResolver::implementTraits(const ScopePtr& scope, AstStatClass* cls, ClassDeclRecord* record)
{
    std::map<Name, TypeId> expectedFieldTypes;

    ExternType* classType = getMutable<ExternType>(follow(record->ty));
    if (!classType)
        return expectedFieldTypes;

    const std::string className = cls->name->name.value;

    // The listed traits, then the traits without parameters they need, each once (the runtime's rule)
    std::vector<std::pair<TypeId, Location>> traits;
    DenseHashSet<TypeId> seen{nullptr};

    // A generic trait listed with type arguments (`implements Listable<string>`): the class implements that
    // instantiation, and what it gets from the trait has the arguments substituted for the trait's generics
    std::map<TypeId, TraitInstantiation> instantiations;

    for (const AstClassTraitRef& ref : cls->implements)
    {
        TypeId trait = constraints->resolveTraitRef(scope, ref);
        if (!trait || seen.contains(trait))
            continue;

        seen.insert(trait);
        traits.emplace_back(trait, ref.trait->location);

        if (std::optional<TraitInstantiation> instantiation = constraints->instantiateTraitRef(scope, ref))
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

    // A trait function generic over `Self`, as this class has it: the class for `Self` and for `self` (`Self & Trait`),
    // so it isn't generic in the class
    auto instantiateSelfFunction = [&](TypeId trait, const Property& prop, const ExternType::TraitInfo::SelfFunction& function, Location location)
    {
        TraitInstantiation instantiation;
        if (auto it = instantiations.find(trait); it != instantiations.end())
            instantiation = it->second;
        else
            instantiation.instantiated = trait;

        instantiation.params.push_back(function.generic);
        instantiation.args.push_back(record->ty);
        if (function.selfType)
        {
            instantiation.params.push_back(function.selfType);
            instantiation.args.push_back(record->ty);
        }

        return instantiateTraitProperty(scope, location, trait, instantiation, prop);
    };

    // A member of `trait` as this class has it
    auto instantiateMemberOf = [&](TypeId trait, const ExternType* traitType, const Name& name, const Property& prop, Location location)
    {
        const ExternType::TraitInfo& info = *traitType->traitInfo;
        if (auto function = info.selfFunctions.find(name); function != info.selfFunctions.end())
            return instantiateSelfFunction(trait, prop, function->second, location);
        return instantiateProperty(trait, prop, location);
    };

    // A trait field naming `Self`, as this class has it: the field's template with the class for `Self`, and the trait's
    // arguments for its generics
    auto instantiateSelfField = [&](TypeId trait, const Property& prop, TypeId fieldTemplate, TypeId selfMarker, Location location)
    {
        TraitInstantiation instantiation;
        if (auto it = instantiations.find(trait); it != instantiations.end())
            instantiation = it->second;
        else
            instantiation.instantiated = trait;

        instantiation.params.push_back(selfMarker);
        instantiation.args.push_back(record->ty);

        Property templated = prop;
        templated.readTy = fieldTemplate;
        if (prop.writeTy)
            templated.writeTy = fieldTemplate;

        return instantiateTraitProperty(scope, location, trait, instantiation, templated);
    };

    for (size_t i = 0; i < traits.size(); ++i)
    {
        const ExternType* traitType = get<ExternType>(traits[i].first);
        LUAU_ASSERT(traitType);

        for (TypeId listed : traitType->implementedTraits)
        {
            TypeId needed = traitTemplateOf(listed);
            const ExternType* neededType = get<ExternType>(needed);
            bool implied = neededType && neededType->traitInfo && !neededType->traitInfo->hasParameters;

            if (!implied || seen.contains(needed))
                continue;

            seen.insert(needed);
            traits.emplace_back(needed, traits[i].second);

            // `implements Mut<string>`, where `Mut<T>` needs `Base<T>`, implements `Base<string>`. A mismatch with a
            // listed `Base<...>` is reported by TypeChecker2, once the arguments are solved.
            auto needing = instantiations.find(traits[i].first);
            std::vector<TypeId> needingArguments = needing != instantiations.end() ? needing->second.args : std::vector<TypeId>{};
            std::vector<TypeId> copiedReferences;
            std::optional<std::vector<TypeId>> arguments =
                neededTraitTypeArguments(arena, *traitType, needed, needingArguments, copiedReferences);
            if (!arguments)
                continue;

            Location location = traits[i].second;
            instantiations.emplace(needed, constraints->instantiateImpliedTrait(scope, location, needed, std::move(*arguments), std::move(copiedReferences)));
        }
    }


    auto fieldNamesOf = [](const ExternType* objectType) -> std::set<Name>*
    {
        ClassFieldUserData* data = dynamic_cast<ClassFieldUserData*>(objectType->userData.get());
        return data ? &data->fieldNames : nullptr;
    };

    ExternType* classValueType = classValueTypeOf(classType);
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

    // Where the class declares its own member `name`: a field, a function, or a primary constructor parameter
    auto ownMemberLocation = [&](const Name& name) -> std::optional<Location>
    {
        for (const AstClassMember& member : cls->members)
        {
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && name == prop->name.value && !prop->qualifiedTrait)
                return prop->nameLocation;
            if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && name == method->functionName.value && !method->qualifiedTrait)
                return method->nameLocation;
        }

        if (cls->primaryConstructor)
        {
            for (AstLocal* param : cls->primaryConstructor->args)
                if (name == param->name.value)
                    return param->location;
        }

        return std::nullopt;
    };

    // An error about the class's own member `name` goes on the trait it breaks and on the member itself
    auto reportOnMember = [&](const Name& name, Location traitLocation, const std::string& message)
    {
        constraints->reportError(traitLocation, GenericError{message});

        if (std::optional<Location> memberLocation = ownMemberLocation(name))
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
        for (const AstClassMember& member : cls->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            if (prop && name == prop->name.value && prop->defaultValue && !prop->qualifiedTrait)
                return true;
        }

        if (cls->primaryConstructor)
        {
            for (AstLocal* param : cls->primaryConstructor->args)
                if (name == param->name.value)
                    return true;
        }

        return false;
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
    bool hasConstructor = cls->primaryConstructor != nullptr;
    for (const AstClassMember& member : cls->members)
    {
        if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && method->functionName == "__init")
            hasConstructor = true;
    }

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

        if (const ExternType* traitValueType = classValueTypeOf(traitType))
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

                if (isTraitField(name) != classDeclaresField)
                    reportOnMember(name, location, format("'%s' is already provided by trait '%s'", name.c_str(), traitType->name.c_str()));
                else if (info.finals.count(name))
                    reportOnMember(name, location, format("'%s' is final in trait '%s' and can't be overridden", name.c_str(), traitType->name.c_str()));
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

        for (const auto& [name, prop] : traitType->props())
        {
            if (!provide(name, prop))
                continue;

            auto selfTemplate = info.selfFieldTemplates.find(name);
            if (selfTemplate != info.selfFieldTemplates.end() && info.selfMarker)
                classType->props()[name] = instantiateSelfField(trait, prop, selfTemplate->second, *info.selfMarker, location);
            else
                classType->props()[name] = instantiateMemberOf(trait, traitType, name, prop, location);

            if (classFields && isTraitField(name))
                classFields->insert(name);
        }

        ExternType* traitValueType = classValueTypeOf(traitType);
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
                if (provide(name, prop))
                    classMetatable->props[name] = instantiateMemberOf(trait, traitType, name, prop, location);
            }
        }
    }

    // Every expectation has to be met by the finished class, by the class itself or by another trait
    for (const auto& [trait, location] : traits)
    {
        const ExternType* traitType = get<ExternType>(trait);

        for (const auto& [name, optional] : traitType->traitInfo->expectations)
        {
            // `expect trait to implement own`: the traits needing it define the member, not the class
            if (traitType->traitInfo->traitOnly.count(name))
                continue;

            // `expect trait to implement`: only a trait that needs this one may provide the member
            auto target = traitType->traitInfo->expectTargets.find(name);
            bool onlyTraitsProvide = target != traitType->traitInfo->expectTargets.end() &&
                                     target->second == ExternType::TraitInfo::Provider::Trait;
            if (onlyTraitsProvide && (own.count(name) || ownStatics.count(name)))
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
