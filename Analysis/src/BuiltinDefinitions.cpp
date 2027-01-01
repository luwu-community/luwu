// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/BuiltinDefinitions.h"

#include "Luau/ApplyTypeFunction.h"
#include "Luau/Ast.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/ClassMemberWords.h"
#include "Luau/Clone.h"
#include "Luau/Common.h"
#include "Luau/ConstraintGenerator.h"
#include "Luau/ConstraintSolver.h"
#include "Luau/DenseHash.h"
#include "Luau/Error.h"
#include "Luau/Frontend.h"
#include "Luau/IntegerModes.h"
#include "Luau/Module.h"
#include "Luau/NotNull.h"
#include "Luau/Simplify.h"
#include "Luau/Subtyping.h"
#include "Luau/Symbol.h"
#include "Luau/Type.h"
#include "Luau/StringUtils.h"
#include "Luau/TypeChecker2.h"
#include "Luau/TypeFunction.h"
#include "Luau/TypeInfer.h"
#include "Luau/TypePack.h"
#include "Luau/TypeUtils.h"
#include "Luau/VisitType.h"

#include <algorithm>
#include <cmath>
#include <string_view>

/** FIXME: Many of these type definitions are not quite completely accurate.
 *
 * Some of them require richer generics than we have.  For instance, we do not yet have a way to talk
 * about a function that takes any number of values, but where each value must have some specific type.
 */

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(DebugLuwuRuntimeTypesLibrary)
LUAU_FASTFLAG(DebugLuwuUnicodeText)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(DebugLuwuBufferBatched)
LUAU_FASTFLAG(DebugLuwuTags)

namespace Luau
{

struct MagicSelect final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
};

struct MagicSetMetatable final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& ctx) override;
    bool typeCheck(const MagicFunctionTypeCheckContext& ctx) override;
};

struct MagicAssert final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& ctx) override;
};

struct MagicPack final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
};

struct MagicClone final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
    bool typeCheck(const MagicFunctionTypeCheckContext& ctx) override;
};

// Luwu Classes (rfcs/classes): `rawset` is declared to take `{[K]: V}`, which an object still satisfies, but the
// runtime only accepts tables. This magic function only adds that check.
struct MagicRawset final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override
    {
        return std::nullopt;
    }
    bool infer(const MagicFunctionCallContext&) override
    {
        return false;
    }
    bool typeCheck(const MagicFunctionTypeCheckContext& ctx) override;
};

struct MagicFreeze final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
    bool typeCheck(const MagicFunctionTypeCheckContext& ctx) override;
};

struct MagicFormat final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
    bool typeCheck(const MagicFunctionTypeCheckContext& context) override;
};

struct MagicMatch final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
};

struct MagicGmatch final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
};

// Luwu: `table.sort` reads the element type of its table and never decides it. Upstream solves `<V>({V}, ...)` like any
// generic. A comparator's unannotated parameters are then `unknown`. A `table.sort(t)` solved before the writes to
// `local t = {}` also leaves `t` with an unknown element type. Later uses of the elements decide that type instead.
struct MagicSort final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>>
    handleOldSolver(struct TypeChecker&, const std::shared_ptr<struct Scope>&, const class AstExprCall&, WithPredicate<TypePackId>) override
    {
        return std::nullopt;
    }

    bool infer(const MagicFunctionCallContext&) override
    {
        return false;
    }

    std::optional<TypeId> unfilledArgument(TypePackId arguments) const override;
    std::optional<TypeId> signatureFor(NotNull<ConstraintSolver> solver, TypePackId arguments) const override;
};

struct MagicFind final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
};

// Luwu class reflection (rfcs/classes): types the lists of `class.fields` and `class.members` as `{ class.Member<T> }`.
// `T` is the union of the listed members' types. The declared `class.Member<unknown>` stays when a member isn't known.
struct MagicClassList final : MagicFunction
{
    enum class Lists
    {
        Fields,
        Members,
    };

    explicit MagicClassList(Lists lists)
        : lists(lists)
    {
    }

    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;

    Lists lists;
};

// Luwu class reflection (rfcs/classes): reports a `member:is(...)` call with two words that no member can have together
struct MagicMemberIs final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;
    bool typeCheck(const MagicFunctionTypeCheckContext& context) override;
};

struct MagicPcall final : MagicFunction
{
    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& ctx) override;
};

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): `buffer.unpack*(b, offset, count)` returns `count`
// values, but only the call site knows how many. When the count is a whole number literal we bind the call to a
// pack of exactly that many numbers rather than the open `...number` pack the API declares: builtin signatures
// refuse an open pack where they expect arguments, which is what keeps
// `vector.create(buffer.unpackf32(b, i, 3))` from typechecking even though the count is written as a literal, and
// no caller can tell how many values an open pack carries. Counts we cannot give an exact pack for - a variable or
// expression, zero, a non integral value, an `integer` literal such as `3i` which the runtime rejects because the
// batch is specified in numbers, or a count above kMaxLiteralCount - keep the declared open pack, which still flows
// into variadic contexts.
struct MagicUnpack final : MagicFunction
{
    // A ceiling on the pack we are willing to materialize, purely to bound the work: the analyzer builds one type
    // per value and then re-walks that pack while resolving the enclosing call, and measured cost per call grows
    // roughly linearly to about 16k values (13ms) before turning superlinear and tripping the checker's own
    // complexity limit at 32k. 4096 keeps a wide margin under that knee and is orders of magnitude past the widest
    // all-number signature the standard library declares (5 parameters); batches named by a literal this large are
    // not a real workload, and they keep the open pack instead of costing analysis time.
    static constexpr int kMaxLiteralCount = 4096;

    std::optional<WithPredicate<TypePackId>> handleOldSolver(
        struct TypeChecker&,
        const std::shared_ptr<struct Scope>&,
        const class AstExprCall&,
        WithPredicate<TypePackId>
    ) override;
    bool infer(const MagicFunctionCallContext& context) override;

    // Returns the batch size when this call names one we can give an exact return pack for
    static std::optional<int> preciseCount(const AstExprCall& callSite);
};

TypeId makeUnion(TypeArena& arena, std::vector<TypeId>&& types)
{
    return arena.addType(UnionType{std::move(types)});
}

TypeId makeIntersection(TypeArena& arena, std::vector<TypeId>&& types)
{
    return arena.addType(IntersectionType{std::move(types)});
}

TypeId makeOption(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId t)
{
    LUAU_ASSERT(t);
    return makeUnion(arena, {builtinTypes->nilType, t});
}

TypeId makeFunction(
    TypeArena& arena,
    std::optional<TypeId> selfType,
    std::initializer_list<TypeId> paramTypes,
    std::initializer_list<TypeId> retTypes,
    bool checked
)
{
    return makeFunction(arena, selfType, {}, {}, paramTypes, {}, retTypes, checked);
}

TypeId makeFunction(
    TypeArena& arena,
    std::optional<TypeId> selfType,
    std::initializer_list<TypeId> generics,
    std::initializer_list<TypePackId> genericPacks,
    std::initializer_list<TypeId> paramTypes,
    std::initializer_list<TypeId> retTypes,
    bool checked
)
{
    return makeFunction(arena, selfType, generics, genericPacks, paramTypes, {}, retTypes, checked);
}

TypeId makeFunction(
    TypeArena& arena,
    std::optional<TypeId> selfType,
    std::initializer_list<TypeId> paramTypes,
    std::initializer_list<std::string> paramNames,
    std::initializer_list<TypeId> retTypes,
    bool checked
)
{
    return makeFunction(arena, selfType, {}, {}, paramTypes, paramNames, retTypes, checked);
}

TypeId makeFunction(
    TypeArena& arena,
    std::optional<TypeId> selfType,
    std::initializer_list<TypeId> generics,
    std::initializer_list<TypePackId> genericPacks,
    std::initializer_list<TypeId> paramTypes,
    std::initializer_list<std::string> paramNames,
    std::initializer_list<TypeId> retTypes,
    bool checked
)
{
    std::vector<TypeId> params;
    if (selfType)
        params.push_back(*selfType);
    for (auto&& p : paramTypes)
        params.push_back(p);

    TypePackId paramPack = arena.addTypePack(std::move(params));
    TypePackId retPack = arena.addTypePack(std::vector<TypeId>(retTypes));
    FunctionType ftv{generics, genericPacks, paramPack, retPack, {}, selfType.has_value()};

    if (selfType)
    {
        ftv.argNames.emplace_back(Luau::FunctionArgument{"self", {}});
    }

    if (paramNames.size() != 0)
    {
        for (auto&& p : paramNames)
            ftv.argNames.emplace_back(Luau::FunctionArgument{p, Location{}});
    }
    else if (selfType)
    {
        // If argument names were not provided, but we have already added a name for 'self' argument, we have to fill remaining slots as well
        for (size_t i = 0; i < paramTypes.size(); i++)
            ftv.argNames.emplace_back(std::nullopt);
    }

    ftv.isCheckedFunction = checked;

    return arena.addType(std::move(ftv));
}

void attachMagicFunction(TypeId ty, std::shared_ptr<MagicFunction> magic)
{
    if (auto ftv = getMutable<FunctionType>(ty))
        ftv->magic = std::move(magic);
    else
        LUAU_ASSERT(!"Got a non functional type");
}

Property makeProperty(TypeId ty, std::optional<std::string> documentationSymbol)
{
    return {
        /* type */ ty,
        /* deprecated */ false,
        /* deprecatedSuggestion */ {},
        /* location */ std::nullopt,
        /* tags */ {},
        documentationSymbol,
    };
}

void addGlobalBinding(GlobalTypes& globals, const std::string& name, TypeId ty, const std::string& packageName)
{
    addGlobalBinding(globals, globals.globalScope, name, ty, packageName);
}

void addGlobalBinding(GlobalTypes& globals, const std::string& name, Binding binding)
{
    addGlobalBinding(globals, globals.globalScope, name, std::move(binding));
}

void addGlobalBinding(GlobalTypes& globals, const ScopePtr& scope, const std::string& name, TypeId ty, const std::string& packageName)
{
    std::string documentationSymbol = packageName + "/global/" + name;
    addGlobalBinding(globals, scope, name, Binding{ty, Location{}, {}, {}, documentationSymbol});
}

void addGlobalBinding(GlobalTypes& globals, const ScopePtr& scope, const std::string& name, Binding binding)
{
    scope->bindings[globals.globalNames.names->getOrAdd(name.c_str())] = binding;
}

std::optional<Binding> tryGetGlobalBinding(GlobalTypes& globals, const std::string& name)
{
    AstName astName = globals.globalNames.names->getOrAdd(name.c_str());
    auto it = globals.globalScope->bindings.find(astName);
    if (it != globals.globalScope->bindings.end())
        return it->second;

    return std::nullopt;
}

TypeId getGlobalBinding(GlobalTypes& globals, const std::string& name)
{
    auto t = tryGetGlobalBinding(globals, name);
    LUAU_ASSERT(t.has_value());
    return t->typeId;
}

Binding* tryGetGlobalBindingRef(GlobalTypes& globals, const std::string& name)
{
    AstName astName = globals.globalNames.names->get(name.c_str());
    if (astName == AstName())
        return nullptr;

    auto it = globals.globalScope->bindings.find(astName);
    if (it != globals.globalScope->bindings.end())
        return &it->second;

    return nullptr;
}

void assignPropDocumentationSymbols(TableType::Props& props, const std::string& baseName)
{
    for (auto& [name, prop] : props)
    {
        prop.documentationSymbol = baseName + "." + name;
    }
}

static void finalizeGlobalBindings(ScopePtr scope)
{
    for (const auto& pair : scope->bindings)
    {
        persist(pair.second.typeId);

        if (TableType* ttv = getMutable<TableType>(pair.second.typeId))
        {
            if (!ttv->name)
                ttv->name = "typeof(" + toString(pair.first) + ")";
        }
    }
}

// `vector` is a language primitive (its own nominal root) that reuses the ExternType
// representation for its x/y/z fields and operator metatable. Like the string metatable, this is
// built directly on the shared `builtinTypes` arena so there is a single canonical `vector` type.
// Luwu try expressions: `none` is the empty option, so it has `get` (giving `none`) and `expect` (which raises), which
// the result library gives it at runtime through its type's metatable
void makeNoneMetatable(NotNull<BuiltinTypes> builtinTypes)
{
    PrimitiveType* none = getMutable<PrimitiveType>(builtinTypes->noneType);
    LUAU_ASSERT(none);

    // Every GlobalTypes (the checker's and autocomplete's) calls this on the same shared `none`
    if (none->metatable)
        return;

    NotNull<TypeArena> arena{builtinTypes->arena.get()};
    TypeId noneTy = builtinTypes->noneType;
    TypeId message = makeOption(builtinTypes, *arena, builtinTypes->stringType);

    TableType methods{{}, std::nullopt, TypeLevel{}, TableState::Sealed};
    methods.props["get"] = {makeFunction(*arena, noneTy, {}, {noneTy})};
    methods.props["expect"] = {makeFunction(*arena, noneTy, {message}, {builtinTypes->neverType})};

    TableType metatable{{}, std::nullopt, TypeLevel{}, TableState::Sealed};
    metatable.props["__index"] = {arena->addType(std::move(methods))};
    none->metatable = arena->addType(std::move(metatable));
    persist(*none->metatable);
}

// Luwu Integers (rfcs/integers.md): an integer's methods are the `integer` library's functions with the integer first,
// which the VM gives integers through their type's metatable (lintegerlib.cpp). Each is generic over the receiver's mode:
// `x:sadd(y)` takes and gives integers of `x`'s mode. `tonumber`'s result and `cast`'s `integer.Mode` are classes the
// definitions declare, which this shared arena can't name, so they're `unknown` here. MagicIntegerCast gives `cast` the
// mode it's passed.
void makeIntegerMetatable(NotNull<BuiltinTypes> builtinTypes)
{
    PrimitiveType* integer = getMutable<PrimitiveType>(builtinTypes->integerType);
    LUAU_ASSERT(integer);

    // Every GlobalTypes (the checker's and autocomplete's) calls this on the same shared `integer`
    if (integer->metatable)
        return;

    NotNull<TypeArena> arena{builtinTypes->arena.get()};
    TypeId integerTy = builtinTypes->integerType;
    TypeId optionalInteger = makeOption(builtinTypes, *arena, integerTy);

    // The integers in the methods' signatures, which get the methods too once the metatable exists: a call's result is one
    std::vector<TypeId> signatureIntegers;
    auto integerOf = [&](TypeId mode)
    {
        PrimitiveType modeInteger{PrimitiveType::Integer};
        modeInteger.mode = mode;
        TypeId result = arena->addType(std::move(modeInteger));
        signatureIntegers.push_back(result);
        return result;
    };

    // `<T>(self: integer<T>, params...) -> result`, where `sameMode` stands for `integer<T>` in the parameters and result
    const TypeId sameMode = nullptr;
    auto method = [&](std::vector<TypeId> params, TypeId result, bool variadic = false)
    {
        TypeId mode = arena->addType(GenericType{"T", Polarity::Mixed});
        TypeId self = integerOf(mode);
        auto inMode = [&](TypeId ty)
        {
            return ty == sameMode ? self : ty;
        };

        std::vector<TypeId> args{self};
        for (TypeId param : params)
            args.push_back(inMode(param));
        std::optional<TypePackId> rest = variadic ? std::optional{arena->addTypePack(VariadicTypePack{self})} : std::nullopt;

        FunctionType fn{{mode}, {}, arena->addTypePack(TypePack{std::move(args), rest}), arena->addTypePack({inMode(result)})};
        fn.hasSelf = true;
        return arena->addType(std::move(fn));
    };

    TableType methods{{}, std::nullopt, TypeLevel{}, TableState::Sealed};
    for (const char* name : {"abs", "signum", "sqrt", "log2", "log10", "bnot", "countlz", "countrz", "popcount", "bswap"})
        methods.props[name] = {method({}, sameMode)};
    for (const char* name : {"sadd", "ssub", "smul", "cadd", "csub", "cmul", "cdiv"})
        methods.props[name] = {method({sameMode}, sameMode)};
    for (const char* name : {"pow", "spow", "cpow", "lshift", "rshift", "lrotate", "rrotate"})
        methods.props[name] = {method({integerTy}, sameMode)};
    for (const char* name : {"band", "bor", "bxor"})
        methods.props[name] = {method({}, sameMode, /* variadic */ true)};
    methods.props["btest"] = {method({}, builtinTypes->booleanType, /* variadic */ true)};
    methods.props["clamp"] = {method({sameMode, sameMode}, sameMode)};
    methods.props["extract"] = {method({integerTy, optionalInteger}, sameMode)};
    methods.props["replace"] = {method({sameMode, integerTy, optionalInteger}, sameMode)};
    methods.props["tonumber"] = {method({}, builtinTypes->unknownType)};

    TypeId cast = makeFunction(*arena, integerTy, {builtinTypes->unknownType}, {integerTy});
    attachMagicFunction(cast, std::make_shared<MagicIntegerCast>());
    methods.props["cast"] = {cast};

    // a method's docs are the library function's, so hovering `x:sadd(y)` shows `integer.sadd`
    for (auto& [name, method] : methods.props)
        method.documentationSymbol = "@luau/global/integer." + name;

    TableType metatable{{}, std::nullopt, TypeLevel{}, TableState::Sealed};
    metatable.props["__index"] = {arena->addType(std::move(methods))};
    integer->metatable = arena->addType(std::move(metatable));
    persist(*integer->metatable);

    // Every mode's type has the same methods
    for (TypeId modeType : builtinTypes->integerModeTypes)
        getMutable<PrimitiveType>(modeType)->metatable = integer->metatable;
    for (TypeId signatureInteger : signatureIntegers)
        getMutable<PrimitiveType>(signatureInteger)->metatable = integer->metatable;
}

void makeVectorMetatable(NotNull<BuiltinTypes> builtinTypes)
{
    NotNull<TypeArena> arena{builtinTypes->arena.get()};
    const TypeId vectorTy = builtinTypes->vectorType;
    const TypeId numberType = builtinTypes->numberType;

    ExternType* vectorCls = getMutable<ExternType>(vectorTy);
    LUAU_ASSERT(vectorCls);

    // Every GlobalTypes (the checker's and autocomplete's) calls this on the same shared `vector`.
    if (vectorCls->metatable)
        return;

    vectorCls->props()["x"] = Property::readonly(numberType);
    vectorCls->props()["y"] = Property::readonly(numberType);
    vectorCls->props()["z"] = Property::readonly(numberType);

    vectorCls->metatable = arena->addType(TableType{{}, std::nullopt, TypeLevel{}, TableState::Sealed});
    TableType* metatableTy = getMutable<TableType>(*vectorCls->metatable);

    metatableTy->props["__add"] = {makeFunction(*arena, vectorTy, {vectorTy}, {vectorTy})};
    metatableTy->props["__sub"] = {makeFunction(*arena, vectorTy, {vectorTy}, {vectorTy})};
    metatableTy->props["__unm"] = {makeFunction(*arena, vectorTy, {}, {vectorTy})};

    std::initializer_list<TypeId> mulOverloads{
        makeFunction(*arena, vectorTy, {vectorTy}, {vectorTy}),
        makeFunction(*arena, vectorTy, {numberType}, {vectorTy}),
    };
    metatableTy->props["__mul"] = {makeIntersection(*arena, mulOverloads)};
    metatableTy->props["__div"] = {makeIntersection(*arena, mulOverloads)};
    metatableTy->props["__idiv"] = {makeIntersection(*arena, mulOverloads)};

    // vectorType is persistent, so its freshly-added metatable must be too.
    persist(*vectorCls->metatable);
}

// Luwu bundles: the class of each fixed size, as the `bundle` library exports them (kBundleClassNames in
// lcollectionslib.cpp). Larger bundles are `BigBundle<T...>`.
static const char* const kBundleClassNames[] = {
    "Bundle0", "Bundle1", "Bundle2", "Bundle3", "Bundle4", "Bundle5", "Bundle6",
};
static constexpr size_t kBundleClassCount = sizeof(kBundleClassNames) / sizeof(kBundleClassNames[0]);
static const char* const kBigBundleName = "BigBundle";
static_assert(kBundleClassCount == kBundleFixedMax + 1, "one bundle class per fixed size");

