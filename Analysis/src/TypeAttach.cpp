// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/TypeAttach.h"

#include "Luau/ApplyTypeFunction.h"
#include "Luau/Ast.h"
#include "Luau/Module.h"
#include "Luau/RecursionCounter.h"
#include "Luau/Scope.h"
#include "Luau/StructuralTypeEquality.h"
#include "Luau/ToString.h"
#include "Luau/TypeInfer.h"
#include "Luau/TypePack.h"
#include "Luau/Type.h"
#include "Luau/TypeArena.h"
#include "Luau/TypeFunction.h"

#include <algorithm>
#include <new>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

static char* allocateString(Luau::Allocator& allocator, std::string_view contents)
{
    char* result = (char*)allocator.allocate(contents.size() + 1);
    memcpy(result, contents.data(), contents.size());
    result[contents.size()] = '\0';

    return result;
}

template<typename... Data>
static char* allocateString(Luau::Allocator& allocator, const char* format, Data... data)
{
    int len = snprintf(nullptr, 0, format, data...);
    char* result = (char*)allocator.allocate(len + 1);
    snprintf(result, len + 1, format, data...);
    return result;
}

using SyntheticNames = std::unordered_map<const void*, char*>;

namespace Luau
{

// The props arrays below are raw allocations, so each entry is constructed in place: AstTableProp has
// fields beyond the ones set here (the access keyword's location, attributes) that must not be left
// uninitialized.
static void constructProp(AstTableProp* slot, AstName name, AstType* type, AstTableAccess access)
{
    AstTableProp* prop = new (slot) AstTableProp{};
    prop->name = name;
    prop->location = Location();
    prop->type = type;
    prop->access = access;
}

// How many AstTableProp entries `props` attaches as: one for a property whose read and write types
// are the same, otherwise one for each of its read and write types.
//
// Luwu: upstream Luau (as of 0.739) sizes the array one entry per property (`props.size()`), but the
// loops that fill it write a separate Read and Write entry for a property whose read and write types
// differ (`{ read x: number, write x: string }`). They write past the end of the allocation and
// corrupt whatever the arena put after it; `luau-analyze --annotate` on such a type asserts
// "Unknown AstType" in a debug build. We size the array by the entries actually written and assert
// that the loops wrote exactly that many.
template<typename Props>
static size_t countPropEntries(const Props& props)
{
    size_t entries = 0;
    for (const auto& [_, prop] : props)
    {
        if (prop.isShared())
            entries += 1;
        else
            entries += (prop.readTy ? 1 : 0) + (prop.writeTy ? 1 : 0);
    }
    return entries;
}

static const char* getName(Allocator* allocator, SyntheticNames* syntheticNames, const GenericType& gen)
{
    size_t s = syntheticNames->size();
    char*& n = (*syntheticNames)[&gen];
    if (!n)
    {
        std::string str = gen.explicitName ? gen.name : generateName(s);
        n = static_cast<char*>(allocator->allocate(str.size() + 1));
        strcpy(n, str.c_str());
    }

    return n;
}

static const char* getName(Allocator* allocator, SyntheticNames* syntheticNames, const GenericTypePack& gen)
{
    size_t s = syntheticNames->size();
    char*& n = (*syntheticNames)[&gen];
    if (!n)
    {
        std::string str = gen.explicitName ? gen.name : generateName(s);
        n = static_cast<char*>(allocator->allocate(str.size() + 1));
        strcpy(n, str.c_str());
    }

    return n;
}

// How an annotation refers to a type alias: `Tree`, or `B.Tree` for one from the module that the local `B` requires
struct AliasReference
{
    std::optional<Name> prefix;
    Name name;
};

// Whether `alias`, given these type arguments, is the type `ty`. The answer is no when instantiating it is too complex.
static bool aliasIs(const TypeFun& alias, const Type& ty, const std::vector<TypeId>& typeArguments, const std::vector<TypePackId>& packArguments)
{
    if (alias.typeParams.size() != typeArguments.size() || alias.typePackParams.size() != packArguments.size())
        return false;

    TypeId instance = follow(alias.type);

    TypeArena arena;
    if (!typeArguments.empty() || !packArguments.empty())
    {
        ApplyTypeFunction instantiate{&arena};
        for (size_t i = 0; i < typeArguments.size(); ++i)
            instantiate.typeArguments[follow(alias.typeParams[i].ty)] = typeArguments[i];
        for (size_t i = 0; i < packArguments.size(); ++i)
            instantiate.typePackArguments[follow(alias.typePackParams[i].tp)] = packArguments[i];

        std::optional<TypeId> substituted = instantiate.substitute(instance);
        if (!substituted)
            return false;
        instance = follow(*substituted);
    }

    SeenSet seen;
    return areEqual(seen, ty, *instance);
}

// The way to write the alias `name` at `site` so that it means `ty`, or nullopt when nothing in scope there does
static std::optional<AliasReference> findAlias(
    const TypeAnnotationSite& site,
    const Name& name,
    const Type& ty,
    const std::vector<TypeId>& typeArguments,
    const std::vector<TypePackId>& packArguments
)
{
    if (std::optional<TypeFun> alias = site.scope->lookupType(name); alias && aliasIs(*alias, ty, typeArguments, packArguments))
        return AliasReference{std::nullopt, name};

    // Sorting makes a type that two modules export always get the same prefix
    std::set<Name> prefixes;
    for (const Scope* scope = site.scope; scope; scope = scope->parent.get())
    {
        for (const auto& [prefix, types] : scope->importedTypeBindings)
        {
            if (types.count(name))
                prefixes.insert(prefix);
        }
    }

    for (const Name& prefix : prefixes)
    {
        // The prefix can only be used after the `require` it comes from
        std::optional<Binding> required = site.scope->linearSearchForBinding(prefix);
        if (!required || !(required->location.end <= site.position))
            continue;

        std::optional<TypeFun> alias = site.scope->lookupImportedType(prefix, name);
        if (alias && aliasIs(*alias, ty, typeArguments, packArguments))
            return AliasReference{prefix, name};
    }

    return std::nullopt;
}

class TypeRehydrationVisitor
{
    std::map<void*, int> seen;
    int count = 0;

