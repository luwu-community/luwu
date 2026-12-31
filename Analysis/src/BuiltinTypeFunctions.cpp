// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/BuiltinTypeFunctions.h"

#include "Luau/Common.h"
#include "Luau/ConstraintSolver.h"
#include "Luau/Instantiation.h"
#include "Luau/IntegerModes.h"
#include "Luau/OverloadResolver.h"
#include "Luau/Scope.h"
#include "Luau/Simplify.h"
#include "Luau/Subtyping.h"
#include "Luau/Type.h"
#include "Luau/TypeArena.h"
#include "Luau/TypeUtils.h"
#include "Luau/Instantiation2.h"
#include "Luau/Unifier2.h"
#include "Luau/UserDefinedTypeFunction.h"
#include "Luau/VisitType.h"

LUAU_DYNAMIC_FASTINT(LuauTypeFamilyApplicationCartesianProductLimit)
LUAU_DYNAMIC_FASTINTVARIABLE(LuauStepRefineRecursionLimit, 64)

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuTags)

namespace Luau
{

namespace
{

template<typename F, typename... Args>
std::optional<TypeFunctionReductionResult<TypeId>> tryDistributeTypeFunctionApp(
    F f,
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx,
    Args&&... args
)
{
    // op (a | b) (c | d) ~ (op a (c | d)) | (op b (c | d)) ~ (op a c) | (op a d) | (op b c) | (op b d)
    Reduction reductionStatus = Reduction::MaybeOk;
    std::vector<TypeId> blockedTypes;
    std::vector<TypeId> results;
    size_t cartesianProductSize = 1;

    const UnionType* firstUnion = nullptr;
    size_t unionIndex = 0;

    std::vector<TypeId> arguments = typeParams;
    for (size_t i = 0; i < arguments.size(); ++i)
    {
        const UnionType* ut = get<UnionType>(follow(arguments[i]));
        if (!ut)
            continue;

        // We want to find the first union type in the set of arguments to distribute that one and only that one union.
        // The function `f` we have is recursive, so `arguments[unionIndex]` will be updated in-place for each option in
        // the union we've found in this context, so that index will no longer be a union type. Any other arguments at
        // index + 1 or after will instead be distributed, if those are a union, which will be subjected to the same rules.
        if (!firstUnion && ut)
        {
            firstUnion = ut;
            unionIndex = i;
        }

        cartesianProductSize *= std::distance(begin(ut), end(ut));

        // TODO: We'd like to report that the type function application is too complex here.
        if (size_t(DFInt::LuauTypeFamilyApplicationCartesianProductLimit) <= cartesianProductSize)
            return {{std::nullopt, Reduction::Erroneous, {}, {}}};
    }

    if (!firstUnion)
    {
        // If we couldn't find any union type argument, we're not distributing.
        return std::nullopt;
    }

    for (TypeId option : firstUnion)
    {
        arguments[unionIndex] = option;

        TypeFunctionReductionResult<TypeId> result = f(instance, arguments, packParams, ctx, args...); // NOLINT
        blockedTypes.insert(blockedTypes.end(), result.blockedTypes.begin(), result.blockedTypes.end());
        if (result.reductionStatus != Reduction::MaybeOk)
            reductionStatus = result.reductionStatus;

        if (reductionStatus != Reduction::MaybeOk || !result.result)
            break;
        else
            results.push_back(*result.result);
    }

    if (reductionStatus != Reduction::MaybeOk || !blockedTypes.empty())
        return {{std::nullopt, reductionStatus, std::move(blockedTypes), {}}};

    if (!results.empty())
    {
        if (results.size() == 1)
            return {{results[0], Reduction::MaybeOk, {}, {}}};

        TypeId resultTy = ctx->arena->addType(
            TypeFunctionInstanceType{
                NotNull{&ctx->builtins->typeFunctions->unionFunc},
                std::move(results),
                {},
            }
        );

        ctx->freshInstances.emplace_back(resultTy);
        return {{resultTy, Reduction::MaybeOk}};
    }

    return std::nullopt;
}

} // namespace

static std::optional<TypePackId> solveFunctionCall(NotNull<TypeFunctionContext> ctx, const Location& location, TypeId fnTy, TypePackId argsPack)
{
    auto resolver = std::make_unique<OverloadResolver>(
        ctx->builtins, ctx->arena, ctx->normalizer, ctx->typeFunctionRuntime, ctx->scope, ctx->ice, ctx->limits, location
    );

    DenseHashSet<TypeId> uniqueTypes{nullptr};
    OverloadResolution resolution = resolver->resolveOverload(fnTy, argsPack, location, NotNull{&uniqueTypes}, /* useFreeTypeBounds */ false);

    if (resolution.ok.empty() && resolution.potentialOverloads.empty())
        return std::nullopt;

    SelectedOverload selected = resolution.getUnambiguousOverload();

    if (!selected.overload.has_value())
        return std::nullopt;

    TypePackId retPack = ctx->arena->freshTypePack(ctx->scope, Polarity::Positive);
    TypeId prospectiveFunction = ctx->arena->addType(FunctionType{argsPack, retPack});

    // FIXME: It's too bad that we have to bust out the Unifier here.  We should
    // be able to know the set of implied constraints and generic substitutions
    // that are implied by that overload.
    //
    // Given that, we should be able to compute the return pack directly.

    Unifier2 unifier{ctx->arena, ctx->builtins, ctx->scope, ctx->ice};

    const UnifyResult unifyResult = unifier.unify(*selected.overload, prospectiveFunction);

    switch (unifyResult)
    {
    case Luau::UnifyResult::Ok:
        break;
    case Luau::UnifyResult::OccursCheckFailed:
        return std::nullopt;
    case Luau::UnifyResult::TooComplex:
        return std::nullopt;
    }

    if (!unifier.genericSubstitutions.empty() || !unifier.genericPackSubstitutions.empty())
    {
        auto newRetTp = getApproximateReturnTypeForFunctionCall(*selected.overload).value_or(ctx->builtins->errorTypePack);

        std::optional<TypePackId> subst = instantiate2(
            ctx->arena,
            std::move(unifier.genericSubstitutions),
            std::move(unifier.genericPackSubstitutions),
            ctx->subtyping,
            ctx->scope,
            newRetTp
        );

        if (!subst)
            return std::nullopt;

        retPack = *subst;
    }

    // After we solve for the instantiated function type of this metamethod,
    // we may have new free types if the metamethod was generic. We capture
    // these so that they can be generalized later and we don't end up with
    // free types in type checking.
    for (const auto& ty : unifier.newFreshTypes)
        trackInteriorFreeType(ctx->scope, ty);

    for (const auto& tp : unifier.newFreshTypePacks)
        trackInteriorFreeTypePack(ctx->scope, tp);

    return retPack;
}

TypeFunctionReductionResult<TypeId> notTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("not type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId ty = follow(typeParams.at(0));

    if (ty == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    if (isPending(ty, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {ty}, {}};

    if (auto result = tryDistributeTypeFunctionApp(notTypeFunction, instance, typeParams, packParams, ctx))
        return *result;

    // `not` operates on anything and returns a `boolean` always.
    return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> lenTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("len type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId operandTy = follow(typeParams.at(0));

    if (operandTy == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // check to see if the operand type is resolved enough, and wait to reduce if not
    // the use of `typeFromNormal` later necessitates blocking on local types.
    if (isPending(operandTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {operandTy}, {}};

    std::shared_ptr<const NormalizedType> normTy = ctx->normalizer->normalize(operandTy);
    NormalizationResult inhabited = ctx->normalizer->isInhabited(normTy.get());

    // if the type failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normTy || inhabited == NormalizationResult::HitLimits)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if the operand type is error suppressing, we can immediately reduce to `number`.
    if (normTy->shouldSuppressErrors())
        return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};

    // # always returns a number, even if its operand is never.
    // if we're checking the length of a string, that works!
    if (inhabited == NormalizationResult::False || normTy->isSubtypeOfString())
        return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};

    // we use the normalized operand here in case there was an intersection or union.
    TypeId normalizedOperand = follow(ctx->normalizer->typeFromNormal(*normTy));
    if (normTy->hasTopTable() || get<TableType>(normalizedOperand))
        return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};

    if (auto result = tryDistributeTypeFunctionApp(lenTypeFunction, instance, typeParams, packParams, ctx))
        return *result;

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, operandTy, "__len", Location{});

    // Luwu: an intersection has the `__len` of a part that has one, so a generic narrowed to a bundle
    // (`T & .(...unknown)`) has a length. Upstream looks for a metatable on the whole intersection, which has none.
    if (const IntersectionType* parts = get<IntersectionType>(normalizedOperand); parts && !mmType)
    {
        for (TypeId part : parts->parts)
        {
            mmType = findMetatableEntry(ctx->builtins, dummy, part, "__len", Location{});
            if (mmType)
            {
                operandTy = follow(part);
                break;
            }
        }
    }

    if (!mmType)
    {
        // If we have a metatable type with no __len, this means we still have a table with default length function
        if (get<MetatableType>(normalizedOperand))
            return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};

        return {std::nullopt, Reduction::Erroneous, {}, {}};
    }

    mmType = follow(*mmType);
    if (isPending(*mmType, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {*mmType}, {}};

    // We only care that we _can_ solve this function, it doesn't matter what it returns.
    if (!solveFunctionCall(ctx, ctx->constraint ? ctx->constraint->location : Location{}, *mmType, ctx->arena->addTypePack({operandTy})))
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // `len` must return a `number`.
    return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> unmTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("unm type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId operandTy = follow(typeParams.at(0));

    if (operandTy == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // check to see if the operand type is resolved enough, and wait to reduce if not
    if (isPending(operandTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {operandTy}, {}};

    operandTy = follow(operandTy);

    std::shared_ptr<const NormalizedType> normTy = ctx->normalizer->normalize(operandTy);

    // if the operand failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if the operand is error suppressing, we can just go ahead and reduce.
    if (normTy->shouldSuppressErrors())
        return {operandTy, Reduction::MaybeOk, {}, {}};

    // if we have a `never`, we can never observe that the operation didn't work.
    if (is<NeverType>(operandTy))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // If the type is exactly `number`, we can reduce now.
    if (normTy->isExactlyNumber())
        return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};

    // Luwu Integers (rfcs/integers.md): negating an integer gives one of its mode. Upstream's integers have no operators.
    if (FFlag::DebugLuwuIntegers && isInteger(collapseIntegerUnion(ctx->builtins, *ctx->arena, operandTy)))
        return {operandTy, Reduction::MaybeOk, {}, {}};

    if (auto result = tryDistributeTypeFunctionApp(unmTypeFunction, instance, typeParams, packParams, ctx))
        return *result;

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, operandTy, "__unm", Location{});
    if (!mmType)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    mmType = follow(*mmType);
    if (isPending(*mmType, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {*mmType}, {}};

    auto result = solveFunctionCall(ctx, ctx->constraint ? ctx->constraint->location : Location{}, *mmType, ctx->arena->addTypePack({operandTy}));
    if (!result)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    if (auto ret = first(*result))
        return {ret, Reduction::MaybeOk, {}, {}};
    else
        return {std::nullopt, Reduction::Erroneous, {}, {}};
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `<-container` gives an array's element or nil, and a value
// with `__pop` whatever that returns first. Anything else reduces to the error type, and TypeChecker2 says why.
TypeFunctionReductionResult<TypeId> popTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("pop type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId containerTy = follow(typeParams.at(0));

    if (containerTy == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    if (isPending(containerTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {containerTy}, {}};

    std::shared_ptr<const NormalizedType> normTy = ctx->normalizer->normalize(containerTy);
    if (!normTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    if (normTy->shouldSuppressErrors())
        return {ctx->builtins->anyType, Reduction::MaybeOk, {}, {}};

    if (is<NeverType>(containerTy))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    if (auto result = tryDistributeTypeFunctionApp(popTypeFunction, instance, typeParams, packParams, ctx))
        return *result;

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    if (std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, containerTy, "__pop", Location{}))
    {
        TypeId popFn = follow(*mmType);
        if (isPending(popFn, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {popFn}, {}};

        auto result = solveFunctionCall(ctx, ctx->constraint ? ctx->constraint->location : Location{}, popFn, ctx->arena->addTypePack({containerTy}));
        if (!result)
            return {ctx->builtins->errorType, Reduction::MaybeOk, {}, {}};

        if (std::optional<TypeId> popped = first(*result))
            return {*popped, Reduction::MaybeOk, {}, {}};

        return {ctx->builtins->nilType, Reduction::MaybeOk, {}, {}};
    }

    // without `__pop`, a table pops raw, whatever its other metamethods
    TypeId tableTy = containerTy;
    if (const MetatableType* metatable = get<MetatableType>(containerTy))
        tableTy = follow(metatable->table);

    const TableType* table = get<TableType>(tableTy);
    if (std::optional<TypeId> element = table ? rawArrayElement(*table, ctx->builtins) : std::nullopt)
    {
        // an empty table pops nil
        if (get<NeverType>(follow(*element)))
            return {ctx->builtins->nilType, Reduction::MaybeOk, {}, {}};

        return {addUnion(ctx->arena, ctx->builtins, {*element, ctx->builtins->nilType}), Reduction::MaybeOk, {}, {}};
    }

    return {ctx->builtins->errorType, Reduction::MaybeOk, {}, {}};
}

TypeFunctionContext::TypeFunctionContext(
    NotNull<ConstraintSolver> cs,
    NotNull<Scope> scope,
    NotNull<const Constraint> constraint,
    NotNull<Subtyping> subtyping
)
    : arena(cs->arena)
    , builtins(cs->builtinTypes)
    , scope(scope)
    , normalizer(cs->normalizer)
    , typeFunctionRuntime(cs->typeFunctionRuntime)
    , ice(NotNull{&cs->iceReporter})
    , limits(NotNull{&cs->limits})
    , subtyping(subtyping)
    , solver(cs.get())
    , constraint(constraint.get())
{
}

NotNull<Constraint> TypeFunctionContext::pushConstraint(ConstraintV&& c) const
{
    LUAU_ASSERT(solver);
    NotNull<Constraint> newConstraint = solver->pushConstraint(scope, constraint ? constraint->location : Location{}, std::move(c));

    // Every constraint that is blocked on the current constraint must also be
    // blocked on this new one.
    if (constraint)
        solver->inheritBlocks(NotNull{constraint}, newConstraint);

    return newConstraint;
}


TypeFunctionReductionResult<TypeId> numericBinopTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx,
    const std::string metamethod
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId lhsTy = follow(typeParams.at(0));
    TypeId rhsTy = follow(typeParams.at(1));

    // isPending of `lhsTy` or `rhsTy` would return true, even if it cycles. We want a different answer for that.
    if (lhsTy == instance || rhsTy == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // if we have a `never`, we can never observe that the math operator is unreachable.
    if (is<NeverType>(lhsTy) || is<NeverType>(rhsTy))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    const Location location = ctx->constraint ? ctx->constraint->location : Location{};

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (isPending(lhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {lhsTy}, {}};
    else if (isPending(rhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {rhsTy}, {}};

    // TODO: Normalization needs to remove cyclic type functions from a `NormalizedType`.
    std::shared_ptr<const NormalizedType> normLhsTy = ctx->normalizer->normalize(lhsTy);
    std::shared_ptr<const NormalizedType> normRhsTy = ctx->normalizer->normalize(rhsTy);

    // if either failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normLhsTy || !normRhsTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if one of the types is error suppressing, we can reduce to `any` since we should suppress errors in the result of the usage.
    if (normLhsTy->shouldSuppressErrors() || normRhsTy->shouldSuppressErrors())
        return {ctx->builtins->anyType, Reduction::MaybeOk, {}, {}};

    // if we're adding two `number` types, the result is `number`.
    if (normLhsTy->isExactlyNumber() && normRhsTy->isExactlyNumber())
        return {ctx->builtins->numberType, Reduction::MaybeOk, {}, {}};

    // Luwu Integers (rfcs/integers.md): arithmetic on integers of one mode gives that mode, and `^` gives the base's.
    // Upstream's integers have no operators. Two modes and an integer with a number raise at runtime: TypeChecker2
    // reports those, so they give the integer operand's type here.
    TypeId lhsInteger = collapseIntegerUnion(ctx->builtins, *ctx->arena, lhsTy);
    TypeId rhsInteger = collapseIntegerUnion(ctx->builtins, *ctx->arena, rhsTy);
    if (FFlag::DebugLuwuIntegers && isIntegerArithmetic(lhsInteger, rhsInteger))
    {
        bool power = metamethod == "__pow";
        TypeId result = integerArithmeticResult(ctx->builtins, *ctx->arena, lhsInteger, rhsInteger, power);
        return {result, Reduction::MaybeOk, {}, {}};
    }

    if (auto result = tryDistributeTypeFunctionApp(numericBinopTypeFunction, instance, typeParams, packParams, ctx, metamethod))
        return *result;

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<BinaryOperatorFunction> op = findBinaryOperatorFunction(ctx->builtins, dummy, lhsTy, rhsTy, metamethod, location, location);
    if (!op)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    TypeId mmType = follow(op->fn);
    if (isPending(mmType, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {mmType}, {}};

    TypePackId argPack = ctx->arena->addTypePack({lhsTy, rhsTy});

    if (op->swapped)
    {
        TypePack* p = getMutable<TypePack>(argPack);
        std::swap(p->head.front(), p->head.back());
    }

    std::optional<TypePackId> retPack = solveFunctionCall(ctx, location, mmType, argPack);
    if (!retPack.has_value())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    TypePack extracted = extendTypePack(*ctx->arena, ctx->builtins, *retPack, 1);
    if (extracted.head.empty())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    return {extracted.head.front(), Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> addTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("add type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__add");
}

TypeFunctionReductionResult<TypeId> subTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("sub type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__sub");
}

TypeFunctionReductionResult<TypeId> mulTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("mul type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__mul");
}

TypeFunctionReductionResult<TypeId> divTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("div type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__div");
}

TypeFunctionReductionResult<TypeId> idivTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("integer div type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__idiv");
}

TypeFunctionReductionResult<TypeId> powTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("pow type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__pow");
}

TypeFunctionReductionResult<TypeId> modTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("modulo type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return numericBinopTypeFunction(instance, typeParams, packParams, ctx, "__mod");
}

TypeFunctionReductionResult<TypeId> concatTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("concat type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId lhsTy = follow(typeParams.at(0));
    TypeId rhsTy = follow(typeParams.at(1));

    // isPending of `lhsTy` or `rhsTy` would return true, even if it cycles. We want a different answer for that.
    if (lhsTy == instance || rhsTy == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (isPending(lhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {lhsTy}, {}};
    else if (isPending(rhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {rhsTy}, {}};

    std::shared_ptr<const NormalizedType> normLhsTy = ctx->normalizer->normalize(lhsTy);
    std::shared_ptr<const NormalizedType> normRhsTy = ctx->normalizer->normalize(rhsTy);

    // if either failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normLhsTy || !normRhsTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if one of the types is error suppressing, we can reduce to `any` since we should suppress errors in the result of the usage.
    if (normLhsTy->shouldSuppressErrors() || normRhsTy->shouldSuppressErrors())
        return {ctx->builtins->anyType, Reduction::MaybeOk, {}, {}};

    // if we have a `never`, we can never observe that the operator didn't work.
    if (is<NeverType>(lhsTy) || is<NeverType>(rhsTy))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // if we're concatenating two elements that are either strings or numbers, the result is `string`.
    if ((normLhsTy->isSubtypeOfString() || normLhsTy->isExactlyNumber()) && (normRhsTy->isSubtypeOfString() || normRhsTy->isExactlyNumber()))
        return {ctx->builtins->stringType, Reduction::MaybeOk, {}, {}};

    if (auto result = tryDistributeTypeFunctionApp(concatTypeFunction, instance, typeParams, packParams, ctx))
        return *result;

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<BinaryOperatorFunction> op = findBinaryOperatorFunction(ctx->builtins, dummy, lhsTy, rhsTy, "__concat", Location{}, Location{});
    if (!op)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    TypeId mmType = follow(op->fn);
    if (isPending(mmType, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {mmType}, {}};

    std::vector<TypeId> inferredArgs;
    if (!op->swapped)
        inferredArgs = {lhsTy, rhsTy};
    else
        inferredArgs = {rhsTy, lhsTy};

    std::optional<TypePackId> retPack = solveFunctionCall(
        ctx, ctx->constraint ? ctx->constraint->location : Location{}, mmType, ctx->arena->addTypePack(std::move(inferredArgs))
    );
    if (!retPack)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    TypePack extracted = extendTypePack(*ctx->arena, ctx->builtins, *retPack, 1);
    if (extracted.head.empty())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    return {extracted.head.front(), Reduction::MaybeOk, {}, {}};
}

namespace
{
bool isBlockedOrUnsolvedType(TypeId ty)
{
    if (auto tfit = get<TypeFunctionInstanceType>(ty); tfit && tfit->state == TypeFunctionInstanceState::Unsolved)
        return true;
    return is<BlockedType, PendingExpansionType>(ty);
}
} // namespace

TypeFunctionReductionResult<TypeId> andTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("and type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId lhsTy = follow(typeParams.at(0));
    TypeId rhsTy = follow(typeParams.at(1));

    // t1 = and<lhs, t1> ~> lhs
    if (follow(rhsTy) == instance && lhsTy != rhsTy)
        return {lhsTy, Reduction::MaybeOk, {}, {}};
    // t1 = and<t1, rhs> ~> rhs
    if (follow(lhsTy) == instance && lhsTy != rhsTy)
        return {rhsTy, Reduction::MaybeOk, {}, {}};

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (isPending(lhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {lhsTy}, {}};
    else if (isPending(rhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {rhsTy}, {}};

    // And evalutes to a boolean if the LHS is falsy, and the RHS type if LHS is truthy.
    SimplifyResult filteredLhs = simplifyIntersection(ctx->builtins, ctx->arena, lhsTy, ctx->builtins->falsyType);
    SimplifyResult overallResult = simplifyUnion(ctx->builtins, ctx->arena, rhsTy, filteredLhs.result);
    std::vector<TypeId> blockedTypes{};
    for (auto ty : filteredLhs.blockedTypes)
        blockedTypes.push_back(ty);
    for (auto ty : overallResult.blockedTypes)
        blockedTypes.push_back(ty);
    return {overallResult.result, Reduction::MaybeOk, std::move(blockedTypes), {}};
}

TypeFunctionReductionResult<TypeId> orTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("or type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId lhsTy = follow(typeParams.at(0));
    TypeId rhsTy = follow(typeParams.at(1));

    // t1 = or<lhs, t1> ~> lhs
    if (follow(rhsTy) == instance && lhsTy != rhsTy)
        return {lhsTy, Reduction::MaybeOk, {}, {}};
    // t1 = or<t1, rhs> ~> rhs
    if (follow(lhsTy) == instance && lhsTy != rhsTy)
        return {rhsTy, Reduction::MaybeOk, {}, {}};

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (isBlockedOrUnsolvedType(lhsTy))
        return {std::nullopt, Reduction::MaybeOk, {lhsTy}, {}};
    else if (isBlockedOrUnsolvedType(rhsTy))
        return {std::nullopt, Reduction::MaybeOk, {rhsTy}, {}};

    // Or evalutes to the LHS type if the LHS is truthy, and the RHS type if LHS is falsy.
    SimplifyResult filteredLhs = simplifyIntersection(ctx->builtins, ctx->arena, lhsTy, ctx->builtins->truthyType);
    SimplifyResult overallResult = simplifyUnion(ctx->builtins, ctx->arena, rhsTy, filteredLhs.result);
    std::vector<TypeId> blockedTypes{};
    for (auto ty : filteredLhs.blockedTypes)
        blockedTypes.push_back(ty);
    for (auto ty : overallResult.blockedTypes)
        blockedTypes.push_back(ty);
    return {overallResult.result, Reduction::MaybeOk, std::move(blockedTypes), {}};
}

static TypeFunctionReductionResult<TypeId> comparisonTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx,
    const std::string metamethod
)
{

    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId lhsTy = follow(typeParams.at(0));
    TypeId rhsTy = follow(typeParams.at(1));

    if (lhsTy == instance || rhsTy == instance)
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    if (isBlockedOrUnsolvedType(lhsTy))
        return {std::nullopt, Reduction::MaybeOk, {lhsTy}, {}};
    else if (isBlockedOrUnsolvedType(rhsTy))
        return {std::nullopt, Reduction::MaybeOk, {rhsTy}, {}};

    // Algebra Reduction Rules for comparison type functions
    // Note that comparing to never tells you nothing about the other operand
    // lt< 'a , never> -> continue
    // lt< never, 'a>  -> continue
    // lt< 'a, t>      -> 'a is t - we'll solve the constraint, return and solve lt<t, t> -> bool
    // lt< t, 'a>      -> same as above
    bool canSubmitConstraint = ctx->solver && ctx->constraint;
    bool lhsFree = get<FreeType>(lhsTy) != nullptr;
    bool rhsFree = get<FreeType>(rhsTy) != nullptr;
    if (canSubmitConstraint)
    {
        // Implement injective type functions for comparison type functions
        // lt <number, t> implies t is number
        // lt <t, number> implies t is number
        if (lhsFree && isNumber(rhsTy))
            emplaceType<BoundType>(asMutable(lhsTy), ctx->builtins->numberType);
        else if (rhsFree && isNumber(lhsTy))
            emplaceType<BoundType>(asMutable(rhsTy), ctx->builtins->numberType);
    }

    // The above might have caused the operand types to be rebound, we need to follow them again
    lhsTy = follow(lhsTy);
    rhsTy = follow(rhsTy);

    // check to see if both operand types are resolved enough, and wait to reduce if not

    std::shared_ptr<const NormalizedType> normLhsTy = ctx->normalizer->normalize(lhsTy);
    std::shared_ptr<const NormalizedType> normRhsTy = ctx->normalizer->normalize(rhsTy);
    NormalizationResult lhsInhabited = ctx->normalizer->isInhabited(normLhsTy.get());
    NormalizationResult rhsInhabited = ctx->normalizer->isInhabited(normRhsTy.get());

    // if either failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normLhsTy || !normRhsTy || lhsInhabited == NormalizationResult::HitLimits || rhsInhabited == NormalizationResult::HitLimits)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if one of the types is error suppressing, we can just go ahead and reduce.
    if (normLhsTy->shouldSuppressErrors() || normRhsTy->shouldSuppressErrors())
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    // if we have an uninhabited type (e.g. `never`), we can never observe that the comparison didn't work.
    if (lhsInhabited == NormalizationResult::False || rhsInhabited == NormalizationResult::False)
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    // If both types are some strict subset of `string`, we can reduce now.
    if (normLhsTy->isSubtypeOfString() && normRhsTy->isSubtypeOfString())
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    // If both types are exactly `number`, we can reduce now.
    if (normLhsTy->isExactlyNumber() && normRhsTy->isExactlyNumber())
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    // Luwu Integers (rfcs/integers.md): integers of one mode are ordered. Upstream's integers have no operators. TypeChecker2
    // reports comparing two modes, or an integer and a number.
    bool integerComparison = isIntegerArithmetic(
        collapseIntegerUnion(ctx->builtins, *ctx->arena, lhsTy),
        collapseIntegerUnion(ctx->builtins, *ctx->arena, rhsTy)
    );
    if (FFlag::DebugLuwuIntegers && integerComparison)
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    if (auto result = tryDistributeTypeFunctionApp(comparisonTypeFunction, instance, typeParams, packParams, ctx, metamethod))
        return *result;

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, lhsTy, metamethod, Location{});
    if (!mmType)
        mmType = findMetatableEntry(ctx->builtins, dummy, rhsTy, metamethod, Location{});

    if (!mmType)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    mmType = follow(*mmType);
    if (isPending(*mmType, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {*mmType}, {}};

    // We only care that we _can_ solve this function, it doesn't matter what it returns.
    if (!solveFunctionCall(ctx, ctx->constraint ? ctx->constraint->location : Location{}, *mmType, ctx->arena->addTypePack({lhsTy, rhsTy})))
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> ltTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("lt type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return comparisonTypeFunction(instance, typeParams, packParams, ctx, "__lt");
}

TypeFunctionReductionResult<TypeId> leTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("le type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return comparisonTypeFunction(instance, typeParams, packParams, ctx, "__le");
}

TypeFunctionReductionResult<TypeId> eqTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("eq type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId lhsTy = follow(typeParams.at(0));
    TypeId rhsTy = follow(typeParams.at(1));

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (isPending(lhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {lhsTy}, {}};
    else if (isPending(rhsTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {rhsTy}, {}};

    std::shared_ptr<const NormalizedType> normLhsTy = ctx->normalizer->normalize(lhsTy);
    std::shared_ptr<const NormalizedType> normRhsTy = ctx->normalizer->normalize(rhsTy);
    NormalizationResult lhsInhabited = ctx->normalizer->isInhabited(normLhsTy.get());
    NormalizationResult rhsInhabited = ctx->normalizer->isInhabited(normRhsTy.get());

    // if either failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normLhsTy || !normRhsTy || lhsInhabited == NormalizationResult::HitLimits || rhsInhabited == NormalizationResult::HitLimits)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if one of the types is error suppressing, we can just go ahead and reduce.
    if (normLhsTy->shouldSuppressErrors() || normRhsTy->shouldSuppressErrors())
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    // if we have a `never`, we can never observe that the comparison didn't work.
    if (lhsInhabited == NormalizationResult::False || rhsInhabited == NormalizationResult::False)
        return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, lhsTy, "__eq", Location{});
    if (!mmType)
        mmType = findMetatableEntry(ctx->builtins, dummy, rhsTy, "__eq", Location{});

    // if neither type has a metatable entry for `__eq`, then we'll check for inhabitance of the intersection!
    NormalizationResult intersectInhabited = ctx->normalizer->isIntersectionInhabited(lhsTy, rhsTy);
    if (!mmType)
    {
        if (intersectInhabited == NormalizationResult::True)
            return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}}; // if it's inhabited, everything is okay!

        // we might be in a case where we still want to accept the comparison...
        if (intersectInhabited == NormalizationResult::False)
        {
            // if they're both subtypes of `string` but have no common intersection, the comparison is allowed but always `false`.
            if (normLhsTy->isSubtypeOfString() && normRhsTy->isSubtypeOfString())
                return {ctx->builtins->falseType, Reduction::MaybeOk, {}, {}};

            // if they're both subtypes of `boolean` but have no common intersection, the comparison is allowed but always `false`.
            if (normLhsTy->isSubtypeOfBooleans() && normRhsTy->isSubtypeOfBooleans())
                return {ctx->builtins->falseType, Reduction::MaybeOk, {}, {}};
        }

        return {std::nullopt, Reduction::Erroneous, {}, {}}; // if it's not, then this type function is irreducible!
    }

    mmType = follow(*mmType);
    if (isPending(*mmType, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {*mmType}, {}};

    if (!solveFunctionCall(ctx, ctx->constraint ? ctx->constraint->location : Location{}, *mmType, ctx->arena->addTypePack({lhsTy, rhsTy})))
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    return {ctx->builtins->booleanType, Reduction::MaybeOk, {}, {}};
}

// Collect types that prevent us from reducing a particular refinement.
struct FindRefinementBlockers : TypeOnceVisitor
{
    DenseHashSet<TypeId> found{nullptr};

    FindRefinementBlockers()
        : TypeOnceVisitor("FindRefinementBlockers", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty, const BlockedType&) override
    {
        found.insert(ty);
        return false;
    }

    bool visit(TypeId ty, const PendingExpansionType&) override
    {
        found.insert(ty);
        return false;
    }

    bool visit(TypeId ty, const ExternType&) override
    {
        return false;
    }
};

struct ContainsRefinableType : TypeOnceVisitor
{
    bool found = false;
    ContainsRefinableType()
        : TypeOnceVisitor("ContainsRefinableType", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty) override
    {
        // Default case: if we find *some* type that's worth refining against,
        // then we can claim that this type contains a refineable type.
        found = true;
        return false;
    }

    bool visit(TypeId Ty, const NoRefineType&) override
    {
        // No refine types aren't interesting
        return false;
    }

    bool visit(TypeId ty, const TableType&) override
    {
        return !found;
    }
    bool visit(TypeId ty, const MetatableType&) override
    {
        return !found;
    }
    bool visit(TypeId ty, const FunctionType&) override
    {
        return !found;
    }
    bool visit(TypeId ty, const UnionType&) override
    {
        return !found;
    }
    bool visit(TypeId ty, const IntersectionType&) override
    {
        return !found;
    }
    bool visit(TypeId ty, const NegationType&) override
    {
        return !found;
    }
};

namespace
{

bool isTruthyOrFalsyType(TypeId ty)
{
    ty = follow(ty);
    return isApproximatelyTruthyType(ty) || isApproximatelyFalsyType(ty);
}

struct RefineTypeScrubber : public Substitution
{
    NotNull<TypeFunctionContext> ctx;
    TypeId needle;

    explicit RefineTypeScrubber(NotNull<TypeFunctionContext> ctx, TypeId needle)
        : Substitution(ctx->arena)
        , ctx{ctx}
        , needle{needle}
    {
    }

    bool isDirty(TypePackId tp) override
    {
        return false;
    }

    bool ignoreChildren(TypePackId tp) override
    {
        return false;
    }

    TypePackId clean(TypePackId tp) override
    {
        return tp;
    }

    bool isDirty(TypeId ty) override
    {
        if (auto ut = get<UnionType>(ty))
        {
            for (auto option : ut)
            {
                if (option == needle)
                    return true;
            }
        }
        else if (auto it = get<IntersectionType>(ty))
        {
            for (auto part : it)
            {
                if (part == needle)
                    return true;
            }
        }
        return ty == needle;
    }

    bool ignoreChildren(TypeId ty) override
    {
        return !is<UnionType, IntersectionType>(ty);
    }

    TypeId clean(TypeId ty) override
    {
        // NOTE: this feels pretty similar to other places where we try to
        // filter over a set type, may be worth combining those in the future.
        if (auto ut = get<UnionType>(ty))
        {
            TypeIds newOptions;
            for (auto option : ut)
            {
                if (option != needle && !is<NeverType>(option))
                    newOptions.insert(option);
            }
            if (newOptions.empty())
                return ctx->builtins->neverType;
            else if (newOptions.size() == 1)
                return *newOptions.begin();
            else
                return ctx->arena->addType(UnionType{newOptions.take()});
        }
        else if (auto it = get<IntersectionType>(ty))
        {
            TypeIds newParts;
            for (auto part : it)
            {
                if (part != needle && !is<UnknownType>(part))
                    newParts.insert(part);
            }
            if (newParts.empty())
                return ctx->builtins->unknownType;
            else if (newParts.size() == 1)
                return *newParts.begin();
            else
                return ctx->arena->addType(IntersectionType{newParts.take()});
        }
        else if (ty == needle)
            return ctx->builtins->unknownType;
        else
            return ty;
    }
};

bool occurs(TypeId haystack, TypeId needle, DenseHashSet<TypeId>& seen)
{
    if (needle == haystack)
        return true;

    if (seen.contains(haystack))
        return false;

    seen.insert(haystack);

    if (auto ut = get<UnionType>(haystack))
    {
        for (auto option : ut)
            if (occurs(option, needle, seen))
                return true;
    }

    if (auto it = get<UnionType>(haystack))
    {
        for (auto part : it)
            if (occurs(part, needle, seen))
                return true;
    }

    return false;
}

bool occurs(TypeId haystack, TypeId needle)
{
    DenseHashSet<TypeId> seen{nullptr};
    return occurs(haystack, needle, seen);
}

} // namespace

// Luwu bundles: whether `ty` is a bundle, or a union of only bundles
static bool isBundles(TypeId ty)
{
    ty = follow(ty);
    if (const UnionType* options = get<UnionType>(ty))
    {
        for (TypeId option : options)
        {
            const ExternType* etv = get<ExternType>(follow(option));
            if (!etv || !isBundle(etv))
                return false;
        }
        return true;
    }
    const ExternType* etv = get<ExternType>(ty);
    return etv && isBundle(etv);
}

TypeFunctionReductionResult<TypeId> refineTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() < 2 || !packParams.empty())
    {
        ctx->ice->ice("refine type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId targetTy = follow(typeParams.at(0));

    // If we end up minting a refine type like:
    //
    //  t1 where t1 = refine<T | t1, Y>
    //
    // This can create a degenerate set type such as:
    //
    //  t1 where t1 = (T | t1) & Y
    //
    // Instead, we can clip the recursive part:
    //
    //  t1 where t1 = refine<T | t1, Y> => refine<T, Y>
    if (occurs(targetTy, instance))
    {
        RefineTypeScrubber rts{ctx, instance};
        if (auto result = rts.substitute(targetTy))
            targetTy = *result;
    }

    std::vector<TypeId> discriminantTypes;
    for (size_t i = 1; i < typeParams.size(); i++)
    {
        auto discriminant = follow(typeParams[i]);

        // Filter out any top level types that are meaningless to refine
        // against.
        if (is<UnknownType, NoRefineType>(discriminant))
            continue;

        // If the discriminant type is only:
        // - The `*no-refine*` type (covered above) or;
        // - tables, metatables, unions, intersections, functions, or
        //   negations containing `*no-refine*` (covered below).
        // There's no point in refining against it.
        ContainsRefinableType crt;
        crt.traverse(discriminant);

        if (crt.found)
            discriminantTypes.push_back(discriminant);
    }

    // if we don't have any real refinements, i.e. they're all `*no-refine*`, then we can reduce immediately.
    if (discriminantTypes.empty())
        return {targetTy, {}};

    const bool targetIsPending = isBlockedOrUnsolvedType(targetTy);

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (targetIsPending)
        return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};
    else
    {
        for (auto t : discriminantTypes)
        {
            if (isPending(t, ctx->solver))
                return {std::nullopt, Reduction::MaybeOk, {t}, {}};
        }
    }

    int stepRefineCount = 0;

    // Luwu: the copied tables in `target`. The next discriminant can narrow them without another copy.
    DenseHashSet<TypeId> copiedTables{nullptr};

    // Refine a target type and a discriminant one at a time.
    // Returns result : TypeId, toBlockOn : vector<TypeId>
    auto stepRefine = [&stepRefineCount, &copiedTables, &ctx](TypeId target, TypeId discriminant) -> std::pair<TypeId, std::vector<TypeId>>
    {
        RecursionLimiter rl{"BuiltInTypeFunctions::stepRefine", &stepRefineCount, DFInt::LuauStepRefineRecursionLimit};

        std::vector<TypeId> toBlock;
        // we need a more complex check for blocking on the discriminant in particular
        FindRefinementBlockers frb;
        frb.traverse(discriminant);

        if (!frb.found.empty())
            return {nullptr, {frb.found.begin(), frb.found.end()}};

        if (auto ty = intersectWithSimpleDiscriminant(ctx->builtins, ctx->arena, target, discriminant, &copiedTables))
            return {*ty, {}};

        // Luwu: `unknown & ~Cat` is `~Cat` and needs no normalizing.
        if (const NegationType* negation = get<NegationType>(discriminant); negation && is<UnknownType>(follow(target)))
        {
            if (is<PrimitiveType, SingletonType, ExternType>(follow(negation->ty)))
                return {discriminant, {}};
        }

        // What follows can put one table in several places of its result
        copiedTables.clear();

        // NOTE: This block causes us to refine too early in some cases.
        if (auto negation = get<NegationType>(discriminant))
        {
            if (auto primitive = get<PrimitiveType>(follow(negation->ty));
                primitive && (primitive->type == PrimitiveType::NilType || primitive->type == PrimitiveType::NoneType))
            {
                SimplifyResult result = simplifyIntersection(ctx->builtins, ctx->arena, target, discriminant);

                std::vector<TypeId> blocked;
                for (TypeId ty : result.blockedTypes)
                {
                    if (is<BlockedType, PendingExpansionType>(follow(ty)))
                        blocked.push_back(ty);
                }

                if (auto ut = get<UnionType>(follow(target)))
                {
                    for (TypeId option : ut)
                    {
                        if (isBlockedOrUnsolvedType(follow(option)))
                            blocked.push_back(option);
                    }
                }

                if (!blocked.empty())
                    return {nullptr, std::move(blocked)};

                return {result.result, {}};
            }
        }

        // If the target type is a table, then simplification already implements the logic to deal with refinements properly since the
        // type of the discriminant is guaranteed to only ever be an (arbitrarily-nested) table of a single property type.
        // We also fire for simple discriminants such as false? and ~(false?): the falsy and truthy types respectively.
        // Luwu bundles: a test of a bundle's position refines it with a table of that position, which simplification
        // narrows (`if b.1 == "ok"`). Normalization would keep the intersection.
        bool testsBundlePosition = isBundles(target) && is<TableType>(discriminant);
        if (is<TableType>(target) || isTruthyOrFalsyType(discriminant) || testsBundlePosition)
        {
            SimplifyResult result = simplifyIntersection(ctx->builtins, ctx->arena, target, discriminant);
            // Simplification considers free and generic types to be
            // 'blocking', but that's not suitable for refine<>.
            //
            // If we are only blocked on those types, we consider
            // the simplification a success and reduce.
            if (std::all_of(
                    begin(result.blockedTypes),
                    end(result.blockedTypes),
                    [](TypeId v)
                    {
                        return is<FreeType, GenericType>(follow(v));
                    }
                ))
            {
                return {result.result, {}};
            }
            else
                return {nullptr, {result.blockedTypes.begin(), result.blockedTypes.end()}};

            return {result.result, {}};
        }


        // In the general case, we'll still use normalization though.
        TypeId intersection = ctx->arena->addType(IntersectionType{{target, discriminant}});
        std::shared_ptr<const NormalizedType> normIntersection = ctx->normalizer->normalize(intersection);
        std::shared_ptr<const NormalizedType> normType = ctx->normalizer->normalize(target);

        // if the intersection failed to normalize, we can't reduce, but know nothing about inhabitance.
        if (!normIntersection || !normType)
            return {nullptr, {}};

        std::vector<TypeId> blockedTypes;

        // Iteration through an unordered map. Not good!
        for (const auto& [ty, _] : normIntersection->tyvars)
        {
            auto followed = follow(ty);
            if (is<BlockedType>(followed))
                blockedTypes.emplace_back(followed);
        }

        if (!blockedTypes.empty())
            return {nullptr, std::move(blockedTypes)};

        TypeId resultTy = ctx->normalizer->typeFromNormal(*normIntersection);
        // include the error type if the target type is error-suppressing and the intersection we computed is not
        if (normType->shouldSuppressErrors() && !normIntersection->shouldSuppressErrors())
            resultTy = addUnion(ctx->arena, ctx->builtins, {resultTy, ctx->builtins->errorType});

        return {resultTy, {}};
    };

    // refine target with each discriminant type in sequence (reverse of insertion order)
    // If we cannot proceed, block. If all discriminant types refine successfully, return
    // the result
    TypeId target = targetTy;
    while (!discriminantTypes.empty())
    {
        TypeId discriminant = discriminantTypes.back();

        discriminant = follow(discriminant);

        // first, we'll see if simplifying the discriminant alone will solve our problem...
        if (auto ut = get<UnionType>(discriminant))
        {
            TypeId workingType = ctx->builtins->neverType;

            for (auto optionAsDiscriminant : ut->options)
            {
                SimplifyResult simplified = simplifyUnion(ctx->builtins, ctx->arena, workingType, optionAsDiscriminant);

                if (!simplified.blockedTypes.empty())
                    return {std::nullopt, Reduction::MaybeOk, {simplified.blockedTypes.begin(), simplified.blockedTypes.end()}, {}};

                workingType = simplified.result;
            }

            discriminant = workingType;
        }

        // Luwu Enums (rfcs/nested-declarations.md): a failed check for the trait `T` gives `~(T | class<T>)`. Applying `~T`
        // and `~class<T>` in turn is the same as applying both together. An enum is only split by one class at a time.
        if (auto nt = get<NegationType>(discriminant))
        {
            const UnionType* negated = get<UnionType>(follow(nt->ty));
            if (negated && std::all_of(begin(negated), end(negated), [](TypeId option) { return is<ExternType>(follow(option)); }))
            {
                discriminantTypes.pop_back();
                for (TypeId option : negated)
                    discriminantTypes.push_back(ctx->arena->addType(NegationType{option}));
                continue;
            }
        }

        // if not, we try distributivity: a & (b | c) <=> (a & b) | (a & c)
        if (auto ut = get<UnionType>(discriminant))
        {
            TypeId finalRefined = ctx->builtins->neverType;

            for (auto optionAsDiscriminant : ut->options)
            {
                // Every option refines the same `target` and has to leave its tables unchanged
                copiedTables.clear();
                auto [refined, blocked] = stepRefine(target, follow(optionAsDiscriminant));

                if (blocked.empty() && refined == nullptr)
                    return {std::nullopt, Reduction::MaybeOk, {}, {}};

                if (!blocked.empty())
                    return {std::nullopt, Reduction::MaybeOk, blocked, {}};

                SimplifyResult simplified = simplifyUnion(ctx->builtins, ctx->arena, finalRefined, refined);

                if (!simplified.blockedTypes.empty())
                    return {std::nullopt, Reduction::MaybeOk, {simplified.blockedTypes.begin(), simplified.blockedTypes.end()}, {}};

                finalRefined = simplified.result;
            }

            target = finalRefined;
            copiedTables.clear();
            discriminantTypes.pop_back();

            continue;
        }

        auto [refined, blocked] = stepRefine(target, discriminant);

        if (blocked.empty() && refined == nullptr)
            return {std::nullopt, Reduction::MaybeOk, {}, {}};

        if (!blocked.empty())
            return {std::nullopt, Reduction::MaybeOk, blocked, {}};

        target = refined;
        discriminantTypes.pop_back();
    }
    return {target, Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> singletonTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("singleton type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId type = follow(typeParams.at(0));

    // check to see if both operand types are resolved enough, and wait to reduce if not
    if (isPending(type, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {type}, {}};

    TypeId followed = type;
    // we want to follow through a negation here as well.
    if (auto negation = get<NegationType>(followed))
        followed = follow(negation->ty);

    // if we have a singleton type or `nil` or `none`, which are their own singleton types...
    if (get<SingletonType>(followed) || isNil(followed) || isNone(followed))
        return {type, Reduction::MaybeOk, {}, {}};

    // otherwise, we'll return the top type, `unknown`.
    return {ctx->builtins->unknownType, Reduction::MaybeOk, {}, {}};
}

struct CollectUnionTypeOptions : TypeOnceVisitor
{
    NotNull<TypeFunctionContext> ctx;
    DenseHashSet<TypeId> options{nullptr};
    DenseHashSet<TypeId> blockingTypes{nullptr};

    explicit CollectUnionTypeOptions(NotNull<TypeFunctionContext> ctx)
        : TypeOnceVisitor("CollectUnionTypeOptions", /* skipBoundTypes */ true)
        , ctx(ctx)
    {
    }

    bool visit(TypeId ty) override
    {
        options.insert(ty);
        if (isPending(ty, ctx->solver))
            blockingTypes.insert(ty);
        return false;
    }

    bool visit(TypePackId tp) override
    {
        return false;
    }

    bool visit(TypeId ty, const UnionType& ut) override
    {
        // If we have something like:
        //
        //  union<A | B, C | D>
        //
        // We probably just want to consider this to be the same as
        //
        //   union<A, B, C, D>
        return true;
    }

    bool visit(TypeId ty, const TypeFunctionInstanceType& tfit) override
    {
        if (tfit.function->name != ctx->builtins->typeFunctions->unionFunc.name)
        {
            options.insert(ty);
            blockingTypes.insert(ty);
            return false;
        }

        return true;
    }
};

TypeFunctionReductionResult<TypeId> unionTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (!packParams.empty())
    {
        ctx->ice->ice("union type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    // if we only have one parameter, there's nothing to do.
    if (typeParams.size() == 1)
        return {follow(typeParams[0]), Reduction::MaybeOk, {}, {}};


    CollectUnionTypeOptions collector{ctx};
    collector.traverse(instance);

    if (!collector.blockingTypes.empty())
    {
        std::vector<TypeId> blockingTypes{collector.blockingTypes.begin(), collector.blockingTypes.end()};
        return {std::nullopt, Reduction::MaybeOk, std::move(blockingTypes), {}};
    }

    TypeId resultTy = ctx->builtins->neverType;
    for (auto ty : collector.options)
    {
        SimplifyResult result = simplifyUnion(ctx->builtins, ctx->arena, resultTy, ty);
        // This condition might fire if one of the arguments to this type
        // function is a free type somewhere deep in a nested union or
        // intersection type, even though we ran a pass above to capture
        // some blocked types.
        if (!result.blockedTypes.empty())
            return {std::nullopt, Reduction::MaybeOk, {result.blockedTypes.begin(), result.blockedTypes.end()}, {}};

        resultTy = result.result;
    }

    return {resultTy, Reduction::MaybeOk, {}, {}};
}


TypeFunctionReductionResult<TypeId> intersectTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (!packParams.empty())
    {
        ctx->ice->ice("intersect type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    // if we only have one parameter, there's nothing to do.
    if (typeParams.size() == 1)
        return {follow(typeParams[0]), Reduction::MaybeOk, {}, {}};

    // we need to follow all of the type parameters.
    std::vector<TypeId> types;
    types.reserve(typeParams.size());
    for (auto ty : typeParams)
        types.emplace_back(follow(ty));

    // if we only have two parameters and one is `*no-refine*`, we're all done.
    if (types.size() == 2 && get<NoRefineType>(types[1]))
        return {types[0], Reduction::MaybeOk, {}, {}};
    else if (types.size() == 2 && get<NoRefineType>(types[0]))
        return {types[1], Reduction::MaybeOk, {}, {}};

    // check to see if the operand types are resolved enough, and wait to reduce if not
    // if any of them are `never`, the intersection will always be `never`, so we can reduce directly.
    for (auto ty : types)
    {
        if (isPending(ty, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {ty}, {}};
        else if (get<NeverType>(ty))
            return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};
    }

    // fold over the types with `simplifyIntersection`
    TypeId resultTy = ctx->builtins->unknownType;
    // collect types which caused intersection to return never

    // Luwu: a TypeIds keeps the order the types were added in. Upstream uses a DenseHashSet and orders the parts of the
    // intersection below by the addresses of the types. The same code could then get different errors on each run.
    TypeIds unintersectableTypes;
    // Luwu: the copied tables in `resultTy`. The next type can narrow them without another copy.
    DenseHashSet<TypeId> copiedTables{nullptr};
    for (auto ty : types)
    {
        // skip any `*no-refine*` types.
        if (get<NoRefineType>(ty))
            continue;

        if (auto simpleResult = intersectWithSimpleDiscriminant(ctx->builtins, ctx->arena, resultTy, ty, &copiedTables))
        {
            if (get<NeverType>(*simpleResult))
                unintersectableTypes.insert(follow(ty));
            else
                resultTy = *simpleResult;
            continue;
        }

        // The simplified type can hold one table in several places
        copiedTables.clear();
        SimplifyResult result = simplifyIntersection(ctx->builtins, ctx->arena, resultTy, ty);

        // If simplifying the intersection returned never, note the type we tried to intersect it with, and continue trying to intersect with the
        // rest
        if (get<NeverType>(result.result))
        {
            unintersectableTypes.insert(follow(ty));
            continue;
        }
        for (TypeId blockedType : result.blockedTypes)
        {
            if (!get<GenericType>(blockedType))
                return {std::nullopt, Reduction::MaybeOk, {result.blockedTypes.begin(), result.blockedTypes.end()}, {}};
        }

        resultTy = result.result;
    }

    if (!unintersectableTypes.empty())
    {
        // The types that did intersect come first, as in `{ string } & ~table`
        TypeIds parts{resultTy};
        parts.insert(unintersectableTypes.begin(), unintersectableTypes.end());
        if (parts.size() > 1)
            return {ctx->arena->addType(IntersectionType{parts.take()}), Reduction::MaybeOk, {}, {}};

        return {parts.front(), Reduction::MaybeOk, {}, {}};
    }
    // if the intersection simplifies to `never`, this gives us bad autocomplete.
    // we'll just produce the intersection plainly instead, but this might be revisitable
    // if we ever give `never` some kind of "explanation" trail.
    if (get<NeverType>(resultTy))
    {
        TypeId intersection = ctx->arena->addType(IntersectionType{typeParams});
        return {intersection, Reduction::MaybeOk, {}, {}};
    }

    return {resultTy, Reduction::MaybeOk, {}, {}};
}

namespace
{

/**
 * Computes the keys of `ty` into `result`
 * `isRaw` parameter indicates whether or not we should follow __index metamethods
 * returns `false` if `result` should be ignored because the answer is "all strings"
 */
bool computeKeysOf(TypeId ty, Set<std::optional<std::string>>& result, DenseHashSet<TypeId>& seen, bool isRaw, NotNull<TypeFunctionContext> ctx)
{
    // an `__index` reaches here unfollowed
    ty = follow(ty);

    // if the type is the top table type, the answer is just "all strings"
    if (get<PrimitiveType>(ty))
        return false;

    // if we've already seen this type, we can do nothing
    if (seen.contains(ty))
        return true;
    seen.insert(ty);

    // if we have a particular table type, we can insert the keys
    if (auto tableTy = get<TableType>(ty))
    {
        if (tableTy->indexer)
        {
            // if we have a string indexer, the answer is, again, "all strings"
            if (isString(tableTy->indexer->indexType))
                return false;
        }

        for (const auto& [key, _] : tableTy->props)
            result.insert(key);
        return true;
    }

    // otherwise, we have a metatable to deal with
    if (auto metatableTy = get<MetatableType>(ty))
    {
        bool res = true;

        if (!isRaw)
        {
            // findMetatableEntry demands the ability to emit errors, so we must give it
            // the necessary state to do that, even if we intend to just eat the errors.
            ErrorVec dummy;

            std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, ty, "__index", Location{});
            if (mmType)
                res = res && computeKeysOf(*mmType, result, seen, isRaw, ctx);
        }

        res = res && computeKeysOf(metatableTy->table, result, seen, isRaw, ctx);

        return res;
    }

    if (auto classTy = get<ExternType>(ty))
    {
        for (const auto& [key, _] : classTy->props())
            result.insert(key);

        bool res = true;
        if (classTy->metatable && !isRaw)
        {
            // findMetatableEntry demands the ability to emit errors, so we must give it
            // the necessary state to do that, even if we intend to just eat the errors.
            ErrorVec dummy;

            std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, ty, "__index", Location{});
            if (mmType)
                res = res && computeKeysOf(*mmType, result, seen, isRaw, ctx);
        }

        if (classTy->parent)
            res = res && computeKeysOf(follow(*classTy->parent), result, seen, isRaw, ctx);

        return res;
    }

    // Normalization only vouches for the outer type. An `__index` can hold anything, like a function or `any`, which can
    // answer any key.
    return false;
}

} // namespace

TypeFunctionReductionResult<TypeId> keyofFunctionImpl(
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx,
    bool isRaw
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("keyof type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId operandTy = follow(typeParams.at(0));

    std::shared_ptr<const NormalizedType> normTy = ctx->normalizer->normalize(operandTy);

    // if the operand failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!normTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if we don't have either just tables or just extern types, we've got nothing to get keys of (at least until a future version perhaps adds extern
    // types as well)
    if (normTy->hasTables() == normTy->hasExternTypes())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // this is sort of atrocious, but we're trying to reject any type that has not normalized to a table or a union of tables.
    if (normTy->hasTops() || normTy->hasBooleans() || normTy->hasErrors() || normTy->hasNils() || normTy->hasNumbers() || normTy->hasStrings() ||
        normTy->hasThreads() || normTy->hasBuffers() || normTy->hasFunctions() || normTy->hasTyvars())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // We're going to collect the keys in here, and we use optional strings
    // so that we can differentiate between the empty string and _no_ string.
    Set<std::optional<std::string>> keys{std::nullopt};

    // computing the keys for extern types
    if (normTy->hasExternTypes())
    {
        LUAU_ASSERT(!normTy->hasTables());

        // seen set for key computation for extern types
        DenseHashSet<TypeId> seen{{}};

        auto externTypeIter = normTy->externTypes.ordering.begin();
        auto externTypeIterEnd = normTy->externTypes.ordering.end();
        LUAU_ASSERT(externTypeIter != externTypeIterEnd); // should be guaranteed by the `hasExternTypes` check earlier

        // collect all the properties from the first class type
        if (!computeKeysOf(*externTypeIter, keys, seen, isRaw, ctx))
            return {ctx->builtins->stringType, Reduction::MaybeOk, {}, {}}; // if it failed, we have a top type!

        // we need to look at each class to remove any keys that are not common amongst them all
        while (++externTypeIter != externTypeIterEnd)
        {
            seen.clear(); // we'll reuse the same seen set

            Set<std::optional<std::string>> localKeys{std::nullopt};

            // we can skip to the next class if this one is a top type
            if (!computeKeysOf(*externTypeIter, localKeys, seen, isRaw, ctx))
                continue;

            for (auto& key : keys)
            {
                // remove any keys that are not present in each class
                if (!localKeys.contains(key))
                    keys.erase(key);
            }
        }
    }

    // computing the keys for tables
    if (normTy->hasTables())
    {
        LUAU_ASSERT(!normTy->hasExternTypes());

        // seen set for key computation for tables
        DenseHashSet<TypeId> seen{{}};

        auto tablesIter = normTy->tables.begin();
        LUAU_ASSERT(tablesIter != normTy->tables.end()); // should be guaranteed by the `hasTables` check earlier

        // collect all the properties from the first table type
        if (!computeKeysOf(*tablesIter, keys, seen, isRaw, ctx))
            return {ctx->builtins->stringType, Reduction::MaybeOk, {}, {}}; // if it failed, we have the top table type!

        // we need to look at each tables to remove any keys that are not common amongst them all
        while (++tablesIter != normTy->tables.end())
        {
            seen.clear(); // we'll reuse the same seen set

            Set<std::optional<std::string>> localKeys{std::nullopt};

            // we can skip to the next table if this one is the top table type
            if (!computeKeysOf(*tablesIter, localKeys, seen, isRaw, ctx))
                continue;

            for (auto& key : keys)
            {
                // remove any keys that are not present in each table
                if (!localKeys.contains(key))
                    keys.erase(key);
            }
        }
    }

    // if the set of keys is empty, `keyof<T>` is `never`
    if (keys.empty())
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // everything is validated, we need only construct our big union of singletons now!
    std::vector<TypeId> singletons;
    singletons.reserve(keys.size());

    for (const auto& key : keys)
    {
        if (key)
            singletons.push_back(ctx->arena->addType(SingletonType{StringSingleton{*key}}));
    }

    // If there's only one entry, we don't need a UnionType.
    // We can take straight take it from the first entry
    // because it was added into the type arena already.
    if (singletons.size() == 1)
        return {singletons.front(), Reduction::MaybeOk, {}, {}};

    return {ctx->arena->addType(UnionType{std::move(singletons)}), Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> keyofTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("keyof type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return keyofFunctionImpl(typeParams, packParams, ctx, /* isRaw */ false);
}

TypeFunctionReductionResult<TypeId> rawkeyofTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("rawkeyof type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return keyofFunctionImpl(typeParams, packParams, ctx, /* isRaw */ true);
}

/* Searches through table's or class's props/indexer to find the property of `ty`
   If found, appends that property to `result` and returns true
   Else, returns false */
bool searchPropsAndIndexer(
    TypeId ty,
    TableType::Props tblProps,
    std::optional<TableIndexer> tblIndexer,
    DenseHashSet<TypeId>& result,
    NotNull<TypeFunctionContext> ctx
)
{
    ty = follow(ty);

    // index into tbl's properties
    if (auto stringSingleton = get<StringSingleton>(get<SingletonType>(ty)))
    {
        if (tblProps.find(stringSingleton->value) != tblProps.end())
        {

            Property& prop = tblProps.at(stringSingleton->value);

            TypeId propTy;
            if (prop.readTy)
                propTy = follow(*prop.readTy);
            else if (prop.writeTy)
                propTy = follow(*prop.writeTy);
            else // found the property, but there was no type associated with it
                return false;

            // property is a union type -> we need to extend our reduction type
            if (auto propUnionTy = get<UnionType>(propTy))
            {
                for (TypeId option : propUnionTy->options)
                {
                    result.insert(follow(option));
                }
            }
            else // property is a singular type or intersection type -> we can simply append
                result.insert(propTy);

            return true;
        }
    }

    // index into tbl's indexer
    if (tblIndexer)
    {
        TypeId indexType = follow(tblIndexer->indexType);

        if (auto tfit = get<TypeFunctionInstanceType>(indexType))
        {
            // if we have an index function here, it means we're in a cycle, so let's see if it's well-founded if we tie the knot
            if (tfit->function.get() == &ctx->builtins->typeFunctions->indexFunc)
                indexType = follow(tblIndexer->indexResultType);
        }

        if (isSubtype(ty, indexType, ctx->arena, ctx->builtins, ctx->scope, ctx->normalizer, ctx->typeFunctionRuntime, ctx->ice))
        {
            TypeId idxResultTy = follow(tblIndexer->indexResultType);

            // indexResultType is a union type -> we need to extend our reduction type
            if (auto idxResUnionTy = get<UnionType>(idxResultTy))
            {
                for (TypeId option : idxResUnionTy->options)
                {
                    result.insert(follow(option));
                }
            }
            else // indexResultType is a singular type or intersection type -> we can simply append
                result.insert(idxResultTy);

            return true;
        }
    }

    return false;
}

bool tblIndexInto(
    TypeId indexer,
    TypeId indexee,
    DenseHashSet<TypeId>& result,
    DenseHashSet<TypeId>& seenSet,
    NotNull<TypeFunctionContext> ctx,
    bool isRaw
)
{
    indexer = follow(indexer);
    indexee = follow(indexee);

    if (seenSet.contains(indexee))
        return false;
    seenSet.insert(indexee);

    if (auto unionTy = get<UnionType>(indexee))
    {
        bool res = true;
        for (auto component : unionTy)
        {
            // if the component is in the seen set and isn't the indexee itself,
            // we can skip it cause it means we encountered it in an earlier component in the union.
            if (seenSet.contains(component) && component != indexee)
                continue;

            res = res && tblIndexInto(indexer, component, result, seenSet, ctx, isRaw);
        }
        return res;
    }

    if (get<FunctionType>(indexee))
    {
        TypePackId argPack = ctx->arena->addTypePack({indexer});

        std::optional<TypePackId> retPack = solveFunctionCall(ctx, ctx->scope->location, indexee, argPack);

        if (!retPack.has_value())
            return false;

        TypePack extracted = extendTypePack(*ctx->arena, ctx->builtins, *retPack, 1);
        if (extracted.head.empty())
            return false;

        result.insert(follow(extracted.head.front()));
        return true;
    }

    // we have a table type to try indexing
    if (auto tableTy = get<TableType>(indexee))
    {
        return searchPropsAndIndexer(indexer, tableTy->props, tableTy->indexer, result, ctx);
    }

    // we have a metatable type to try indexing
    if (auto metatableTy = get<MetatableType>(indexee))
    {
        if (auto tableTy = get<TableType>(follow(metatableTy->table)))
        {

            // try finding all properties within the current scope of the table
            if (searchPropsAndIndexer(indexer, tableTy->props, tableTy->indexer, result, ctx))
                return true;
        }

        // if the code reached here, it means we weren't able to find all properties -> look into __index metamethod
        if (!isRaw)
        {
            // findMetatableEntry demands the ability to emit errors, so we must give it
            // the necessary state to do that, even if we intend to just eat the errors.
            ErrorVec dummy;
            std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, indexee, "__index", Location{});
            if (mmType)
                return tblIndexInto(indexer, *mmType, result, seenSet, ctx, isRaw);
        }
    }

    return false;
}

bool tblIndexInto(TypeId indexer, TypeId indexee, DenseHashSet<TypeId>& result, NotNull<TypeFunctionContext> ctx, bool isRaw)
{
    DenseHashSet<TypeId> seenSet{{}};
    return tblIndexInto(indexer, indexee, result, seenSet, ctx, isRaw);
}

/* Vocabulary note: indexee refers to the type that contains the properties,
                    indexer refers to the type that is used to access indexee
   Example:         index<Person, "name"> => `Person` is the indexee and `"name"` is the indexer */
TypeFunctionReductionResult<TypeId> indexFunctionImpl(
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx,
    bool isRaw
)
{
    TypeId indexeeTy = follow(typeParams.at(0));

    if (isPending(indexeeTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {indexeeTy}, {}};

    std::shared_ptr<const NormalizedType> indexeeNormTy = ctx->normalizer->normalize(indexeeTy);

    // if the indexee failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!indexeeNormTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // if the indexee is `any`, then indexing also gives us `any`.
    if (indexeeNormTy->shouldSuppressErrors())
        return {ctx->builtins->anyType, Reduction::MaybeOk, {}, {}};

    // if we don't have either just tables or just extern types, we've got nothing to index into
    if (indexeeNormTy->hasTables() == indexeeNormTy->hasExternTypes())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // we're trying to reject any type that has not normalized to a table or extern type or a union of tables or extern types.
    if (indexeeNormTy->hasTops() || indexeeNormTy->hasBooleans() || indexeeNormTy->hasErrors() || indexeeNormTy->hasNils() ||
        indexeeNormTy->hasNumbers() || indexeeNormTy->hasStrings() || indexeeNormTy->hasThreads() || indexeeNormTy->hasBuffers() ||
        indexeeNormTy->hasFunctions() || indexeeNormTy->hasTyvars())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    TypeId indexerTy = follow(typeParams.at(1));

    if (isPending(indexerTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {indexerTy}, {}};

    std::shared_ptr<const NormalizedType> indexerNormTy = ctx->normalizer->normalize(indexerTy);

    // if the indexer failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!indexerNormTy)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // we're trying to reject any type that is not a string singleton or primitive (string, number, boolean, thread, nil, function, table, or buffer)
    if (indexerNormTy->hasTops() || indexerNormTy->hasErrors())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // indexer can be a union —> break them down into a vector
    const std::vector<TypeId>* typesToFind = nullptr;
    const std::vector<TypeId> singleType{indexerTy};
    if (auto unionTy = get<UnionType>(indexerTy))
        typesToFind = &unionTy->options;
    else
        typesToFind = &singleType;

    DenseHashSet<TypeId> properties{{}}; // vector of types that will be returned

    if (indexeeNormTy->hasExternTypes())
    {
        LUAU_ASSERT(!indexeeNormTy->hasTables());

        if (isRaw) // rawget should never reduce for extern types (to match the behavior of the rawget global function)
            return {std::nullopt, Reduction::Erroneous, {}, {}};

        // at least one class is guaranteed to be in the iterator by .hasExternTypes()
        for (auto externTypeIter = indexeeNormTy->externTypes.ordering.begin(); externTypeIter != indexeeNormTy->externTypes.ordering.end();
             ++externTypeIter)
        {
            auto externTy = get<ExternType>(*externTypeIter);
            if (!externTy)
            {
                LUAU_ASSERT(false); // this should not be possible according to normalization's spec
                return {std::nullopt, Reduction::Erroneous, {}, {}};
            }

            for (TypeId ty : *typesToFind)
            {
                // Search for all instances of indexer in class->props and class->indexer
                if (searchPropsAndIndexer(ty, externTy->props(), externTy->indexer, properties, ctx))
                    continue; // Indexer was found in this class, so we can move on to the next

                auto parent = externTy->parent;
                bool foundInParent = false;
                while (parent && !foundInParent)
                {
                    auto parentExternType = get<ExternType>(follow(*parent));
                    foundInParent = searchPropsAndIndexer(ty, parentExternType->props(), parentExternType->indexer, properties, ctx);
                    parent = parentExternType->parent;
                }

                // we move on to the next type if any of the parents we went through had the property.
                if (foundInParent)
                    continue;

                // If code reaches here,that means the property not found -> check in the metatable's __index

                // findMetatableEntry demands the ability to emit errors, so we must give it
                // the necessary state to do that, even if we intend to just eat the errors.
                ErrorVec dummy;
                std::optional<TypeId> mmType = findMetatableEntry(ctx->builtins, dummy, *externTypeIter, "__index", Location{});
                if (!mmType) // if a metatable does not exist, there is no where else to look
                    return {std::nullopt, Reduction::Erroneous, {}, {}};

                if (!tblIndexInto(ty, *mmType, properties, ctx, isRaw)) // if indexer is not in the metatable, we fail to reduce
                    return {std::nullopt, Reduction::Erroneous, {}, {}};
            }
        }
    }

    if (indexeeNormTy->hasTables())
    {
        LUAU_ASSERT(!indexeeNormTy->hasExternTypes());

        // at least one table is guaranteed to be in the iterator by .hasTables()
        for (auto tablesIter = indexeeNormTy->tables.begin(); tablesIter != indexeeNormTy->tables.end(); ++tablesIter)
        {
            for (TypeId ty : *typesToFind)
                if (!tblIndexInto(ty, *tablesIter, properties, ctx, isRaw))
                {
                    if (isRaw)
                        properties.insert(ctx->builtins->nilType);
                    else
                        return {std::nullopt, Reduction::Erroneous, {}, {}};
                }
        }
    }

    // If the type being reduced to is a single type, no need to union
    if (properties.size() == 1)
        return {*properties.begin(), Reduction::MaybeOk, {}, {}};

    return {ctx->arena->addType(UnionType{std::vector<TypeId>(properties.begin(), properties.end())}), Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> indexTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("index type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return indexFunctionImpl(typeParams, packParams, ctx, /* isRaw */ false);
}

TypeFunctionReductionResult<TypeId> rawgetTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("rawget type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return indexFunctionImpl(typeParams, packParams, ctx, /* isRaw */ true);
}

TypeFunctionReductionResult<TypeId> setmetatableTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 2 || !packParams.empty())
    {
        ctx->ice->ice("setmetatable type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    const Location location = ctx->constraint ? ctx->constraint->location : Location{};

    TypeId targetTy = follow(typeParams.at(0));
    TypeId metatableTy = follow(typeParams.at(1));

    if (FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
    {
        // Having the target type be a pending table does not block dispatch.
        if (isPending(targetTy, ctx->solver) && !is<TableType>(targetTy))
            return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};
    }
    else
    {
        if (isPending(targetTy, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};
    }


    std::shared_ptr<const NormalizedType> targetNorm = ctx->normalizer->normalize(targetTy);

    // if the operand failed to normalize, we can't reduce, but know nothing about inhabitance.
    if (!targetNorm)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    // cannot setmetatable on something without table parts.
    if (!targetNorm->hasTables())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // we're trying to reject any type that has not normalized to a table or a union/intersection of tables.
    if (targetNorm->hasTops() || targetNorm->hasBooleans() || targetNorm->hasErrors() || targetNorm->hasNils() || targetNorm->hasNumbers() ||
        targetNorm->hasStrings() || targetNorm->hasThreads() || targetNorm->hasBuffers() || targetNorm->hasFunctions() || targetNorm->hasTyvars() ||
        targetNorm->hasExternTypes())
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    if (FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
    {
        // Having the metatable type be a pending table does not block dispatch.
        if (isPending(metatableTy, ctx->solver) && !is<TableType>(metatableTy))
            return {std::nullopt, Reduction::MaybeOk, {metatableTy}, {}};
    }
    else
    {
        if (isPending(metatableTy, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {metatableTy}, {}};
    }

    // if the supposed metatable is not a table, we will fail to reduce.
    if (!get<TableType>(metatableTy) && !get<MetatableType>(metatableTy))
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    if (targetNorm->tables.size() == 1)
    {
        TypeId table = *targetNorm->tables.begin();

        // findMetatableEntry demands the ability to emit errors, so we must give it
        // the necessary state to do that, even if we intend to just eat the errors.
        ErrorVec dummy;

        std::optional<TypeId> metatableMetamethod = findMetatableEntry(ctx->builtins, dummy, table, "__metatable", location);

        // if the `__metatable` metamethod is present, then the table is locked and we cannot `setmetatable` on it.
        if (metatableMetamethod)
            return {std::nullopt, Reduction::Erroneous, {}, {}};

        TypeId withMetatable = ctx->arena->addType(MetatableType{table, metatableTy});

        return {withMetatable, Reduction::MaybeOk, {}, {}};
    }

    TypeId result = ctx->builtins->neverType;

    for (auto componentTy : targetNorm->tables)
    {
        // findMetatableEntry demands the ability to emit errors, so we must give it
        // the necessary state to do that, even if we intend to just eat the errors.
        ErrorVec dummy;

        std::optional<TypeId> metatableMetamethod = findMetatableEntry(ctx->builtins, dummy, componentTy, "__metatable", location);

        // if the `__metatable` metamethod is present, then the table is locked and we cannot `setmetatable` on it.
        if (metatableMetamethod)
            return {std::nullopt, Reduction::Erroneous, {}, {}};

        TypeId withMetatable = ctx->arena->addType(MetatableType{componentTy, metatableTy});
        SimplifyResult simplified = simplifyUnion(ctx->builtins, ctx->arena, result, withMetatable);

        if (!simplified.blockedTypes.empty())
        {
            std::vector<TypeId> blockedTypes{};
            blockedTypes.reserve(simplified.blockedTypes.size());
            for (auto ty : simplified.blockedTypes)
                blockedTypes.push_back(ty);
            return {std::nullopt, Reduction::MaybeOk, std::move(blockedTypes), {}};
        }

        result = simplified.result;
    }

    return {result, Reduction::MaybeOk, {}, {}};
}

static TypeFunctionReductionResult<TypeId> getmetatableHelper(TypeId targetTy, const Location& location, NotNull<TypeFunctionContext> ctx)
{
    targetTy = follow(targetTy);

    std::optional<TypeId> result = std::nullopt;
    bool erroneous = true;

    if (get<TableType>(targetTy))
        erroneous = false;

    if (auto mt = get<MetatableType>(targetTy))
    {
        result = mt->metatable;
        erroneous = false;
    }

    if (auto clazz = get<ExternType>(targetTy))
    {
        // Luwu Classes (rfcs/classes): an object's, tag's, class's or trait's metatable is internal. `getmetatable`
        // returns nil for all of them at runtime without looking at `__metatable`, so the type their `metatable` field
        // records is not what the call gives.
        std::optional<LuwuNominalKind> kind = luwuNominalKindOf(targetTy);
        if (kind && kind != LuwuNominalKind::Vector)
            return {ctx->builtins->nilType, Reduction::MaybeOk, {}, {}};

        result = clazz->metatable;
        erroneous = false;
    }

    if (auto primitive = get<PrimitiveType>(targetTy))
    {
        if (primitive->type == PrimitiveType::Table)
        {
            // If we have `table` then we could have something with a
            // metatable, so claim the result is `table?`.
            result = ctx->arena->addType(UnionType{{ctx->builtins->tableType, ctx->builtins->nilType}});
        }
        else
        {
            result = primitive->metatable;
        }
        erroneous = false;
    }

    if (auto singleton = get<SingletonType>(targetTy))
    {
        if (get<StringSingleton>(singleton))
        {
            auto primitiveString = get<PrimitiveType>(ctx->builtins->stringType);
            result = primitiveString->metatable;
        }
        erroneous = false;
    }

    if (get<AnyType>(targetTy))
    {
        // getmetatable<any> ~ any
        result = targetTy;
        erroneous = false;
    }

    if (get<ErrorType>(targetTy))
    {
        // getmetatable<error> ~ error
        result = targetTy;
        erroneous = false;
    }

    if (erroneous)
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    // findMetatableEntry demands the ability to emit errors, so we must give it
    // the necessary state to do that, even if we intend to just eat the errors.
    ErrorVec dummy;

    std::optional<TypeId> metatableMetamethod = findMetatableEntry(ctx->builtins, dummy, targetTy, "__metatable", location);

    if (metatableMetamethod)
        return {metatableMetamethod, Reduction::MaybeOk, {}, {}};

    if (result)
        return {result, Reduction::MaybeOk, {}, {}};

    return {ctx->builtins->nilType, Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> getmetatableTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("getmetatable type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    const Location location = ctx->constraint ? ctx->constraint->location : Location{};

    TypeId targetTy = follow(typeParams.at(0));

    if (isPending(targetTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};

    if (auto ut = get<UnionType>(targetTy))
    {
        std::vector<TypeId> options{};
        options.reserve(ut->options.size());

        for (auto option : ut->options)
        {
            TypeFunctionReductionResult<TypeId> result = getmetatableHelper(option, location, ctx);

            if (!result.result)
                return result;

            options.push_back(*result.result);
        }

        return {ctx->arena->addType(UnionType{std::move(options)}), Reduction::MaybeOk, {}, {}};
    }

    if (auto it = get<IntersectionType>(targetTy))
    {
        std::vector<TypeId> parts{};
        parts.reserve(it->parts.size());

        bool erroredWithUnknown = false;

        for (auto part : it->parts)
        {
            TypeFunctionReductionResult<TypeId> result = getmetatableHelper(part, location, ctx);

            if (!result.result)
            {
                // Don't immediately error if part is unknown
                if (get<UnknownType>(follow(part)))
                {
                    erroredWithUnknown = true;
                    continue;
                }
                else
                    return result;
            }

            parts.push_back(*result.result);
        }

        // If all parts are unknown, return erroneous reduction
        if (erroredWithUnknown && parts.empty())
            return {std::nullopt, Reduction::Erroneous, {}, {}};

        if (parts.size() == 1)
            return {parts.front(), Reduction::MaybeOk, {}, {}};

        return {ctx->arena->addType(IntersectionType{std::move(parts)}), Reduction::MaybeOk, {}, {}};
    }

    return getmetatableHelper(targetTy, location, ctx);
}

// Luwu Classes (rfcs/classes): `object<C>`, the type of a class or trait value's objects. The inverse of `class<T>`:
// an object type is its own `object<...>`, so `object<class<object<Dog>>>` is `Dog`. Distributes over unions.
static TypeFunctionReductionResult<TypeId> objectTypeHelper(TypeId targetTy, NotNull<TypeFunctionContext> ctx)
{
    targetTy = follow(targetTy);

    if (isPending(targetTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};

    // A value of no class has no objects either
    if (is<NeverType>(targetTy))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // `class` and `trait`, the tops of the value lattices, make values of any class: `object`, or a tag
    if (targetTy == ctx->builtins->classType || targetTy == ctx->builtins->traitType)
        return {anyMadeByClassType(ctx->builtins, ctx->arena), Reduction::MaybeOk, {}, {}};
    if (targetTy == ctx->builtins->objectType || targetTy == ctx->builtins->tagType)
        return {targetTy, Reduction::MaybeOk, {}, {}};

    if (std::optional<TypeId> objectType = objectTypeOfClassValue(ctx->builtins, targetTy))
        return {*objectType, Reduction::MaybeOk, {}, {}};

    // An object type (linked back to its class or trait with `Klass`) is already what `object<...>` gives
    if (declaringValueOf(targetTy))
        return {targetTy, Reduction::MaybeOk, {}, {}};

    if (auto ut = get<UnionType>(targetTy))
    {
        std::vector<TypeId> options{};
        options.reserve(ut->options.size());

        // UnionTypeIterator flattens nested unions, so the recursion below never reaches this branch again
        for (TypeId option : ut)
        {
            TypeFunctionReductionResult<TypeId> result = objectTypeHelper(option, ctx);

            // Propagates a blocked argument as well as a bad one
            if (!result.result)
                return result;

            if (!is<NeverType>(follow(*result.result)))
                options.push_back(*result.result);
        }

        if (options.empty())
            return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

        if (options.size() == 1)
            return {options.front(), Reduction::MaybeOk, {}, {}};

        return {ctx->arena->addType(UnionType{std::move(options)}), Reduction::MaybeOk, {}, {}};
    }

    // `object<T>` is written by hand, so anything else is a user error rather than a silently uninhabited type
    return {std::nullopt, Reduction::Erroneous, {}, {}};
}

// Luwu Integers (rfcs/integers.md): `integer<T>` for a mode that wasn't known when the annotation was read, like
// `integer<integer.Mode<"u8">>`
static TypeFunctionReductionResult<TypeId> integerTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("integer type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId modeTy = follow(typeParams[0]);
    if (isPending(modeTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {modeTy}, {}};

    if (std::optional<TypeId> integerTy = integerTypeWithMode(ctx->builtins, *ctx->arena, modeTy))
        return {*integerTy, Reduction::MaybeOk, {}, {}};

    return {std::nullopt, Reduction::Erroneous, {}, {}};
}

TypeFunctionReductionResult<TypeId> objectTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("object type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return objectTypeHelper(typeParams.at(0), ctx);
}

std::optional<TypeId> objectTypeOfClassValue(NotNull<BuiltinTypes> builtinTypes, TypeId classValue)
{
    // only a class value (rooted at `class`), a trait (rooted at `trait`, refined by `class.implements`), and the
    // constructor of a tag (rooted at `tag`) have an object type. `relation` carries the link to it.
    const ExternType* klass = get<ExternType>(follow(classValue));
    if (!klass || !nominalValueKind(*klass))
        return std::nullopt;

    if (const Obj* obj = klass->relation->get_if<Obj>())
        return obj->ty;

    return std::nullopt;
}

std::optional<TypeId> selfClassOfReceiver(NotNull<BuiltinTypes> builtinTypes, TypeId receiver)
{
    std::optional<TypeId> object = objectTypeOfClassValue(builtinTypes, receiver);
    if (!object && declaringValueOf(receiver))
        object = receiver;

    const ExternType* objectType = object ? get<ExternType>(follow(*object)) : nullptr;
    if (!objectType || objectType->traitInfo)
        return std::nullopt;

    return object;
}

// The mirror of `object<C>`: maps an object type to the class value it was declared by. Only an object
// type (a type rooted at `object`) has one; `relation` carries the link back.
//
// Distributes over unions. Intersections are deliberately left to error for now: with no inheritance
// an `A & B` of two classes is uninhabited, but pinning that down properly is normalization work
// that belongs with traits.
static TypeFunctionReductionResult<TypeId> classValueHelper(TypeId targetTy, NotNull<TypeFunctionContext> ctx)
{
    targetTy = follow(targetTy);

    if (isPending(targetTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};

    if (std::optional<TypeId> classValue = classValueOfObjectType(ctx->builtins, targetTy))
        return {*classValue, Reduction::MaybeOk, {}, {}};

    if (auto ut = get<UnionType>(targetTy))
    {
        std::vector<TypeId> options{};
        options.reserve(ut->options.size());

        // UnionTypeIterator flattens nested unions (and stops on one that contains itself), so the
        // recursion below never reaches this branch again.
        for (TypeId option : ut)
        {
            TypeFunctionReductionResult<TypeId> result = classValueHelper(option, ctx);

            // Propagates a blocked argument as well as a bad one.
            if (!result.result)
                return result;

            // An uninhabited option contributes nothing to the union.
            if (!is<NeverType>(follow(*result.result)))
                options.push_back(*result.result);
        }

        if (options.empty())
            return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

        if (options.size() == 1)
            return {options.front(), Reduction::MaybeOk, {}, {}};

        return {ctx->arena->addType(UnionType{std::move(options)}), Reduction::MaybeOk, {}, {}};
    }

    // `class<T>` is written by hand, so a bad argument is a user error rather than a silently uninhabited type.
    return {std::nullopt, Reduction::Erroneous, {}, {}};
}

TypeFunctionReductionResult<TypeId> classTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("class type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return classValueHelper(typeParams.at(0), ctx);
}

// Luwu Tags (rfcs/tags.md): the type of `types.<name>`, or `tag` when the `types` library isn't declared
static TypeId typesLibraryMember(NotNull<TypeFunctionContext> ctx, const char* name)
{
    std::optional<Binding> types = ctx->scope->linearSearchForBinding("types");
    const TableType* library = types ? get<TableType>(follow(types->typeId)) : nullptr;
    auto member = library ? library->props.find(name) : TableType::Props::const_iterator{};
    if (!library || member == library->props.end() || !member->second.readTy)
        return ctx->builtins->tagType;

    return *member->second.readTy;
}

// The name of `types.<name>` that describes the primitive `ty` at runtime, or nullptr when `ty` isn't one
static const char* primitiveTypeValueName(NotNull<BuiltinTypes> builtinTypes, TypeId ty)
{
    if (ty == builtinTypes->vectorType)
        return "vector";

    const PrimitiveType* primitive = get<PrimitiveType>(ty);
    if (!primitive)
        return nullptr;

    switch (primitive->type)
    {
    case PrimitiveType::Number:
        return "number";
    case PrimitiveType::Integer:
        return "integer";
    case PrimitiveType::String:
        return "string";
    case PrimitiveType::Boolean:
        return "boolean";
    case PrimitiveType::Buffer:
        return "buffer";
    case PrimitiveType::Thread:
        return "thread";
    case PrimitiveType::Function:
        return "function";
    case PrimitiveType::NoneType:
        return "none";
    default:
        return nullptr;
    }
}

// Luwu try expressions: the type of the global enum `Option` or `Result` when `ty` is that enum or one of its variants. A
// container of either variant holds the enum as its type.
static std::optional<TypeId> builtinEnumValue(NotNull<TypeFunctionContext> ctx, TypeId ty)
{
    const char* enumName = nullptr;
    if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
    {
        if (primitive->type == PrimitiveType::NoneType)
            enumName = "Option";
    }
    else if (const ExternType* etv = get<ExternType>(ty); etv && etv->definitionModuleName == "@luau")
    {
        const bool isEnum = etv->traitInfo && etv->traitInfo->isEnum;
        if (isEnum || isMadeByClass(ty))
        {
            if (etv->name == "Option" || etv->name == "Some")
                enumName = "Option";
            else if (etv->name == "Result" || etv->name == "Ok" || etv->name == "Err")
                enumName = "Result";
        }
    }

    std::optional<Binding> enumValue = enumName ? ctx->scope->linearSearchForBinding(enumName) : std::nullopt;
    if (!enumValue)
        return std::nullopt;
    return enumValue->typeId;
}

// One option of `typevalue<T>`'s argument, or nullopt when it says nothing about the container
static std::optional<TypeId> typeValueOf(NotNull<TypeFunctionContext> ctx, TypeId ty)
{
    if (std::optional<TypeId> enumValue = builtinEnumValue(ctx, ty))
        return enumValue;
    if (const char* name = primitiveTypeValueName(ctx->builtins, ty))
        return typesLibraryMember(ctx, name);

    // Luwu Traits (rfcs/classes/traits.md): a container given a trait as its type holds the trait, and one typed by the
    // trait without it holds the class of its first value
    const ExternType* etv = get<ExternType>(ty);
    if (etv && etv->traitInfo)
    {
        std::optional<TypeId> trait = declaringValueOf(ty);
        std::optional<TypeId> implementor = classValueOfObjectType(ctx->builtins, ty);
        if (trait && implementor)
            return ctx->arena->addType(UnionType{{*trait, *implementor}});
        return trait ? trait : implementor;
    }

    if (isMadeByClass(ty))
        return classValueOfObjectType(ctx->builtins, ty);

    return std::nullopt;
}

// `class | trait | tag`: any value a container can hold in `v.type`
static TypeId anyTypeValue(NotNull<TypeFunctionContext> ctx)
{
    std::vector<TypeId> options{ctx->builtins->classType};
    if (FFlag::LuwuTraits)
        options.push_back(ctx->builtins->traitType);
    options.push_back(ctx->builtins->tagType);
    return ctx->arena->addType(UnionType{std::move(options)});
}

TypeFunctionReductionResult<TypeId> typevalueTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("typevalue type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId targetTy = follow(typeParams.at(0));
    if (isPending(targetTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};

    if (is<NeverType>(targetTy))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    // A container holds one kind of value, or options or results of either variant: every option has to agree
    std::vector<TypeId> elements;
    if (const UnionType* union_ = get<UnionType>(targetTy))
        elements.assign(begin(union_), end(union_));
    else
        elements.push_back(targetTy);

    std::optional<TypeId> agreed;
    for (TypeId element : elements)
    {
        std::optional<TypeId> value = typeValueOf(ctx, follow(element));
        if (!value || (agreed && follow(*agreed) != follow(*value)))
            return {anyTypeValue(ctx), Reduction::MaybeOk, {}, {}};
        agreed = value;
    }

    return {agreed ? *agreed : anyTypeValue(ctx), Reduction::MaybeOk, {}, {}};
}

// Luwu: `oneof<Ok, Err>` is `Ok | Err` with every field of one member that another lacks added to it as `nil`:
// `{ message: string, err: nil } | { err: string, message: nil }`. A table type is a shape that a vector, an extern
// type's value or a class object can fit, so reading a field a member doesn't declare is an error; declared as `nil`,
// testing the field (`if result.message then`) tells the members apart. Its arguments are flattened, unions included:
// `oneof<Result, Timeout>` works on an existing union. Members that aren't table types are kept as they are.
TypeFunctionReductionResult<TypeId> oneofTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (!typeParams.empty() || packParams.size() != 1)
    {
        ctx->ice->ice("oneof type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    // A tail (`oneof<T...>`) has members that aren't known yet
    auto [arguments, tail] = flatten(packParams[0]);
    if (tail)
    {
        TypePackId rest = follow(*tail);
        bool pending = get<BlockedTypePack>(rest) || get<FreeTypePack>(rest) || get<TypeFunctionInstanceTypePack>(rest);
        if (pending)
            return {std::nullopt, Reduction::MaybeOk, {}, {rest}};
        return {std::nullopt, Reduction::MaybeOk, {}, {}};
    }

    std::vector<TypeId> members;
    DenseHashSet<TypeId> seen{nullptr};
    std::vector<TypeId> pending;
    std::vector<TypeId> queue{arguments.rbegin(), arguments.rend()};
    while (!queue.empty())
    {
        TypeId ty = follow(queue.back());
        queue.pop_back();
        if (seen.contains(ty))
            continue;
        seen.insert(ty);

        if (isPending(ty, ctx->solver))
            pending.push_back(ty);
        else if (const UnionType* ut = get<UnionType>(ty))
            queue.insert(queue.end(), ut->options.rbegin(), ut->options.rend());
        else
            members.push_back(ty);
    }
    if (!pending.empty())
        return {std::nullopt, Reduction::MaybeOk, std::move(pending), {}};

    // Every field of a table member: the members in order, each one's fields by name
    std::vector<Name> fields;
    for (TypeId member : members)
    {
        if (const TableType* table = get<TableType>(member))
        {
            for (const auto& [name, _] : table->props)
            {
                if (std::find(fields.begin(), fields.end(), name) == fields.end())
                    fields.push_back(name);
            }
        }
    }

    std::vector<TypeId> options;
    options.reserve(members.size());
    for (TypeId member : members)
    {
        const TableType* table = get<TableType>(member);
        if (!table)
        {
            options.push_back(member);
            continue;
        }

        // A copy without the alias's name: it has fields the alias doesn't, and printing it as `Ok` would hide them
        TableType withNils = *table;
        withNils.name.reset();
        withNils.syntheticName.reset();
        for (const Name& field : fields)
        {
            if (!withNils.props.count(field))
                withNils.props[field] = Property::readonly(ctx->builtins->nilType);
        }
        options.push_back(ctx->arena->addType(std::move(withNils)));
    }

    if (options.empty())
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};
    if (options.size() == 1)
        return {options[0], Reduction::MaybeOk, {}, {}};
    return {ctx->arena->addType(UnionType{std::move(options)}), Reduction::MaybeOk, {}, {}};
}

TypeFunctionReductionResult<TypeId> weakoptionalTypeFunc(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("weakoptional type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId targetTy = follow(typeParams.at(0));

    if (isPending(targetTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {targetTy}, {}};

    if (is<NeverType>(instance))
        return {ctx->builtins->nilType, Reduction::MaybeOk, {}, {}};

    std::shared_ptr<const NormalizedType> targetNorm = ctx->normalizer->normalize(targetTy);

    if (!targetNorm)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};

    auto result = ctx->normalizer->isInhabited(targetNorm.get());
    if (result == NormalizationResult::False)
        return {ctx->builtins->nilType, Reduction::MaybeOk, {}, {}};

    return {targetTy, Reduction::MaybeOk, {}, {}};
}

// Luwu: whether `ty` has no values; nullopt while that can't be told yet
static std::optional<bool> uninhabited(TypeId ty, NotNull<TypeFunctionContext> ctx)
{
    std::shared_ptr<const NormalizedType> norm = ctx->normalizer->normalize(ty);
    if (!norm)
        return std::nullopt;
    return ctx->normalizer->isInhabited(norm.get()) == NormalizationResult::False;
}

const ExternType* traitOfValue(TypeId traitValue)
{
    const ExternType* value = get<ExternType>(follow(traitValue));
    const Obj* object = value && value->relation ? get_if<Obj>(&*value->relation) : nullptr;
    const ExternType* trait = object ? get<ExternType>(follow(object->ty)) : nullptr;
    return trait && trait->traitInfo ? trait : nullptr;
}

std::optional<TypeId> scopedMemberOf(TypeId traitValue, const std::string& name)
{
    const ExternType* trait = traitOfValue(traitValue);
    if (!trait)
        return std::nullopt;

    const ExternType::Member* scoped = trait->traitInfo->findScoped(name);
    return scoped ? scoped->prop.readTy : std::nullopt;
}

// Luwu Traits (rfcs/classes/traits.md): `qualified<V, "name">`, the trait's scoped member `name`, or `V.name` for one of
// its other members
static TypeFunctionReductionResult<TypeId> qualifiedTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    const SingletonType* nameSingleton = typeParams.size() == 2 ? get<SingletonType>(follow(typeParams[1])) : nullptr;
    const StringSingleton* name = nameSingleton ? get<StringSingleton>(nameSingleton) : nullptr;
    if (!name || !packParams.empty())
    {
        ctx->ice->ice("qualified type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId traitValue = follow(typeParams[0]);
    if (isPending(traitValue, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {traitValue}, {}};

    if (std::optional<TypeId> scoped = scopedMemberOf(traitValue, name->value))
        return {*scoped, Reduction::MaybeOk, {}, {}};

    const ExternType* value = get<ExternType>(traitValue);
    const Property* prop = value && traitOfValue(traitValue) ? lookupExternTypeProp(value, name->value) : nullptr;
    if (prop && prop->readTy)
        return {*prop->readTy, Reduction::MaybeOk, {}, {}};

    return {ctx->builtins->unknownType, Reduction::MaybeOk, {}, {}};
}

// Luwu ok operators: what a value's `__ok` says about it
enum class Okness
{
    // no `__ok`, or `__ok: true`
    Ok,
    // `__ok: false`
    NotOk,
    // a `__ok` that's a function or a `boolean`, which only the value decides
    Either,
};

static Okness oknessOf(const std::optional<TypeId>& okTy)
{
    if (!okTy)
        return Okness::Ok;

    const SingletonType* singleton = get<SingletonType>(follow(*okTy));
    const BooleanSingleton* boolean = singleton ? get<BooleanSingleton>(singleton) : nullptr;
    if (!boolean)
        return Okness::Either;

    return boolean->value ? Okness::Ok : Okness::NotOk;
}

// Luwu ok operators: the `__ok` of an object, a class value or a table's metatable decides whether the value is ok. The
// parts of an intersection are one value, so a part that's never ok makes the whole never ok.
static Okness oknessOf(TypeId ty)
{
    ty = follow(ty);

    if (const ExternType* extern_ = get<ExternType>(ty))
    {
        const Property* ok = lookupExternTypeProp(extern_, "__ok");
        return oknessOf(ok ? ok->readTy : std::nullopt);
    }

    if (const MetatableType* withMetatable = get<MetatableType>(ty))
    {
        const TableType* metatable = get<TableType>(follow(withMetatable->metatable));
        auto ok = metatable ? metatable->props.find("__ok") : TableType::Props::const_iterator{};
        bool found = metatable && ok != metatable->props.end();
        return oknessOf(found ? ok->second.readTy : std::nullopt);
    }

    if (const IntersectionType* intersection = get<IntersectionType>(ty))
    {
        Okness result = Okness::Ok;
        for (TypeId part : intersection->parts)
        {
            Okness partOkness = oknessOf(part);
            if (partOkness == Okness::NotOk)
                return Okness::NotOk;
            if (partOkness == Okness::Either)
                result = Okness::Either;
        }
        return result;
    }

    return Okness::Ok;
}

// Luwu ok operators: the members of `ty` (a union's options, an enum's variants, or `ty` itself) whose okness `keep`
// accepts, or the member to wait on while one is still pending
static TypeFunctionReductionResult<TypeId> filterByOkness(TypeId ty, bool (*keep)(Okness), NotNull<TypeFunctionContext> ctx)
{
    ty = follow(ty);
    if (isPending(ty, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {ty}, {}};

    std::vector<TypeId> options;
    if (const UnionType* unionType = get<UnionType>(ty))
        options = unionType->options;
    else
        options.push_back(ty);

    std::vector<TypeId> members;
    for (TypeId option : options)
    {
        // `Err` is the variant of `Result` that isn't ok
        const std::vector<TypeId> variants = enumVariants(ctx->arena, option);
        if (variants.empty())
            members.push_back(option);
        else
            members.insert(members.end(), variants.begin(), variants.end());
    }

    std::vector<TypeId> kept;
    for (TypeId member : members)
    {
        member = follow(member);
        if (isPending(member, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {member}, {}};

        if (keep(oknessOf(member)))
            kept.push_back(member);
    }

    if (kept.size() == members.size())
        return {ty, Reduction::MaybeOk, {}, {}};
    if (kept.empty())
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};
    if (kept.size() == 1)
        return {kept[0], Reduction::MaybeOk, {}, {}};
    return {ctx->arena->addType(UnionType{std::move(kept)}), Reduction::MaybeOk, {}, {}};
}

// Luwu ok operators: `okpart<T>` drops the members of T whose `__ok` is `false`. With `refine` taking out `nil` and
// `none`, it types the value `?` lets through.
static TypeFunctionReductionResult<TypeId> okpartTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("okpart type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return filterByOkness(
        typeParams[0],
        [](Okness okness)
        {
            return okness != Okness::NotOk;
        },
        ctx
    );
}

// Luwu ok operators: `notokpart<T>` is the members of T whose `__ok` can say they aren't ok. With `refine` keeping `nil`
// and `none`, it types the value `?` doesn't let through.
static TypeFunctionReductionResult<TypeId> notokpartTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("notokpart type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    return filterByOkness(
        typeParams[0],
        [](Okness okness)
        {
            return okness != Okness::Ok;
        },
        ctx
    );
}

TypeFunctionReductionResult<TypeId> unlessneverTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() < 3 || !packParams.empty())
    {
        ctx->ice->ice("unlessnever type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId refined = follow(typeParams[0]);
    TypeId fallback = follow(typeParams[1]);
    if (isPending(refined, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {refined}, {}};

    std::optional<bool> refinedIsEmpty = uninhabited(refined, ctx);
    if (!refinedIsEmpty)
        return {std::nullopt, Reduction::MaybeOk, {}, {}};
    if (!*refinedIsEmpty)
        return {refined, Reduction::MaybeOk, {}, {}};

    for (size_t i = 2; i < typeParams.size(); ++i)
    {
        TypeId tests = follow(typeParams[i]);
        if (isPending(tests, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {tests}, {}};
        std::optional<bool> contradicts = uninhabited(tests, ctx);
        if (!contradicts)
            return {std::nullopt, Reduction::MaybeOk, {}, {}};
        if (*contradicts)
        {
            if (isPending(fallback, ctx->solver))
                return {std::nullopt, Reduction::MaybeOk, {fallback}, {}};
            return {fallback, Reduction::MaybeOk, {}, {}};
        }
    }
    return {refined, Reduction::MaybeOk, {}, {}};
}

// Luwu try expressions: the error hints of each function `fnTy` can be (an overload set's, a union's), or nullopt while
// `fnTy` is still pending. `closed` says whether every one of them has a closed hint (FunctionType::errorHintClosed).
static std::optional<std::vector<TypeId>> errorHintsOf(TypeId fnTy, NotNull<TypeFunctionContext> ctx, bool& closed)
{
    closed = true;
    std::vector<TypeId> parts;
    if (const IntersectionType* overloads = get<IntersectionType>(fnTy))
        parts.assign(overloads->parts.begin(), overloads->parts.end());
    else if (const UnionType* options = get<UnionType>(fnTy))
        parts.assign(options->options.begin(), options->options.end());
    else
        parts.push_back(fnTy);

    std::vector<TypeId> hints;
    for (TypeId part : parts)
    {
        part = follow(part);
        if (isPending(part, ctx->solver))
            return std::nullopt;

        // a callable object raises what its `__call` does
        if (!get<FunctionType>(part))
        {
            ErrorVec ignored;
            if (std::optional<TypeId> call = findMetatableEntry(ctx->builtins, ignored, part, "__call", Location{}))
                part = follow(*call);
        }

        const FunctionType* function = get<FunctionType>(part);
        bool partClosed = function && function->errorHint && function->errorHintClosed;
        closed = closed && partClosed;
        if (!function || !function->errorHint)
            continue;

        // the `never` that closes a hint isn't an error it raises
        TypeId hint = follow(*function->errorHint);
        const UnionType* members = get<UnionType>(hint);
        if (partClosed && members)
        {
            for (TypeId member : members->options)
            {
                if (!get<NeverType>(follow(member)))
                    hints.push_back(member);
            }
        }
        else if (!partClosed || !get<NeverType>(hint))
        {
            hints.push_back(hint);
        }
    }
    return hints;
}

TypeFunctionReductionResult<TypeId> raisesTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("raises type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId fnTy = follow(typeParams[0]);
    if (isPending(fnTy, ctx->solver))
        return {std::nullopt, Reduction::MaybeOk, {fnTy}, {}};

    bool closed = false;
    std::optional<std::vector<TypeId>> hints = errorHintsOf(fnTy, ctx, closed);
    if (!hints)
        return {std::nullopt, Reduction::MaybeOk, {fnTy}, {}};

    // A union built directly: simplifying it would let an `unknown` in a hint absorb the other members. A closed hint
    // raises nothing it doesn't name, so it gets no weakunknown.
    std::vector<TypeId> options = std::move(*hints);
    if (!closed)
        options.push_back(ctx->builtins->weakUnknownType);
    if (options.empty())
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};
    if (options.size() == 1)
        return {options[0], Reduction::MaybeOk, {}, {}};
    return {ctx->arena->addType(UnionType{std::move(options)}), Reduction::MaybeOk, {}, {}};
}

// The types that make up `ty` through unions, intersections, and negations, `ty` included.
static std::vector<TypeId> collectNegatedParts(TypeId ty)
{
    // This walk doesn't recurse because a script can nest unions as deep as it likes
    std::vector<TypeId> parts;
    std::vector<TypeId> queue{ty};
    DenseHashSet<TypeId> seen{nullptr};

    while (!queue.empty())
    {
        TypeId current = follow(queue.back());
        queue.pop_back();

        if (seen.contains(current))
            continue;
        seen.insert(current);
        parts.push_back(current);

        if (auto u = get<UnionType>(current))
            queue.insert(queue.end(), begin(u), end(u));
        else if (auto i = get<IntersectionType>(current))
            queue.insert(queue.end(), begin(i), end(i));
        else if (auto n = get<NegationType>(current))
            queue.push_back(n->ty);
    }

    return parts;
}

static bool isNonNegatable(TypeId ty)
{
    return is<TableType, MetatableType, FunctionType>(ty);
}

std::optional<TypeId> findNonNegatableType(TypeId ty)
{
    for (TypeId part : collectNegatedParts(ty))
    {
        if (isNonNegatable(part))
            return part;
    }

    return std::nullopt;
}

// The `T` of an unreduced `~T`
static std::optional<TypeId> getNegatedType(TypeId ty)
{
    const TypeFunctionInstanceType* instance = get<TypeFunctionInstanceType>(follow(ty));
    if (instance && instance->function->name == "negate" && instance->typeArguments.size() == 1)
        return follow(instance->typeArguments[0]);
    return std::nullopt;
}

bool isInvalidNegation(TypeId ty)
{
    std::optional<TypeId> negated = getNegatedType(ty);
    return negated && (findNonNegatableType(*negated) || negatesItself(ty));
}

bool negatesItself(TypeId ty)
{
    ty = follow(ty);
    std::optional<TypeId> negated = getNegatedType(ty);
    if (!negated)
        return false;

    std::vector<TypeId> queue{*negated};
    DenseHashSet<TypeId> seen{nullptr};

    while (!queue.empty())
    {
        TypeId current = queue.back();
        queue.pop_back();

        for (TypeId part : collectNegatedParts(current))
        {
            if (part == ty)
                return true;
            if (seen.contains(part))
                continue;
            seen.insert(part);

            if (std::optional<TypeId> inner = getNegatedType(part))
                queue.push_back(*inner);
        }
    }

    return false;
}

std::optional<TypeId> findNegatedGeneric(TypeId ty, const std::vector<GenericTypeDefinition>& allowed)
{
    for (TypeId part : collectNegatedParts(ty))
    {
        auto isPart = [part](const GenericTypeDefinition& parameter)
        {
            return follow(parameter.ty) == part;
        };

        if (is<GenericType>(part) && std::none_of(allowed.begin(), allowed.end(), isPart))
            return part;
    }

    return std::nullopt;
}

static TypeFunctionReductionResult<TypeId> negateTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    if (typeParams.size() != 1 || !packParams.empty())
    {
        ctx->ice->ice("negate type function: encountered a type function instance without the required argument structure");
        LUAU_ASSERT(false);
    }

    TypeId ty = follow(typeParams.at(0));

    // `type T = ~T` has no answer
    if (negatesItself(instance))
        return {std::nullopt, Reduction::Erroneous, {}, {}};

    for (TypeId part : collectNegatedParts(ty))
    {
        if (isNonNegatable(part))
            return {std::nullopt, Reduction::Erroneous, {}, {}};

        if (isPending(part, ctx->solver))
            return {std::nullopt, Reduction::MaybeOk, {part}, {}};
    }

    if (is<AnyType, ErrorType>(ty))
        return {ty, Reduction::MaybeOk, {}, {}};

    if (is<UnknownType>(ty))
        return {ctx->builtins->neverType, Reduction::MaybeOk, {}, {}};

    if (is<NeverType>(ty))
        return {ctx->builtins->unknownType, Reduction::MaybeOk, {}, {}};

    if (auto negation = get<NegationType>(ty))
        return {negation->ty, Reduction::MaybeOk, {}, {}};

    return {ctx->arena->addType(NegationType{ty}), Reduction::MaybeOk, {}, {}};
}

BuiltinTypeFunctions::BuiltinTypeFunctions()
    : userFunc{"user", userDefinedTypeFunction}
    , notFunc{"not", notTypeFunction}
    , lenFunc{"len", lenTypeFunction}
    , unmFunc{"unm", unmTypeFunction}
    , popFunc{"pop", popTypeFunction}
    , addFunc{"add", addTypeFunction}
    , subFunc{"sub", subTypeFunction}
    , mulFunc{"mul", mulTypeFunction}
    , divFunc{"div", divTypeFunction}
    , idivFunc{"idiv", idivTypeFunction}
    , powFunc{"pow", powTypeFunction}
    , modFunc{"mod", modTypeFunction}
    , concatFunc{"concat", concatTypeFunction}
    , andFunc{"and", andTypeFunction, /*canReduceGenerics*/ true}
    , orFunc{"or", orTypeFunction, /*canReduceGenerics*/ true}
    , ltFunc{"lt", ltTypeFunction}
    , leFunc{"le", leTypeFunction}
    , negateFunc{"negate", negateTypeFunction}
    , refineFunc{"refine", refineTypeFunction, /*canReduceGenerics*/ true}
    , singletonFunc{"singleton", singletonTypeFunction}
    , unionFunc{"union", unionTypeFunction}
    , intersectFunc{"intersect", intersectTypeFunction}
    , keyofFunc{"keyof", keyofTypeFunction}
    , rawkeyofFunc{"rawkeyof", rawkeyofTypeFunction}
    , indexFunc{"index", indexTypeFunction}
    , rawgetFunc{"rawget", rawgetTypeFunction}
    , setmetatableFunc{"setmetatable", setmetatableTypeFunction}
    , getmetatableFunc{"getmetatable", getmetatableTypeFunction}
    , objectFunc{"object", objectTypeFunction}
    , integerFunc{"integer", integerTypeFunction}
    , classFunc{"class", classTypeFunction}
    , typevalueFunc{"typevalue", typevalueTypeFunction}
    , weakoptionalFunc{"weakoptional", weakoptionalTypeFunc}
    , unlessneverFunc{"unlessnever", unlessneverTypeFunction}
    , raisesFunc{"raises", raisesTypeFunction}
    , qualifiedFunc{"qualified", qualifiedTypeFunction}
    , okpartFunc{"okpart", okpartTypeFunction}
    , notokpartFunc{"notokpart", notokpartTypeFunction}
    , oneofFunc{"oneof", oneofTypeFunction}
{
}

void BuiltinTypeFunctions::addToScope(NotNull<TypeArena> arena, NotNull<Scope> scope) const
{
    // make a type function for a one-argument type function
    auto mkUnaryTypeFunction = [&](const TypeFunction* tf)
    {
        TypeId t = arena->addType(GenericType{"T", Polarity::Negative});
        GenericTypeDefinition genericT{t};

        return TypeFun{{genericT}, arena->addType(TypeFunctionInstanceType{NotNull{tf}, {t}, {}})};
    };

    // make a type function for a two-argument type function with a default argument for the second type being the first
    auto mkBinaryTypeFunctionWithDefault = [&](const TypeFunction* tf)
    {
        TypeId t = arena->addType(GenericType{"T", Polarity::Negative});
        TypeId u = arena->addType(GenericType{"U", Polarity::Negative});
        GenericTypeDefinition genericT{t};
        GenericTypeDefinition genericU{u, {t}};

        return TypeFun{{genericT, genericU}, arena->addType(TypeFunctionInstanceType{NotNull{tf}, {t, u}, {}})};
    };

    // make a two-argument type function without the default arguments
    auto mkBinaryTypeFunction = [&](const TypeFunction* tf)
    {
        TypeId t = arena->addType(GenericType{"T", Polarity::Negative});
        TypeId u = arena->addType(GenericType{"U", Polarity::Negative});
        GenericTypeDefinition genericT{t};
        GenericTypeDefinition genericU{u};

        return TypeFun{{genericT, genericU}, arena->addType(TypeFunctionInstanceType{NotNull{tf}, {t, u}, {}})};
    };

    scope->exportedTypeBindings[lenFunc.name] = mkUnaryTypeFunction(&lenFunc);
    scope->exportedTypeBindings[unmFunc.name] = mkUnaryTypeFunction(&unmFunc);

    scope->exportedTypeBindings[addFunc.name] = mkBinaryTypeFunctionWithDefault(&addFunc);
    scope->exportedTypeBindings[subFunc.name] = mkBinaryTypeFunctionWithDefault(&subFunc);
    scope->exportedTypeBindings[mulFunc.name] = mkBinaryTypeFunctionWithDefault(&mulFunc);
    scope->exportedTypeBindings[divFunc.name] = mkBinaryTypeFunctionWithDefault(&divFunc);
    scope->exportedTypeBindings[idivFunc.name] = mkBinaryTypeFunctionWithDefault(&idivFunc);
    scope->exportedTypeBindings[powFunc.name] = mkBinaryTypeFunctionWithDefault(&powFunc);
    scope->exportedTypeBindings[modFunc.name] = mkBinaryTypeFunctionWithDefault(&modFunc);
    scope->exportedTypeBindings[concatFunc.name] = mkBinaryTypeFunctionWithDefault(&concatFunc);

    scope->exportedTypeBindings[ltFunc.name] = mkBinaryTypeFunctionWithDefault(&ltFunc);
    scope->exportedTypeBindings[leFunc.name] = mkBinaryTypeFunctionWithDefault(&leFunc);
    scope->exportedTypeBindings[keyofFunc.name] = mkUnaryTypeFunction(&keyofFunc);
    scope->exportedTypeBindings[rawkeyofFunc.name] = mkUnaryTypeFunction(&rawkeyofFunc);

    scope->exportedTypeBindings[indexFunc.name] = mkBinaryTypeFunction(&indexFunc);
    scope->exportedTypeBindings[rawgetFunc.name] = mkBinaryTypeFunction(&rawgetFunc);

    scope->exportedTypeBindings[setmetatableFunc.name] = mkBinaryTypeFunction(&setmetatableFunc);
    scope->exportedTypeBindings[getmetatableFunc.name] = mkUnaryTypeFunction(&getmetatableFunc);

    if (FFlag::DebugLuwuTryExpressions)
        scope->exportedTypeBindings[raisesFunc.name] = mkUnaryTypeFunction(&raisesFunc);
    if (FFlag::LuwuClasses && FFlag::DebugLuwuTags)
        scope->exportedTypeBindings[typevalueFunc.name] = mkUnaryTypeFunction(&typevalueFunc);

    // Luwu: `oneof<A, B, ...>` takes any number of types, so its one generic is a pack
    TypePackId members = arena->addTypePack(GenericTypePack{"T"});
    scope->exportedTypeBindings[oneofFunc.name] =
        TypeFun{{}, {GenericTypePackDefinition{members}}, arena->addType(TypeFunctionInstanceType{NotNull{&oneofFunc}, {}, {members}})};
}

} // namespace Luau