// Luwu bundles: the most values a bundle holds (LUWU_BUNDLE_LIMIT in the VM)
static constexpr size_t kBundleLimit = 1024;

// Luwu bundles: a type the `bundle` library exports. It's looked up in the outermost scope, where the builtin library's
// types are: a module can file its own types under the name `bundle`.
static std::optional<TypeFun> bundleExport(const Scope* scope, const char* name)
{
    while (scope->parent)
        scope = scope->parent.get();
    return scope->lookupImportedType("bundle", name);
}

bool isBundlePackCall(const AstExprCall* call)
{
    const AstExprIndexName* index = call->func->as<AstExprIndexName>();
    const AstExprGlobal* library = index ? index->expr->as<AstExprGlobal>() : nullptr;
    return library && library->name == "bundle" && index->index == "pack";
}

// Luwu bundles: whether the literal `arg` can be a value of the type `position`. Anything that isn't a string or boolean
// literal, and any type this doesn't look into (a generic, a table), counts as fitting.
static bool literalFits(const AstExpr* arg, TypeId position)
{
    const AstExprConstantString* string = arg->as<AstExprConstantString>();
    const AstExprConstantBool* boolean = arg->as<AstExprConstantBool>();
    if (!string && !boolean)
        return true;

    position = follow(position);
    if (const UnionType* options = get<UnionType>(position))
    {
        for (TypeId option : options->options)
        {
            if (literalFits(arg, option))
                return true;
        }
        return false;
    }

    if (const SingletonType* singleton = get<SingletonType>(position))
    {
        if (const StringSingleton* text = get<StringSingleton>(singleton))
            return string && text->value == std::string_view(string->value.data, string->value.size);
        const BooleanSingleton* flag = get<BooleanSingleton>(singleton);
        return boolean && flag && flag->value == boolean->value;
    }

    if (const PrimitiveType* primitive = get<PrimitiveType>(position))
    {
        if (primitive->type == PrimitiveType::String)
            return string != nullptr;
        if (primitive->type == PrimitiveType::Boolean)
            return boolean != nullptr;
        return false;
    }
    return true;
}

std::optional<std::vector<TypeId>> expectedBundlePositions(
    TypeArena* arena,
    const Scope* scope,
    TypeId expected,
    const AstExprCall* literal,
    const AstExpr* completing
)
{
    size_t count = literal->args.size;
    expected = follow(expected);
    if (std::optional<std::vector<TypeId>> positions = bundlePositions(scope, expected))
        return positions;

    // An intersection's first bundle part decides: the literal is still checked against the whole intersection
    if (const IntersectionType* parts = get<IntersectionType>(expected))
    {
        for (TypeId part : parts->parts)
        {
            if (std::optional<std::vector<TypeId>> positions = expectedBundlePositions(arena, scope, part, literal, completing))
                return positions;
        }
        return std::nullopt;
    }

    const UnionType* options = get<UnionType>(expected);
    if (!options)
        return std::nullopt;

    // The literal's strings and booleans pick out the bundles it can be: `.(true, 1)` where an
    // `.(true, number) | .(false, string)` goes is the first. A position of several left can be what it is in any of them.
    std::vector<std::vector<TypeId>> candidates;
    for (TypeId option : options->options)
    {
        std::optional<std::vector<TypeId>> positions = bundlePositions(scope, option);
        if (!positions || positions->size() != count)
            continue;

        bool fits = true;
        for (size_t i = 0; i < count && fits; i++)
            fits = literal->args.data[i] == completing || literalFits(literal->args.data[i], (*positions)[i]);
        if (fits)
            candidates.push_back(std::move(*positions));
    }
    if (candidates.empty())
        return std::nullopt;
    if (candidates.size() == 1)
        return std::move(candidates[0]);

    std::vector<TypeId> merged;
    for (size_t i = 0; i < count; i++)
    {
        std::vector<TypeId> members;
        for (const std::vector<TypeId>& candidate : candidates)
            members.push_back(candidate[i]);
        merged.push_back(arena->addType(UnionType{std::move(members)}));
    }
    return merged;
}

std::optional<BundleShape> bundleShapeOf(TypeId ty)
{
    ty = follow(ty);
    if (const ExternType* etv = get<ExternType>(ty))
        return bundleShape(etv);

    const IntersectionType* parts = get<IntersectionType>(ty);
    if (!parts)
        return std::nullopt;
    for (TypeId part : parts->parts)
    {
        const ExternType* etv = get<ExternType>(follow(part));
        if (std::optional<BundleShape> shape = etv ? bundleShape(etv) : std::nullopt)
            return shape;
    }
    return std::nullopt;
}

std::optional<TypeId> readBundlePosition(NotNull<BuiltinTypes> builtinTypes, NotNull<TypeArena> arena, TypeId ty, size_t position)
{
    ty = follow(ty);
    if (const ExternType* etv = get<ExternType>(ty))
    {
        std::optional<BundleShape> shape = bundleShape(etv);
        if (!shape)
            return std::nullopt;
        return shape->at(builtinTypes, position).value_or(builtinTypes->errorType);
    }

    const IntersectionType* parts = get<IntersectionType>(ty);
    if (!parts)
        return std::nullopt;

    std::optional<TypeId> result;
    for (TypeId part : parts->parts)
    {
        const ExternType* etv = get<ExternType>(follow(part));
        std::optional<BundleShape> shape = etv ? bundleShape(etv) : std::nullopt;
        if (!shape)
            continue;
        TypeId read = shape->at(builtinTypes, position).value_or(builtinTypes->errorType);
        result = result ? simplifyIntersection(builtinTypes, arena, *result, read).result : read;
    }
    return result;
}

std::optional<std::vector<TypeId>> bundlePositions(const Scope* scope, TypeId ty)
{
    ty = follow(ty);
    const ExternType* etv = get<ExternType>(ty);
    if (!etv)
        return std::nullopt;

    if (std::optional<TypeFun> big = bundleExport(scope, kBigBundleName))
    {
        bool isBig = etv->genericTemplate && follow(*etv->genericTemplate) == follow(big->type) && etv->instantiatedTypePackParams.size() == 1;
        if (isBig)
        {
            auto [positions, tail] = flatten(etv->instantiatedTypePackParams[0]);
            if (tail)
                return std::nullopt;
            return positions;
        }
    }

    for (size_t size = 0; size < kBundleClassCount; size++)
    {
        std::optional<TypeFun> declared = bundleExport(scope, kBundleClassNames[size]);
        if (!declared)
            continue;

        TypeId declaredTy = follow(declared->type);
        if (size == 0 && ty == declaredTy)
            return std::vector<TypeId>{};
        if (etv->genericTemplate && follow(*etv->genericTemplate) == declaredTy && etv->instantiatedTypeParams.size() == size)
            return etv->instantiatedTypeParams;
    }
    return std::nullopt;
}

// Luwu bundles: the bundle class instance whose positions have the types `positions`, then the types of `rest` when
// there's a rest, or nullopt past the bundle limit. A bundle with a rest (`.(number, T...)`) has no size the checker
// knows, so it's a `BigBundle`, which any size fits by position.
static std::optional<TypeId> bundleType(
    const MagicFunctionCallContext& context,
    std::vector<TypeId> positions,
    std::optional<TypePackId> rest = std::nullopt
)
{
    if (positions.size() > kBundleLimit)
        return std::nullopt;

    bool fixed = !rest && positions.size() < kBundleClassCount;
    const Scope* scope = context.constraint->scope.get();
    std::optional<TypeFun> declared = bundleExport(scope, fixed ? kBundleClassNames[positions.size()] : kBigBundleName);
    if (!declared)
        return std::nullopt;
    if (fixed && positions.empty())
        return declared->type;

    TypeArena* arena = context.solver->arena;
    std::vector<TypeId> typeArguments;
    std::vector<TypePackId> packArguments;
    if (fixed)
        typeArguments = std::move(positions);
    else
        packArguments.push_back(arena->addTypePack(TypePack{std::move(positions), rest}));

    std::vector<TypeId> copiedReferences;
    TypeId instance = instantiateGenericNominal(arena, declared->type, std::move(typeArguments), std::move(packArguments), copiedReferences);
    for (TypeId reference : copiedReferences)
        context.solver->queueExpansion(reference, context.constraint->scope, context.constraint->location);
    return instance;
}

// Luwu builtin classes: what `typeof` gives an object of each class the `collections` library exports
// (luaopen_collections)
static const std::pair<const char*, const char*> kCollectionsTypeofNames[] = {
    {"orderedmap", "OrderedMap"},
    {"vec", "Vec"},
    {"vecdeque", "VecDeque"},
    {"text", "Text"},
};

// Luwu builtin classes: what `typeof` gives an object of each global result class (luaopen_result)
static const std::pair<const char*, const char*> kResultTypeofNames[] = {
    {"some", "Some"},
    {"ok", "Ok"},
    {"err", "Err"},
};

bool isBuiltinClassTypeofName(const std::string& name)
{
    if (name == "bundle")
        return bundleLibraryEnabled();
    // Luwu Text: the collections library has `Text` only with the `u8` integers and Unicode text it's built on
    if (name == "text")
        return collectionsLibraryEnabled() && integerLibraryEnabled() && FFlag::DebugLuwuUnicodeText;
    for (const auto& [typeofName, className] : kCollectionsTypeofNames)
    {
        if (name == typeofName)
            return collectionsLibraryEnabled();
    }
    for (const auto& [typeofName, className] : kResultTypeofNames)
    {
        if (name == typeofName)
            return resultLibraryEnabled();
    }
    return false;
}

// Luwu builtin classes: the class type of the `collections` or result class whose objects `typeof` names `name`
static std::optional<TypeId> collectionsTypeofType(const Scope* globalScope, const std::string& name)
{
    for (const auto& [typeofName, className] : kCollectionsTypeofNames)
    {
        if (name != typeofName)
            continue;
        if (std::optional<TypeFun> declared = globalScope->lookupImportedType("collections", className))
            return follow(declared->type);
    }
    for (const auto& [typeofName, className] : kResultTypeofNames)
    {
        if (name != typeofName)
            continue;
        if (std::optional<TypeFun> declared = globalScope->lookupType(className))
            return follow(declared->type);
    }
    return std::nullopt;
}

std::optional<TypeId> builtinClassTypeofType(
    TypeArena* arena,
    NotNull<BuiltinTypes> builtinTypes,
    const Scope* globalScope,
    const std::string& name,
    std::vector<TypeId>& copiedReferences
)
{
    if (name != "bundle")
        return collectionsTypeofType(globalScope, name);

    // `.(...unknown)`, which every bundle is (isAnyBundle)
    std::optional<TypeFun> big = bundleExport(globalScope, kBigBundleName);
    if (!big)
        return std::nullopt;
    TypePackId anyPositions = arena->addTypePack(TypePack{{}, arena->addTypePack(VariadicTypePack{builtinTypes->unknownType})});
    return instantiateGenericNominal(arena, big->type, {}, {anyPositions}, copiedReferences);
}

std::optional<std::string> fixedElementContainerName(TypeArena* arena, const Scope* scope, TypeId classValue)
{
    const ExternType* classType = get<ExternType>(follow(classValue));
    const Obj* instance = classType && classType->relation ? classType->relation->get_if<Obj>() : nullptr;
    const ExternType* object = instance ? get<ExternType>(follow(instance->ty)) : nullptr;
    if (!object)
        return std::nullopt;
    TypeId objectTemplate = follow(object->genericTemplate.value_or(instance->ty));

    const Scope* globalScope = scope;
    while (globalScope->parent)
        globalScope = globalScope->parent.get();

    const std::pair<const char*, const char*> containers[] = {{"vec", "Vec"}, {"vecdeque", "VecDeque"}};
    for (const auto& [typeofName, name] : containers)
    {
        std::optional<TypeId> declared = collectionsTypeofType(globalScope, typeofName);
        if (declared && follow(*declared) == objectTemplate)
            return std::string(name);
    }
    return std::nullopt;
}

// The name in `names` whose builtin global type is `object` or the generic type that `object` instantiates, or nullptr
static const char* findGlobalNominal(const Scope* scope, TypeId object, std::initializer_list<const char*> names)
{
    object = follow(object);
    const ExternType* type = get<ExternType>(object);
    if (!type)
        return nullptr;
    TypeId objectTemplate = follow(type->genericTemplate.value_or(object));

    const Scope* globalScope = scope;
    while (globalScope->parent)
        globalScope = globalScope->parent.get();

    for (const char* name : names)
    {
        std::optional<TypeFun> declared = globalScope->lookupType(name);
        if (declared && follow(declared->type) == objectTemplate)
            return name;
    }
    return nullptr;
}

std::optional<BuiltinVariant> builtinVariant(const Scope* scope, TypeId ty)
{
    const char* name = findGlobalNominal(scope, ty, {"Some", "Ok", "Err"});
    if (!name)
        return std::nullopt;

    const ExternType* object = get<ExternType>(follow(ty));
    std::optional<TypeId> value;
    if (object->instantiatedTypeParams.size() == 1)
        value = object->instantiatedTypeParams[0];
    return BuiltinVariant{name, value};
}

std::optional<std::string> builtinEnumPlural(const Scope* scope, TypeId ty)
{
    if (findGlobalNominal(scope, ty, {"Option", "Some"}))
        return "options";
    if (findGlobalNominal(scope, ty, {"Result", "Ok", "Err"}))
        return "results";
    return std::nullopt;
}

// Luwu bundles: the position a literal number names, or nullopt for anything else
static std::optional<size_t> literalPosition(const AstExpr* expr)
{
    const AstExprConstantNumber* number = expr->as<AstExprConstantNumber>();
    if (!number || number->value != std::floor(number->value) || number->value < 0 || number->value > double(kBundleLimit))
        return std::nullopt;
    return size_t(number->value);
}

// Luwu bundles: the range of positions a call's literal arguments `first` and `last` name, defaulting to the whole bundle
// of `size` values. nullopt when an argument isn't a literal, or the range is out of bounds, which raises at runtime.
static std::optional<std::pair<size_t, size_t>> literalRange(const AstExprCall* call, size_t firstArg, size_t size)
{
    size_t first = 1;
    size_t last = size;
    if (call->args.size > firstArg)
    {
        std::optional<size_t> position = literalPosition(call->args.data[firstArg]);
        if (!position)
            return std::nullopt;
        first = *position;
    }
    if (call->args.size > firstArg + 1)
    {
        std::optional<size_t> position = literalPosition(call->args.data[firstArg + 1]);
        if (!position)
            return std::nullopt;
        last = *position;
    }

    bool inBounds = first >= 1 && last <= size && last + 1 >= first;
    if (!inBounds)
        return std::nullopt;
    return std::make_pair(first, last);
}

// Luwu bundles: the types of the positions a call's literal arguments `first` and `last` pick out of a bundle with a rest
// (`b:sub(2)`, `bundle.unpack(b, 2, 3)`). A range without an end keeps the rest: `.(number, T...)` from 2 is `T...`, and
// `.(number, ...string)` from 5 is `...string`. A range with an end has a size, and a generic pack's positions in it
// are `unknown`. nullopt when an argument isn't a literal, or a range without an end starts inside a generic pack.
static std::optional<TypePack> sliceBundleWithRest(
    NotNull<BuiltinTypes> builtinTypes,
    const AstExprCall* call,
    size_t firstArg,
    const BundleShape& shape
)
{
    size_t first = 1;
    if (call->args.size > firstArg)
    {
        std::optional<size_t> position = literalPosition(call->args.data[firstArg]);
        if (!position || *position < 1)
            return std::nullopt;
        first = *position;
    }

    if (call->args.size <= firstArg + 1)
    {
        if (first <= shape.head.size() + 1)
            return TypePack{std::vector<TypeId>(shape.head.begin() + (first - 1), shape.head.end()), shape.rest};
        if (shape.rest && get<VariadicTypePack>(follow(*shape.rest)))
            return TypePack{{}, shape.rest};
        return std::nullopt;
    }

    std::optional<size_t> last = literalPosition(call->args.data[firstArg + 1]);
    if (!last || *last + 1 < first)
        return std::nullopt;

    std::vector<TypeId> positions;
    for (size_t position = first; position <= *last; position++)
        positions.push_back(shape.at(builtinTypes, position - 1).value_or(builtinTypes->unknownType));
    return TypePack{std::move(positions), std::nullopt};
}

// Luwu bundles: the positions a call's literal arguments `first` and `last` pick out of a bundle (`b:sub(2, 3)`), or
// nullopt when an argument isn't a literal or the range is out of bounds
static std::optional<TypePack> sliceBundle(
    NotNull<BuiltinTypes> builtinTypes,
    const AstExprCall* call,
    size_t firstArg,
    const BundleShape& shape
)
{
    if (shape.rest)
        return sliceBundleWithRest(builtinTypes, call, firstArg, shape);

    std::optional<std::pair<size_t, size_t>> range = literalRange(call, firstArg, shape.head.size());
    if (!range)
        return std::nullopt;
    return TypePack{std::vector<TypeId>(shape.head.begin() + (range->first - 1), shape.head.begin() + range->second), std::nullopt};
}

// Luwu bundles: the union of the positions of a bundle that's only its rest, or nullopt for a generic pack
static std::optional<TypeId> anyRestPosition(NotNull<TypeArena> arena, TypePackId rest)
{
    return BundleShape{{}, rest}.anyPosition(arena);
}

namespace
{

// Luwu bundles: the types of `bundle.pack`, `bundle.unpack`, `bundle.concat`, `b:sub` and `b:with`. Each position of a
// bundle keeps its own type, and a literal position picks out one. Without enough to go on (a multiret argument, a
// position that isn't a literal) the declared types stand.
struct MagicBundle final : MagicFunction
{
    enum class Operation
    {
        Pack,
        Unpack,
        Concat,
        Sub,
        With,
    };

    explicit MagicBundle(Operation operation)
        : operation(operation)
    {
    }

    std::optional<WithPredicate<TypePackId>> handleOldSolver(TypeChecker&, const ScopePtr&, const AstExprCall&, WithPredicate<TypePackId>) override
    {
        return std::nullopt;
    }