    // The types whose type arguments are being written. An argument can lead back to the same type.
    std::set<const void*> writingArgumentsOf;

    bool hasSeen(const void* tv)
    {
        void* ttv = const_cast<void*>(tv);
        auto it = seen.find(ttv);
        if (it != seen.end() && it->second < count)
            return true;

        seen[ttv] = count;
        return false;
    }

    // The unions, intersections and negations being written. A type can reach itself through them alone, without a
    // table in between, so they need their own guard.
    std::set<const void*> writing;

    // The generics declared by the function types being written. They hide aliases of the same name.
    std::vector<Name> genericNames;

    // How many cycle markers the annotation has so far. An annotation with a marker doesn't parse.
    size_t markers = 0;

    // What findAlias found for each type it was asked about
    std::unordered_map<const void*, std::optional<AliasReference>> aliases;

    AstType* cycle(const char* marker = "*CYCLE*")
    {
        ++markers;
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName(marker), std::nullopt, Location());
    }

    bool isBanned(const Name& name) const
    {
        return options.bannedNames.find(name) != options.bannedNames.end();
    }

    AstArray<AstTypeOrPack> writeArguments(
        const void* owner,
        const std::vector<TypeId>& typeArguments,
        const std::vector<TypePackId>& packArguments
    )
    {
        writingArgumentsOf.insert(owner);

        AstArray<AstTypeOrPack> parameters;
        parameters.size = typeArguments.size() + packArguments.size();
        parameters.data = static_cast<AstTypeOrPack*>(allocator->allocate(sizeof(AstTypeOrPack) * parameters.size));

        for (size_t i = 0; i < typeArguments.size(); ++i)
            parameters.data[i] = {Luau::visit(*this, typeArguments[i]->ty), {}};

        for (size_t i = 0; i < packArguments.size(); ++i)
            parameters.data[typeArguments.size() + i] = {{}, rehydrate(packArguments[i])};

        writingArgumentsOf.erase(owner);
        return parameters;
    }

