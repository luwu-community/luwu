// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Type.h"

#include "Luau/BuiltinDefinitions.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/Common.h"
#include "Luau/StructuralTypeEquality.h"
#include "Luau/DenseHash.h"
#include "Luau/Error.h"
#include "Luau/IntegerModes.h"
#include "Luau/RecursionCounter.h"
#include "Luau/StringUtils.h"
#include "Luau/ToString.h"
#include "Luau/TypeArena.h"
#include "Luau/TypeFunction.h"
#include "Luau/TypeInfer.h"
#include "Luau/TypePack.h"
#include "Luau/VecDeque.h"
#include "Luau/VisitType.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

LUAU_FASTFLAG(DebugLuauFreezeArena)

LUAU_FASTINTVARIABLE(LuauTypeMaximumStringifierLength, 500)
LUAU_FASTINTVARIABLE(LuauTableTypeMaximumStringifierLength, 0)
LUAU_FASTINT(LuauTypeInferRecursionLimit)
LUAU_FASTFLAG(LuauInstantiateInSubtyping)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuTags)

namespace Luau
{

// LUAU_NOINLINE prevents unwrapLazy from being inlined into advance below; advance is important to keep inlineable
static LUAU_NOINLINE TypeId unwrapLazy(LazyType* ltv)
{
    TypeId unwrapped = ltv->unwrapped.load();

    if (unwrapped)
        return unwrapped;

    ltv->unwrap(*ltv);
    unwrapped = ltv->unwrapped.load();

    if (!unwrapped)
        throw InternalCompilerError("Lazy Type didn't fill in unwrapped type field");

    if (get<LazyType>(unwrapped))
        throw InternalCompilerError("Lazy Type cannot resolve to another Lazy Type");

    return unwrapped;
}

TypeId follow(TypeId t)
{
    return follow(t, FollowOption::Normal);
}

TypeId follow(TypeId t, FollowOption followOption)
{
    return follow(
        t,
        followOption,
        nullptr,
        [](const void*, TypeId t) -> TypeId
        {
            return t;
        }
    );
}

TypeId follow(TypeId t, const void* context, TypeId (*mapper)(const void*, TypeId))
{
    return follow(t, FollowOption::Normal, context, mapper);
}

TypeId follow(TypeId t, FollowOption followOption, const void* context, TypeId (*mapper)(const void*, TypeId))
{
    auto advance = [followOption, context, mapper](TypeId ty) -> std::optional<TypeId>
    {
        TypeId mapped = mapper(context, ty);

        if (auto btv = get<Unifiable::Bound<TypeId>>(mapped))
            return btv->boundTo;

        if (auto ttv = get<TableType>(mapped))
            return ttv->boundTo;

        if (auto ltv = getMutable<LazyType>(mapped); ltv && followOption != FollowOption::DisableLazyTypeThunks)
            return unwrapLazy(ltv);

        return std::nullopt;
    };

    TypeId cycleTester = t; // Null once we've determined that there is no cycle
    if (auto a = advance(cycleTester))
        cycleTester = *a;
    else
        return t;

    if (!advance(cycleTester)) // Short circuit traversal for the rather common case when advance(advance(t)) == null
        return cycleTester;

    while (true)
    {
        auto a1 = advance(t);
        if (a1)
            t = *a1;
        else
            return t;

        if (nullptr != cycleTester)
        {
            auto a2 = advance(cycleTester);
            if (a2)
            {
                auto a3 = advance(*a2);
                if (a3)
                    cycleTester = *a3;
                else
                    cycleTester = nullptr;
            }
            else
                cycleTester = nullptr;

            if (t == cycleTester)
                throw InternalCompilerError("Luau::follow detected a Type cycle!!");
        }
    }
}

std::vector<TypeId> flattenIntersection(TypeId ty)
{
    if (!get<IntersectionType>(follow(ty)))
        return {ty};

    std::unordered_set<TypeId> seen;
    VecDeque<TypeId> queue{ty};

    std::vector<TypeId> result;

    while (!queue.empty())
    {
        TypeId current = follow(queue.front());
        queue.pop_front();

        if (seen.find(current) != seen.end())
            continue;

        seen.insert(current);

        if (auto itv = get<IntersectionType>(current))
        {
            for (TypeId ty : itv->parts)
                queue.push_back(ty);
        }
        else
            result.push_back(current);
    }

    return result;
}

bool isPrim(TypeId ty, PrimitiveType::Type primType)
{
    auto p = get<PrimitiveType>(follow(ty));
    return p && p->type == primType;
}

bool isNil(TypeId ty)
{
    return isPrim(ty, PrimitiveType::NilType);
}

bool isBoolean(TypeId ty)
{
    if (isPrim(ty, PrimitiveType::Boolean) || get<BooleanSingleton>(get<SingletonType>(follow(ty))))
        return true;

    if (auto utv = get<UnionType>(follow(ty)))
        return std::all_of(begin(utv), end(utv), isBoolean);

    return false;
}

bool isNumber(TypeId ty)
{
    return isPrim(ty, PrimitiveType::Number);
}

bool isInteger(TypeId ty)
{
    return isPrim(ty, PrimitiveType::Integer);
}

// Returns true when ty is a subtype of string
bool isString(TypeId ty)
{
    ty = follow(ty);

    if (isPrim(ty, PrimitiveType::String) || get<StringSingleton>(get<SingletonType>(ty)))
        return true;

    if (auto utv = get<UnionType>(ty))
        return std::all_of(begin(utv), end(utv), isString);

    return false;
}

// Returns true when ty is a supertype of string
bool maybeString(TypeId ty)
{
    ty = follow(ty);

    if (isPrim(ty, PrimitiveType::String) || get<AnyType>(ty))
        return true;

    if (auto utv = get<UnionType>(ty))
        return std::any_of(begin(utv), end(utv), maybeString);

    return false;
}

bool isThread(TypeId ty)
{
    return isPrim(ty, PrimitiveType::Thread);
}

bool isBuffer(TypeId ty)
{
    return isPrim(ty, PrimitiveType::Buffer);
}

bool isNone(TypeId ty)
{
    return isPrim(ty, PrimitiveType::NoneType);
}

bool hasNoneVariant(TypeId ty)
{
    const ExternType* enumType = get<ExternType>(follow(ty));
    if (enumType && enumType->genericTemplate)
        enumType = get<ExternType>(follow(*enumType->genericTemplate));
    if (!enumType || !enumType->traitInfo)
        return false;

    const std::vector<TypeId>& variants = enumType->traitInfo->variants;
    return std::any_of(variants.begin(), variants.end(), isNone);
}

bool isOptional(TypeId ty)
{
    if (isNil(ty))
        return true;

    ty = follow(ty);

    if (get<AnyType>(ty) || get<UnknownType>(ty))
        return true;

    auto utv = get<UnionType>(ty);
    if (!utv)
        return false;

    return std::any_of(begin(utv), end(utv), isOptional);
}

// `answers` holds the types visited so far. An entry is false until the visit of that type ends, for types that contain
// themselves.
static bool mayBeNilOrNone(TypeId ty, DenseHashMap<TypeId, bool>& answers)
{
    ty = follow(ty);

    if (const bool* answer = answers.find(ty))
        return *answer;
    answers[ty] = false;

    auto partMayBeNilOrNone = [&answers](TypeId part)
    {
        return mayBeNilOrNone(part, answers);
    };

    bool result = isOptional(ty) || isNone(ty) || hasNoneVariant(ty);

    // Luwu: `~string` can be nil, and `~string & ~nil` can't
    if (const NegationType* negation = get<NegationType>(ty))
        result = !isOptional(negation->ty);
    else if (const IntersectionType* itv = get<IntersectionType>(ty))
        result = std::all_of(begin(itv), end(itv), partMayBeNilOrNone);
    else if (const UnionType* utv = get<UnionType>(ty); utv && !result)
        result = std::any_of(begin(utv), end(utv), partMayBeNilOrNone);

    answers[ty] = result;
    return result;
}

bool mayBeNilOrNone(TypeId ty)
{
    DenseHashMap<TypeId, bool> answers{nullptr};
    return mayBeNilOrNone(ty, answers);
}

bool isTableIntersection(TypeId ty)
{
    if (!get<IntersectionType>(follow(ty)))
        return false;

    std::vector<TypeId> parts = flattenIntersection(ty);
    return std::all_of(parts.begin(), parts.end(), getTableType);
}

bool isTableUnion(TypeId ty)
{
    const UnionType* ut = get<UnionType>(follow(ty));
    if (!ut)
        return false;

    return std::all_of(begin(ut), end(ut), getTableType);
}

bool isOverloadedFunction(TypeId ty)
{
    if (!get<IntersectionType>(follow(ty)))
        return false;

    auto isFunction = [](TypeId part) -> bool
    {
        return get<FunctionType>(part);
    };

    std::vector<TypeId> parts = flattenIntersection(ty);
    return std::all_of(parts.begin(), parts.end(), isFunction);
}

std::optional<TypeId> getMetatable(TypeId type, NotNull<BuiltinTypes> builtinTypes)
{
    type = follow(type);

    if (const MetatableType* mtType = get<MetatableType>(type))
        return mtType->metatable;
    else if (const ExternType* externType = get<ExternType>(type))
        return externType->metatable;
    else if (isString(type))
    {
        auto ptv = get<PrimitiveType>(builtinTypes->stringType);
        LUAU_ASSERT(ptv && ptv->metatable);
        return ptv->metatable;
    }
    else if (const IntersectionType* itv = get<IntersectionType>(type))
    {
        // Luwu: a value of an intersection is a value of every part, so a string part makes it a string: `string & ~"p"`,
        // what `x ~= "p"` leaves of a string
        for (TypeId part : itv)
        {
            if (isString(part))
                return getMetatable(part, builtinTypes);
        }
    }

    return std::nullopt;
}

const TableType* getTableType(TypeId type)
{
    type = follow(type);

    if (const TableType* ttv = get<TableType>(type))
        return ttv;
    else if (const MetatableType* mtv = get<MetatableType>(type))
        return get<TableType>(follow(mtv->table));
    else
        return nullptr;
}

TableType* getMutableTableType(TypeId type)
{
    return const_cast<TableType*>(getTableType(type));
}

const std::string* getName(TypeId type)
{
    type = follow(type);
    if (auto mtv = get<MetatableType>(type))
    {
        if (mtv->syntheticName)
            return &*mtv->syntheticName;
        type = follow(mtv->table);
    }

    if (auto ttv = get<TableType>(type))
    {
        if (ttv->name)
            return &*ttv->name;
        if (ttv->syntheticName)
            return &*ttv->syntheticName;
    }

    return nullptr;
}

std::optional<ModuleName> getDefinitionModuleName(TypeId type)
{
    type = follow(type);

    if (auto ttv = get<TableType>(type))
    {
        if (!ttv->definitionModuleName.empty())
            return ttv->definitionModuleName;
    }
    else if (auto ftv = get<FunctionType>(type))
    {
        if (ftv->definition)
            return ftv->definition->definitionModuleName;
    }
    else if (auto etv = get<ExternType>(type))
    {
        if (!etv->definitionModuleName.empty())
            return etv->definitionModuleName;
    }

    return std::nullopt;
}

bool isSubset(const UnionType& super, const UnionType& sub)
{
    std::unordered_set<TypeId> superTypes;

    for (TypeId id : super.options)
        superTypes.insert(id);

    for (TypeId id : sub.options)
    {
        if (superTypes.find(id) == superTypes.end())
            return false;
    }

    return true;
}
bool hasPrimitiveTypeInIntersection(TypeId ty, PrimitiveType::Type primTy)
{
    TypeId tf = follow(ty);
    if (isPrim(tf, primTy))
        return true;

    for (auto t : flattenIntersection(tf))
        return isPrim(follow(t), primTy);
    return false;
}
// When typechecking an assignment `x = e`, we typecheck `x:T` and `e:U`,
// then instantiate U if `isGeneric(U)` is true, and `maybeGeneric(T)` is false.
bool isGeneric(TypeId ty)
{
    LUAU_ASSERT(!FFlag::LuauInstantiateInSubtyping);

    ty = follow(ty);
    if (auto ftv = get<FunctionType>(ty))
        return ftv->generics.size() > 0 || ftv->genericPacks.size() > 0;
    else
        // TODO: recurse on type synonyms CLI-39914
        // TODO: recurse on table types CLI-39914
        return false;
}

bool maybeGeneric(TypeId ty)
{
    LUAU_ASSERT(!FFlag::LuauInstantiateInSubtyping);

    ty = follow(ty);

    if (get<FreeType>(ty))
        return true;

    if (auto ttv = get<TableType>(ty))
    {
        // TODO: recurse on table types CLI-39914
        (void)ttv;
        return true;
    }

    if (auto itv = get<IntersectionType>(ty))
    {
        return std::any_of(begin(itv), end(itv), maybeGeneric);
    }

    return isGeneric(ty);
}

bool maybeSingleton(TypeId ty)
{
    ty = follow(ty);
    if (get<SingletonType>(ty))
        return true;
    if (const UnionType* utv = get<UnionType>(ty))
        for (TypeId option : utv)
            if (get<SingletonType>(follow(option)))
                return true;
    if (const IntersectionType* itv = get<IntersectionType>(ty))
        for (TypeId part : itv)
            if (maybeSingleton(part)) // will i regret this?
                return true;
    if (const TypeFunctionInstanceType* tfit = get<TypeFunctionInstanceType>(ty))
        if (tfit->function->name == "keyof" || tfit->function->name == "rawkeyof")
            return true;
    return false;
}

bool hasLength(TypeId ty, DenseHashSet<TypeId>& seen, int* recursionCount)
{
    RecursionLimiter _rl("Type::hasLength", recursionCount, FInt::LuauTypeInferRecursionLimit);

    ty = follow(ty);

    if (seen.contains(ty))
        return true;

    if (isString(ty) || isPrim(ty, PrimitiveType::Table) || get<AnyType>(ty) || get<TableType>(ty) || get<MetatableType>(ty))
        return true;

    // Luwu: an extern type with a `__len` metamethod has a length, so `#` works on a union of bundles or on a generic
    // narrowed to one (`T & .(...unknown)`). Upstream only counts tables and strings here: a lone extern type's `__len`
    // is found before this is asked.
    if (const ExternType* etv = get<ExternType>(ty); etv && etv->metatable)
    {
        const TableType* metatable = get<TableType>(follow(*etv->metatable));
        if (metatable && metatable->props.count("__len"))
            return true;
    }

    // Luwu: a refined generic stays `intersect<T, X>` until `T` is known, and has a length when a part has one
    if (const TypeFunctionInstanceType* instance = get<TypeFunctionInstanceType>(ty); instance && instance->function->name == "intersect")
    {
        seen.insert(ty);
        for (TypeId part : instance->typeArguments)
        {
            if (hasLength(part, seen, recursionCount))
                return true;
        }
        return false;
    }

    if (auto uty = get<UnionType>(ty))
    {
        seen.insert(ty);

        for (TypeId part : uty->options)
        {
            if (!hasLength(part, seen, recursionCount))
                return false;
        }

        return true;
    }

    if (auto ity = get<IntersectionType>(ty))
    {
        seen.insert(ty);

        for (TypeId part : ity->parts)
        {
            if (hasLength(part, seen, recursionCount))
                return true;
        }

        return false;
    }

    return false;
}

// New constructors
FreeType::FreeType(TypeLevel level, TypeId lowerBound, TypeId upperBound)
    : index(Unifiable::freshIndex())
    , level(level)
    , lowerBound(lowerBound)
    , upperBound(upperBound)
{
}

FreeType::FreeType(Scope* scope, TypeId lowerBound, TypeId upperBound, Polarity polarity)
    : index(Unifiable::freshIndex())
    , scope(scope)
    , lowerBound(lowerBound)
    , upperBound(upperBound)
    , polarity(polarity)
{
}

FreeType::FreeType(Scope* scope, TypeLevel level, TypeId lowerBound, TypeId upperBound)
    : index(Unifiable::freshIndex())
    , level(level)
    , scope(scope)
    , lowerBound(lowerBound)
    , upperBound(upperBound)
{
}

GenericType::GenericType()
    : index(Unifiable::freshIndex())
    , name("g" + std::to_string(index))
{
}

GenericType::GenericType(TypeLevel level)
    : index(Unifiable::freshIndex())
    , level(level)
    , name("g" + std::to_string(index))
{
}

GenericType::GenericType(const Name& name, Polarity polarity)
    : index(Unifiable::freshIndex())
    , name(name)
    , explicitName(true)
    , polarity(polarity)
{
}

GenericType::GenericType(Scope* scope, Polarity polarity)
    : index(Unifiable::freshIndex())
    , scope(scope)
    , polarity(polarity)
{
}

GenericType::GenericType(TypeLevel level, const Name& name)
    : index(Unifiable::freshIndex())
    , level(level)
    , name(name)
    , explicitName(true)
{
}

GenericType::GenericType(Scope* scope, const Name& name)
    : index(Unifiable::freshIndex())
    , scope(scope)
    , name(name)
    , explicitName(true)
{
}

GenericType::GenericType(Scope* scope, Name name, Polarity polarity)
    : index(Unifiable::freshIndex())
    , scope(scope)
    , name(std::move(name))
    , explicitName(true)
    , polarity(polarity)
{
}


BlockedType::BlockedType()
    : index(Unifiable::freshIndex())
{
}

const Constraint* BlockedType::getOwner() const
{
    return owner;
}

void BlockedType::setOwner(const Constraint* newOwner)
{
    LUAU_ASSERT(owner == nullptr);

    if (owner != nullptr)
        return;

    owner = newOwner;
}

void BlockedType::replaceOwner(const Constraint* newOwner)
{
    owner = newOwner;
}

PendingExpansionType::PendingExpansionType(
    std::optional<AstName> prefix,
    AstName name,
    std::vector<TypeId> typeArguments,
    std::vector<TypePackId> packArguments
)
    : prefix(prefix)
    , name(name)
    , typeArguments(std::move(typeArguments))
    , packArguments(std::move(packArguments))
    , index(++nextIndex)
{
}

std::atomic<size_t> PendingExpansionType::nextIndex{0};

FunctionType::FunctionType(TypePackId argTypes, TypePackId retTypes, std::optional<FunctionDefinition> defn, bool hasSelf)
    : definition(std::move(defn))
    , argTypes(argTypes)
    , retTypes(retTypes)
    , hasSelf(hasSelf)
{
}

FunctionType::FunctionType(TypeLevel level, TypePackId argTypes, TypePackId retTypes, std::optional<FunctionDefinition> defn, bool hasSelf)
    : definition(std::move(defn))
    , level(level)
    , argTypes(argTypes)
    , retTypes(retTypes)
    , hasSelf(hasSelf)
{
}

FunctionType::FunctionType(
    std::vector<TypeId> generics,
    std::vector<TypePackId> genericPacks,
    TypePackId argTypes,
    TypePackId retTypes,
    std::optional<FunctionDefinition> defn,
    bool hasSelf
)
    : definition(std::move(defn))
    , generics(std::move(generics))
    , genericPacks(std::move(genericPacks))
    , argTypes(argTypes)
    , retTypes(retTypes)
    , hasSelf(hasSelf)
{
}

FunctionType::FunctionType(
    TypeLevel level,
    std::vector<TypeId> generics,
    std::vector<TypePackId> genericPacks,
    TypePackId argTypes,
    TypePackId retTypes,
    std::optional<FunctionDefinition> defn,
    bool hasSelf
)
    : definition(std::move(defn))
    , generics(std::move(generics))
    , genericPacks(std::move(genericPacks))
    , level(level)
    , argTypes(argTypes)
    , retTypes(retTypes)
    , hasSelf(hasSelf)
{
}

Property::Property() {}

Property::Property(
    TypeId readTy,
    bool deprecated,
    const std::string& deprecatedSuggestion,
    std::optional<Location> location,
    const Tags& tags,
    const std::optional<std::string>& documentationSymbol,
    std::optional<Location> typeLocation
)
    : deprecated(deprecated)
    , deprecatedSuggestion(deprecatedSuggestion)
    , location(location)
    , typeLocation(typeLocation)
    , tags(tags)
    , documentationSymbol(documentationSymbol)
    , readTy(readTy)
    , writeTy(readTy)
{
}

Property Property::readonly(TypeId ty)
{
    Property p;
    p.readTy = ty;
    return p;
}

Property Property::writeonly(TypeId ty)
{
    Property p;
    p.writeTy = ty;
    return p;
}

Property Property::rw(TypeId ty)
{
    return Property::rw(ty, ty);
}

Property Property::rw(TypeId read, TypeId write)
{
    Property p;
    p.readTy = read;
    p.writeTy = write;
    return p;
}

Property Property::create(std::optional<TypeId> read, std::optional<TypeId> write)
{
    if (read && !write)
        return Property::readonly(*read);
    else if (!read && write)
        return Property::writeonly(*write);
    else
    {
        LUAU_ASSERT(read && write);
        return Property::rw(*read, *write);
    }
}

TypeId Property::type_DEPRECATED() const
{
    LUAU_ASSERT(readTy);
    return *readTy;
}

void Property::setType(TypeId ty)
{
    readTy = ty;
    writeTy = ty;
}

void Property::makeShared()
{
    if (writeTy)
        writeTy = readTy;
}

bool Property::isShared() const
{
    return readTy && writeTy && readTy == writeTy;
}

bool Property::isReadOnly() const
{
    return readTy && !writeTy;
}

bool Property::isWriteOnly() const
{
    return !readTy && writeTy;
}

bool Property::isReadWrite() const
{
    return readTy && writeTy;
}

TableType::TableType(TableState state, TypeLevel level, Scope* scope)
    : state(state)
    , level(level)
    , scope(scope)
{
}

TableType::TableType(const Props& props, const std::optional<TableIndexer>& indexer, TypeLevel level, TableState state)
    : props(props)
    , indexer(indexer)
    , state(state)
    , level(level)
{
}

TableType::TableType(const Props& props, const std::optional<TableIndexer>& indexer, TypeLevel level, Scope* scope, TableState state)
    : props(props)
    , indexer(indexer)
    , state(state)
    , level(level)
    , scope(scope)
{
}

Type* asMutable(TypeId ty)
{
    return const_cast<Type*>(ty);
}

bool Type::operator==(const Type& rhs) const
{
    SeenSet seen;
    return areEqual(seen, *this, rhs);
}

bool Type::operator!=(const Type& rhs) const
{
    SeenSet seen;
    return !areEqual(seen, *this, rhs);
}

Type& Type::operator=(const TypeVariant& rhs)
{
    ty = rhs;
    return *this;
}

Type& Type::operator=(TypeVariant&& rhs)
{
    ty = std::move(rhs);
    return *this;
}

Type& Type::operator=(const Type& rhs)
{
    LUAU_ASSERT(owningArena == rhs.owningArena);
    LUAU_ASSERT(!rhs.persistent);

    reassign(rhs);

    return *this;
}

Type Type::clone() const
{
    return *this;
}

TypeId makeFunction(
    TypeArena& arena,
    std::optional<TypeId> selfType,
    std::initializer_list<TypeId> generics,
    std::initializer_list<TypePackId> genericPacks,
    std::initializer_list<TypeId> paramTypes,
    std::initializer_list<std::string> paramNames,
    std::initializer_list<TypeId> retTypes
);

TypeId makeStringMetatable(NotNull<BuiltinTypes> builtinTypes, SolverMode mode); // BuiltinDefinitions.cpp

BuiltinTypes::BuiltinTypes()
    : arena(new TypeArena)
    , debugFreezeArena(FFlag::DebugLuauFreezeArena)
    , typeFunctions(std::make_unique<BuiltinTypeFunctions>())
    , nilType(arena->addType(Type{PrimitiveType{PrimitiveType::NilType}, /*persistent*/ true}))
    , numberType(arena->addType(Type{PrimitiveType{PrimitiveType::Number}, /*persistent*/ true}))
    , integerType(arena->addType(Type{PrimitiveType{PrimitiveType::Integer}, /*persistent*/ true}))
    , stringType(arena->addType(Type{PrimitiveType{PrimitiveType::String}, /*persistent*/ true}))
    , booleanType(arena->addType(Type{PrimitiveType{PrimitiveType::Boolean}, /*persistent*/ true}))
    , threadType(arena->addType(Type{PrimitiveType{PrimitiveType::Thread}, /*persistent*/ true}))
    , bufferType(arena->addType(Type{PrimitiveType{PrimitiveType::Buffer}, /*persistent*/ true}))
    , noneType(arena->addType(Type{PrimitiveType{PrimitiveType::NoneType}, /*persistent*/ true}))
    , functionType(arena->addType(Type{PrimitiveType{PrimitiveType::Function}, /*persistent*/ true}))
    , externType(arena->addType(Type{ExternType{"userdata", {}, std::nullopt, std::nullopt, {}, {}, {}, {}}, /*persistent*/ true}))
    , objectType(arena->addType(Type{ExternType{"object", {}, std::nullopt, std::nullopt, {}, {}, {}, {}}, /*persistent*/ true}))
    , tagType(arena->addType(Type{ExternType{"tag", {}, std::nullopt, std::nullopt, {}, {}, {}, {}}, /*persistent*/ true}))
    , classType(arena->addType(Type{ExternType{"class", {}, std::nullopt, std::nullopt, {}, {}, {}, {}}, /*persistent*/ true}))
    , traitType(arena->addType(Type{ExternType{"trait", {}, std::nullopt, std::nullopt, {}, {}, {}, {}}, /*persistent*/ true}))
    , vectorType(arena->addType(Type{ExternType{"vector", {}, std::nullopt, std::nullopt, {}, {}, {}, {}}, /*persistent*/ true}))
    , tableType(arena->addType(Type{PrimitiveType{PrimitiveType::Table}, /*persistent*/ true}))
    , emptyTableType(arena->addType(Type{TableType{TableState::Sealed, TypeLevel{}, nullptr}, /*persistent*/ true}))
    , trueType(arena->addType(Type{SingletonType{BooleanSingleton{true}}, /*persistent*/ true}))
    , falseType(arena->addType(Type{SingletonType{BooleanSingleton{false}}, /*persistent*/ true}))
    , anyType(arena->addType(Type{AnyType{}, /*persistent*/ true}))
    , unknownType(arena->addType(Type{UnknownType{}, /*persistent*/ true}))
    , weakUnknownType(arena->addType(Type{UnknownType{}, /*persistent*/ true}))
    , neverType(arena->addType(Type{NeverType{}, /*persistent*/ true}))
    , errorType(arena->addType(Type{ErrorType{}, /*persistent*/ true}))
    , noRefineType(arena->addType(Type{NoRefineType{}, /*persistent*/ true}))
    , falsyType(arena->addType(Type{UnionType{{falseType, nilType, noneType}}, /*persistent*/ true}))
    , truthyType(arena->addType(Type{NegationType{falsyType}, /*persistent*/ true}))
    , notNilType(arena->addType(Type{NegationType{nilType}, /*persistent*/ true}))
    , optionalNumberType(arena->addType(Type{UnionType{{numberType, nilType}}, /*persistent*/ true}))
    , optionalStringType(arena->addType(Type{UnionType{{stringType, nilType}}, /*persistent*/ true}))
    , emptyTypePack(arena->addTypePack(TypePackVar{TypePack{{}}, /*persistent*/ true}))
    , anyTypePack(arena->addTypePack(TypePackVar{VariadicTypePack{anyType}, /*persistent*/ true}))
    , unknownTypePack(arena->addTypePack(TypePackVar{VariadicTypePack{unknownType}, /*persistent*/ true}))
    , neverTypePack(arena->addTypePack(TypePackVar{VariadicTypePack{neverType}, /*persistent*/ true}))
    , uninhabitableTypePack(arena->addTypePack(TypePackVar{TypePack{{neverType}, neverTypePack}, /*persistent*/ true}))
    , errorTypePack(arena->addTypePack(TypePackVar{ErrorTypePack{}, /*persistent*/ true}))
{
    std::vector<TypeId> modeNames;
    for (int mode = 0; mode < kIntegerModeCount; ++mode)
    {
        integerModeNames[mode] = arena->addType(Type{SingletonType{StringSingleton{integerModeName(IntegerMode(mode))}}, /*persistent*/ true});
        PrimitiveType modeType{PrimitiveType::Integer};
        modeType.mode = integerModeNames[mode];
        integerModeTypes[mode] = arena->addType(Type{std::move(modeType), /*persistent*/ true});
        modeNames.push_back(integerModeNames[mode]);
    }
    everyIntegerModeName = arena->addType(Type{UnionType{std::move(modeNames)}, /*persistent*/ true});

    freeze(*arena);
}

BuiltinTypes::~BuiltinTypes()
{
    // Destroy the arena with the same memory management flags it was created with
    bool prevFlag = FFlag::DebugLuauFreezeArena;
    FFlag::DebugLuauFreezeArena.value = debugFreezeArena;

    unfreeze(*arena);
    arena.reset(nullptr);

    FFlag::DebugLuauFreezeArena.value = prevFlag;
}

TypeId BuiltinTypes::errorRecoveryType(TypeId guess) const
{
    return guess;
}

TypePackId BuiltinTypes::errorRecoveryTypePack(TypePackId guess) const
{
    return guess;
}

BuiltinTypes::NominalRoots BuiltinTypes::nominalRoots() const
{
    // Luwu Traits (rfcs/classes/traits.md): no value is a trait without traits, so `trait` stays out of the top. Luwu
    // Tags (rfcs/tags.md): the same goes for `tag`.
    NominalRoots roots{{externType, classType, objectType, vectorType}, 4};
    if (FFlag::LuwuClasses && FFlag::LuwuTraits)
        roots.roots[roots.count++] = traitType;
    if (FFlag::LuwuClasses && FFlag::DebugLuwuTags)
        roots.roots[roots.count++] = tagType;
    return roots;
}

// A nominal type's root is its parent's root (or the parent itself, if the
// parent is a root). A parentless type is its own root, represented as nullopt.
static std::optional<TypeId> deriveNominalRoot(std::optional<TypeId> parent)
{
    if (!parent)
        return std::nullopt;

    // Every constructor that passes a parent has already checked it is an extern type (a superclass
    // that isn't one is reported and never reaches here), and nothing re-derives `root` if `parent`
    // is set later.
    const ExternType* parentEtv = get<ExternType>(follow(*parent));
    LUAU_ASSERT(parentEtv);
    if (parentEtv)
        return parentEtv->root.value_or(*parent);

    return std::nullopt;
}

ExternType::ExternType(
    Name name,
    Props props,
    std::optional<TypeId> parent,
    std::optional<TypeId> metatable,
    Tags tags,
    std::shared_ptr<ClassUserData> userData,
    ModuleName definitionModuleName,
    std::optional<Location> definitionLocation
)
    : name(std::move(name))
    , memberStorage(std::move(props))
    , parent(parent)
    , root(deriveNominalRoot(parent))
    , metatable(metatable)
    , tags(std::move(tags))
    , userData(std::move(userData))
    , definitionModuleName(std::move(definitionModuleName))
    , definitionLocation(definitionLocation)
{
}

ExternType::ExternType(
    Name name,
    Props props,
    std::optional<TypeId> parent,
    std::optional<TypeId> metatable,
    Tags tags,
    std::shared_ptr<ClassUserData> userData,
    ModuleName definitionModuleName,
    std::optional<Location> definitionLocation,
    std::optional<TableIndexer> indexer
)
    : name(std::move(name))
    , memberStorage(std::move(props))
    , parent(parent)
    , root(deriveNominalRoot(parent))
    , metatable(metatable)
    , tags(std::move(tags))
    , userData(std::move(userData))
    , definitionModuleName(std::move(definitionModuleName))
    , definitionLocation(definitionLocation)
    , indexer(indexer)
{
}

ExternType::Props& ExternType::props()
{
    if (hasUnbuiltMembers())
        buildNominalMembers(*this);
    return memberStorage;
}

const ExternType::Props& ExternType::props() const
{
    if (hasUnbuiltMembers())
        buildNominalMembers(*this);
    return memberStorage;
}

bool ExternType::Member::hasModifiers(int wanted) const
{
    return (modifiers & wanted) == wanted;
}

bool ExternType::Member::isPlacedOn(Placement readers) const
{
    return placement.isPlacedOn(readers);
}

bool ExternType::Member::isField() const
{
    return kind == Kind::Field;
}

bool ExternType::Member::isObjectField() const
{
    return isField() && placement.isObjectsOnly() && !hasModifiers(Scoped);
}

bool ExternType::Member::isReadOnTagConstructors() const
{
    return isReadOnClassValues() || (takesClass && isPlacedOn(PlacementWord::Tags));
}

bool ExternType::Member::isReadOnClassValues() const
{
    bool onlyOperator = kind == Kind::Metamethod && takesSelf;
    return isPlacedOn(PlacementWord::Classes) && !onlyOperator;
}

bool ExternType::Member::isCopiedToTraits() const
{
    return isPlacedOn(PlacementWord::Traits) && !hasModifiers(Expected) && !hasModifiers(Scoped);
}

Property ExternType::Member::asReadOnTraits() const
{
    LUAU_ASSERT(prop.readTy);
    Property copy = Property::readonly(*prop.readTy);
    copy.location = prop.location;
    copy.isPrivate = prop.isPrivate;
    return copy;
}

ExternType::Member::ExpectedOf ExternType::Member::expectedOf() const
{
    bool byClass = expectTarget == AstClassExpectTarget::Class;
    bool byTrait = expectTarget == AstClassExpectTarget::Trait;

    if (!placement.isTraitAlone())
    {
        if (byClass)
            return ExpectedOf::Class;
        return byTrait ? ExpectedOf::Trait : ExpectedOf::ClassOrTrait;
    }

    if (isPlacedOn(PlacementWord::Traits))
        return ExpectedOf::ForTraits;
    if (byClass)
        return ExpectedOf::OwnOfClass;
    return byTrait ? ExpectedOf::OwnOfTrait : ExpectedOf::OwnOfClassOrTrait;
}

bool ExternType::Member::isExpectedOf(PlacementWord instances) const
{
    return isObjectField() || !placement.forClassOf(instances).empty();
}

const ExternType::Member* ExternType::TraitInfo::find(const Name& name, Placement readers) const
{
    for (const Member& member : members)
    {
        if (member.name == name && member.isPlacedOn(readers) && !member.hasModifiers(Member::Scoped))
            return &member;
    }
    return nullptr;
}

bool ExternType::TraitInfo::isOnObjectType(const Member& member) const
{
    if (member.hasModifiers(Member::Scoped) || !member.placement.isOnInstances())
        return false;
    return member.isPlacedOn(PlacementWord::Objects) || !find(member.name, PlacementWord::Objects);
}

const ExternType::Member* ExternType::TraitInfo::findScoped(const Name& name) const
{
    for (const Member& member : members)
    {
        if (member.name == name && member.hasModifiers(Member::Scoped))
            return &member;
    }
    return nullptr;
}

const ExternType::Member* ExternType::TraitInfo::findQualified(const Name& name, bool scoped) const
{
    return scoped ? findScoped(name) : find(name, PlacementWord::Own);
}

const char* nominalValueKind(const ExternType& etv)
{
    // A class or trait value links to its object type with `Obj`; an object links back to its class with `Klass`
    if (!etv.root || !etv.relation || !etv.relation->get_if<Obj>())
        return nullptr;

    const ExternType* rootEtv = get<ExternType>(follow(*etv.root));
    if (rootEtv && rootEtv->name == "class")
        return "class";
    if (rootEtv && rootEtv->name == "trait")
        return "trait";
    // Luwu Tags (rfcs/tags.md): `Some` of `tag Some(value: T)`
    if (rootEtv && rootEtv->name == "tag")
        return "tag";
    return nullptr;
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the instantiation in `instantiations` of the same template
// with the same type arguments as `etv`, and the same name and kind (an object type or a class value). One without type
// arguments is never bound: a class value and its object type can share a template.
static std::optional<TypeId> findEqualInstantiation(const std::vector<TypeId>& instantiations, const ExternType& etv)
{
    bool hasArguments = !etv.instantiatedTypeParams.empty() || !etv.instantiatedTypePackParams.empty();
    if (!hasArguments)
        return std::nullopt;

    for (TypeId candidate : instantiations)
    {
        const ExternType* other = get<ExternType>(candidate);
        bool sameKind = other && other->name == etv.name && other->relation.has_value() == etv.relation.has_value() &&
                        (!etv.relation || other->relation->index() == etv.relation->index());
        bool same = sameKind && follow(*other->genericTemplate) == follow(*etv.genericTemplate) &&
                    other->instantiatedTypeParams.size() == etv.instantiatedTypeParams.size() &&
                    other->instantiatedTypePackParams == etv.instantiatedTypePackParams;
        for (size_t i = 0; same && i < etv.instantiatedTypeParams.size(); i++)
            same = follow(other->instantiatedTypeParams[i]) == follow(etv.instantiatedTypeParams[i]);
        if (same)
            return candidate;
    }
    return std::nullopt;
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): how many different instantiations of one template `persist`
// builds. Without a limit the walk never ends for a method of `H<T>` that returns `H<{T}>`: that leads to `H<{{T}}>` and on.
constexpr size_t kMaxPersistedInstantiations = 64;

static bool hasTooManyInstantiations(const std::vector<TypeId>& instantiations, const ExternType& etv)
{
    size_t count = 0;
    for (TypeId candidate : instantiations)
    {
        const ExternType* other = get<ExternType>(candidate);
        if (other && follow(*other->genericTemplate) == follow(*etv.genericTemplate))
            count++;
    }
    return count >= kMaxPersistedInstantiations;
}

static void persistPack(TypePackId tp, std::vector<TypeId>& instantiations);

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): `instantiations` are the instantiations seen so far in the
// whole walk, which later equal ones are bound to
static void persistType(TypeId ty, std::vector<TypeId>& instantiations)
{
    VecDeque<TypeId> queue{ty};

    while (!queue.empty())
    {
        TypeId t = queue.front();
        queue.pop_front();

        if (t->persistent)
            continue;

        asMutable(t)->persistent = true;

        if (auto btv = get<BoundType>(t))
            queue.push_back(btv->boundTo);
        else if (auto ftv = get<FunctionType>(t))
        {
            persistPack(ftv->argTypes, instantiations);
            persistPack(ftv->retTypes, instantiations);
        }
        else if (auto ttv = get<TableType>(t))
        {
            LUAU_ASSERT(ttv->state != TableState::Free && ttv->state != TableState::Unsealed);

            for (const auto& [_name, prop] : ttv->props)
            {
                if (prop.readTy)
                    queue.push_back(*prop.readTy);
                if (prop.writeTy)
                    queue.push_back(*prop.writeTy);
            }

            if (ttv->indexer)
            {
                queue.push_back(ttv->indexer->indexType);
                queue.push_back(ttv->indexer->indexResultType);
            }
        }
        else if (auto etv = get<ExternType>(t))
        {
            // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the members of an instantiation are built here,
            // since the arena is frozen after this. Each build makes new instantiations, so one equal to an instantiation
            // already seen is bound to it. Otherwise `Vec<T>`'s `concat`, which takes `self: Vec<string>`, would build a
            // `Vec<string>` whose `concat` builds another one, forever.
            if (etv->genericTemplate)
            {
                if (std::optional<TypeId> same = findEqualInstantiation(instantiations, *etv))
                {
                    emplaceType<BoundType>(asMutable(t), *same);
                    continue;
                }
                if (hasTooManyInstantiations(instantiations, *etv))
                {
                    emplaceType<AnyType>(asMutable(t));
                    continue;
                }
                instantiations.push_back(t);
            }

            for (const auto& [_name, prop] : etv->props())
            {

                if (prop.readTy)
                    queue.push_back(*prop.readTy);
                if (prop.writeTy)
                    queue.push_back(*prop.writeTy);
            }
        }
        else if (auto utv = get<UnionType>(t))
        {
            for (TypeId opt : utv->options)
                queue.push_back(opt);
        }
        else if (auto itv = get<IntersectionType>(t))
        {
            for (TypeId opt : itv->parts)
                queue.push_back(opt);
        }
        else if (auto mtv = get<MetatableType>(t))
        {
            queue.push_back(mtv->table);
            queue.push_back(mtv->metatable);
        }
        else if (get<GenericType>(t) || get<AnyType>(t) || get<FreeType>(t) || get<SingletonType>(t) || get<PrimitiveType>(t) || get<NegationType>(t))
        {
        }
        else if (auto tfit = get<TypeFunctionInstanceType>(t))
        {
            for (auto ty : tfit->typeArguments)
                queue.push_back(ty);

            for (auto tp : tfit->packArguments)
                persistPack(tp, instantiations);
        }
        else
        {
            LUAU_ASSERT(!"TypeId is not supported in a persist call");
        }
    }
}

static void persistPack(TypePackId tp, std::vector<TypeId>& instantiations)
{
    if (tp->persistent)
        return;

    asMutable(tp)->persistent = true;

    if (auto p = get<TypePack>(tp))
    {
        for (TypeId ty : p->head)
            persistType(ty, instantiations);
        if (p->tail)
            persistPack(*p->tail, instantiations);
    }
    else if (auto vtp = get<VariadicTypePack>(tp))
    {
        persistType(vtp->ty, instantiations);
    }
    else if (get<GenericTypePack>(tp))
    {
    }
    else if (auto tfitp = get<TypeFunctionInstanceTypePack>(tp))
    {
        for (auto ty : tfitp->typeArguments)
            persistType(ty, instantiations);

        for (auto tp : tfitp->packArguments)
            persistPack(tp, instantiations);
    }
    else
    {
        LUAU_ASSERT(!"TypePackId is not supported in a persist call");
    }
}

void persist(TypeId ty)
{
    std::vector<TypeId> instantiations;
    persistType(ty, instantiations);
}

void persist(TypePackId tp)
{
    std::vector<TypeId> instantiations;
    persistPack(tp, instantiations);
}

const TypeLevel* getLevel(TypeId ty)
{
    ty = follow(ty);

    if (auto ftv = get<FreeType>(ty))
        return &ftv->level;
    else if (auto ttv = get<TableType>(ty))
        return &ttv->level;
    else if (auto ftv = get<FunctionType>(ty))
        return &ftv->level;
    else
        return nullptr;
}

TypeLevel* getMutableLevel(TypeId ty)
{
    return const_cast<TypeLevel*>(getLevel(ty));
}

std::optional<TypeLevel> getLevel(TypePackId tp)
{
    tp = follow(tp);

    if (auto ftv = get<FreeTypePack>(tp))
        return ftv->level;
    else
        return std::nullopt;
}

const Property* lookupExternTypeProp(const ExternType* cls, const Name& name)
{
    while (cls)
    {
        auto it = cls->props().find(name);
        if (it != cls->props().end())
            return &it->second;

        if (cls->parent)
            cls = get<ExternType>(*cls->parent);
        else
            return nullptr;

        LUAU_ASSERT(cls);
    }

    return nullptr;
}

// Two independently-produced clones of the same generic nominal type instantiation (e.g. one
// `List<string>` built while resolving a type annotation, another built for a function call's
// return type) are not the same TypeId, but should still be treated as the same nominal type.
// Compare by the declaration they both stem from plus their instantiation arguments instead.
static bool isSameGenericNominalInstantiation(const ExternType* a, const ExternType* b);

// A type argument to a generic nominal type can itself be a generic nominal type instantiated
// at a different call site (e.g. `Result<string, Option<List<string>>>`'s `Option<List<string>>`
// argument) -- those need the same nominal comparison recursively, not raw TypeId equality.
static bool sameNominalTypeArg(TypeId a, TypeId b)
{
    a = follow(a);
    b = follow(b);
    if (a == b)
        return true;

    const ExternType* aEt = get<ExternType>(a);
    const ExternType* bEt = get<ExternType>(b);
    if (aEt && bEt)
        return isSameGenericNominalInstantiation(aEt, bEt);

    return false;
}

// Whether two extern types come from one declaration, whatever their type arguments
static bool isSameNominalDeclaration(const ExternType* a, const ExternType* b)
{
    if (a->name != b->name || a->definitionModuleName != b->definitionModuleName || a->definitionLocation != b->definitionLocation)
        return false;

    // A class declaration produces two extern types -- the class value and its object type -- from
    // the same AstStatClass, so they share name, module and location. `root` is what tells them
    // apart (`class` vs `object`); without this, `local c: class<Cat> = someCat` and
    // `local o: Cat = Cat` both typecheck.
    if (a->root != b->root)
        return false;

    // Luwu Tags (rfcs/tags.md): `tag State(name: string)` and the tags it makes share the root `tag`. Only the declaration's
    // value has a value kind.
    return (nominalValueKind(*a) != nullptr) == (nominalValueKind(*b) != nullptr);
}

static bool isSameGenericNominalInstantiation(const ExternType* a, const ExternType* b)
{
    if (!isSameNominalDeclaration(a, b))
        return false;

    if (a->instantiatedTypeParams.size() != b->instantiatedTypeParams.size())
        return false;

    if (a->instantiatedTypePackParams.size() != b->instantiatedTypePackParams.size())
        return false;

    for (size_t i = 0; i < a->instantiatedTypeParams.size(); ++i)
    {
        if (!sameNominalTypeArg(a->instantiatedTypeParams[i], b->instantiatedTypeParams[i]))
            return false;
    }

    for (size_t i = 0; i < a->instantiatedTypePackParams.size(); ++i)
    {
        if (follow(a->instantiatedTypePackParams[i]) != follow(b->instantiatedTypePackParams[i]))
            return false;
    }

    return true;
}

// `parent` is the bare, un-instantiated declaration of a generic nominal type (e.g. the
// `Exception<Data>` used as the discriminant for `typeof(x) == "Exception"`, as opposed to any
// specific instantiation like `Exception<{kind: "IoError"}>`) if every one of its "instantiated"
// type arguments is actually just its own declared generic placeholder rather than a concrete
// argument. See ConstraintGenerator.cpp's handling of AstStatDeclareExternType, which sets this
// up on the canonical extern type object.
static bool isBareGenericNominalRoot(const ExternType* cls, const ExternType* parent)
{
    if (!isSameNominalDeclaration(cls, parent))
        return false;

    for (TypeId param : parent->instantiatedTypeParams)
        if (!get<GenericType>(follow(param)))
            return false;

    for (TypePackId param : parent->instantiatedTypePackParams)
        if (!get<GenericTypePack>(follow(param)))
            return false;

    return true;
}

bool isBundle(const ExternType* etv)
{
    const ExternType* declared = etv->genericTemplate ? get<ExternType>(follow(*etv->genericTemplate)) : etv;
    return declared && declared->printsAsBundle;
}

bool isAnyBundle(const ExternType* etv)
{
    std::optional<BundleShape> shape = bundleShape(etv);
    if (!shape || !shape->head.empty() || !shape->rest)
        return false;

    const VariadicTypePack* rest = get<VariadicTypePack>(follow(*shape->rest));
    return rest && get<UnknownType>(follow(rest->ty));
}

std::optional<TypeId> BundleShape::at(NotNull<BuiltinTypes> builtinTypes, size_t index) const
{
    if (index < head.size())
        return head[index];
    if (!rest)
        return std::nullopt;
    if (const VariadicTypePack* variadic = get<VariadicTypePack>(follow(*rest)))
        return variadic->ty;
    return builtinTypes->unknownType;
}

std::optional<TypeId> BundleShape::anyPosition(NotNull<TypeArena> arena) const
{
    std::vector<TypeId> members;
    auto add = [&members](TypeId ty)
    {
        ty = follow(ty);
        if (std::find(members.begin(), members.end(), ty) == members.end())
            members.push_back(ty);
    };

    for (TypeId position : head)
        add(position);
    if (rest)
    {
        const VariadicTypePack* variadic = get<VariadicTypePack>(follow(*rest));
        if (!variadic)
            return std::nullopt;
        add(variadic->ty);
    }

    if (members.empty())
        return std::nullopt;
    if (members.size() == 1)
        return members[0];
    return arena->addType(UnionType{std::move(members)});
}

std::optional<BundleShape> bundleShape(const ExternType* etv)
{
    if (!isBundle(etv))
        return std::nullopt;

    // a fixed size's positions are its type arguments, a `BigBundle`'s are its type pack
    if (etv->instantiatedTypePackParams.empty())
        return BundleShape{etv->instantiatedTypeParams, std::nullopt};

    auto [head, rest] = flatten(etv->instantiatedTypePackParams[0]);
    return BundleShape{std::move(head), rest};
}

TypePackId bundlePositionPack(NotNull<TypeArena> arena, const ExternType* etv)
{
    if (!etv->instantiatedTypePackParams.empty())
        return etv->instantiatedTypePackParams[0];
    return arena->addTypePack(etv->instantiatedTypeParams);
}

// Luwu bundles: the most digits a position has, since a bundle holds at most 1024 values
static constexpr size_t kBundlePositionDigits = 4;

std::optional<size_t> bundlePositionOfName(const std::string& name)
{
    bool digits = !name.empty() && name[0] != '0' && name.size() <= kBundlePositionDigits &&
                  std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!digits)
        return std::nullopt;
    return size_t(std::stoul(name)) - 1;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether `parent` is a bundle of a fixed size whose
// positions are all `unknown`, like the `.(unknown, unknown)` a bundle pattern's size test narrows to, and `cls` a
// bundle of the same size. Bundles can't change, so every bundle of a size is one of those.
static bool isAnyBundleOfItsSize(const ExternType* cls, const ExternType* parent)
{
    if (!isBundle(cls) || !isBundle(parent) || !cls->genericTemplate || !parent->genericTemplate)
        return false;
    if (follow(*cls->genericTemplate) != follow(*parent->genericTemplate) || !parent->instantiatedTypePackParams.empty())
        return false;

    for (TypeId position : parent->instantiatedTypeParams)
    {
        if (!get<UnknownType>(follow(position)))
            return false;
    }
    return true;
}

// The extern type hierarchy walk: `cls` or one of its parents is `parent`, or the same generic nominal type
static bool isNominalSubclass(const ExternType* cls, const ExternType* parent)
{
    // Luwu bundles: whatever its class, every bundle is an `.(...unknown)`, which `typeof(x) == "bundle"` narrows to
    if (isAnyBundle(parent) && isBundle(cls))
        return true;
    if (isAnyBundleOfItsSize(cls, parent))
        return true;

    while (cls)
    {
        // Luwu: classes and traits a type function made are the same when their keys are (ExternType::generatedKey)
        bool sameGenerated =
            cls->generatedKey && parent->generatedKey && (cls->generatedKey == parent->generatedKey || *cls->generatedKey == *parent->generatedKey);
        if (cls == parent || sameGenerated)
            return true;
        else if (FFlag::LuwuGenericNominals && isSameGenericNominalInstantiation(cls, parent))
            return true;
        else if (FFlag::LuwuGenericNominals && isBareGenericNominalRoot(cls, parent))
            return true;
        else if (!cls->parent)
            return false;

        cls = get<ExternType>(*cls->parent);
        LUAU_ASSERT(cls);
    }

    return false;
}

// Whether `params` has `param`, looking through bound types
template<typename T>
static bool hasParam(const std::vector<T>& params, T param)
{
    return std::any_of(
        params.begin(),
        params.end(),
        [&](T other)
        {
            return follow(other) == follow(param);
        }
    );
}

template<typename T>
static bool leavesOpen(const ExternType* variant, const ExternType* enumType, size_t index, std::vector<T> ExternType::* params)
{
    if (variant == enumType || !enumType->traitInfo || !enumType->traitInfo->isEnum)
        return false;

    const ExternType* variantTemplate = variant->genericTemplate ? get<ExternType>(follow(*variant->genericTemplate)) : variant;
    const ExternType* enumTemplate = enumType->genericTemplate ? get<ExternType>(follow(*enumType->genericTemplate)) : enumType;
    if (!variantTemplate || !enumTemplate || index >= (enumTemplate->*params).size() || index >= (enumType->*params).size())
        return false;

    return !hasParam(variantTemplate->*params, (enumTemplate->*params)[index]);
}

bool leavesEnumParamOpen(const ExternType* variant, const ExternType* enumType, size_t index)
{
    return leavesOpen(variant, enumType, index, &ExternType::instantiatedTypeParams);
}

bool leavesEnumPackParamOpen(const ExternType* variant, const ExternType* enumType, size_t index)
{
    return leavesOpen(variant, enumType, index, &ExternType::instantiatedTypePackParams);
}

// Luwu Enums (rfcs/nested-declarations.md): whether `implemented`, the instantiation of its enum that `variant` implements,
// has the arguments of `enumType` in every parameter that `variant` uses
static bool isEnumOfVariant(const ExternType* variant, const ExternType* implemented, const ExternType* enumType)
{
    if (!implemented->traitInfo || !implemented->traitInfo->isEnum || !isSameNominalDeclaration(implemented, enumType))
        return false;

    if (implemented->instantiatedTypeParams.size() != enumType->instantiatedTypeParams.size() ||
        implemented->instantiatedTypePackParams.size() != enumType->instantiatedTypePackParams.size())
        return false;

    for (size_t i = 0; i < implemented->instantiatedTypeParams.size(); ++i)
    {
        if (!leavesEnumParamOpen(variant, implemented, i) &&
            !sameNominalTypeArg(implemented->instantiatedTypeParams[i], enumType->instantiatedTypeParams[i]))
            return false;
    }

    for (size_t i = 0; i < implemented->instantiatedTypePackParams.size(); ++i)
    {
        if (!leavesEnumPackParamOpen(variant, implemented, i) &&
            follow(implemented->instantiatedTypePackParams[i]) != follow(enumType->instantiatedTypePackParams[i]))
            return false;
    }

    return true;
}

// Luwu Traits (rfcs/classes/traits.md): whether `cls` implements (or, for a trait, needs) `trait`, directly or through
// the traits those need. This is not inheritance -- nothing is inherited, and a class's parent is untouched -- but it
// is the same question for subtyping: an object is a subtype of every trait its class implements, and a trait of every
// trait it needs. `needs` forms a graph that may have diamonds (and, in erroneous code, cycles), so each trait is
// visited once.
static bool implementsTrait(const ExternType* cls, const ExternType* trait)
{
    // A root (`object`, `class`) is reached through `cls`'s parents. A class value implements the traits that describe
    // class values (traitDescribesClassValues), and those traits' object types sit under `object`, which a class value
    // never is.
    if (!trait->root)
        return false;

    // This runs on every failed nominal subtype test. Most traits need no others, so the ones `cls` implements directly
    // are checked before setting up the walk.
    bool anyNeeds = false;
    for (TypeId implemented : cls->implementedTraits)
    {
        const ExternType* implementedCls = get<ExternType>(follow(implemented));
        if (!implementedCls)
            continue;

        if (isNominalSubclass(implementedCls, trait) || isEnumOfVariant(cls, implementedCls, trait))
            return true;

        anyNeeds |= !implementedCls->implementedTraits.empty();
    }

    if (!anyNeeds)
        return false;

    std::vector<const ExternType*> pending;
    DenseHashSet<const ExternType*> visited{nullptr};

    auto push = [&](const ExternType* from)
    {
        for (TypeId implemented : from->implementedTraits)
        {
            const ExternType* implementedCls = get<ExternType>(follow(implemented));
            if (implementedCls && !visited.contains(implementedCls))
            {
                visited.insert(implementedCls);
                pending.push_back(implementedCls);
            }
        }
    };

    push(cls);

    while (!pending.empty())
    {
        const ExternType* current = pending.back();
        pending.pop_back();

        if (isNominalSubclass(current, trait) || isEnumOfVariant(cls, current, trait))
            return true;

        push(current);
    }

    return false;
}

const ExternType* findNominalSupertype(const ExternType* cls, const ExternType* nominal)
{
    std::vector<const ExternType*> pending{cls};
    DenseHashSet<const ExternType*> visited{nullptr};
    visited.insert(cls);

    auto push = [&](TypeId next)
    {
        const ExternType* nextCls = get<ExternType>(follow(next));
        if (nextCls && !visited.contains(nextCls))
        {
            visited.insert(nextCls);
            pending.push_back(nextCls);
        }
    };

    // Breadth first: a type `cls` lists itself is found before one reached through `needs`.
    for (size_t i = 0; i < pending.size(); ++i)
    {
        const ExternType* current = pending[i];
        if (isSameNominalDeclaration(current, nominal))
            return current;

        if (current->parent)
            push(*current->parent);

        for (TypeId implemented : current->implementedTraits)
            push(implemented);
    }

    return nullptr;
}

static bool isSubclassOrImplements(const ExternType* cls, const ExternType* parent)
{
    if (isNominalSubclass(cls, parent))
        return true;

    // only types that implement or need traits have anything more to search
    return !cls->implementedTraits.empty() && implementsTrait(cls, parent);
}

// Luwu Traits (rfcs/classes/traits.md): upstream's name. With traits this answers "is `cls` a nominal subtype of `parent`",
// by extern type inheritance or by implementing a trait (see implementsTrait).
bool isSubclass(const ExternType* cls, const ExternType* parent)
{
    // Luwu Traits (rfcs/classes/traits.md): a subtype of an intersection of traits is a subtype of every one of them.
    // Its parts are traits, never intersections themselves (Normalizer::intersectTraits flattens them).
    if (!parent->traitIntersection.empty() && cls != parent)
    {
        for (TypeId trait : parent->traitIntersection)
        {
            const ExternType* traitCls = get<ExternType>(follow(trait));
            if (!traitCls || !isSubclassOrImplements(cls, traitCls))
                return false;
        }

        return true;
    }

    return isSubclassOrImplements(cls, parent);
}

bool isTraitLike(const ExternType* ty)
{
    return ty->traitInfo.has_value() || !ty->traitIntersection.empty();
}

// Whether no trait in `trait`'s needs graph, `trait` included, has a member `missing` says a value lacks. Never true with
// an enum in the graph (rfcs/nested-declarations.md): only objects of a variant like `Shape.Circle(2)` are a `Shape`.
template<typename Missing>
static bool traitDescribesValues(const ExternType* trait, Missing missing)
{
    // `needs` can't form a cycle, but a type can be cyclic while it's being built
    std::vector<const ExternType*> queue{trait};
    std::set<const ExternType*> seen{trait};
    for (size_t i = 0; i < queue.size(); ++i)
    {
        const ExternType* current = queue[i];
        if (!current || !current->traitInfo || current->traitInfo->isEnum || missing(*current->traitInfo))
            return false;

        for (TypeId needed : current->implementedTraits)
        {
            const ExternType* neededType = get<ExternType>(follow(needed));
            if (seen.insert(neededType).second)
                queue.push_back(neededType);
        }
    }
    return true;
}

bool traitDescribesClassValues(const ExternType* trait)
{
    return traitDescribesValues(
        trait,
        [](const ExternType::TraitInfo& info)
        {
            return info.needsObject;
        }
    );
}

bool traitDescribesTraitValues(const ExternType* trait)
{
    return traitDescribesValues(
        trait,
        [](const ExternType::TraitInfo& info)
        {
            return info.notOnTraitValues;
        }
    );
}

const Property* findNominalMember(const ExternType* type, const Name& name)
{
    // props() builds an instantiation's members on first read, so it's read once
    const ExternType::Props& props = type->props();
    if (auto it = props.find(name); it != props.end())
        return &it->second;

    const TableType* metatable = type->metatable ? get<TableType>(follow(*type->metatable)) : nullptr;
    if (metatable)
    {
        if (auto it = metatable->props.find(name); it != metatable->props.end())
            return &it->second;
    }

    return nullptr;
}


const std::vector<TypeId>& getTypes(const UnionType* utv)
{
    return utv->options;
}

const std::vector<TypeId>& getTypes(const IntersectionType* itv)
{
    return itv->parts;
}

UnionTypeIterator begin(const UnionType* utv)
{
    return UnionTypeIterator{utv};
}

UnionTypeIterator end(const UnionType* utv)
{
    return UnionTypeIterator{};
}

IntersectionTypeIterator begin(const IntersectionType* itv)
{
    return IntersectionTypeIterator{itv};
}

IntersectionTypeIterator end(const IntersectionType* itv)
{
    return IntersectionTypeIterator{};
}

TypeId freshType(NotNull<TypeArena> arena, NotNull<BuiltinTypes> builtinTypes, Scope* scope, Polarity polarity)
{
    return arena->addType(FreeType{scope, builtinTypes->neverType, builtinTypes->unknownType, polarity});
}

std::vector<TypeId> filterMap(TypeId type, TypeIdPredicate predicate)
{
    type = follow(type);

    if (auto utv = get<UnionType>(type))
    {
        std::set<TypeId> options;
        for (TypeId option : utv)
            if (auto out = predicate(follow(option)))
                options.insert(*out);

        return std::vector<TypeId>(options.begin(), options.end());
    }
    else if (auto out = predicate(type))
        return {*out};

    return {};
}

static Tags* getTags(TypeId ty)
{
    ty = follow(ty);

    if (auto ftv = getMutable<FunctionType>(ty))
        return &ftv->tags;
    else if (auto ttv = getMutable<TableType>(ty))
        return &ttv->tags;
    else if (auto etv = getMutable<ExternType>(ty))
        return &etv->tags;

    return nullptr;
}

void attachTag(TypeId ty, const std::string& tagName)
{
    if (auto tags = getTags(ty))
        tags->push_back(tagName);
    else
        LUAU_ASSERT(!"This TypeId does not support tags");
}

void attachTag(Property& prop, const std::string& tagName)
{
    prop.tags.push_back(tagName);
}

// We would ideally not expose this because it could cause a footgun.
// If the Base class has a tag and you ask if Derived has that tag, it would return false.
// Unfortunately, there's already use cases that's hard to disentangle. For now, we expose it.
bool hasTag(const Tags& tags, const std::string& tagName)
{
    return std::find(tags.begin(), tags.end(), tagName) != tags.end();
}

bool hasTag(TypeId ty, const std::string& tagName)
{
    ty = follow(ty);

    // We special case extern types because getTags only returns a pointer to one vector of tags.
    // But extern types has multiple vector of tags, represented throughout the hierarchy.
    if (auto etv = get<ExternType>(ty))
    {
        while (etv)
        {
            if (hasTag(etv->tags, tagName))
                return true;
            else if (!etv->parent)
                return false;

            etv = get<ExternType>(*etv->parent);
            LUAU_ASSERT(etv);
        }
    }
    else if (auto tags = getTags(ty))
        return hasTag(*tags, tagName);

    return false;
}

bool hasTag(const Property& prop, const std::string& tagName)
{
    return hasTag(prop.tags, tagName);
}

bool metadataHasTypes(const TypeMetadataTable& metadata)
{
    bool hasTypes = false;
    forEachMetadataType(
        metadata,
        [&](TypeId)
        {
            hasTypes = true;
        }
    );
    return hasTypes;
}

bool TypeFun::operator==(const TypeFun& rhs) const
{
    return type == rhs.type && typeParams == rhs.typeParams && typePackParams == rhs.typePackParams;
}

bool GenericTypeDefinition::operator==(const GenericTypeDefinition& rhs) const
{
    return ty == rhs.ty && defaultValue == rhs.defaultValue;
}

bool GenericTypePackDefinition::operator==(const GenericTypePackDefinition& rhs) const
{
    return tp == rhs.tp && defaultValue == rhs.defaultValue;
}

template<>
LUAU_NOINLINE Unifiable::Bound<TypeId>* emplaceType<BoundType>(Type* ty, TypeId& tyArg)
{
    LUAU_ASSERT(ty != follow(tyArg));
    return &ty->ty.emplace<BoundType>(tyArg);
}

} // namespace Luau