    bool infer(const MagicFunctionCallContext& context) override
    {
        const auto& [argTypes, argTail] = flatten(context.arguments);
        NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;
        TypeArena* arena = context.solver->arena;

        std::optional<TypePackId> result;
        switch (operation)
        {
        case Operation::Pack:
        {
            // `bundle.pack(...)` with `...: T...` is a `.(T...)`
            if (std::optional<TypeId> bundle = bundleType(context, argTypes, argTail))
                result = arena->addTypePack({*bundle});
            break;
        }
        case Operation::Concat:
        {
            if (argTail)
                return false;
            std::vector<TypeId> head;
            std::optional<TypePackId> rest;
            for (TypeId arg : argTypes)
            {
                std::optional<BundleShape> part = bundleShapeOf(arg);
                if (!part)
                    return false;
                if (!rest)
                {
                    head.insert(head.end(), part->head.begin(), part->head.end());
                    rest = part->rest;
                    continue;
                }

                // Positions after a rest have no index the checker knows, so they join it: `.(...string)` then
                // `.(number)` is `.(...string | number)`. Past a generic pack, they could be anything.
                bool empty = part->head.empty() && !part->rest;
                if (empty)
                    continue;
                std::optional<TypeId> before = anyRestPosition(NotNull{arena}, *rest);
                std::optional<TypeId> after = part->anyPosition(NotNull{arena});
                TypeId joined = builtinTypes->unknownType;
                if (before && after)
                    joined = simplifyUnion(builtinTypes, NotNull{arena}, *before, *after).result;
                rest = arena->addTypePack(VariadicTypePack{joined});
            }
            if (std::optional<TypeId> bundle = bundleType(context, std::move(head), rest))
                result = arena->addTypePack({*bundle});
            break;
        }
        case Operation::Unpack:
        case Operation::Sub:
        {
            if (argTypes.empty())
                return false;
            std::optional<BundleShape> shape = bundleShapeOf(argTypes[0]);
            if (!shape)
                return false;

            // `b:sub(i, j)` doesn't list `b` among the call's arguments; `bundle.unpack(b, i, j)` does
            size_t firstArg = context.callSite->self ? 0 : 1;
            std::optional<TypePack> slice = sliceBundle(builtinTypes, context.callSite, firstArg, *shape);
            if (!slice)
            {
                // a range that isn't literal can hold any of the positions, as many times as the bundle has values
                std::optional<TypeId> anyPosition = shape->anyPosition(NotNull{arena});
                if (!anyPosition)
                    return false;
                slice = TypePack{{}, arena->addTypePack(VariadicTypePack{*anyPosition})};
            }

            if (operation == Operation::Unpack)
                result = arena->addTypePack(std::move(*slice));
            else if (std::optional<TypeId> bundle = bundleType(context, std::move(slice->head), slice->tail))
                result = arena->addTypePack({*bundle});
            break;
        }
        case Operation::With:
        {
            if (argTypes.size() < 3)
                return false;
            std::optional<BundleShape> shape = bundleShapeOf(argTypes[0]);
            if (!shape)
                return false;

            // A literal position takes the value's type. A literal position past the head is somewhere in the rest, and
            // any other position could be any of them.
            size_t positionArg = context.callSite->self ? 0 : 1;
            std::optional<size_t> position;
            if (context.callSite->args.size > positionArg)
                position = literalPosition(context.callSite->args.data[positionArg]);

            std::vector<TypeId>& head = shape->head;
            TypeId value = argTypes[2];
            bool exact = position && *position >= 1 && *position <= head.size();
            if (exact)
            {
                head[*position - 1] = value;
            }
            else
            {
                bool inRest = position && *position > head.size() && shape->rest;
                if (!inRest)
                {
                    for (TypeId& slot : head)
                        slot = simplifyUnion(builtinTypes, NotNull{arena}, slot, value).result;
                }
                if (shape->rest)
                {
                    std::optional<TypeId> anyPosition = anyRestPosition(NotNull{arena}, *shape->rest);
                    if (!anyPosition)
                        return false;
                    TypeId joined = simplifyUnion(builtinTypes, NotNull{arena}, *anyPosition, value).result;
                    shape->rest = arena->addTypePack(VariadicTypePack{joined});
                }
            }

            if (std::optional<TypeId> bundle = bundleType(context, std::move(head), shape->rest))
                result = arena->addTypePack({*bundle});
            break;
        }
        }

        if (!result)
            return false;

        asMutable(context.result)->ty.emplace<BoundTypePack>(*result);
        return true;
    }

private:
    Operation operation;
};

} // namespace

// Luwu collections and bundles: loads a builtin library's declarations as the exports of a module called `name`
// A builtin module's globals keep the documentation symbols every builtin has (`@luau/global/class`), which editors' docs
// files use, though loadDefinitionFile named them after the module (`@luau/class/global/class`)
static void restoreDocumentationSymbols(ScopePtr library, const std::string& moduleName)
{
    const std::string from = moduleName + "/global/";
    const std::string to = "@luau/global/";
    auto restore = [&](std::optional<std::string>& symbol)
    {
        if (symbol && symbol->compare(0, from.size(), from) == 0)
            symbol = to + symbol->substr(from.size());
    };

    for (auto& [name, binding] : library->bindings)
    {
        restore(binding.documentationSymbol);
        TableType* table = getMutable<TableType>(follow(binding.typeId));
        ExternType* externType = table ? nullptr : getMutable<ExternType>(follow(binding.typeId));
        TableType::Props* props = table ? &table->props : externType ? &externType->props() : nullptr;
        if (!props)
            continue;
        for (auto& [propName, prop] : *props)
            restore(prop.documentationSymbol);
    }
}

static void registerBuiltinModule(
    Frontend& frontend,
    GlobalTypes& globals,
    const Name& name,
    const std::string& source,
    bool typeCheckForAutocomplete
)
{
    // each module is its own definition module, so a type's definitionLocation points into one source
    const std::string moduleName = "@luau/" + name;
    ScopePtr library = std::make_shared<Scope>(globals.globalScope);
    LoadDefinitionFileResult result =
        frontend.loadDefinitionFile(globals, library, source, moduleName, /* captureComments */ false, typeCheckForAutocomplete);
    LUAU_ASSERT(result.success);
    restoreDocumentationSymbols(library, moduleName);
    globals.builtinModules.push_back({moduleName, source});

    // Luwu collections: `Groups` is what `v:groups(n)` gives, and it stays unnameable until loops are values (`loop`)
    std::unordered_map<Name, TypeFun> exported = library->exportedTypeBindings;
    if (name == "collections")
        exported.erase("Groups");

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a library that's a declared trait (`Error`) exports the trait
    // and its nested classes, `Error.NotFound`, which code names as the library's types
    if (exported.count(name))
    {
        // code names the trait's type without a prefix: `function missing(): Error`
        globals.globalScope->exportedTypeBindings[name] = exported[name];

        std::unordered_map<Name, TypeFun> members;
        const std::string prefix = name + ".";
        for (const auto& [typeName, fun] : exported)
        {
            if (typeName.compare(0, prefix.size(), prefix) == 0)
                members[typeName.substr(prefix.size())] = fun;
        }
        exported = std::move(members);
    }

    globals.globalScope->importedTypeBindings[name] = std::move(exported);
    globals.globalScope->importedModules[name] = moduleName;
    for (const auto& [symbol, binding] : library->bindings)
        globals.globalScope->bindings[symbol] = binding;
}

// Luwu bundles: gives the library's functions and each bundle class's `sub` and `with` their exact types (MagicBundle),
// and has the classes print as `.(A, B)`
static void prepareBundleTypes(GlobalTypes& globals)
{
    using Operation = MagicBundle::Operation;

    if (const TableType* library = get<TableType>(follow(getGlobalBinding(globals, "bundle"))))
    {
        const std::pair<const char*, Operation> functions[] = {
            {"pack", Operation::Pack},
            {"unpack", Operation::Unpack},
            {"concat", Operation::Concat},
            {"sub", Operation::Sub},
            {"with", Operation::With},
        };
        for (const auto& [name, operation] : functions)
        {
            auto prop = library->props.find(name);
            if (prop != library->props.end() && prop->second.readTy)
                attachMagicFunction(*prop->second.readTy, std::make_shared<MagicBundle>(operation));
        }
    }

    for (const auto& [name, declared] : globals.globalScope->importedTypeBindings["bundle"])
    {
        ExternType* etv = getMutable<ExternType>(follow(declared.type));
        if (!etv)
            continue;

        etv->printsAsBundle = true;

        // `b[n]` reads any position: the union of the positions' types, which a `BigBundle` can't spell
        if (!etv->instantiatedTypePackParams.empty())
        {
            etv->indexer = TableIndexer{globals.builtinTypes->numberType, globals.builtinTypes->unknownType, /* isReadOnly */ true};
        }
        else if (etv->instantiatedTypeParams.size() == 1)
        {
            etv->indexer = TableIndexer{globals.builtinTypes->numberType, etv->instantiatedTypeParams[0], /* isReadOnly */ true};
        }
        else if (!etv->instantiatedTypeParams.empty())
        {
            TypeId positions = globals.globalTypes.addType(UnionType{etv->instantiatedTypeParams});
            etv->indexer = TableIndexer{globals.builtinTypes->numberType, positions, /* isReadOnly */ true};
        }

        const std::pair<const char*, Operation> methods[] = {
            {"sub", Operation::Sub},
            {"with", Operation::With},
        };
        for (const auto& [method, operation] : methods)
        {
            auto prop = etv->props().find(method);
            if (prop != etv->props().end() && prop->second.readTy)
                attachMagicFunction(*prop->second.readTy, std::make_shared<MagicBundle>(operation));
        }
    }
}

// `class.Member`, or the global `Member` where the class library isn't a module (classLibraryIsModule)
static std::optional<TypeFun> lookupClassMemberType(const Scope& scope)
{
    if (std::optional<TypeFun> member = scope.lookupImportedType("class", "Member"))
        return member;
    return scope.lookupType("Member");
}

// Attaches MagicMemberIs to the `is` of `class.Member` and of each `class.Member<T>` that the class library returns.
// `class.members` returns a `class.Member<unknown>` with a copy of the method.
static void attachMagicMemberIs(GlobalTypes& globals)
{
    struct Attacher final : TypeOnceVisitor
    {
        TypeId member;

        explicit Attacher(TypeId member)
            : TypeOnceVisitor("attachMagicMemberIs", /* skipBoundTypes */ true)
            , member(member)
        {
        }

        bool visit(TypeId ty, const ExternType& etv) override
        {
            if (ty != member && (!etv.genericTemplate || follow(*etv.genericTemplate) != member))
                return false;

            auto method = etv.props().find("is");
            if (method != etv.props().end() && method->second.readTy)
                attachMagicFunction(*method->second.readTy, std::make_shared<MagicMemberIs>());
            return false;
        }
    };

    std::optional<TypeFun> member = lookupClassMemberType(*globals.globalScope);
    if (!member)
        return;

    // `class.Member<string>` is a `class.Member<unknown>` because nothing can change what a member holds
    attachTag(follow(member->type), kCovariantArgumentsTagName);

    Attacher attacher{follow(member->type)};
    attacher.traverse(member->type);
    attacher.traverse(getGlobalBinding(globals, "class"));
}

// Luwu Tags (rfcs/tags.md): makes `declared` a type of tags. It can be the objects of a builtin class (under `object`), a class
// value (under `class`), or an extern type (under `userdata`).
static void declareTagValues(NotNull<BuiltinTypes> builtinTypes, TypeId declared)
{
    ExternType* values = getMutable<ExternType>(follow(declared));
    LUAU_ASSERT(
        values && (values->parent == builtinTypes->objectType || values->parent == builtinTypes->classType || values->parent == builtinTypes->externType)
    );
    if (!values)
        return;

    values->parent = builtinTypes->tagType;
    values->root = builtinTypes->tagType;
}

// Luwu Tags (rfcs/tags.md): the instantiations the definitions made of `templates` before their classes became tag
// classes, like the `Some<T>` in `Option<T>`
struct EarlyTagInstantiations : TypeOnceVisitor
{
    NotNull<BuiltinTypes> builtinTypes;
    DenseHashSet<TypeId> templates{nullptr};

    explicit EarlyTagInstantiations(NotNull<BuiltinTypes> builtinTypes)
        : TypeOnceVisitor("EarlyTagInstantiations", /* skipBoundTypes */ true)
        , builtinTypes(builtinTypes)
    {
    }

    bool visit(TypeId ty, const ExternType& etv) override
    {
        bool instantiatesTemplate = etv.genericTemplate && templates.contains(follow(*etv.genericTemplate));
        if (instantiatesTemplate && etv.parent == builtinTypes->objectType)
            declareTagValues(builtinTypes, ty);
        return true;
    }
};

// Luwu Try Expressions: code names the variants of the builtin enums without a prefix, `Some<T>` for `Option.Some<T>`
static void exportEnumVariants(GlobalTypes& globals)
{
    std::unordered_map<Name, TypeFun>& types = globals.globalScope->exportedTypeBindings;
    const std::pair<const char*, const char*> variants[] = {{"Some", "Option.Some"}, {"Ok", "Result.Ok"}, {"Err", "Result.Err"}};
    for (const auto& [name, path] : variants)
    {
        if (auto it = types.find(path); it != types.end())
            types.insert_or_assign(name, TypeFun{it->second});
    }
}

// Luwu Enums (rfcs/nested-declarations.md): makes the primitive `None` a variant of the enum `Option`, next to its class `Some`
static void addNoneVariant(GlobalTypes& globals)
{
    std::optional<TypeFun> option = resultLibraryEnabled() ? globals.globalScope->lookupType("Option") : std::nullopt;
    if (!option)
        return;

    ExternType* enumType = getMutable<ExternType>(follow(option->type));
    LUAU_ASSERT(enumType && enumType->traitInfo && enumType->traitInfo->variants.size() == 1);
    enumType->traitInfo->variants.push_back(globals.builtinTypes->noneType);

    // `Option.None` reads it like the class `Option.Some`
    ExternType* enumValue = getMutable<ExternType>(follow(getGlobalBinding(globals, "Option")));
    LUAU_ASSERT(enumValue);
    enumValue->props()["None"] = Property::readonly(globals.builtinTypes->noneType);
}

// Luwu try expressions: leaves the parameter `why` out of the members of `Error.Uncatchable`. It's a scoped field in the VM,
// but a declaration can't say that. A class that implements the trait can have another member with the name `why`.
static void hideUncatchableText(GlobalTypes& globals)
{
    std::optional<TypeFun> uncatchable = globals.globalScope->lookupImportedType("Error", "Uncatchable");
    LUAU_ASSERT(uncatchable);

    ExternType* trait = getMutable<ExternType>(follow(uncatchable->type));
    LUAU_ASSERT(trait && trait->traitInfo);
    trait->props().erase("why");
}