    // A reference to the alias that `ty` is the target of, or nullptr when `ty` has no alias or the alias's name doesn't
    // mean `ty` where the annotation goes.
    template<typename T>
    AstType* aliasReference(const T& ty, const std::vector<TypeId>& typeArguments, const std::vector<TypePackId>& packArguments)
    {
        if (!ty.name || !options.site || isBanned(*ty.name) || writingArgumentsOf.count(&ty))
            return nullptr;

        if (std::find(genericNames.begin(), genericNames.end(), *ty.name) != genericNames.end())
            return nullptr;

        auto [it, isNew] = aliases.try_emplace(&ty);
        if (isNew)
            it->second = findAlias(*options.site, *ty.name, Type{ty}, typeArguments, packArguments);

        if (!it->second)
            return nullptr;

        // `alias` is a copy because writing the arguments can add to `aliases`
        const AliasReference alias = *it->second;

        std::optional<AstName> prefix;
        std::optional<Location> prefixLocation;
        if (alias.prefix)
        {
            prefix = AstName(allocateString(*allocator, *alias.prefix));
            prefixLocation = Location();
        }

        AstArray<AstTypeOrPack> parameters = writeArguments(&ty, typeArguments, packArguments);
        return allocator->alloc<AstTypeReference>(
            Location(), prefix, AstName(allocateString(*allocator, alias.name)), prefixLocation, Location(), parameters.size != 0, parameters
        );
    }

    AstType* aliasReference(const UnionType& ty)
    {
        return aliasReference(ty, ty.instantiatedTypeParams, ty.instantiatedTypePackParams);
    }

    AstType* aliasReference(const IntersectionType& ty)
    {
        return aliasReference(ty, ty.instantiatedTypeParams, ty.instantiatedTypePackParams);
    }

    // Only a plain alias can be written: a function type doesn't record the type arguments of a generic one.
    AstType* aliasReference(const FunctionType& ty)
    {
        return aliasReference(ty, {}, {});
    }

    // What to write for `ty` once it's written out as `written`. When a cycle inside it was written as a marker,
    // `ty`'s alias replaces all of it: `{ Tree }` for `{ number | <Cycle> }`. `markersBefore` is the count from before
    // `ty` was written.
    template<typename T>
    AstType* withoutMarkers(const T& ty, AstType* written, size_t markersBefore)
    {
        const size_t markersAfter = markers;
        if (markersAfter == markersBefore)
            return written;

        AstType* reference = aliasReference(ty);
        if (!reference)
            return written;

        // Only the markers in the reference's type arguments are left
        markers = markersBefore + (markers - markersAfter);
        return reference;
    }

public:
    TypeRehydrationVisitor(Allocator* alloc, SyntheticNames* syntheticNames, const TypeRehydrationOptions& options = TypeRehydrationOptions())
        : allocator(alloc)
        , syntheticNames(syntheticNames)
        , options(options)
    {
    }

    AstTypePack* rehydrate(TypePackId tp);

    bool wroteCycleMarker() const
    {
        return markers > 0;
    }