void registerBuiltinGlobals(Frontend& frontend, GlobalTypes& globals, bool typeCheckForAutocomplete)
{
    LUAU_ASSERT(!globals.globalTypes.types.isFrozen());
    LUAU_ASSERT(!globals.globalTypes.typePacks.isFrozen());

    TypeArena& arena = globals.globalTypes;
    NotNull<BuiltinTypes> builtinTypes = globals.builtinTypes;
    NotNull<Scope> globalScope{globals.globalScope.get()};

    if (frontend.getLuauSolverMode() == SolverMode::New)
        builtinTypes->typeFunctions->addToScope(NotNull{&arena}, NotNull{globals.globalScope.get()});


    bool classLibraryModule = classLibraryIsModule(frontend.getLuauSolverMode());
    LoadDefinitionFileResult loadResult = frontend.loadDefinitionFile(
        globals,
        globals.globalScope,
        getBuiltinDefinitionSource(classLibraryModule),
        "@luau",
        /* captureComments */ false,
        typeCheckForAutocomplete
    );
    LUAU_ASSERT(loadResult.success);

    exportEnumVariants(globals);
    addNoneVariant(globals);

    // Luwu Tags (rfcs/tags.md): `Some` and `Ok` are tags with a field (addtagvariant in lresultlib.cpp). The definitions
    // declare them as classes. Their types become tags before anything instantiates the generic classes.
    if (FFlag::DebugLuwuTags && resultLibraryEnabled())
    {
        EarlyTagInstantiations instantiations{builtinTypes};
        for (const char* name : {"Some", "Ok"})
        {
            std::optional<TypeFun> declared = globals.globalScope->lookupType(name);
            LUAU_ASSERT(declared);
            if (!declared)
                continue;

            declareTagValues(builtinTypes, declared->type);
            declareTagValues(builtinTypes, getGlobalBinding(globals, name));
            instantiations.templates.insert(follow(declared->type));
        }

        for (const auto& [_, alias] : globals.globalScope->exportedTypeBindings)
            instantiations.traverse(alias.type);
        for (const auto& [_, alias] : globals.globalScope->privateTypeBindings)
            instantiations.traverse(alias.type);
        for (const auto& [_, binding] : globals.globalScope->bindings)
            instantiations.traverse(binding.typeId);
    }

    if (classLibraryModule)
        registerBuiltinModule(frontend, globals, "class", getClassDefinitionSource(), typeCheckForAutocomplete);

    if (FFlag::DebugLuwuRuntimeTypesLibrary)
        registerBuiltinModule(frontend, globals, "types", getTypesLibraryDefinitionSource(), typeCheckForAutocomplete);

    TypeId genericK = arena.addType(GenericType{globalScope, "K", Polarity::Mixed});
    TypeId genericV = arena.addType(GenericType{globalScope, "V", Polarity::Mixed});
    TypeId mapOfKtoV = arena.addType(TableType{{}, TableIndexer(genericK, genericV), globals.globalScope->level, TableState::Generic});

    std::optional<TypeId> stringMetatableTy = getMetatable(builtinTypes->stringType, builtinTypes);
    LUAU_ASSERT(stringMetatableTy);
    const TableType* stringMetatableTable = get<TableType>(follow(*stringMetatableTy));
    LUAU_ASSERT(stringMetatableTable);

    auto it = stringMetatableTable->props.find("__index");
    LUAU_ASSERT(it != stringMetatableTable->props.end());

    addGlobalBinding(globals, "string", *it->second.readTy, "@luau");
    addGlobalBinding(globals, "string", *it->second.writeTy, "@luau");

    // next<K, V>(t: Table<K, V>, i: K?) -> (K?, V)
    TypePackId nextArgsTypePack = arena.addTypePack(TypePack{{mapOfKtoV, makeOption(builtinTypes, arena, genericK)}});
    TypePackId nextRetsTypePack = arena.addTypePack(TypePack{{makeOption(builtinTypes, arena, genericK), genericV}});
    addGlobalBinding(globals, "next", arena.addType(FunctionType{{genericK, genericV}, {}, nextArgsTypePack, nextRetsTypePack}), "@luau");

    TypePackId pairsArgsTypePack = arena.addTypePack({mapOfKtoV});

    TypeId pairsNext = arena.addType(FunctionType{nextArgsTypePack, nextRetsTypePack});
    TypePackId pairsReturnTypePack = arena.addTypePack(TypePack{{pairsNext, mapOfKtoV, builtinTypes->nilType}});

    // pairs<K, V>(t: Table<K, V>) -> ((Table<K, V>, K?) -> (K, V), Table<K, V>, nil)
    addGlobalBinding(globals, "pairs", arena.addType(FunctionType{{genericK, genericV}, {}, pairsArgsTypePack, pairsReturnTypePack}), "@luau");

    TypeId genericMT = arena.addType(GenericType{globalScope, "MT", Polarity::Mixed});

    TableType tab{TableState::Generic, globals.globalScope->level};
    TypeId tabTy = arena.addType(std::move(tab));

    TypeId tableMetaMT = arena.addType(MetatableType{tabTy, genericMT});

    TypeId genericT = arena.addType(GenericType{globalScope, "T", Polarity::Mixed});

    if (frontend.getLuauSolverMode() == SolverMode::New)
    {
        // getmetatable : <T>(T) -> getmetatable<T>
        TypeId getmtReturn = arena.addType(TypeFunctionInstanceType{builtinTypes->typeFunctions->getmetatableFunc, {genericT}});
        addGlobalBinding(globals, "getmetatable", makeFunction(arena, std::nullopt, {genericT}, {}, {genericT}, {getmtReturn}), "@luau");
    }
    else
    {
        // getmetatable : <MT>({ @metatable MT, {+ +} }) -> MT
        addGlobalBinding(globals, "getmetatable", makeFunction(arena, std::nullopt, {genericMT}, {}, {tableMetaMT}, {genericMT}), "@luau");
    }

    if (frontend.getLuauSolverMode() == SolverMode::New)
    {
        // setmetatable<T: {}, MT>(T, MT) -> setmetatable<T, MT>
        TypeId setmtReturn = arena.addType(TypeFunctionInstanceType{builtinTypes->typeFunctions->setmetatableFunc, {genericT, genericMT}});
        addGlobalBinding(
            globals, "setmetatable", makeFunction(arena, std::nullopt, {genericT, genericMT}, {}, {genericT, genericMT}, {setmtReturn}), "@luau"
        );
    }
    else
    {
        // clang-format off
        // setmetatable<T: {}, MT>(T, MT) -> { @metatable MT, T }
        addGlobalBinding(globals, "setmetatable",
            arena.addType(
                FunctionType{
                    {genericMT},
                    {},
                    arena.addTypePack(TypePack{{tabTy, genericMT}}),
                    arena.addTypePack(TypePack{{tableMetaMT}})
                }
            ), "@luau"
        );
        // clang-format on
    }

    finalizeGlobalBindings(globals.globalScope);

    attachMagicFunction(getGlobalBinding(globals, "assert"), std::make_shared<MagicAssert>());
    attachMagicFunction(getGlobalBinding(globals, "pcall"), std::make_shared<MagicPcall>());

    if (frontend.getLuauSolverMode() == SolverMode::New)
    {
        // declare function assert<T>(value: T, errorMessage: string?): intersect<T, ~(false?)>
        TypeId genericT = arena.addType(GenericType{globalScope, "T", Polarity::Mixed});

        TypeId refinedTy = arena.addType(
            TypeFunctionInstanceType{
                NotNull{&builtinTypes->typeFunctions->intersectFunc}, {genericT, arena.addType(NegationType{builtinTypes->falsyType})}, {}
            }
        );

        TypeId assertTy = arena.addType(
            FunctionType{
                {genericT}, {}, arena.addTypePack(TypePack{{genericT, builtinTypes->optionalStringType}}), arena.addTypePack(TypePack{{refinedTy}})
            }
        );
        addGlobalBinding(globals, "assert", assertTy, "@luau");
    }

    attachMagicFunction(getGlobalBinding(globals, "setmetatable"), std::make_shared<MagicSetMetatable>());
    attachMagicFunction(getGlobalBinding(globals, "rawset"), std::make_shared<MagicRawset>());
    attachMagicFunction(getGlobalBinding(globals, "select"), std::make_shared<MagicSelect>());

    // Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): every `unpack*` shares one magic, since the batch
    // size is read off the call site rather than off the element type being unpacked
    if (FFlag::DebugLuwuBufferBatched)
    {
        if (TableType* btv = getMutable<TableType>(getGlobalBinding(globals, "buffer")))
        {
            static const char* const kUnpackNames[] = {
                "unpacki8",
                "unpacku8",
                "unpacki16",
                "unpacku16",
                "unpacki32",
                "unpacku32",
                "unpackf32",
                "unpackf64",
            };

            for (const char* name : kUnpackNames)
            {
                auto it = btv->props.find(name);
                if (it != btv->props.end())
                    attachMagicFunction(*it->second.readTy, std::make_shared<MagicUnpack>());
            }
        }
    }

    if (TableType* ttv = getMutable<TableType>(getGlobalBinding(globals, "table")))
    {
        if (frontend.getLuauSolverMode() == SolverMode::New)
        {
            // CLI-114044 - The new solver does not yet support generic tables,
            // which act, in an odd way, like generics that are constrained to
            // the top table type.  We do the best we can by modelling these
            // functions using unconstrained generics.  It's not quite right,
            // but it'll be ok for now.
            TypeId genericTy = arena.addType(GenericType{globalScope, "T", Polarity::Mixed});
            TypePackId thePack = arena.addTypePack({genericTy});
            TypeId idTyWithMagic = arena.addType(FunctionType{{genericTy}, {}, thePack, thePack});
            ttv->props["freeze"] = makeProperty(idTyWithMagic, "@luau/global/table.freeze");

            TypeId idTy = arena.addType(FunctionType{{genericTy}, {}, thePack, thePack});

            ttv->props["clone"] = makeProperty(idTy, "@luau/global/table.clone");
        }
        else
        {
            // tabTy is a generic table type which we can't express via declaration syntax yet
            ttv->props["freeze"] = makeProperty(makeFunction(arena, std::nullopt, {tabTy}, {tabTy}), "@luau/global/table.freeze");
            ttv->props["clone"] = makeProperty(makeFunction(arena, std::nullopt, {tabTy}, {tabTy}), "@luau/global/table.clone");
        }

        ttv->props["getn"].deprecated = true;
        ttv->props["getn"].deprecatedSuggestion = "#";
        ttv->props["foreach"].deprecated = true;
        ttv->props["foreachi"].deprecated = true;

        attachMagicFunction(*ttv->props["pack"].readTy, std::make_shared<MagicPack>());
        attachMagicFunction(*ttv->props["clone"].readTy, std::make_shared<MagicClone>());
        attachMagicFunction(*ttv->props["freeze"].readTy, std::make_shared<MagicFreeze>());
        attachMagicFunction(*ttv->props["sort"].readTy, std::make_shared<MagicSort>());
    }

    if (FFlag::LuwuClasses && FFlag::LuauAllowGlobalDeclarationToBeCalledClass)
    {
        if (TableType* ctv = getMutable<TableType>(getGlobalBinding(globals, "class")))
        {
            // Luwu class reflection (rfcs/classes): with it, `class.fields` lists `class.Member`s
            if (auto it = ctv->props.find("fields"); it != ctv->props.end() && it->second.readTy)
            {
                if (classReflectionEnabled())
                    attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassList>(MagicClassList::Lists::Fields));
                else
                    attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassFields>());
            }
            if (auto it = ctv->props.find("members"); it != ctv->props.end() && it->second.readTy)
                attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassList>(MagicClassList::Lists::Members));
            if (auto it = ctv->props.find("member"); it != ctv->props.end() && it->second.readTy)
                attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassMember>());
            attachMagicMemberIs(globals);
            if (auto it = ctv->props.find("name"); it != ctv->props.end() && it->second.readTy)
                attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassName>());
            if (auto it = ctv->props.find("of"); it != ctv->props.end() && it->second.readTy)
                attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassOf>());
            if (auto it = ctv->props.find("isinstance"); it != ctv->props.end() && it->second.readTy)
                attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassInstanceCheck>());
            if (auto it = ctv->props.find("implements"); it != ctv->props.end() && it->second.readTy)
                attachMagicFunction(*it->second.readTy, std::make_shared<MagicClassInstanceCheck>());
        }
    }

    TypeId requireTy = getGlobalBinding(globals, "require");
    attachTag(requireTy, kRequireTagName);
    attachMagicFunction(requireTy, std::make_shared<MagicRequire>());

    // Luwu collections and bundles: builtin modules. Their types are their exports, filed under the library's name the way
    // a required module's are, so code imports them (`type .{ Vec } = collections`, `const .{ Pair } = bundle`) or names
    // them (`collections.Vec<T>`) instead of finding them as globals. The library value is a global.
    // `bundle` goes first: `collections` declarations name its types.
    if (bundleLibraryEnabled())
    {
        registerBuiltinModule(frontend, globals, "bundle", getBundleDefinitionSource(), typeCheckForAutocomplete);
        prepareBundleTypes(globals);
    }
    if (collectionsLibraryEnabled())
    {
        registerBuiltinModule(frontend, globals, "collections", getCollectionsDefinitionSource(), typeCheckForAutocomplete);

        // Luwu Tags (rfcs/tags.md): `types.number` and the other values that describe a container's elements are
        // tags at runtime. Their type is the opaque `PrimitiveType` the collections declarations give them, unless a
        // fuller `types` library declares them otherwise.
        std::optional<Binding> types = FFlag::DebugLuwuTags ? globals.globalScope->linearSearchForBinding("types") : std::nullopt;
        const TableType* library = types ? get<TableType>(follow(types->typeId)) : nullptr;
        auto number = library ? library->props.find("number") : TableType::Props::const_iterator{};
        bool opaque = library && number != library->props.end() && number->second.readTy && get<ExternType>(follow(*number->second.readTy));
        if (opaque)
            declareTagValues(builtinTypes, *number->second.readTy);
    }
    // Luwu ast library: after `collections`, whose `Groups` NodeList's declaration names
    if (astLibraryEnabled())
        registerBuiltinModule(frontend, globals, "ast", getAstDefinitionSource(), typeCheckForAutocomplete);

    if (serializationLibraryEnabled(frontend.getLuauSolverMode()))
        registerBuiltinModule(frontend, globals, "serialization", getSerializationDefinitionSource(), typeCheckForAutocomplete);
    // Luwu structured runtime errors: `Error.NotIndexable` and the other variants are types too
    if (resultLibraryEnabled())
    {
        registerBuiltinModule(frontend, globals, "Error", getErrorDefinitionSource(), typeCheckForAutocomplete);
        hideUncatchableText(globals);
    }

    // Luwu Integers (rfcs/integers.md): `integer.Mode` is a type too
    if (integerLibraryEnabled())
        registerBuiltinModule(frontend, globals, "integer", getIntegerDefinitionSource(), typeCheckForAutocomplete);

    // Global scope cannot be the parent of the type checking environment because it can be changed by the embedder
    globals.globalTypeFunctionScope->exportedTypeBindings = globals.globalScope->exportedTypeBindings;
    globals.globalTypeFunctionScope->builtinTypeNames = globals.globalScope->builtinTypeNames;

    // Type function runtime also removes a few standard libraries and globals, so we will take only the ones that are defined
    static constexpr const char* typeFunctionRuntimeBindings[] = {
        // Libraries
        "math",
        "table",
        "string",
        "bit32",
        "utf8",
        "buffer",

        // Globals
        "None",
        "none",
        "assert",
        "error",
        "print",
        "next",
        "ipairs",
        "pairs",
        "select",
        "unpack",
        "getmetatable",
        "setmetatable",
        "rawget",
        "rawset",
        "rawlen",
        "rawequal",
        "tonumber",
        "tostring",
        "type",
        "typeof",
    };

    for (auto& name : typeFunctionRuntimeBindings)
    {
        AstName astName = globals.globalNames.names->get(name);
        LUAU_ASSERT(astName.value);

        globals.globalTypeFunctionScope->bindings[astName] = globals.globalScope->bindings[astName];
    }

    // Luwu: only the new solver runs type functions, and their typedefs use what only it understands (`read`)
    if (frontend.getLuauSolverMode() == SolverMode::New)
    {
        LoadDefinitionFileResult typeFunctionLoadResult = frontend.loadDefinitionFile(
            globals, globals.globalTypeFunctionScope, getTypeFunctionDefinitionSource(), "@luau", /* captureComments */ false, false
        );
        LUAU_ASSERT(typeFunctionLoadResult.success);

        // Luwu: `t:is("table")` narrows `t` to the table kind of `type`. Every kind shares the one `is`, so it is still the
        // magic function when `t` hasn't been narrowed yet.
        std::optional<TypeFun> typeKinds = globals.globalTypeFunctionScope->lookupType("type");
        const UnionType* kinds = typeKinds ? get<UnionType>(follow(typeKinds->type)) : nullptr;
        std::optional<TypeId> sharedIs;
        for (TypeId kind : kinds ? kinds->options : std::vector<TypeId>{})
        {
            TableType* kindTable = getMutable<TableType>(follow(kind));
            auto is = kindTable ? kindTable->props.find("is") : TableType::Props::iterator{};
            if (!kindTable || is == kindTable->props.end() || !is->second.readTy)
                continue;

            if (!sharedIs)
            {
                sharedIs = *is->second.readTy;
                attachMagicFunction(*sharedIs, std::make_shared<MagicTypeFunctionIs>());
            }

            is->second = Property::readonly(*sharedIs);
        }
    }

    finalizeGlobalBindings(globals.globalTypeFunctionScope);
}

static std::vector<TypeId> parseFormatString(NotNull<BuiltinTypes> builtinTypes, const char* data, size_t size)
{
    const char* options = "cdiouxXeEfgGqs*";

    std::vector<TypeId> result;

    for (size_t i = 0; i < size; ++i)
    {
        if (data[i] == '%')
        {
            i++;

            if (i < size && data[i] == '%')
                continue;

            // we just ignore all characters (including flags/precision) up until first alphabetic character
            while (i < size && !(data[i] > 0 && (isalpha(data[i]) || data[i] == '*')))
                i++;

            if (i == size)
                break;

            if (data[i] == 'q' || data[i] == 's')
                result.push_back(builtinTypes->stringType);
            else if (data[i] == '*')
                result.push_back(builtinTypes->unknownType);
            else if (strchr(options, data[i]))
                result.push_back(builtinTypes->numberType);
            else
                result.push_back(builtinTypes->errorRecoveryType(builtinTypes->anyType));
        }
    }

    return result;
}

std::optional<WithPredicate<TypePackId>> MagicFormat::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    AstExprConstantString* fmt = nullptr;
    if (auto index = expr.func->as<AstExprIndexName>(); index && expr.self)
    {
        if (auto group = index->expr->as<AstExprGroup>())
            fmt = group->expr->as<AstExprConstantString>();
        else
            fmt = index->expr->as<AstExprConstantString>();
    }

    if (!expr.self && expr.args.size > 0)
        fmt = expr.args.data[0]->as<AstExprConstantString>();

    if (!fmt)
        return std::nullopt;

    std::vector<TypeId> expected = parseFormatString(typechecker.builtinTypes, fmt->value.data, fmt->value.size);
    const auto& [params, tail] = flatten(paramPack);

    size_t paramOffset = 1;
    size_t dataOffset = expr.self ? 0 : 1;

    // unify the prefix one argument at a time
    for (size_t i = 0; i < expected.size() && i + paramOffset < params.size(); ++i)
    {
        Location location = expr.args.data[std::min(i + dataOffset, expr.args.size - 1)]->location;

        typechecker.unify(params[i + paramOffset], expected[i], scope, location);
    }

    // if we know the argument count or if we have too many arguments for sure, we can issue an error
    size_t numActualParams = params.size();
    size_t numExpectedParams = expected.size() + 1; // + 1 for the format string

    if (numExpectedParams != numActualParams && (!tail || numExpectedParams < numActualParams))
        typechecker.reportError(TypeError{expr.location, CountMismatch{numExpectedParams, std::nullopt, numActualParams}});

    return WithPredicate<TypePackId>{arena.addTypePack({typechecker.stringType})};
}

bool MagicFormat::infer(const MagicFunctionCallContext& context)
{
    TypeArena* arena = context.solver->arena;

    auto iter = begin(context.arguments);

    // we'll suppress any errors for `string.format` if the format string is error suppressing.
    if (iter == end(context.arguments) || shouldSuppressErrors(context.solver->normalizer, follow(*iter)) == ErrorSuppression::Suppress)
    {
        TypePackId resultPack = arena->addTypePack({context.solver->builtinTypes->stringType});
        asMutable(context.result)->ty.emplace<BoundTypePack>(resultPack);
        return true;
    }

    AstExprConstantString* fmt = nullptr;
    if (auto index = context.callSite->func->as<AstExprIndexName>(); index && context.callSite->self)
        fmt = unwrapGroup(index->expr)->as<AstExprConstantString>();

    if (!context.callSite->self && context.callSite->args.size > 0)
        fmt = context.callSite->args.data[0]->as<AstExprConstantString>();

    std::optional<std::string_view> formatString;
    if (fmt)
        formatString = {fmt->value.data, fmt->value.size};
    else if (auto singleton = get<SingletonType>(follow(*iter)))
    {
        if (auto stringSingleton = get<StringSingleton>(singleton))
            formatString = {stringSingleton->value};
    }

    if (!formatString)
        return false;

    std::vector<TypeId> expected = parseFormatString(context.solver->builtinTypes, formatString->data(), formatString->size());
    const auto& [params, tail] = flatten(context.arguments);

    size_t paramOffset = 1;

    // unify the prefix one argument at a time - needed if any of the involved types are free
    for (size_t i = 0; i < expected.size() && i + paramOffset < params.size(); ++i)
    {
        context.solver->unify(context.constraint, params[i + paramOffset], expected[i]);
    }

    // if we know the argument count or if we have too many arguments for sure, we can issue an error
    size_t numActualParams = params.size();
    size_t numExpectedParams = expected.size() + 1; // + 1 for the format string

    if (numExpectedParams != numActualParams && (!tail || numExpectedParams < numActualParams))
        context.solver->reportError(TypeError{context.callSite->location, CountMismatch{numExpectedParams, std::nullopt, numActualParams}});

    // This is invoked at solve time, so we just need to provide a type for the result of :/.format
    TypePackId resultPack = arena->addTypePack({context.solver->builtinTypes->stringType});
    asMutable(context.result)->ty.emplace<BoundTypePack>(resultPack);

    return true;
}

bool MagicFormat::typeCheck(const MagicFunctionTypeCheckContext& context)
{
    auto iter = begin(context.arguments);

    if (iter == end(context.arguments))
    {
        context.typechecker->reportError(CountMismatch{1, std::nullopt, 0, CountMismatch::Arg, true, "string.format"}, context.callSite->location);
        return true;
    }

    // we'll suppress any errors for `string.format` if the format string is error suppressing.
    if (shouldSuppressErrors(NotNull{&context.typechecker->normalizer}, follow(*iter)) == ErrorSuppression::Suppress)
    {
        return true;
    }

    AstExprConstantString* fmt = nullptr;
    if (auto index = context.callSite->func->as<AstExprIndexName>(); index && context.callSite->self)
        fmt = unwrapGroup(index->expr)->as<AstExprConstantString>();

    if (!context.callSite->self && context.callSite->args.size > 0)
        fmt = context.callSite->args.data[0]->as<AstExprConstantString>();

    std::optional<std::string_view> formatString;
    if (fmt)
        formatString = {fmt->value.data, fmt->value.size};
    else if (auto singleton = get<SingletonType>(follow(*iter)))
    {
        if (auto stringSingleton = get<StringSingleton>(singleton))
            formatString = {stringSingleton->value};
    }

    if (!formatString)
        return true;

    // CLI-150726: The block below effectively constructs a type pack and then type checks it by going parameter-by-parameter.
    // This does _not_ handle cases like:
    //
    //  local foo : () -> (...string) = (nil :: any)
    //  print(string.format("%s %d %s", foo()))
    //
    // ... which should be disallowed.

    std::vector<TypeId> expected = parseFormatString(context.builtinTypes, formatString->data(), formatString->size());

    const auto& [params, tail] = flatten(context.arguments);

    size_t paramOffset = 1;
    // Compare the expressions passed with the types the function expects to determine whether this function was called with : or .
    bool calledWithSelf = expected.size() == context.callSite->args.size;
    // unify the prefix one argument at a time
    for (size_t i = 0; i < expected.size() && i + paramOffset < params.size(); ++i)
    {
        TypeId actualTy = params[i + paramOffset];
        TypeId expectedTy = expected[i];
        Location location = context.callSite->args.data[std::min(context.callSite->args.size - 1, i + (calledWithSelf ? 0 : paramOffset))]->location;
        // use subtyping instead here
        SubtypingResult result = context.typechecker->subtyping->isSubtype(actualTy, expectedTy, context.checkScope);

        if (!result.isSubtype)
        {
            switch (shouldSuppressErrors(NotNull{&context.typechecker->normalizer}, actualTy))
            {
            case ErrorSuppression::Suppress:
                break;
            case ErrorSuppression::NormalizationFailed:
                break;
            case ErrorSuppression::DoNotSuppress:
                Reasonings reasonings = context.typechecker->explainReasonings(actualTy, expectedTy, location, result);

                if (!reasonings.suppressed)
                    context.typechecker->reportError(TypeMismatch{expectedTy, actualTy, reasonings.toString()}, location);
            }
        }
    }

    return true;
}

static std::vector<TypeId> parsePatternString(NotNull<BuiltinTypes> builtinTypes, const char* data, size_t size)
{
    std::vector<TypeId> result;
    int depth = 0;
    bool parsingSet = false;

    for (size_t i = 0; i < size; ++i)
    {
        if (data[i] == '%')
        {
            ++i;
            if (!parsingSet && i < size && data[i] == 'b')
                i += 2;
        }
        else if (!parsingSet && data[i] == '[')
        {
            parsingSet = true;
            if (i + 1 < size && data[i + 1] == ']')
                i += 1;
        }
        else if (parsingSet && data[i] == ']')
        {
            parsingSet = false;
        }
        else if (data[i] == '(')
        {
            if (parsingSet)
                continue;

            if (i + 1 < size && data[i + 1] == ')')
            {
                i++;
                result.push_back(builtinTypes->optionalNumberType);
                continue;
            }

            ++depth;
            result.push_back(builtinTypes->optionalStringType);
        }
        else if (data[i] == ')')
        {
            if (parsingSet)
                continue;

            --depth;

            if (depth < 0)
                break;
        }
    }

    if (depth != 0 || parsingSet)
        return std::vector<TypeId>();

    if (result.empty())
        result.push_back(builtinTypes->optionalStringType);

    return result;
}

std::optional<WithPredicate<TypePackId>> MagicGmatch::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);
    const auto& [params, tail] = flatten(paramPack);

    if (params.size() != 2)
        return std::nullopt;

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    AstExprConstantString* pattern = nullptr;
    size_t index = expr.self ? 0 : 1;
    if (expr.args.size > index)
        pattern = expr.args.data[index]->as<AstExprConstantString>();

    if (!pattern)
        return std::nullopt;

    std::vector<TypeId> returnTypes = parsePatternString(typechecker.builtinTypes, pattern->value.data, pattern->value.size);

    if (returnTypes.empty())
        return std::nullopt;

    typechecker.unify(params[0], typechecker.stringType, scope, expr.args.data[0]->location);

    const TypePackId emptyPack = arena.addTypePack({});
    const TypePackId returnList = arena.addTypePack(std::move(returnTypes));
    const TypeId iteratorType = arena.addType(FunctionType{emptyPack, returnList});
    return WithPredicate<TypePackId>{arena.addTypePack({iteratorType})};
}

bool MagicGmatch::infer(const MagicFunctionCallContext& context)
{
    const auto& [params, tail] = flatten(context.arguments);

    if (params.size() != 2)
        return false;

    TypeArena* arena = context.solver->arena;

    AstExprConstantString* pattern = nullptr;
    size_t index = context.callSite->self ? 0 : 1;
    if (context.callSite->args.size > index)
        pattern = context.callSite->args.data[index]->as<AstExprConstantString>();

    if (!pattern)
        return false;

    std::vector<TypeId> returnTypes = parsePatternString(context.solver->builtinTypes, pattern->value.data, pattern->value.size);

    if (returnTypes.empty())
        return false;

    context.solver->unify(context.constraint, params[0], context.solver->builtinTypes->stringType);

    const TypePackId emptyPack = arena->addTypePack({});
    const TypePackId returnList = arena->addTypePack(std::move(returnTypes));
    const TypeId iteratorType = arena->addType(FunctionType{emptyPack, returnList});
    const TypePackId resTypePack = arena->addTypePack({iteratorType});
    asMutable(context.result)->ty.emplace<BoundTypePack>(resTypePack);

    return true;
}

std::optional<WithPredicate<TypePackId>> MagicMatch::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);
    const auto& [params, tail] = flatten(paramPack);

    if (params.size() < 2 || params.size() > 3)
        return std::nullopt;

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    AstExprConstantString* pattern = nullptr;
    size_t patternIndex = expr.self ? 0 : 1;
    if (expr.args.size > patternIndex)
        pattern = expr.args.data[patternIndex]->as<AstExprConstantString>();

    if (!pattern)
        return std::nullopt;

    std::vector<TypeId> returnTypes = parsePatternString(typechecker.builtinTypes, pattern->value.data, pattern->value.size);

    if (returnTypes.empty())
        return std::nullopt;

    typechecker.unify(params[0], typechecker.stringType, scope, expr.args.data[0]->location);

    const TypeId optionalNumber = arena.addType(UnionType{{typechecker.nilType, typechecker.numberType}});

    size_t initIndex = expr.self ? 1 : 2;
    if (params.size() == 3 && expr.args.size > initIndex)
        typechecker.unify(params[2], optionalNumber, scope, expr.args.data[initIndex]->location);

    const TypePackId returnList = arena.addTypePack(std::move(returnTypes));
    return WithPredicate<TypePackId>{returnList};
}

bool MagicMatch::infer(const MagicFunctionCallContext& context)
{
    const auto& [params, tail] = flatten(context.arguments);

    if (params.size() < 2 || params.size() > 3)
        return false;

    TypeArena* arena = context.solver->arena;

    AstExprConstantString* pattern = nullptr;
    size_t patternIndex = context.callSite->self ? 0 : 1;
    if (context.callSite->args.size > patternIndex)
        pattern = context.callSite->args.data[patternIndex]->as<AstExprConstantString>();

    if (!pattern)
        return false;

    std::vector<TypeId> returnTypes = parsePatternString(context.solver->builtinTypes, pattern->value.data, pattern->value.size);

    if (returnTypes.empty())
        return false;

    context.solver->unify(context.constraint, params[0], context.solver->builtinTypes->stringType);

    const TypeId optionalNumber = arena->addType(UnionType{{context.solver->builtinTypes->nilType, context.solver->builtinTypes->numberType}});

    size_t initIndex = context.callSite->self ? 1 : 2;
    if (params.size() == 3 && context.callSite->args.size > initIndex)
        context.solver->unify(context.constraint, params[2], optionalNumber);

    const TypePackId returnList = arena->addTypePack(std::move(returnTypes));
    asMutable(context.result)->ty.emplace<BoundTypePack>(returnList);

    return true;
}

std::optional<TypeId> MagicSort::unfilledArgument(TypePackId arguments) const
{
    std::optional<TypeId> first = Luau::first(arguments);
    if (!first)
        return std::nullopt;

    TypeId table = follow(*first);
    const TableType* ttv = get<TableType>(table);
    if (!ttv || ttv->state != TableState::Unsealed)
        return std::nullopt;

    if (!ttv->indexer)
        return table;

    const FreeType* element = get<FreeType>(follow(ttv->indexer->indexResultType));
    const bool nothing_written = element && get<NeverType>(follow(element->lowerBound));
    if (!nothing_written)
        return std::nullopt;

    return table;
}

// The type written to a table that's still being inferred. Passing the free element type itself to a comparator would let
// the comparator's body add to what the table holds.
static TypeId writtenElementType(TypeArena& arena, TypeId element)
{
    const FreeType* free_element = get<FreeType>(element);
    if (!free_element)
        return element;

    TypeId lower = follow(free_element->lowerBound);
    if (get<NeverType>(lower))
        return element;

    // A literal such as `{ "a" }` holds `"a"` or more, up to `string`
    TypeId upper = follow(free_element->upperBound);
    if (get<SingletonType>(lower) && get<PrimitiveType>(upper))
        return upper;

    const UnionType* options = get<UnionType>(lower);
    if (!options)
        return lower;

    // A free member is `element` itself or a type bounded by `element`
    std::vector<TypeId> written;
    for (TypeId option : options)
    {
        if (!get<FreeType>(follow(option)))
            written.push_back(follow(option));
    }

    if (written.empty())
        return element;

    if (written.size() == 1)
        return written.front();

    return arena.addType(UnionType{std::move(written)});
}

std::optional<TypeId> MagicSort::signatureFor(NotNull<ConstraintSolver> solver, TypePackId arguments) const
{
    std::optional<TypeId> first = Luau::first(arguments);
    if (!first)
        return std::nullopt;

    // The generic signature reports an argument that isn't an array
    const TableType* table = get<TableType>(follow(*first));
    if (!table || !table->indexer)
        return std::nullopt;

    TypeArena& arena = *solver->arena;
    const TypeId element = writtenElementType(arena, follow(table->indexer->indexResultType));

    // With nothing known about the elements, a comparator is checked against the generic signature
    const TypeId known = follow(element);
    const FreeType* free_element = get<FreeType>(known);
    const bool nothing_known = get<UnknownType>(known) || (free_element && get<NeverType>(follow(free_element->lowerBound)));
    if (nothing_known)
        return std::nullopt;

    // The first parameter is the argument's type. This call then adds nothing to what the table holds.
    const TypeId comparator = makeFunction(arena, std::nullopt, {element, element}, {solver->builtinTypes->booleanType});
    const TypeId optional_comparator = makeOption(solver->builtinTypes, arena, comparator);

    return makeFunction(arena, std::nullopt, {*first, optional_comparator}, {});
}

std::optional<WithPredicate<TypePackId>> MagicFind::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);
    const auto& [params, tail] = flatten(paramPack);

    if (params.size() < 2 || params.size() > 4)
        return std::nullopt;

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    AstExprConstantString* pattern = nullptr;
    size_t patternIndex = expr.self ? 0 : 1;
    if (expr.args.size > patternIndex)
        pattern = expr.args.data[patternIndex]->as<AstExprConstantString>();

    if (!pattern)
        return std::nullopt;

    bool plain = false;
    size_t plainIndex = expr.self ? 2 : 3;
    if (expr.args.size > plainIndex)
    {
        AstExprConstantBool* p = expr.args.data[plainIndex]->as<AstExprConstantBool>();
        plain = p && p->value;
    }

    std::vector<TypeId> returnTypes;
    if (!plain)
    {
        returnTypes = parsePatternString(typechecker.builtinTypes, pattern->value.data, pattern->value.size);

        if (returnTypes.empty())
            return std::nullopt;
    }

    typechecker.unify(params[0], typechecker.stringType, scope, expr.args.data[0]->location);

    const TypeId optionalNumber = arena.addType(UnionType{{typechecker.nilType, typechecker.numberType}});
    const TypeId optionalBoolean = arena.addType(UnionType{{typechecker.nilType, typechecker.booleanType}});

    size_t initIndex = expr.self ? 1 : 2;
    if (params.size() >= 3 && expr.args.size > initIndex)
        typechecker.unify(params[2], optionalNumber, scope, expr.args.data[initIndex]->location);

    if (params.size() == 4 && expr.args.size > plainIndex)
        typechecker.unify(params[3], optionalBoolean, scope, expr.args.data[plainIndex]->location);

    returnTypes.insert(returnTypes.begin(), {optionalNumber, optionalNumber});

    const TypePackId returnList = arena.addTypePack(std::move(returnTypes));
    return WithPredicate<TypePackId>{returnList};
}

bool MagicFind::infer(const MagicFunctionCallContext& context)
{
    const auto& [params, tail] = flatten(context.arguments);

    if (params.size() < 2 || params.size() > 4)
        return false;

    TypeArena* arena = context.solver->arena;
    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;

    AstExprConstantString* pattern = nullptr;
    size_t patternIndex = context.callSite->self ? 0 : 1;
    if (context.callSite->args.size > patternIndex)
        pattern = context.callSite->args.data[patternIndex]->as<AstExprConstantString>();

    if (!pattern)
        return false;

    bool plain = false;
    size_t plainIndex = context.callSite->self ? 2 : 3;
    if (context.callSite->args.size > plainIndex)
    {
        AstExprConstantBool* p = context.callSite->args.data[plainIndex]->as<AstExprConstantBool>();
        plain = p && p->value;
    }

    std::vector<TypeId> returnTypes;
    if (!plain)
    {
        returnTypes = parsePatternString(builtinTypes, pattern->value.data, pattern->value.size);

        if (returnTypes.empty())
            return false;
    }

    context.solver->unify(context.constraint, params[0], builtinTypes->stringType);

    const TypeId optionalNumber = arena->addType(UnionType{{builtinTypes->nilType, builtinTypes->numberType}});
    const TypeId optionalBoolean = arena->addType(UnionType{{builtinTypes->nilType, builtinTypes->booleanType}});

    size_t initIndex = context.callSite->self ? 1 : 2;
    if (params.size() >= 3 && context.callSite->args.size > initIndex)
        context.solver->unify(context.constraint, params[2], optionalNumber);

    if (params.size() == 4 && context.callSite->args.size > plainIndex)
        context.solver->unify(context.constraint, params[3], optionalBoolean);

    returnTypes.insert(returnTypes.begin(), {optionalNumber, optionalNumber});

    const TypePackId returnList = arena->addTypePack(std::move(returnTypes));
    asMutable(context.result)->ty.emplace<BoundTypePack>(returnList);
    return true;
}

std::optional<WithPredicate<TypePackId>> MagicPcall::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    // pcall() is only magic in the new solver.
    return std::nullopt;
}

// In the specific case that pcall's first argument returns 0 values, the result
// of pcall is itself (boolean, unknown) Else treat it as an ordinary function
// per its type in EmbeddedBuiltinDefinitions.cpp
bool MagicPcall::infer(const MagicFunctionCallContext& ctx)
{
    const auto [argHead, argTail] = flatten(ctx.arguments);

    if (argHead.empty())
        return false;

    TypeId fnTy = follow(argHead[0]);
    const FunctionType* fn = get<FunctionType>(fnTy);
    if (!fn)
        return false;

    const auto [fnReturnHead, fnReturnTail] = flatten(fn->retTypes);
    if (!fnReturnHead.empty() || fnReturnTail.has_value())
        return false;

    TypePackId res = ctx.solver->arena->addTypePack({ctx.solver->builtinTypes->booleanType, ctx.solver->builtinTypes->unknownType});
    asMutable(ctx.result)->ty.emplace<BoundTypePack>(res);

    return true;
}

TypeId makeStringMetatable(NotNull<BuiltinTypes> builtinTypes, SolverMode mode)
{
    NotNull<TypeArena> arena{builtinTypes->arena.get()};

    const TypeId nilType = builtinTypes->nilType;
    const TypeId numberType = builtinTypes->numberType;
    const TypeId booleanType = builtinTypes->booleanType;
    const TypeId stringType = builtinTypes->stringType;

    const TypeId optionalNumber = arena->addType(UnionType{{nilType, numberType}});
    const TypeId optionalString = arena->addType(UnionType{{nilType, stringType}});
    const TypeId optionalBoolean = arena->addType(UnionType{{nilType, booleanType}});

    const TypePackId oneStringPack = arena->addTypePack({stringType});
    const TypePackId anyTypePack = builtinTypes->anyTypePack;

    const TypePackId variadicTailPack = mode == SolverMode::New ? builtinTypes->unknownTypePack : anyTypePack;
    const TypePackId emptyPack = arena->addTypePack({});
    const TypePackId stringVariadicList = arena->addTypePack(TypePackVar{VariadicTypePack{stringType}});
    const TypePackId numberVariadicList = arena->addTypePack(TypePackVar{VariadicTypePack{numberType}});


    FunctionType formatFTV{arena->addTypePack(TypePack{{stringType}, variadicTailPack}), oneStringPack};
    formatFTV.isCheckedFunction = true;
    const TypeId formatFn = arena->addType(std::move(formatFTV));
    attachMagicFunction(formatFn, std::make_shared<MagicFormat>());


    const TypeId stringToStringType = makeFunction(*arena, std::nullopt, {}, {}, {stringType}, {}, {stringType}, /* checked */ true);

    const TypeId replArgType = arena->addType(
        UnionType{
            {stringType,
             arena->addType(TableType({}, TableIndexer(stringType, stringType), TypeLevel{}, TableState::Generic)),
             makeFunction(*arena, std::nullopt, {}, {}, {stringType}, {}, {stringType}, /* checked */ false)}
        }
    );
    const TypeId gsubFunc =
        makeFunction(*arena, stringType, {}, {}, {stringType, replArgType, optionalNumber}, {}, {stringType, numberType}, /* checked */ false);
    const TypeId gmatchFunc =
        makeFunction(*arena, stringType, {}, {}, {stringType}, {}, {arena->addType(FunctionType{emptyPack, stringVariadicList})}, /* checked */ true);
    attachMagicFunction(gmatchFunc, std::make_shared<MagicGmatch>());

    FunctionType matchFuncTy{
        arena->addTypePack({stringType, stringType, optionalNumber}), arena->addTypePack(TypePackVar{VariadicTypePack{stringType}})
    };
    matchFuncTy.isCheckedFunction = true;
    const TypeId matchFunc = arena->addType(std::move(matchFuncTy));
    attachMagicFunction(matchFunc, std::make_shared<MagicMatch>());

    FunctionType findFuncTy{
        arena->addTypePack({stringType, stringType, optionalNumber, optionalBoolean}),
        arena->addTypePack(TypePack{{optionalNumber, optionalNumber}, stringVariadicList})
    };
    findFuncTy.isCheckedFunction = true;
    const TypeId findFunc = arena->addType(std::move(findFuncTy));
    attachMagicFunction(findFunc, std::make_shared<MagicFind>());

    // string.byte : string -> number? -> number? -> ...number
    FunctionType stringDotByte{arena->addTypePack({stringType, optionalNumber, optionalNumber}), numberVariadicList};
    stringDotByte.isCheckedFunction = true;

    // string.char : .... number -> string
    FunctionType stringDotChar{numberVariadicList, arena->addTypePack({stringType})};
    stringDotChar.isCheckedFunction = true;

    // string.unpack : string -> string -> number? -> ...any
    FunctionType stringDotUnpack{
        arena->addTypePack(TypePack{{stringType, stringType, optionalNumber}}),
        variadicTailPack,
    };
    stringDotUnpack.isCheckedFunction = true;

    const TypeId splitResult = arena->addType(TableType{{}, TableIndexer{numberType, stringType}, TypeLevel{}, TableState::Sealed});
    TypeId splitFunc;
    // Luwu String Extensions (rfcs/string-extensions.md): split takes an optional maximum number of pieces.
    if (FFlag::LuwuStringExtensions)
    {
        splitFunc = makeFunction(
            *arena, stringType, {}, {}, {optionalString, optionalNumber}, {"sep", "maxpieces"}, {splitResult}, /* checked */ true
        );
    }
    else
    {
        splitFunc = makeFunction(*arena, stringType, {}, {}, {optionalString}, {}, {splitResult}, /* checked */ true);
    }

    TableType::Props stringLib = {
        {"byte", {arena->addType(std::move(stringDotByte))}},
        {"char", {arena->addType(std::move(stringDotChar))}},
        {"find", {findFunc}},
        {"format", {formatFn}}, // FIXME
        {"gmatch", {gmatchFunc}},
        {"gsub", {gsubFunc}},
        {"len", {makeFunction(*arena, stringType, {}, {}, {}, {}, {numberType}, /* checked */ true)}},
        {"lower", {stringToStringType}},
        {"match", {matchFunc}},
        {"rep", {makeFunction(*arena, stringType, {}, {}, {numberType}, {}, {stringType}, /* checked */ true)}},
        {"reverse", {stringToStringType}},
        {"sub", {makeFunction(*arena, stringType, {}, {}, {numberType, optionalNumber}, {}, {stringType}, /* checked */ true)}},
        {"upper", {stringToStringType}},
        {"split", {splitFunc}},
        {"pack",
         {arena->addType(
             FunctionType{
                 arena->addTypePack(TypePack{{stringType}, variadicTailPack}),
                 oneStringPack,
             }
         )}},
        {"packsize", {makeFunction(*arena, stringType, {}, {}, {}, {}, {numberType}, /* checked */ true)}},
        {"unpack", {arena->addType(std::move(stringDotUnpack))}},
    };

    if (FFlag::LuwuStringExtensions)
    {
        // Luwu String Extensions (rfcs/string-extensions.md): you can pass the trims any number of strings to remove. You
        // have to pass at least one needle to cutstart, cutend, startswith, endswith, and contains: `s:startswith()` is an
        // error.
        FunctionType trimFtv{{}, {}, arena->addTypePack(TypePack{{stringType}, stringVariadicList}), oneStringPack, {}, /* hasSelf */ true};
        trimFtv.argNames = {FunctionArgument{"self", {}}};
        trimFtv.isCheckedFunction = true;
        const TypeId trimFunc = arena->addType(std::move(trimFtv));

        const TypePackId needleTestParams = arena->addTypePack(TypePack{{stringType, stringType}, stringVariadicList});
        FunctionType needleTestFtv{{}, {}, needleTestParams, arena->addTypePack({booleanType}), {}, /* hasSelf */ true};
        needleTestFtv.argNames = {FunctionArgument{"self", {}}};
        needleTestFtv.isCheckedFunction = true;
        const TypeId needleTestFunc = arena->addType(std::move(needleTestFtv));

        stringLib["trim"] = {trimFunc};
        stringLib["trimstart"] = {trimFunc};
        stringLib["trimend"] = {trimFunc};
        FunctionType cutFtv{{}, {}, needleTestParams, oneStringPack, {}, /* hasSelf */ true};
        cutFtv.argNames = {FunctionArgument{"self", {}}};
        cutFtv.isCheckedFunction = true;
        const TypeId cutFunc = arena->addType(std::move(cutFtv));

        stringLib["cutstart"] = {cutFunc};
        stringLib["cutend"] = {cutFunc};
        stringLib["startswith"] = {needleTestFunc};
        stringLib["endswith"] = {needleTestFunc};
        stringLib["contains"] = {needleTestFunc};
        stringLib["replace"] = {makeFunction(
            *arena,
            stringType,
            {},
            {},
            {stringType, stringType, optionalNumber},
            {"old", "new", "max"},
            {stringType},
            /* checked */ true
        )};
    }

    if (FFlag::DebugLuwuUnicodeText)
    {
        // Luwu Unicode text handling: case mapping takes an optional locale, and encoding names are string singletons.
        auto singletons = [&](std::initializer_list<const char*> names)
        {
            std::vector<TypeId> options;
            for (const char* name : names)
                options.push_back(arena->addType(SingletonType{StringSingleton{name}}));
            return arena->addType(UnionType{std::move(options)});
        };

        const TypeId optionalLocale = arena->addType(UnionType{{nilType, singletons({"tr", "az", "lt"})}});
        const TypeId caseFunc = makeFunction(*arena, stringType, {}, {}, {optionalLocale}, {"locale"}, {stringType}, /* checked */ true);

        const TypeId unicodeEncoding = singletons({"utf8", "utf16le", "utf16be", "utf32le", "utf32be"});
        const TypeId detectedEncoding = singletons({"utf8", "utf16le", "utf16be", "utf32le", "utf32be", "unknown"});
        const TypeId optionalEncoding = arena->addType(UnionType{{nilType, unicodeEncoding}});

        stringLib["lowercase"] = {caseFunc};
        stringLib["uppercase"] = {caseFunc};
        stringLib["casefold"] = {caseFunc};
        stringLib["encoding"] = {makeFunction(*arena, stringType, {}, {}, {}, {}, {detectedEncoding, booleanType}, /* checked */ true)};
        stringLib["transcode"] = {makeFunction(
            *arena,
            stringType,
            {},
            {},
            {unicodeEncoding, optionalEncoding},
            {"to", "from"},
            {stringType},
            /* checked */ true
        )};
        stringLib["textlen"] = {makeFunction(*arena, stringType, {}, {}, {}, {}, {numberType}, /* checked */ true)};
        stringLib["textsub"] = {makeFunction(*arena, stringType, {}, {}, {numberType, optionalNumber}, {"i", "j"}, {stringType}, /* checked */ true)};
    }

    // Luwu Text: `s:text()` gives a `collections.Text`. The collections library declares that class after this table is
    // made, so the call reads it from the calling module's scope (MagicStringText).
    if (collectionsLibraryEnabled() && integerLibraryEnabled() && FFlag::DebugLuwuUnicodeText)
    {
        TypeId textFunc = makeFunction(*arena, stringType, {}, {}, {}, {}, {builtinTypes->unknownType}, /* checked */ true);
        attachMagicFunction(textFunc, std::make_shared<MagicStringText>());
        stringLib["text"] = {textFunc};
    }

    assignPropDocumentationSymbols(stringLib, "@luau/global/string");

    TypeId tableType = arena->addType(TableType{std::move(stringLib), std::nullopt, TypeLevel{}, TableState::Sealed});

    if (TableType* ttv = getMutable<TableType>(tableType))
        ttv->name = "typeof(string)";

    return arena->addType(TableType{{{{"__index", {tableType}}}}, std::nullopt, TypeLevel{}, TableState::Sealed});
}