    AstType* operator()(const PrimitiveType& ptv)
    {
        switch (ptv.type)
        {
        case PrimitiveType::NilType:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("nil"), std::nullopt, Location());
        case PrimitiveType::Boolean:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("boolean"), std::nullopt, Location());
        case PrimitiveType::Number:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("number"), std::nullopt, Location());
        case PrimitiveType::Integer:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("integer"), std::nullopt, Location());
        case PrimitiveType::String:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("string"), std::nullopt, Location());
        case PrimitiveType::Thread:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("thread"), std::nullopt, Location());
        case PrimitiveType::Buffer:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("buffer"), std::nullopt, Location());
        case PrimitiveType::NoneType:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("none"), std::nullopt, Location());
        case PrimitiveType::Function:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("function"), std::nullopt, Location());
        case PrimitiveType::Table:
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("table"), std::nullopt, Location());
        default:
            LUAU_ASSERT(false); // this should be unreachable.
            return nullptr;
        }
    }

    AstType* operator()(const BlockedType& btv)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("*blocked*"), std::nullopt, Location());
    }

    AstType* operator()(const PendingExpansionType& petv)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("*pending-expansion*"), std::nullopt, Location());
    }

    AstType* operator()(const SingletonType& stv)
    {
        if (const BooleanSingleton* bs = get<BooleanSingleton>(&stv))
            return allocator->alloc<AstTypeSingletonBool>(Location(), bs->value);
        else if (const StringSingleton* ss = get<StringSingleton>(&stv))
        {
            AstArray<char> value;
            value.data = const_cast<char*>(ss->value.c_str());
            value.size = strlen(value.data);
            return allocator->alloc<AstTypeSingletonString>(Location(), value);
        }
        else
            return nullptr;
    }

    AstType* operator()(const AnyType&)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("any"), std::nullopt, Location());
    }

    AstType* operator()(const NoRefineType&)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("*no-refine*"), std::nullopt, Location());
    }

    AstType* operator()(const TableType& ttv)
    {
        RecursionCounter counter(&count);

        if (ttv.name && !isBanned(*ttv.name))
        {
            if (writingArgumentsOf.count(&ttv))
                return cycle();

            AstArray<AstTypeOrPack> parameters = writeArguments(&ttv, ttv.instantiatedTypeParams, ttv.instantiatedTypePackParams);

            return allocator->alloc<AstTypeReference>(
                Location(), std::nullopt, AstName(ttv.name->c_str()), std::nullopt, Location(), parameters.size != 0, parameters
            );
        }

        if (hasSeen(&ttv))
            return cycle("<Cycle>");

        AstArray<AstTableProp> props;
        props.size = countPropEntries(ttv.props);
        props.data = static_cast<AstTableProp*>(allocator->allocate(sizeof(AstTableProp) * props.size));
        int idx = 0;
        for (const auto& [propName, prop] : ttv.props)
        {
            RecursionCounter counter(&count);

            char* name = allocateString(*allocator, propName);

            if (prop.isShared())
            {
                constructProp(&props.data[idx++], AstName(name), Luau::visit(*this, (*prop.readTy)->ty), AstTableAccess::ReadWrite);
            }
            else
            {
                if (prop.readTy)
                {
                    constructProp(&props.data[idx++], AstName(name), Luau::visit(*this, (*prop.readTy)->ty), AstTableAccess::Read);
                }

                if (prop.writeTy)
                {
                    constructProp(&props.data[idx++], AstName(name), Luau::visit(*this, (*prop.writeTy)->ty), AstTableAccess::Write);
                }
            }
        }

        LUAU_ASSERT(size_t(idx) == props.size);

        AstTableIndexer* indexer = nullptr;
        if (ttv.indexer)
        {
            RecursionCounter counter(&count);

            indexer = allocator->alloc<AstTableIndexer>();
            indexer->indexType = Luau::visit(*this, ttv.indexer->indexType->ty);
            indexer->resultType = Luau::visit(*this, ttv.indexer->indexResultType->ty);
        }
        return allocator->alloc<AstTypeTable>(Location(), props, indexer);
    }

    AstType* operator()(const MetatableType& mtv)
    {
        return Luau::visit(*this, mtv.table->ty);
    }

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a generic class instantiation is written with its type arguments
    // (`Box<number>`), or the annotation names the uninstantiated class. An argument can lead back
    // to the same type, so the arguments of a type whose arguments are being written are left out.
    AstType* externTypeReference(const ExternType& etv, char* name)
    {
        if (std::optional<BundleShape> bundle = bundleShape(&etv); bundle && writingArgumentsOf.count(&etv) == 0)
            return bundleReference(etv, *bundle);

        const bool hasArguments = !etv.instantiatedTypeParams.empty() || !etv.instantiatedTypePackParams.empty();
        if (!hasArguments || writingArgumentsOf.count(&etv))
            return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName{name}, std::nullopt, Location());

        AstArray<AstTypeOrPack> parameters = writeArguments(&etv, etv.instantiatedTypeParams, etv.instantiatedTypePackParams);
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName{name}, std::nullopt, Location(), true, parameters);
    }

    // Luwu bundles: a bundle is written the way its type is, `.(A, B)` or `.(A, T...)`
    AstType* bundleReference(const ExternType& etv, const BundleShape& bundle)
    {
        std::vector<TypePackId> rest;
        if (bundle.rest)
            rest.push_back(*bundle.rest);
        AstArray<AstTypeOrPack> parameters = writeArguments(&etv, bundle.head, rest);

        char* name = allocateString(*allocator, etv.name);
        AstTypeReference* reference =
            allocator->alloc<AstTypeReference>(Location(), AstName{"bundle"}, AstName{name}, std::nullopt, Location(), true, parameters);
        reference->fromDotPositional = true;
        return reference;
    }

    AstType* operator()(const ExternType& etv)
    {
        RecursionCounter counter(&count);

        char* name = allocateString(*allocator, etv.name);

        if (!options.expandExternTypeProps || hasSeen(&etv) || count > 1)
            return externTypeReference(etv, name);

        AstArray<AstTableProp> props;
        props.size = countPropEntries(etv.props());
        props.data = static_cast<AstTableProp*>(allocator->allocate(sizeof(AstTableProp) * props.size));

        int idx = 0;
        for (const auto& [propName, prop] : etv.props())
        {
            char* name = allocateString(*allocator, propName);

            if (prop.isShared())
            {
                constructProp(&props.data[idx++], AstName(name), Luau::visit(*this, (*prop.readTy)->ty), AstTableAccess::ReadWrite);
            }
            else
            {
                if (prop.readTy)
                {
                    constructProp(&props.data[idx++], AstName(name), Luau::visit(*this, (*prop.readTy)->ty), AstTableAccess::Read);
                }

                if (prop.writeTy)
                {
                    constructProp(&props.data[idx++], AstName(name), Luau::visit(*this, (*prop.writeTy)->ty), AstTableAccess::Write);
                }
            }
        }

        LUAU_ASSERT(size_t(idx) == props.size);

        AstTableIndexer* indexer = nullptr;
        if (etv.indexer)
        {
            RecursionCounter counter(&count);

            indexer = allocator->alloc<AstTableIndexer>();
            indexer->indexType = Luau::visit(*this, etv.indexer->indexType->ty);
            indexer->resultType = Luau::visit(*this, etv.indexer->indexResultType->ty);
        }

        return allocator->alloc<AstTypeTable>(Location(), props, indexer);
    }

    AstType* operator()(const FunctionType& ftv)
    {
        RecursionCounter counter(&count);

        if (hasSeen(&ftv))
        {
            AstType* reference = aliasReference(ftv);
            return reference ? reference : cycle("<Cycle>");
        }

        const size_t markersBefore = markers;
        const size_t outerGenericNames = genericNames.size();

        AstArray<AstGenericType*> generics;
        generics.size = ftv.generics.size();
        generics.data = static_cast<AstGenericType**>(allocator->allocate(sizeof(AstGenericType) * generics.size));
        size_t numGenerics = 0;
        // Luwu: `follow` backported from upstream 0.736. A generalized function's generic list can
        // hold a bound type, which `get` asserts on and release builds read as garbage.
        for (auto it = ftv.generics.begin(); it != ftv.generics.end(); ++it)
        {
            if (auto gtv = get<GenericType>(follow(*it)))
            {
                generics.data[numGenerics++] = allocator->alloc<AstGenericType>(Location(), AstName(gtv->name.c_str()), nullptr);
                genericNames.push_back(gtv->name);
            }
        }

        AstArray<AstGenericTypePack*> genericPacks;
        genericPacks.size = ftv.genericPacks.size();
        genericPacks.data = static_cast<AstGenericTypePack**>(allocator->allocate(sizeof(AstGenericTypePack) * genericPacks.size));
        size_t numGenericPacks = 0;
        for (auto it = ftv.genericPacks.begin(); it != ftv.genericPacks.end(); ++it)
        {
            if (auto gtv = get<GenericTypePack>(follow(*it)))
                genericPacks.data[numGenericPacks++] = allocator->alloc<AstGenericTypePack>(Location(), AstName(gtv->name.c_str()), nullptr);
        }

        AstArray<AstType*> argTypes;
        const auto& [argVector, argTail] = flatten(ftv.argTypes);
        argTypes.size = argVector.size();
        argTypes.data = static_cast<AstType**>(allocator->allocate(sizeof(AstType*) * argTypes.size));
        for (size_t i = 0; i < argTypes.size; ++i)
        {
            RecursionCounter counter(&count);

            argTypes.data[i] = Luau::visit(*this, (argVector[i])->ty);
        }

        AstTypePack* argTailAnnotation = nullptr;
        if (argTail)
            argTailAnnotation = rehydrate(*argTail);

        AstArray<std::optional<AstArgumentName>> argNames;
        argNames.size = ftv.argNames.size();
        argNames.data = static_cast<std::optional<AstArgumentName>*>(allocator->allocate(sizeof(std::optional<AstArgumentName>) * argNames.size));
        size_t i = 0;
        for (const auto& el : ftv.argNames)
        {
            std::optional<AstArgumentName>* arg = &argNames.data[i++];

            if (el)
                new (arg) std::optional<AstArgumentName>(AstArgumentName(AstName(el->name.c_str()), Location()));
            else
                new (arg) std::optional<AstArgumentName>();
        }

        AstArray<AstType*> returnTypes;
        const auto& [retVector, retTail] = flatten(ftv.retTypes);
        returnTypes.size = retVector.size();
        returnTypes.data = static_cast<AstType**>(allocator->allocate(sizeof(AstType*) * returnTypes.size));
        for (size_t i = 0; i < returnTypes.size; ++i)
        {
            RecursionCounter counter(&count);

            returnTypes.data[i] = Luau::visit(*this, (retVector[i])->ty);
        }

        AstTypePack* retTailAnnotation = nullptr;
        if (retTail)
            retTailAnnotation = rehydrate(*retTail);

        auto returnAnnotation = allocator->alloc<AstTypePackExplicit>(Location(), AstTypeList{returnTypes, retTailAnnotation});
        AstType* written = allocator->alloc<AstTypeFunction>(
            Location(), generics, genericPacks, AstTypeList{argTypes, argTailAnnotation}, argNames, returnAnnotation
        );
        genericNames.resize(outerGenericNames);
        return withoutMarkers(ftv, written, markersBefore);
    }
    AstType* operator()(const ErrorType&)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("Unifiable<Error>"), std::nullopt, Location());
    }
    AstType* operator()(const GenericType& gtv)
    {
        return allocator->alloc<AstTypeReference>(
            Location(), std::nullopt, AstName(getName(allocator, syntheticNames, gtv)), std::nullopt, Location()
        );
    }
    AstType* operator()(const Unifiable::Bound<TypeId>& bound)
    {
        return Luau::visit(*this, bound.boundTo->ty);
    }
    AstType* operator()(const FreeType& ft)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("free"), std::nullopt, Location());
    }
    AstType* operator()(const UnionType& uv)
    {
        if (!writing.insert(&uv).second)
        {
            AstType* reference = aliasReference(uv);
            return reference ? reference : cycle();
        }

        const size_t markersBefore = markers;

        AstArray<AstType*> unionTypes;
        unionTypes.size = uv.options.size();
        unionTypes.data = static_cast<AstType**>(allocator->allocate(sizeof(AstType*) * unionTypes.size));
        for (size_t i = 0; i < unionTypes.size; ++i)
        {
            unionTypes.data[i] = Luau::visit(*this, uv.options[i]->ty);
        }
        AstType* result = withoutMarkers(uv, allocator->alloc<AstTypeUnion>(Location(), unionTypes), markersBefore);
        writing.erase(&uv);
        return result;
    }
    AstType* operator()(const IntersectionType& uv)
    {
        if (!writing.insert(&uv).second)
        {
            AstType* reference = aliasReference(uv);
            return reference ? reference : cycle();
        }

        const size_t markersBefore = markers;

        AstArray<AstType*> intersectionTypes;
        intersectionTypes.size = uv.parts.size();
        intersectionTypes.data = static_cast<AstType**>(allocator->allocate(sizeof(AstType*) * intersectionTypes.size));
        for (size_t i = 0; i < intersectionTypes.size; ++i)
        {
            intersectionTypes.data[i] = Luau::visit(*this, uv.parts[i]->ty);
        }
        AstType* result = withoutMarkers(uv, allocator->alloc<AstTypeIntersection>(Location(), intersectionTypes), markersBefore);
        writing.erase(&uv);
        return result;
    }
    AstType* operator()(const LazyType& ltv)
    {
        if (TypeId unwrapped = ltv.unwrapped.load())
            return Luau::visit(*this, unwrapped->ty);

        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("<Lazy?>"), std::nullopt, Location());
    }
    AstType* operator()(const UnknownType& ttv)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName{"unknown"}, std::nullopt, Location());
    }
    AstType* operator()(const NeverType& ttv)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName{"never"}, std::nullopt, Location());
    }
    AstType* operator()(const NegationType& ntv)
    {
        if (!writing.insert(&ntv).second)
            return cycle();

        AstArray<AstTypeOrPack> params;
        params.size = 1;
        params.data = static_cast<AstTypeOrPack*>(allocator->allocate(sizeof(AstTypeOrPack)));
        params.data[0] = AstTypeOrPack{Luau::visit(*this, ntv.ty->ty), nullptr};
        writing.erase(&ntv);

        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName("negate"), std::nullopt, Location(), true, params);
    }
    AstType* operator()(const TypeFunctionInstanceType& tfit)
    {
        return allocator->alloc<AstTypeReference>(Location(), std::nullopt, AstName{tfit.function->name.c_str()}, std::nullopt, Location());
    }

private:
    Allocator* allocator;
    SyntheticNames* syntheticNames;
    const TypeRehydrationOptions& options;
};

class TypePackRehydrationVisitor
{
public:
    TypePackRehydrationVisitor(Allocator* allocator, SyntheticNames* syntheticNames, TypeRehydrationVisitor* typeVisitor)
        : allocator(allocator)
        , syntheticNames(syntheticNames)
        , typeVisitor(typeVisitor)
    {
        LUAU_ASSERT(allocator);
        LUAU_ASSERT(syntheticNames);
        LUAU_ASSERT(typeVisitor);
    }

    AstTypePack* operator()(const BoundTypePack& btp) const
    {
        return Luau::visit(*this, btp.boundTo->ty);
    }

    AstTypePack* operator()(const BlockedTypePack& btp) const
    {
        return allocator->alloc<AstTypePackGeneric>(Location(), AstName("*blocked*"));
    }

    AstTypePack* operator()(const TypePack& tp) const
    {
        AstArray<AstType*> head;
        head.size = tp.head.size();
        head.data = static_cast<AstType**>(allocator->allocate(sizeof(AstType*) * tp.head.size()));

        for (size_t i = 0; i < tp.head.size(); i++)
            head.data[i] = Luau::visit(*typeVisitor, tp.head[i]->ty);

        AstTypePack* tail = nullptr;

        if (tp.tail)
            tail = Luau::visit(*this, (*tp.tail)->ty);

        return allocator->alloc<AstTypePackExplicit>(Location(), AstTypeList{head, tail});
    }