std::optional<WithPredicate<TypePackId>> MagicSelect::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);

    (void)scope;

    if (expr.args.size <= 0)
    {
        typechecker.reportError(TypeError{expr.location, GenericError{"select should take 1 or more arguments"}});
        return std::nullopt;
    }

    AstExpr* arg1 = expr.args.data[0];
    if (AstExprConstantNumber* num = arg1->as<AstExprConstantNumber>())
    {
        const auto& [v, tail] = flatten(paramPack);

        int offset = int(num->value);
        if (offset > 0)
        {
            if (size_t(offset) < v.size())
            {
                std::vector<TypeId> result(v.begin() + offset, v.end());
                return WithPredicate<TypePackId>{typechecker.currentModule->internalTypes->addTypePack(TypePack{std::move(result), tail})};
            }
            else if (tail)
                return WithPredicate<TypePackId>{*tail};
        }

        typechecker.reportError(TypeError{arg1->location, GenericError{"bad argument #1 to select (index out of range)"}});
    }
    else if (AstExprConstantString* str = arg1->as<AstExprConstantString>())
    {
        if (str->value.size == 1 && str->value.data[0] == '#')
            return WithPredicate<TypePackId>{typechecker.currentModule->internalTypes->addTypePack({typechecker.numberType})};
    }

    return std::nullopt;
}

bool MagicSelect::infer(const MagicFunctionCallContext& context)
{
    if (context.callSite->args.size <= 0)
    {
        context.solver->reportError(TypeError{context.callSite->location, GenericError{"select should take 1 or more arguments"}});
        return false;
    }

    AstExpr* arg1 = context.callSite->args.data[0];

    if (AstExprConstantNumber* num = arg1->as<AstExprConstantNumber>())
    {
        const auto& [v, tail] = flatten(context.arguments);

        int offset = int(num->value);
        if (offset > 0)
        {
            if (size_t(offset) < v.size())
            {
                std::vector<TypeId> res(v.begin() + offset, v.end());
                TypePackId resTypePack = context.solver->arena->addTypePack({std::move(res), tail});
                asMutable(context.result)->ty.emplace<BoundTypePack>(resTypePack);
            }
            else if (tail)
                asMutable(context.result)->ty.emplace<BoundTypePack>(*tail);

            return true;
        }

        return false;
    }

    if (AstExprConstantString* str = arg1->as<AstExprConstantString>())
    {
        if (str->value.size == 1 && str->value.data[0] == '#')
        {
            TypePackId numberTypePack = context.solver->arena->addTypePack({context.solver->builtinTypes->numberType});
            asMutable(context.result)->ty.emplace<BoundTypePack>(numberTypePack);
            return true;
        }
    }

    return false;
}

std::optional<WithPredicate<TypePackId>> MagicSetMetatable::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);

    if (size(paramPack) < 2 && finite(paramPack))
        return std::nullopt;

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    std::vector<TypeId> expectedArgs = typechecker.unTypePack(scope, paramPack, 2, expr.location);

    TypeId target = follow(expectedArgs[0]);
    TypeId mt = follow(expectedArgs[1]);

    typechecker.tablify(target);
    typechecker.tablify(mt);

    if (const auto& tab = get<TableType>(target))
    {
        if (target->persistent)
        {
            typechecker.reportError(TypeError{expr.location, CannotExtendTable{target, CannotExtendTable::Metatable}});
        }
        else
        {
            const TableType* mtTtv = get<TableType>(mt);
            MetatableType mtv{target, mt};
            if ((tab->name || tab->syntheticName) && (mtTtv && (mtTtv->name || mtTtv->syntheticName)))
            {
                std::string tableName = tab->name ? *tab->name : *tab->syntheticName;
                std::string metatableName = mtTtv->name ? *mtTtv->name : *mtTtv->syntheticName;

                if (tableName == metatableName)
                    mtv.syntheticName = tableName;
            }

            TypeId mtTy = arena.addType(std::move(mtv));

            if (expr.args.size < 1)
                return std::nullopt;

            if (!expr.self)
            {
                AstExpr* targetExpr = expr.args.data[0];
                if (AstExprLocal* targetLocal = targetExpr->as<AstExprLocal>())
                {
                    const Name targetName(targetLocal->local->name.value);
                    scope->bindings[targetLocal->local] = Binding{mtTy, expr.location};
                }
            }

            return WithPredicate<TypePackId>{arena.addTypePack({mtTy})};
        }
    }
    else if (get<AnyType>(target) || get<ErrorType>(target) || isTableIntersection(target))
    {
    }
    else if (isTableUnion(target))
    {
        const UnionType* ut = get<UnionType>(target);
        LUAU_ASSERT(ut);

        std::vector<TypeId> resultParts;

        for (TypeId ty : ut)
            resultParts.push_back(arena.addType(MetatableType{ty, mt}));

        return WithPredicate<TypePackId>{arena.addTypePack({arena.addType(UnionType{std::move(resultParts)})})};
    }
    else
    {
        typechecker.reportError(TypeError{expr.location, GenericError{"setmetatable should take a table"}});
    }

    return WithPredicate<TypePackId>{arena.addTypePack({target})};
}

// Luwu: the metamethods a metatable is read for. Each is looked up on the metatable itself, never through its `__index`.
static constexpr const char* kMetamethods[] = {
    "__add",     "__sub",  "__mul",      "__div",  "__idiv", "__mod", "__pow", "__unm",  "__concat", "__eq",  "__lt",
    "__le",      "__len",  "__call",     "__iter", "__tostring", "__newindex", "__metatable", "__mode", "__push", "__pop",
};

// Luwu: `setmetatable(t, { __index = methods })` where `methods` defines `__push` or `__tostring`: the VM looks those up
// on the metatable itself, so they never run from `__index`. A methods table with its own `__index` is itself a
// metatable (`Base.__index = Base` for inheritance), and its metamethods are meant for it, so it isn't reported.
static void reportMetamethodsOnIndex(const MagicFunctionTypeCheckContext& context)
{
    auto it = begin(context.arguments);
    if (it == end(context.arguments) || ++it == end(context.arguments))
        return;

    const TableType* metatable = get<TableType>(follow(*it));
    if (!metatable)
        return;

    auto index = metatable->props.find("__index");
    if (index == metatable->props.end() || !index->second.readTy)
        return;

    const TableType* methods = get<TableType>(follow(*index->second.readTy));
    if (!methods || methods->props.count("__index"))
        return;

    // the `__index = ...` value when the metatable is written at the call, or else the metatable
    Location location = context.callSite->location;
    if (context.callSite->args.size >= 2)
    {
        AstExpr* metatableExpr = context.callSite->args.data[1];
        location = metatableExpr->location;
        if (AstExprTable* literal = metatableExpr->as<AstExprTable>())
        {
            for (const AstExprTable::Item& item : literal->items)
            {
                AstExprConstantString* key = item.key ? item.key->as<AstExprConstantString>() : nullptr;
                if (key && std::string_view(key->value.data, key->value.size) == "__index")
                    location = item.value->location;
            }
        }
    }

    // one the metatable also has is a method that shares the metamethod's code, which is fine
    for (const char* name : kMetamethods)
    {
        if (methods->props.count(name) && !metatable->props.count(name))
            context.typechecker->reportError(
                GenericError{format("Metamethod '%s' should go directly on the metatable, not on __index", name)}, location
            );
    }
}

bool MagicSetMetatable::infer(const MagicFunctionCallContext&)
{
    return false;
}

// Luwu Classes (rfcs/classes): the table library and the raw functions raise "table expected, got object" for an
// object, class or trait value. Several of them are declared over an unconstrained generic (`<T>(T) -> T`), so nothing
// else rejects one. Constraining the generic to tables instead would also reject generic code that passes a `T` along.
// Returns true when it reported an error.
static bool reportLuwuNominalFirstArgument(const MagicFunctionTypeCheckContext& ctx)
{
    if (ctx.callSite->args.size == 0)
        return false;

    const auto& [paramTypes, _] = flatten(ctx.arguments);
    if (paramTypes.empty())
        return false;

    TypeId firstArgument = follow(paramTypes[0]);
    if (!luwuNominalKindOf(firstArgument))
        return false;

    ctx.typechecker->reportError(TypeMismatch{ctx.builtinTypes->tableType, firstArgument}, ctx.callSite->args.data[0]->location);
    return true;
}

// Luwu: the metamethods that get the table they're set on as their first argument
static constexpr const char* kSelfFirstMetamethods[] = {"__call", "__index", "__newindex", "__tostring", "__len", "__iter", "__unm"};

static bool getsSelfFirst(std::string_view name)
{
    for (const char* metamethod : kSelfFirstMetamethods)
    {
        if (name == metamethod)
            return true;
    }
    return false;
}

// A primitive other than `table`, a singleton, or a union of them. The table passed to setmetatable is often `{}` with
// its fields set later, so a table type that doesn't fit it yet isn't reported.
static bool cannotBeATable(TypeId ty, int depth = 0)
{
    // types can be cyclic, and nested unions this deep aren't worth the walk
    constexpr int kMaxDepth = 8;
    if (depth > kMaxDepth)
        return false;

    ty = follow(ty);
    if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
        return primitive->type != PrimitiveType::Table;

    if (get<SingletonType>(ty))
        return true;

    const UnionType* unionType = get<UnionType>(ty);
    if (!unionType)
        return false;

    for (TypeId option : unionType->options)
    {
        if (!cannotBeATable(option, depth + 1))
            return false;
    }
    return true;
}

// Luwu: `setmetatable(t, { __call = function(name: string) ... end })` where the annotated first parameter can't hold
// `t`. Lua passes the table itself first, so the parameter meant for the first argument is the second one.
static void reportMetamethodsMissingSelf(const MagicFunctionTypeCheckContext& context)
{
    if (context.callSite->args.size < 2)
        return;

    AstExprTable* literal = context.callSite->args.data[1]->as<AstExprTable>();
    const auto& [argumentTypes, _] = flatten(context.arguments);
    if (!literal || argumentTypes.size() < 2)
        return;

    TypeId table = follow(argumentTypes[0]);
    const TableType* metatable = get<TableType>(follow(argumentTypes[1]));
    if (!metatable)
        return;

    for (const AstExprTable::Item& item : literal->items)
    {
        AstExprConstantString* key = item.key ? item.key->as<AstExprConstantString>() : nullptr;
        AstExprFunction* function = item.value->as<AstExprFunction>();
        bool annotatedFirstParameter = function && function->args.size > 0 && function->args.data[0]->annotation;
        if (!key || !annotatedFirstParameter)
            continue;

        std::string name(key->value.data, key->value.size);
        auto prop = metatable->props.find(name);
        if (!getsSelfFirst(name) || prop == metatable->props.end() || !prop->second.readTy)
            continue;

        const FunctionType* functionType = get<FunctionType>(follow(*prop->second.readTy));
        if (!functionType)
            continue;

        const auto& [parameterTypes, _tail] = flatten(functionType->argTypes);
        if (parameterTypes.empty() || !cannotBeATable(parameterTypes[0]))
            continue;

        SubtypingResult fits = context.typechecker->subtyping->isSubtype(table, parameterTypes[0], context.checkScope);
        if (fits.isSubtype || fits.isErrorSuppressing)
            continue;

        AstLocal* parameter = function->args.data[0];
        if (parameter->name == "self")
            context.typechecker->reportError(
                GenericError{format("'self' here is the table, which isn't a '%s'", toString(parameterTypes[0]).c_str())}, parameter->location
            );
        else
            context.typechecker->reportError(MetamethodMissingSelf{name, parameter->name.value}, parameter->location);
    }
}

bool MagicSetMetatable::typeCheck(const MagicFunctionTypeCheckContext& ctx)
{
    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): metamethods in `__index`, then the classes check
    reportMetamethodsOnIndex(ctx);
    reportMetamethodsMissingSelf(ctx);
    return reportLuwuNominalFirstArgument(ctx);
}

bool MagicRawset::typeCheck(const MagicFunctionTypeCheckContext& ctx)
{
    return reportLuwuNominalFirstArgument(ctx);
}

bool MagicClone::typeCheck(const MagicFunctionTypeCheckContext& ctx)
{
    return reportLuwuNominalFirstArgument(ctx);
}

std::optional<WithPredicate<TypePackId>> MagicAssert::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, predicates] = std::move(withPredicate);

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    auto [head, tail] = flatten(paramPack);
    if (head.empty() && tail)
    {
        std::optional<TypeId> fst = first(*tail);
        if (!fst)
            return WithPredicate<TypePackId>{paramPack};
        head.push_back(*fst);
    }

    typechecker.resolve(predicates, scope, true);

    if (head.size() > 0)
    {
        auto [ty, ok] = typechecker.pickTypesFromSense(head[0], true, typechecker.builtinTypes->nilType);
        if (get<NeverType>(*ty))
            head = {*ty};
        else
            head[0] = *ty;
    }

    return WithPredicate<TypePackId>{arena.addTypePack(TypePack{std::move(head), tail})};
}

bool MagicAssert::infer(const MagicFunctionCallContext&)
{
    return false;
}

std::optional<WithPredicate<TypePackId>> MagicPack::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    const auto& [paramTypes, paramTail] = flatten(paramPack);

    std::vector<TypeId> options;
    options.reserve(paramTypes.size());
    for (auto type : paramTypes)
        options.push_back(type);

    if (paramTail)
    {
        if (const VariadicTypePack* vtp = get<VariadicTypePack>(*paramTail))
            options.push_back(vtp->ty);
    }

    options = reduceUnion(options);

    // table.pack()         -> {| n: number, [number]: nil |}
    // table.pack(1)        -> {| n: number, [number]: number |}
    // table.pack(1, "foo") -> {| n: number, [number]: number | string |}
    TypeId result = nullptr;
    if (options.empty())
        result = typechecker.nilType;
    else if (options.size() == 1)
        result = options[0];
    else
        result = arena.addType(UnionType{std::move(options)});

    TypeId packedTable =
        arena.addType(TableType{{{"n", {typechecker.numberType}}}, TableIndexer(typechecker.numberType, result), scope->level, TableState::Sealed});

    return WithPredicate<TypePackId>{arena.addTypePack({packedTable})};
}

bool MagicPack::infer(const MagicFunctionCallContext& context)
{

    TypeArena* arena = context.solver->arena;

    const auto& [paramTypes, paramTail] = flatten(context.arguments);

    std::vector<TypeId> options;
    options.reserve(paramTypes.size());
    for (auto type : paramTypes)
        options.push_back(type);

    if (paramTail)
    {
        if (const VariadicTypePack* vtp = get<VariadicTypePack>(*paramTail))
            options.push_back(vtp->ty);
    }

    options = reduceUnion(options);

    // table.pack()         -> {| n: number, [number]: nil |}
    // table.pack(1)        -> {| n: number, [number]: number |}
    // table.pack(1, "foo") -> {| n: number, [number]: number | string |}
    TypeId result = nullptr;
    if (options.empty())
        result = context.solver->builtinTypes->nilType;
    else if (options.size() == 1)
        result = options[0];
    else
        result = arena->addType(UnionType{std::move(options)});

    TypeId numberType = context.solver->builtinTypes->numberType;
    TypeId packedTable = arena->addType(TableType{{{"n", {numberType}}}, TableIndexer(numberType, result), {}, TableState::Sealed});

    TypePackId tableTypePack = arena->addTypePack({packedTable});
    asMutable(context.result)->ty.emplace<BoundTypePack>(tableTypePack);

    return true;
}

// ({+ +}) -> {+ +}
// <T: {}>(T) -> T
std::optional<WithPredicate<TypePackId>> MagicClone::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    auto [paramPack, _predicates] = std::move(withPredicate);

    TypeArena& arena = *typechecker.currentModule->internalTypes;

    // in the old solver, nonstrict in particular is really bad about inferring `...any` for things that are definitely present
    // and the only real way for us to deal with this is to just be more permissive here
    const auto& [paramTypes, paramTail] = extendTypePack(arena, typechecker.builtinTypes, paramPack, 1);
    if (paramTypes.empty() || expr.args.size == 0)
    {
        typechecker.reportError(expr.argLocation, CountMismatch{1, std::nullopt, 0});
        return std::nullopt;
    }

    TypeId inputType = follow(paramTypes[0]);

    if (!get<TableType>(inputType) && !get<IntersectionType>(inputType))
        return std::nullopt;

    if (auto intersectionTy = get<IntersectionType>(inputType))
    {
        for (auto ty : intersectionTy)
            if (!get<TableType>(ty))
                return std::nullopt;
    }

    CloneState cloneState{typechecker.builtinTypes};
    TypeId resultType = shallowClone(inputType, arena, cloneState, /* clonePersistentTypes */ false);

    TypePackId clonedTypePack = arena.addTypePack({resultType});
    return WithPredicate<TypePackId>{clonedTypePack};
}

bool MagicClone::infer(const MagicFunctionCallContext& context)
{
    TypeArena* arena = context.solver->arena;

    const auto& [paramTypes, paramTail] = flatten(context.arguments);
    if (paramTypes.empty() || context.callSite->args.size == 0)
    {
        context.solver->reportError(CountMismatch{1, std::nullopt, 0}, context.callSite->argLocation);
        return false;
    }

    TypeId inputType = follow(paramTypes[0]);

    if (!get<TableType>(inputType))
        return false;

    CloneState cloneState{context.solver->builtinTypes};
    TypeId resultType = shallowClone(inputType, *arena, cloneState, /* ignorePersistent */ true);

    if (auto tableType = getMutable<TableType>(resultType))
    {
        tableType->scope = context.constraint->scope.get();
    }

    trackInteriorFreeType(context.constraint->scope.get(), resultType);

    TypePackId clonedTypePack = arena->addTypePack({resultType});
    asMutable(context.result)->ty.emplace<BoundTypePack>(clonedTypePack);

    return true;
}