    AstTypePack* operator()(const VariadicTypePack& vtp) const
    {
        if (vtp.hidden)
            return nullptr;

        return allocator->alloc<AstTypePackVariadic>(Location(), Luau::visit(*typeVisitor, vtp.ty->ty));
    }

    AstTypePack* operator()(const GenericTypePack& gtp) const
    {
        return allocator->alloc<AstTypePackGeneric>(Location(), AstName(getName(allocator, syntheticNames, gtp)));
    }

    AstTypePack* operator()(const FreeTypePack& gtp) const
    {
        return allocator->alloc<AstTypePackGeneric>(Location(), AstName("free"));
    }

    AstTypePack* operator()(const ErrorTypePack&) const
    {
        return allocator->alloc<AstTypePackGeneric>(Location(), AstName("Unifiable<Error>"));
    }

    AstTypePack* operator()(const TypeFunctionInstanceTypePack& tfitp) const
    {
        return allocator->alloc<AstTypePackGeneric>(Location(), AstName(tfitp.function->name.c_str()));
    }

private:
    Allocator* allocator;
    SyntheticNames* syntheticNames;
    TypeRehydrationVisitor* typeVisitor;
};

AstTypePack* TypeRehydrationVisitor::rehydrate(TypePackId tp)
{
    TypePackRehydrationVisitor tprv(allocator, syntheticNames, this);
    return Luau::visit(tprv, tp->ty);
}

class TypeAttacher : public AstVisitor
{
public:
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // annotations are written into the code as written, not into the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    TypeAttacher(Module& checker, Luau::Allocator* alloc)
        : module(checker)
        , allocator(alloc)
    {
    }
    ScopePtr getScope(const Location& loc)
    {
        Location scopeLocation;
        ScopePtr scope = nullptr;
        for (const auto& s : module.scopes)
        {
            if (s.first.encloses(loc))
            {
                if (!scope || scopeLocation.encloses(s.first))
                {
                    scopeLocation = s.first;
                    scope = s.second;
                }
            }
        }

        return scope;
    }

    TypeRehydrationOptions optionsFor(const Scope* scope, Position position)
    {
        TypeRehydrationOptions options;
        if (scope)
            options.site = TypeAnnotationSite{scope, position};
        return options;
    }

    AstType* typeAst(TypeId type, const TypeRehydrationOptions& options)
    {
        return Luau::visit(TypeRehydrationVisitor(allocator, &syntheticNames, options), type->ty);
    }

    AstArray<Luau::AstType*> typeAstPack(TypePackId type, const TypeRehydrationOptions& options)
    {
        const auto& [v, tail] = flatten(type);

        AstArray<AstType*> result;
        result.size = v.size();
        result.data = static_cast<AstType**>(allocator->allocate(sizeof(AstType*) * v.size()));
        for (size_t i = 0; i < v.size(); ++i)
        {
            result.data[i] = typeAst(v[i], options);
        }
        return result;
    }