static std::optional<TypeId> freezeTable(TypeId inputType, const MagicFunctionCallContext& context)
{
    TypeArena* arena = context.solver->arena;
    inputType = follow(inputType);
    if (auto mt = get<MetatableType>(inputType))
    {
        std::optional<TypeId> frozenTable = freezeTable(mt->table, context);

        if (!frozenTable)
            return std::nullopt;

        TypeId resultType = arena->addType(MetatableType{*frozenTable, mt->metatable, mt->syntheticName});

        return resultType;
    }

    if (get<TableType>(inputType))
    {
        // Clone the input type, this will become our final result type after we mutate it.
        CloneState cloneState{context.solver->builtinTypes};
        TypeId resultType = shallowClone(inputType, *arena, cloneState, /* ignorePersistent */ true);
        auto tableTy = getMutable<TableType>(resultType);
        // `clone` should not break this.
        LUAU_ASSERT(tableTy);
        tableTy->state = TableState::Sealed;

        // We'll mutate the table to make every property type read-only.
        for (auto iter = tableTy->props.begin(); iter != tableTy->props.end();)
        {
            if (iter->second.isWriteOnly())
                iter = tableTy->props.erase(iter);
            else
            {
                iter->second.writeTy = std::nullopt;
                iter++;
            }
        }

        return resultType;
    }

    return std::nullopt;
}

std::optional<WithPredicate<TypePackId>> MagicFreeze::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicFreeze::infer(const MagicFunctionCallContext& context)
{
    TypeArena* arena = context.solver->arena;
    const DataFlowGraph* dfg = context.solver->dfg.get();
    Scope* scope = context.constraint->scope.get();

    const auto& [paramTypes, paramTail] = extendTypePack(*arena, context.solver->builtinTypes, context.arguments, 1);
    if (paramTypes.empty() || context.callSite->args.size == 0)
        return false;

    TypeId inputType = follow(paramTypes[0]);

    AstExpr* targetExpr = context.callSite->args.data[0];
    std::optional<DefId> resultDef = dfg->getDefOptional(targetExpr);
    std::optional<TypeId> resultTy = resultDef ? scope->lookup(*resultDef) : std::nullopt;

    if (resultTy && !get<BlockedType>(follow(resultTy)))
    {
        // If there's an existing result type, but it's _not_ blocked, then
        // we aren't type stating this builtin and should fall back to
        // regular inference.
        return false;
    }

    std::optional<TypeId> frozenType = freezeTable(inputType, context);

    // At this point: we know for sure that if `resultTy` exists, it is a
    // blocked type, and can safely emplace it.
    if (!frozenType)
    {
        if (resultTy)
            asMutable(*resultTy)->ty.emplace<BoundType>(context.solver->builtinTypes->errorType);
        asMutable(context.result)->ty.emplace<BoundTypePack>(context.solver->builtinTypes->errorTypePack);

        return true;
    }

    if (resultTy)
        asMutable(*resultTy)->ty.emplace<BoundType>(*frozenType);
    asMutable(context.result)->ty.emplace<BoundTypePack>(arena->addTypePack({*frozenType}));

    return true;
}

// MagicFreeze is a magic function because table.freeze is a bounded version of the identity function with a custom output (accepts any subtype of
// `table` and returns a read-only version of that table).
bool MagicFreeze::typeCheck(const MagicFunctionTypeCheckContext& ctx)
{
    const auto& [paramTypes, paramTail] = flatten(ctx.arguments);

    if (paramTypes.size() < 1 && !paramTail)
    {
        ctx.typechecker->reportError(CountMismatch{1, 1, 0, CountMismatch::Arg, false, "table.freeze"}, ctx.callSite->location);
        return true;
    }

    std::optional<TypeId> firstParamType;

    if (paramTypes.size() > 0)
    {
        firstParamType = paramTypes[0];
    }
    else if (paramTail)
    {
        // TODO (CLI-185019): We ideally want to report a Count Mismatch error if there's no head but a variadic tail, but CountMismatch requires
        // actual count size, which we don't have with variadic tails, so we can't report it properly yet. Instead, we continue to typecheck with the
        // first argument in the variadic tail and report a type mismatch error based on that, which is more informative than reporting a count
        // mismatch where the head (paramTypes.size()) is 0.
        firstParamType = first(*paramTail);
    }

    if (firstParamType)
    {
        // If a type is found, check if it is a subtype of table.
        ctx.typechecker->testIsSubtype(follow(*firstParamType), ctx.builtinTypes->tableType, ctx.callSite->location);
    }
    else
    {
        // If we can't get a type from the type or type pack, we testIsSubtype against the entire context's argument type pack to report a Type Pack
        // Mismatch error.
        TypePackId tableTyPack = ctx.typechecker->module->internalTypes->addTypePack({ctx.typechecker->builtinTypes->tableType});
        ctx.typechecker->testIsSubtype(follow(ctx.arguments), tableTyPack, ctx.callSite->location);
        return true;
    }

    // Also report error if there's more than 1 argument explicitly provided to table.freeze.
    if (paramTypes.size() > 1)
    {
        ctx.typechecker->reportError(CountMismatch{1, 1, ctx.callSite->args.size, CountMismatch::Arg, false, "table.freeze"}, ctx.callSite->location);
    }

    return true;
}

// Luwu Classes (rfcs/classes): a field's type as `class.fields` returns it. A field holding `nil` shows up as `none` there,
// so `nil` in its type is `none` (`string?` is `string | none`).
static TypeId nilAsNone(TypeArena* arena, NotNull<BuiltinTypes> builtinTypes, TypeId fieldTy)
{
    fieldTy = follow(fieldTy);
    if (isNil(fieldTy))
        return builtinTypes->noneType;

    const UnionType* options = get<UnionType>(fieldTy);
    if (!options)
        return fieldTy;

    bool hasNil = false;
    std::vector<TypeId> replaced;
    for (TypeId option : options)
    {
        bool nil = isNil(option);
        hasNil = hasNil || nil;
        replaced.push_back(nil ? builtinTypes->noneType : option);
    }
    return hasNil ? arena->addType(UnionType{std::move(replaced)}) : fieldTy;
}

// MagicClassFields overrides `class.fields`'s declared `({ [string]: unknown }, boolean)` return
// with the precise per-field type map (and a literal `complete` boolean) when the argument is a
// known class or object type, per rfcs/classes/classes.md's "Type System" section.
std::optional<WithPredicate<TypePackId>> MagicClassFields::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicClassFields::infer(const MagicFunctionCallContext& context)
{
    TypeArena* arena = context.solver->arena;
    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;

    const auto& [paramTypes, paramTail] = flatten(context.arguments);
    if (paramTypes.empty())
        return false;

    const ExternType* etv = get<ExternType>(follow(paramTypes[0]));
    if (!etv)
        return false;

    // `etv` may either be the class (static) type or the object (instance) type. Fields only
    // ever live on the instance type's props (see ConstraintGenerator's class handling); if we
    // were handed the class type, its relation points (via Obj) at the corresponding instance
    // type.
    const ExternType* instanceEtv = etv;
    if (nominalValueKind(*etv))
    {
        if (const Obj* obj = get_if<Obj>(&*etv->relation))
            instanceEtv = get<ExternType>(follow(obj->ty));
    }

    if (!instanceEtv)
        return false;

    // `props` mixes fields and non-metamethod instance methods together; `ClassFieldUserData`
    // (populated by ConstraintGenerator) is the authoritative list of which prop names are
    // actually fields. If it's missing (e.g. an externally-declared `extern type` masquerading
    // as a class), we have no reliable way to tell fields from methods, so bail out to the
    // declared signature.
    const ClassFieldUserData* fieldUserData = dynamic_cast<ClassFieldUserData*>(instanceEtv->userData.get());
    if (!fieldUserData)
        return false;

    TableType::Props resultProps;
    bool complete = true;

    for (const auto& [name, prop] : instanceEtv->props())
    {
        if (fieldUserData->fieldNames.count(name) == 0)
            continue;

        if (!prop.readTy)
            continue;

        if (prop.isPrivate)
        {
            complete = false;
            continue;
        }

        resultProps[name] = Property::readonly(nilAsNone(arena, builtinTypes, *prop.readTy));
    }

    TypeId resultTableTy =
        arena->addType(TableType{std::move(resultProps), std::nullopt, TypeLevel{}, context.constraint->scope.get(), TableState::Sealed});
    TypeId completeTy = complete ? builtinTypes->trueType : builtinTypes->falseType;

    TypePackId resultPack = arena->addTypePack({resultTableTy, completeTy});
    asMutable(context.result)->ty.emplace<BoundTypePack>(resultPack);

    return true;
}

// Luwu class reflection (rfcs/classes): the types whose members `class.member` and the lists of `class.fields` and
// `class.members` read
struct ReflectedType
{
    // The type of the objects, or nullptr for a class value that doesn't say what its objects are
    const ExternType* objects = nullptr;
    // The type of the class or trait itself, or nullptr when an object is passed
    const ExternType* value = nullptr;
};

// The types that reflection on a value of type `classOrObject` reads, or nullopt when it isn't a class, a trait, or an object
static std::optional<ReflectedType> reflectedTypeOf(NotNull<BuiltinTypes> builtinTypes, TypeId classOrObject)
{
    const ExternType* etv = get<ExternType>(follow(classOrObject));
    if (!etv)
        return std::nullopt;

    // Luwu Tags (rfcs/tags.md): a tag's constructor finds the members of the tags it makes, as a class value does its objects'
    bool isClassValue = etv->root == builtinTypes->classType || etv->root == builtinTypes->traitType ||
                        luwuNominalKindOf(classOrObject) == LuwuNominalKind::TagConstructor;
    if (!isClassValue)
        return ReflectedType{etv, nullptr};

    const Obj* made = etv->relation ? get_if<Obj>(&*etv->relation) : nullptr;
    return ReflectedType{made ? get<ExternType>(follow(made->ty)) : nullptr, etv};
}

// The member `name` of a class, trait, or object type: a field, or a function the class or its objects have. nullopt when
// the type isn't known or has no such member.
static std::optional<Property> classMemberProperty(NotNull<BuiltinTypes> builtinTypes, TypeId classOrObject, const std::string& name)
{
    std::optional<ReflectedType> reflected = reflectedTypeOf(builtinTypes, classOrObject);
    if (!reflected)
        return std::nullopt;

    for (const ExternType* type : {reflected->objects, reflected->value})
    {
        const Property* prop = type ? findNominalMember(type, name) : nullptr;
        if (prop)
            return *prop;
    }

    return std::nullopt;
}

// Whether `reflected` names the class or trait that the value has at runtime. An object known only by a trait (`x: Named`) also
// has the members of its class, and any object or class can be an `object`, a `class`, or a `trait`.
static bool knowsItsClass(NotNull<BuiltinTypes> builtinTypes, const ReflectedType& reflected)
{
    const ExternType* objects = reflected.objects;
    // Luwu Tags (rfcs/tags.md): a tag's type says which members it has too
    bool isObjectOrTag = objects && (objects->root == builtinTypes->objectType || objects->root == builtinTypes->tagType);
    if (!isObjectOrTag || !objects->traitIntersection.empty())
        return false;

    if (objects == get<ExternType>(follow(builtinTypes->objectType)))
        return false;

    if (!objects->traitInfo)
        return true;

    // `class<Named>` is some class implementing the trait, and `trait<Named>` some trait needing it
    bool isTraitItself = reflected.value && reflected.value->root == builtinTypes->traitType;
    const std::optional<TypeId>& needing = objects->traitInfo->implementorTrait;
    return isTraitItself && (!needing || get<ExternType>(follow(*needing)) != reflected.value);
}

// The type of every member that `class.fields` or `class.members` lists for `reflected`, as a union. It's `never` when
// nothing is listed, and nullopt when the members aren't all known.
static std::optional<TypeId> listedMembersType(
    NotNull<BuiltinTypes> builtinTypes,
    TypeArena* arena,
    const ReflectedType& reflected,
    MagicClassList::Lists lists,
    bool withPrivate
)
{
    // the members of a generic class without its type arguments (`Box`) have its generics in their types
    bool isGenericClass = reflected.value && reflected.objects && reflected.objects->isGenericTemplate();
    if (isGenericClass || !knowsItsClass(builtinTypes, reflected))
        return std::nullopt;

    const ClassFieldUserData* fields = dynamic_cast<const ClassFieldUserData*>(reflected.objects->userData.get());
    if (!fields)
        return std::nullopt;

    std::vector<TypeId> options;
    DenseHashSet<TypeId> seen;
    auto add = [&](const Property& prop)
    {
        if (!prop.readTy || (prop.isPrivate && !withPrivate))
            return;

        TypeId ty = follow(*prop.readTy);
        auto addOption = [&](TypeId option)
        {
            option = follow(option);
            if (seen.insert(option))
                options.push_back(option);
        };

        if (const UnionType* members = get<UnionType>(ty))
            std::for_each(begin(members), end(members), addOption);
        else
            addOption(ty);
    };
    auto addMetamethods = [&](const ExternType* type)
    {
        const TableType* metatable = type->metatable ? get<TableType>(follow(*type->metatable)) : nullptr;
        if (!metatable)
            return;

        for (const auto& [name, prop] : metatable->props)
        {
            // the `__call` of a class value is its constructor
            if (type != reflected.value || name != "__call")
                add(prop);
        }
    };

    for (const auto& [name, prop] : reflected.objects->props())
    {
        // the VM doesn't list constructors
        if (name == "__init")
            continue;

        if (lists == MagicClassList::Lists::Members || fields->fieldNames.count(name))
            add(prop);
    }

    if (lists == MagicClassList::Lists::Members)
    {
        addMetamethods(reflected.objects);
        if (reflected.value)
        {
            for (const auto& [name, prop] : reflected.value->props())
            {
                if (name != "__init")
                    add(prop);
            }
            addMetamethods(reflected.value);
        }

        // the list also has the members that neither the objects nor the trait read by name: scoped ones, and ones that only
        // implementing classes have
        if (reflected.objects->traitInfo)
        {
            for (const ExternType::Member& member : reflected.objects->traitInfo->members)
            {
                bool isReadByName = !member.hasModifiers(ExternType::Member::Scoped) &&
                                    (findNominalMember(reflected.objects, member.name) || findNominalMember(reflected.value, member.name));
                if (!isReadByName && member.name != "__init")
                    add(member.prop);
            }
        }
    }

    if (options.empty())
        return builtinTypes->neverType;
    if (seen.contains(builtinTypes->unknownType))
        return builtinTypes->unknownType;
    return options.size() == 1 ? options[0] : arena->addType(UnionType{std::move(options)});
}

// Whether a call of `class.fields` or `class.members` lists private members: what the literal passed for `private` says, or
// true for any other expression because its value can be true
static bool mayListPrivateMembers(const AstExprCall* call, size_t argumentCount)
{
    if (!call || call->args.size < 2)
        return argumentCount > 1;

    AstExpr* withPrivate = unwrapGroup(call->args.data[1]);
    if (const AstExprConstantBool* literal = withPrivate->as<AstExprConstantBool>())
        return literal->value;
    return !withPrivate->is<AstExprConstantNil>();
}

// `class.Member<member>`, or nullopt when the class library doesn't declare it
static std::optional<TypeId> classMemberOf(NotNull<ConstraintSolver> solver, TypeId member)
{
    std::optional<TypeFun> classMember = lookupClassMemberType(*solver->rootScope);
    if (!classMember)
        return std::nullopt;

    std::vector<TypeId> copiedReferences;
    TypeId result = instantiateGenericNominal(solver->arena, classMember->type, {member}, {}, copiedReferences);
    return copiedReferences.empty() ? std::optional<TypeId>(result) : std::nullopt;
}

std::optional<WithPredicate<TypePackId>> MagicClassList::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicClassList::infer(const MagicFunctionCallContext& context)
{
    const auto& [paramTypes, paramTail] = flatten(context.arguments);
    if (paramTypes.empty())
        return false;

    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;
    TypeArena* arena = context.solver->arena;
    std::optional<ReflectedType> reflected = reflectedTypeOf(builtinTypes, paramTypes[0]);
    if (!reflected)
        return false;

    bool withPrivate = mayListPrivateMembers(context.callSite, paramTypes.size());
    std::optional<TypeId> listed = listedMembersType(builtinTypes, arena, *reflected, lists, withPrivate);
    std::optional<TypeId> member = listed ? classMemberOf(context.solver, *listed) : std::nullopt;
    if (!member)
        return false;

    // the types of fields and methods can still be unsolved here: this merges the equal ones once they are solved
    if (get<UnionType>(*listed))
        context.solver->pushConstraint(context.constraint->scope, context.constraint->location, SimplifyConstraint{*listed});

    TypeId list = arena->addType(
        TableType{TableType::Props{}, TableIndexer{builtinTypes->numberType, *member}, TypeLevel{}, context.constraint->scope.get(), TableState::Sealed}
    );
    asMutable(context.result)->ty.emplace<BoundTypePack>(arena->addTypePack({list}));
    return true;
}

// The string a call's second argument is written as, when it's a literal
static std::optional<std::string> literalMemberName(const AstExprCall* call)
{
    if (!call || call->args.size < 2)
        return std::nullopt;

    const AstExprConstantString* name = call->args.data[1]->as<AstExprConstantString>();
    if (!name)
        return std::nullopt;

    return std::string(name->value.data, name->value.size);
}

std::optional<WithPredicate<TypePackId>> MagicClassMember::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

std::optional<WithPredicate<TypePackId>> MagicStringText::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicStringText::infer(const MagicFunctionCallContext& context)
{
    std::optional<TypeFun> text = context.solver->rootScope->lookupImportedType("collections", "Text");
    if (!text)
        return false;

    asMutable(context.result)->ty.emplace<BoundTypePack>(context.solver->arena->addTypePack({text->type}));
    return true;
}

bool MagicClassMember::infer(const MagicFunctionCallContext& context)
{
    const auto& [paramTypes, paramTail] = flatten(context.arguments);
    std::optional<std::string> name = literalMemberName(context.callSite);
    if (paramTypes.empty() || !name)
        return false;

    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;
    std::optional<Property> prop = classMemberProperty(builtinTypes, paramTypes[0], *name);
    if (!prop || !prop->readTy)
        return false;

    // `class.member(Box, "value")` doesn't say what the `T` of the generic class `Box` is
    std::optional<ReflectedType> reflected = reflectedTypeOf(builtinTypes, paramTypes[0]);
    bool isGenericClass = reflected->value && reflected->objects && reflected->objects->isGenericTemplate();
    if (isGenericClass && !findNominalMember(reflected->value, *name))
        return false;

    std::optional<TypeId> result = classMemberOf(context.solver, *prop->readTy);
    if (!result)
        return false;

    asMutable(context.result)->ty.emplace<BoundTypePack>(context.solver->arena->addTypePack({*result}));
    return true;
}

bool MagicClassMember::typeCheck(const MagicFunctionTypeCheckContext& context)
{
    // `arguments` has the parameters' declared types; the receiver's own type is the argument's
    std::optional<std::string> name = literalMemberName(context.callSite);
    TypeId* receiver = name ? context.typechecker->module->astTypes.find(context.callSite->args.data[0]) : nullptr;
    if (!receiver)
        return false;

    std::optional<ReflectedType> reflected = reflectedTypeOf(context.builtinTypes, *receiver);
    bool known = reflected && knowsItsClass(context.builtinTypes, *reflected);
    if (known && !classMemberProperty(context.builtinTypes, *receiver, *name))
        context.typechecker->reportError(UnknownProperty{*receiver, *name}, context.callSite->args.data[1]->location);

    return false;
}

std::optional<WithPredicate<TypePackId>> MagicMemberIs::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicMemberIs::infer(const MagicFunctionCallContext&)
{
    return false;
}