    bool visit(AstStatLocal* al) override
    {
        for (size_t i = 0; i < al->vars.size; ++i)
        {
            visitLocal(al->vars.data[i]);
        }
        return true;
    }

    virtual bool visitLocal(AstLocal* local)
    {
        if (local->annotation || leftUnannotated.count(local))
            return true;

        ScopePtr scope = getScope(local->location);
        if (!scope)
            return true;

        std::optional<TypeId> type = scope->lookup(local);
        if (!type)
            return true;

        const TypeRehydrationOptions options = optionsFor(scope.get(), local->location.begin);
        TypeRehydrationVisitor visitor(allocator, &syntheticNames, options);
        AstType* annotation = Luau::visit(visitor, (*type)->ty);

        // The annotation of `local B = require(...)` can't use the types of `B`. When the module's type mentions a
        // recursive alias, no annotation for it parses. The `require` already gives `B` its type.
        if (visitor.wroteCycleMarker() && scope->importedTypeBindings.count(local->name.value))
            leftUnannotated.insert(local);
        else
            local->annotation = annotation;
        return true;
    }

    bool visit(AstExprLocal* al) override
    {
        return visitLocal(al->local);
    }

    bool visit(AstStatFor* stat) override
    {
        visitLocal(stat->var);
        return true;
    }

    bool visit(AstStatForIn* stat) override
    {
        for (size_t i = 0; i < stat->vars.size; ++i)
            visitLocal(stat->vars.data[i]);
        return true;
    }

    bool visit(AstExprFunction* fn) override
    {
        // TODO: add generics if the inferred type of the function is generic CLI-39908
        for (size_t i = 0; i < fn->args.size; ++i)
        {
            AstLocal* arg = fn->args.data[i];
            visitLocal(arg);
        }

        if (!fn->returnAnnotation)
        {
            if (auto result = getScope(fn->body->location))
            {
                TypePackId ret = result->returnType;

                // The return annotation can't name an alias that the body declares. Its names resolve outside the body.
                ScopePtr signatureScope = getScope(fn->location);
                const TypeRehydrationOptions options = optionsFor(signatureScope.get(), fn->body->location.begin);

                AstTypePack* variadicAnnotation = nullptr;
                const auto& [v, tail] = flatten(ret);

                if (tail)
                    variadicAnnotation = TypeRehydrationVisitor(allocator, &syntheticNames, options).rehydrate(*tail);

                fn->returnAnnotation = allocator->alloc<AstTypePackExplicit>(Location(), AstTypeList{typeAstPack(ret, options), variadicAnnotation});
            }
        }

        return true;
    }

private:
    Module& module;
    Allocator* allocator;
    SyntheticNames syntheticNames;

    // Locals that visitLocal decided to leave without an annotation. It runs again at each use of a local.
    std::unordered_set<const AstLocal*> leftUnannotated;
};

void attachTypeData(SourceModule& source, Module& result)
{
    TypeAttacher ta(result, source.allocator.get());
    source.root->visit(&ta);
}

AstType* rehydrateAnnotation(TypeId type, Allocator* allocator, const TypeRehydrationOptions& options)
{
    SyntheticNames syntheticNames;
    return Luau::visit(TypeRehydrationVisitor(allocator, &syntheticNames, options), type->ty);
}

} // namespace Luau