// The word that `argument` of a `member:is(...)` call passes: a string literal, or a value whose type is one string
static std::optional<std::string> memberWord(TypeChecker2& typechecker, AstExpr* argument)
{
    if (const AstExprConstantString* literal = unwrapGroup(argument)->as<AstExprConstantString>())
        return std::string(literal->value.data, literal->value.size);

    const TypeId* ty = typechecker.module->astTypes.find(argument);
    const SingletonType* singleton = ty ? get<SingletonType>(follow(*ty)) : nullptr;
    const StringSingleton* word = singleton ? get<StringSingleton>(singleton) : nullptr;
    return word ? std::optional<std::string>(word->value) : std::nullopt;
}

bool MagicMemberIs::typeCheck(const MagicFunctionTypeCheckContext& context)
{
    std::vector<std::string> words;
    for (AstExpr* argument : context.callSite->args)
    {
        std::optional<std::string> word = memberWord(*context.typechecker, argument);
        // the signature reports a word with a zero byte, and comparing it as a C string would cut it short
        if (!word || word->find('\0') != std::string::npos)
            continue;

        for (const std::string& earlier : words)
        {
            if (classMemberWordsContradict(earlier.c_str(), word->c_str()))
            {
                context.typechecker->reportError(ContradictoryMemberWords{earlier, *word}, argument->location);
                break;
            }
        }
        words.push_back(std::move(*word));
    }
    // `false` also checks the arguments against the signature of `is`. That check reports a misspelled word.
    return false;
}

std::optional<WithPredicate<TypePackId>> MagicClassName::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

// Collects the distinct class names of `ty`, which must be a class type, an object type, a trait, or a
// union of them. Returns false for anything else -- including the `class`/`object`/`trait` top types
// themselves, whose name isn't known -- so the caller can fall back to the declared `string`.
static bool collectClassName(NotNull<BuiltinTypes> builtinTypes, TypeId ty, std::vector<Name>& names)
{
    const ExternType* etv = get<ExternType>(follow(ty));
    if (!etv || !etv->root)
        return false;

    TypeId root = *etv->root;
    if (root != builtinTypes->classType && !isMadeByClassRoot(builtinTypes, root) && root != builtinTypes->traitType)
        return false;

    // a class and its objects share a name, as do the instantiations of a generic class
    if (std::find(names.begin(), names.end(), etv->name) == names.end())
        names.push_back(etv->name);

    return true;
}

static bool collectClassNames(NotNull<BuiltinTypes> builtinTypes, TypeId ty, std::vector<Name>& names)
{
    ty = follow(ty);

    // UnionTypeIterator flattens nested unions and stops on a union that contains itself.
    if (const UnionType* ut = get<UnionType>(ty))
        return std::all_of(
            begin(ut),
            end(ut),
            [&](TypeId option)
            {
                return collectClassName(builtinTypes, option, names);
            }
        );

    return collectClassName(builtinTypes, ty, names);
}

bool MagicClassName::infer(const MagicFunctionCallContext& context)
{
    TypeArena* arena = context.solver->arena;

    const auto& [paramTypes, paramTail] = flatten(context.arguments);
    if (paramTypes.empty())
        return false;

    std::vector<Name> names;
    if (!collectClassNames(context.solver->builtinTypes, paramTypes[0], names))
        return false;

    std::vector<TypeId> singletons;
    singletons.reserve(names.size());
    for (const Name& name : names)
        singletons.push_back(arena->addType(SingletonType{StringSingleton{name}}));

    TypeId resultTy = singletons.size() == 1 ? singletons[0] : arena->addType(UnionType{std::move(singletons)});
    asMutable(context.result)->ty.emplace<BoundTypePack>(arena->addTypePack({resultTy}));

    return true;
}

// The class value that made an object or tag of type `ty`, or nullopt when `ty` isn't known to come from one
static std::optional<TypeId> classOfObjectType(NotNull<BuiltinTypes> builtinTypes, TypeId ty)
{
    // `class<object>` is `class`, but `class.of` of a value typed `object` or `tag` has nothing to narrow to
    const ExternType* etv = get<ExternType>(follow(ty));
    if (!etv || !etv->root || !isMadeByClassRoot(builtinTypes, *etv->root))
        return std::nullopt;

    return classValueOfObjectType(builtinTypes, ty);
}

std::optional<WithPredicate<TypePackId>> MagicIntegerCast::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicIntegerCast::infer(const MagicFunctionCallContext& context)
{
    const auto& [argTypes, argTail] = flatten(context.arguments);
    const size_t modeArgument = 1;
    if (argTypes.size() <= modeArgument)
        return false;

    const ExternType* mode = get<ExternType>(follow(argTypes[modeArgument]));
    if (!mode || !isIntegerModeClass(mode))
        return false;

    std::optional<TypeId> result = integerTypeWithMode(context.solver->builtinTypes, *context.solver->arena, argTypes[modeArgument]);
    if (!result)
        return false;

    asMutable(context.result)->ty.emplace<BoundTypePack>(context.solver->arena->addTypePack({*result}));
    return true;
}

std::optional<WithPredicate<TypePackId>> MagicClassOf::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicClassOf::infer(const MagicFunctionCallContext& context)
{
    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;

    const auto& [paramTypes, paramTail] = flatten(context.arguments);
    if (paramTypes.empty())
        return false;

    TypeId argTy = follow(paramTypes[0]);

    std::vector<TypeId> classes;
    auto addClassOf = [&](TypeId option)
    {
        std::optional<TypeId> cls = classOfObjectType(builtinTypes, option);
        if (cls && std::find(classes.begin(), classes.end(), *cls) == classes.end())
            classes.push_back(*cls);
        return cls.has_value();
    };

    // UnionTypeIterator flattens nested unions and stops on a union that contains itself
    bool known = false;
    if (const UnionType* ut = get<UnionType>(argTy))
        known = std::all_of(begin(ut), end(ut), addClassOf);
    else if (const IntersectionType* it = get<IntersectionType>(argTy))
    {
        // Luwu Traits (rfcs/classes/traits.md): `self` in a trait method generic over `Self` is `Self & Trait`, made by
        // some class implementing the trait; the object types in an intersection say what made it
        known = std::any_of(begin(it), end(it), addClassOf);
    }
    else
        known = addClassOf(argTy);

    if (!known || classes.empty())
        return false;

    TypeArena* arena = context.solver->arena;
    TypeId resultTy = classes.size() == 1 ? classes[0] : arena->addType(UnionType{std::move(classes)});
    asMutable(context.result)->ty.emplace<BoundTypePack>(arena->addTypePack({resultTy}));

    return true;
}

std::optional<WithPredicate<TypePackId>> MagicClassInstanceCheck::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicClassInstanceCheck::infer(const MagicFunctionCallContext&)
{
    // the declared signature types the call; this function only refines
    return false;
}

// Luwu Traits (rfcs/classes/traits.md): a class or trait value with no specific class or trait known: the top `class` or
// `trait` (a parameter typed `class | trait`), or a union or intersection of such values
static bool isAnyClassOrTraitValue(NotNull<BuiltinTypes> builtinTypes, TypeId ty, int depth = 0)
{
    // unions and intersections nest, and types can be cyclic
    constexpr int kMaxDepth = 16;
    if (depth > kMaxDepth)
        return false;

    ty = follow(ty);
    if (ty == builtinTypes->classType || ty == builtinTypes->traitType)
        return true;

    if (const UnionType* u = get<UnionType>(ty))
    {
        for (TypeId option : u->options)
        {
            if (!isAnyClassOrTraitValue(builtinTypes, option, depth + 1) && !objectTypeOfClassValue(builtinTypes, option))
                return false;
        }
        return true;
    }

    if (const IntersectionType* i = get<IntersectionType>(ty))
    {
        for (TypeId part : i->parts)
        {
            if (isAnyClassOrTraitValue(builtinTypes, part, depth + 1))
                return true;
        }
    }

    return false;
}

// Luwu Integers (rfcs/integers.md): the integers a mode object of type `ty` (`Mode<"u8">`) matches in a pattern
static std::optional<TypeId> integersOfModeObject(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId ty)
{
    const ExternType* mode = get<ExternType>(follow(ty));
    if (!mode || !isIntegerModeClass(mode))
        return std::nullopt;

    return integerTypeWithMode(builtinTypes, arena, ty);
}

bool isPatternIsinstance(const AstExprCall& call)
{
    const AstExprIndexName* callee = call.func->as<AstExprIndexName>();
    return call.fromPattern && callee && callee->index == "isinstance" && call.args.size == 2;
}

// Luwu Traits (rfcs/classes/traits.md): `class<Trait>` when implementing classes' values implement the trait too: neither
// the trait nor a trait it needs has a member that needs an object (TraitInfo::needsObject)
static std::optional<TypeId> classValuesImplementing(TypeId traitObject)
{
    const ExternType* etv = get<ExternType>(follow(traitObject));
    if (!etv || !etv->traitInfo || !etv->traitInfo->implementorClass || !traitDescribesClassValues(etv))
        return std::nullopt;
    return etv->traitInfo->implementorClass;
}

// Luwu Tags (rfcs/tags.md): the type of `Continue` from `tag Continue`. The `tag` type and a tag that holds a value have more
// than one value: failing to match one of them doesn't rule the type out.
static bool isTagWithoutField(TypeId ty)
{
    const ExternType* etv = get<ExternType>(follow(ty));
    const ClassFieldUserData* fields = etv ? dynamic_cast<const ClassFieldUserData*>(etv->userData.get()) : nullptr;
    return fields && fields->fieldNames.empty() && luwuNominalKindOf(ty) == LuwuNominalKind::Tag;
}

void MagicClassInstanceCheck::refine(const MagicRefinementContext& context)
{
    // The value checked is the first argument. A method call (`lib:isinstance(c)`) puts `lib` there, which is not what
    // the check is about.
    if (context.callSite->self || context.discriminantTypes.empty() || !context.discriminantTypes[0])
        return;

    const auto& [argTypes, argTail] = flatten(context.arguments);
    if (argTypes.size() < 2)
        return;

    // The objects that pass the check, as `object<C>` names them. The solver has the arguments' types by now (it
    // blocks the call on them), so this reads the class value directly. A value that isn't a class or trait gives
    // the error type.
    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;
    TypeId passed = objectTypeOfClassValue(builtinTypes, argTypes[1]).value_or(builtinTypes->errorType);

    // Luwu Tags (rfcs/tags.md): a tag without a field is the one value of its type
    if (passed == builtinTypes->errorType && isTagWithoutField(argTypes[1]))
        passed = follow(argTypes[1]);

    // Luwu Traits (rfcs/classes/traits.md): with no specific class or trait known (`expected: class | trait`), a value that
    // passes is only known to be some object, or a tag
    if (passed == builtinTypes->errorType && isAnyClassOrTraitValue(builtinTypes, argTypes[1]))
        passed = anyMadeByClassType(builtinTypes, context.solver->arena);
    else if (std::optional<TypeId> classValues = classValuesImplementing(passed))
        passed = context.solver->arena->addType(UnionType{{passed, *classValues}});

    TypeId discriminant = follow(*context.discriminantTypes[0]);

    // Luwu Integers (rfcs/integers.md): a mode in `x is integer.u8` matches the integers of that mode, and a value that
    // didn't match isn't one
    std::optional<TypeId> modeIntegers = std::nullopt;
    if (passed == builtinTypes->errorType && isPatternIsinstance(*context.callSite))
        modeIntegers = integersOfModeObject(builtinTypes, *context.solver->arena, argTypes[1]);
    if (modeIntegers)
    {
        LUAU_ASSERT(get<BlockedType>(discriminant));
        emplaceType<BoundType>(asMutable(discriminant), *modeIntegers);
        return;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name in `x is LIMIT` that holds something other
    // than a class matches a value equal to it. A matched value has the name's type. A value that didn't match can
    // still have it, unless the type has only one value (`"Ok"`, `true`, `nil`).
    if (passed == builtinTypes->errorType && isPatternIsinstance(*context.callSite))
    {
        TypeId operand = follow(argTypes[1]);
        LUAU_ASSERT(get<BlockedType>(discriminant));
        emplaceType<BoundType>(asMutable(discriminant), operand);

        bool oneValue = get<SingletonType>(operand) || isNil(operand);
        std::optional<TypeId> negative = context.negativeDiscriminantTypes.empty() ? std::nullopt : context.negativeDiscriminantTypes[0];
        if (!oneValue && negative && get<BlockedType>(follow(*negative)))
            emplaceType<BoundType>(asMutable(follow(*negative)), builtinTypes->noRefineType);
        return;
    }

    LUAU_ASSERT(get<BlockedType>(discriminant));
    emplaceType<BoundType>(asMutable(discriminant), passed);
}

std::optional<WithPredicate<TypePackId>> MagicTypeFunctionIs::handleOldSolver(
    struct TypeChecker&,
    const std::shared_ptr<struct Scope>&,
    const class AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

bool MagicTypeFunctionIs::infer(const MagicFunctionCallContext&)
{
    // the declared signature types the call; this function only refines
    return false;
}

void MagicTypeFunctionIs::refine(const MagicRefinementContext& context)
{
    // `t:is(tag)` refines its receiver; the tag has to be written out to say which kind it is
    if (!context.callSite->self || context.discriminantTypes.empty() || !context.discriminantTypes[0] || context.callSite->args.size != 1)
        return;

    NotNull<BuiltinTypes> builtinTypes = context.solver->builtinTypes;
    TypeId discriminant = follow(*context.discriminantTypes[0]);
    LUAU_ASSERT(get<BlockedType>(discriminant));

    const AstExprConstantString* tag = context.callSite->args.data[0]->as<AstExprConstantString>();
    if (!tag)
    {
        emplaceType<BoundType>(asMutable(discriminant), builtinTypes->unknownType);
        return;
    }

    // `{ read tag: "table" }`, what `t.tag == "table"` refines `t` by: it picks the kinds with that tag, and its negation in
    // the else branch only rules out that tag, not a kind whose tag can be several (`Primitive`)
    NotNull<TypeArena> arena = context.solver->arena;
    TypeId tagTy = arena->addType(SingletonType{StringSingleton{std::string(tag->value.data, tag->value.size)}});

    TableType tagged{TableState::Sealed, TypeLevel{}, context.scope.get()};
    tagged.props["tag"] = Property::readonly(tagTy);
    emplaceType<BoundType>(asMutable(discriminant), arena->addType(std::move(tagged)));
}

static bool checkRequirePath(TypeChecker& typechecker, AstExpr* expr)
{
    // require(foo.parent.bar) will technically work, but it depends on legacy goop that
    // Luau does not and could not support without a bunch of work.  It's deprecated anyway, so
    // we'll warn here if we see it.
    bool good = true;
    AstExprIndexName* indexExpr = expr->as<AstExprIndexName>();

    while (indexExpr)
    {
        if (indexExpr->index == "parent")
        {
            typechecker.reportError(indexExpr->indexLocation, DeprecatedApiUsed{"parent", "Parent"});
            good = false;
        }

        indexExpr = indexExpr->expr->as<AstExprIndexName>();
    }

    return good;
}

std::optional<WithPredicate<TypePackId>> MagicRequire::handleOldSolver(
    TypeChecker& typechecker,
    const ScopePtr& scope,
    const AstExprCall& expr,
    WithPredicate<TypePackId> withPredicate
)
{
    TypeArena& arena = *typechecker.currentModule->internalTypes;

    if (expr.args.size != 1)
    {
        typechecker.reportError(TypeError{expr.location, GenericError{"require takes 1 argument"}});
        return std::nullopt;
    }

    if (!checkRequirePath(typechecker, expr.args.data[0]))
        return std::nullopt;

    if (auto moduleInfo = typechecker.resolver->resolveModuleInfo(typechecker.currentModule->name, expr))
        return WithPredicate<TypePackId>{arena.addTypePack({typechecker.checkRequire(scope, *moduleInfo, expr.location)})};

    return std::nullopt;
}

static bool checkRequirePathDcr(NotNull<ConstraintSolver> solver, AstExpr* expr)
{
    // require(foo.parent.bar) will technically work, but it depends on legacy goop that
    // Luau does not and could not support without a bunch of work.  It's deprecated anyway, so
    // we'll warn here if we see it.
    bool good = true;
    AstExprIndexName* indexExpr = expr->as<AstExprIndexName>();

    while (indexExpr)
    {
        if (indexExpr->index == "parent")
        {
            solver->reportError(DeprecatedApiUsed{"parent", "Parent"}, indexExpr->indexLocation);
            good = false;
        }

        indexExpr = indexExpr->expr->as<AstExprIndexName>();
    }

    return good;
}

bool MagicRequire::infer(const MagicFunctionCallContext& context)
{
    if (context.callSite->args.size != 1)
    {
        context.solver->reportError(GenericError{"require takes 1 argument"}, context.callSite->location);
        return false;
    }

    if (!checkRequirePathDcr(context.solver, context.callSite->args.data[0]))
        return false;

    if (auto moduleInfo = context.solver->moduleResolver->resolveModuleInfo(context.solver->module->name, *context.callSite))
    {
        TypeId moduleType = context.solver->resolveModule(*moduleInfo, context.callSite->location);
        TypePackId moduleResult = context.solver->arena->addTypePack({moduleType});
        asMutable(context.result)->ty.emplace<BoundTypePack>(moduleResult);

        return true;
    }

    return false;
}

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): the old solver is not on Luwu's supported path for this
// feature, so a literal batch size simply keeps the declared `...number` there
std::optional<WithPredicate<TypePackId>> MagicUnpack::handleOldSolver(
    TypeChecker&,
    const std::shared_ptr<Scope>&,
    const AstExprCall&,
    WithPredicate<TypePackId>
)
{
    return std::nullopt;
}

std::optional<int> MagicUnpack::preciseCount(const AstExprCall& callSite)
{
    // the count is the third argument; if it is missing, ordinary argument checking reports that
    if (callSite.args.size < 3)
        return std::nullopt;

    const AstExprConstantNumber* count = callSite.args.data[2]->as<AstExprConstantNumber>();
    if (!count)
        return std::nullopt;

    // ordered so that the value is only truncated to an int once it is known to be in range, and so that a
    // value that is not a number at all (NaN, an integer literal) cannot get through
    if (!(count->value >= 1) || count->value > double(kMaxLiteralCount))
        return std::nullopt;

    // 3 and 3.0 name a batch size, 2.5 does not
    if (count->value != double(int(count->value)))
        return std::nullopt;

    return int(count->value);
}

bool MagicUnpack::infer(const MagicFunctionCallContext& context)
{
    std::optional<int> count = preciseCount(*context.callSite);
    if (!count)
        return false;

    std::vector<TypeId> rets(size_t(*count), context.solver->builtinTypes->numberType);
    TypePackId retPack = context.solver->arena->addTypePack({std::move(rets), std::nullopt});

    asMutable(context.result)->ty.emplace<BoundTypePack>(retPack);
    return true;
}

bool matchSetMetatable(const AstExprCall& call)
{
    const char* smt = "setmetatable";

    if (call.args.size != 2)
        return false;

    const AstExprGlobal* funcAsGlobal = call.func->as<AstExprGlobal>();
    if (!funcAsGlobal || funcAsGlobal->name != smt)
        return false;

    return true;
}

bool matchTableFreeze(const AstExprCall& call)
{
    if (call.args.size < 1)
        return false;

    const AstExprIndexName* index = call.func->as<AstExprIndexName>();
    if (!index || index->index != "freeze")
        return false;

    const AstExprGlobal* global = index->expr->as<AstExprGlobal>();
    if (!global || global->name != "table")
        return false;

    return true;
}

bool matchAssert(const AstExprCall& call)
{
    if (call.args.size < 1)
        return false;

    const AstExprGlobal* funcAsGlobal = call.func->as<AstExprGlobal>();
    if (!funcAsGlobal || funcAsGlobal->name != "assert")
        return false;

    return true;
}

bool matchTypeOf(const AstExprCall& call)
{
    if (call.args.size != 1)
        return false;

    const AstExprGlobal* funcAsGlobal = call.func->as<AstExprGlobal>();
    if (!funcAsGlobal || (funcAsGlobal->name != "typeof" && funcAsGlobal->name != "type"))
        return false;

    return true;
}

bool shouldTypestateForFirstArgument(const AstExprCall& call)
{
    // TODO: magic function for setmetatable and assert and then add them
    return matchTableFreeze(call);
}

} // namespace Luau
