// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/TypeUtils.h"
#include "Luau/ApplyTypeFunction.h"

#include "Luau/ClassMemberNames.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/Common.h"
#include "Luau/IterativeTypeVisitor.h"
#include "Luau/Normalize.h"
#include "Luau/Scope.h"
#include "Luau/Simplify.h"
#include "Luau/ToString.h"
#include "Luau/Type.h"
#include "Luau/TypeInfer.h"
#include "Luau/TypePack.h"
#include "Luau/VisitType.h"

#include <algorithm>

LUAU_FASTFLAG(DebugLuwuLiteralTypes)

LUAU_FASTFLAG(DebugLuwuTags)

namespace Luau
{

bool inConditional(const TypeContext& context)
{
    return context == TypeContext::Condition;
}

bool occursCheck(TypeId needle, TypeId haystack)
{
    LUAU_ASSERT(get<BlockedType>(needle) || get<PendingExpansionType>(needle));
    haystack = follow(haystack);

    if (needle == haystack)
        return true;
    else if (auto ut = get<UnionType>(haystack))
    {
        for (TypeId option : ut)
        {
            if (occursCheck(needle, option))
                return true;
        }
    }
    else if (auto it = get<IntersectionType>(haystack))
    {
        for (TypeId part : it)
        {
            if (occursCheck(needle, part))
                return true;
        }
    }

    return false;
}

std::optional<TypeId> findMetatableEntry(
    NotNull<BuiltinTypes> builtinTypes,
    ErrorVec& errors,
    TypeId type,
    const std::string& entry,
    Location location
)
{
    type = follow(type);

    std::optional<TypeId> metatable = getMetatable(type, builtinTypes);
    if (!metatable)
        return std::nullopt;

    TypeId unwrapped = follow(*metatable);

    if (get<AnyType>(unwrapped))
        return builtinTypes->anyType;

    const TableType* mtt = getTableType(unwrapped);
    if (!mtt)
    {
        errors.emplace_back(location, GenericError{"Metatable was not a table"});
        return std::nullopt;
    }

    auto it = mtt->props.find(entry);
    if (it != mtt->props.end())
    {
        if (it->second.readTy)
            return it->second.readTy;
        else
            return it->second.writeTy;
    }
    else
        return std::nullopt;
}

bool isObjectType(TypeId ty)
{
    const ExternType* etv = get<ExternType>(follow(ty));
    return etv && etv->relation && etv->relation->get_if<Klass>();
}

std::optional<std::string> reflectedOperatorName(const std::string& metamethod)
{
    // Every metamethod name starts with `__`. The entries in ClassMemberNames.cpp say which operators have a reflected one.
    std::string reflected = "__r" + metamethod.substr(2);
    if (!findClassMemberName(reflected.c_str()))
        return std::nullopt;

    return reflected;
}

std::optional<BinaryOperatorFunction> findBinaryOperatorFunction(
    NotNull<BuiltinTypes> builtinTypes,
    ErrorVec& errors,
    TypeId lhsTy,
    TypeId rhsTy,
    const std::string& metamethod,
    Location lhsLocation,
    Location rhsLocation
)
{
    if (std::optional<TypeId> fn = findMetatableEntry(builtinTypes, errors, lhsTy, metamethod, lhsLocation))
        return BinaryOperatorFunction{*fn, false};

    // Luwu Classes (rfcs/classes): the VM calls `rhs:__rmul(lhs)` for an object on the right. Luwu Traits
    // (rfcs/classes/traits.md): and for a class or trait value with its own reflected operator.
    bool rhsIsObject = isObjectType(rhsTy);
    std::optional<std::string> reflected = isLuwuNominalValue(rhsTy) ? reflectedOperatorName(metamethod) : std::nullopt;
    if (reflected)
    {
        if (std::optional<TypeId> fn = findMetatableEntry(builtinTypes, errors, rhsTy, *reflected, rhsLocation))
            return BinaryOperatorFunction{*fn, true};
    }

    // Upstream types the right operand's metamethod as taking `(rhs, lhs)` while the VM passes `(lhs, rhs)`. Luwu keeps
    // upstream's order for tables and userdata. For an object it uses the VM's order: with upstream's, `3 - v` would check
    // against `v`'s `__sub(self, other)` and then raise at runtime with `3` as `self`.
    if (std::optional<TypeId> fn = findMetatableEntry(builtinTypes, errors, rhsTy, metamethod, rhsLocation))
        return BinaryOperatorFunction{*fn, !rhsIsObject};

    return std::nullopt;
}

std::optional<TypeId> findTablePropertyRespectingMeta(
    NotNull<BuiltinTypes> builtinTypes,
    ErrorVec& errors,
    TypeId ty,
    const std::string& name,
    Location location,
    bool useNewSolver
)
{
    return findTablePropertyRespectingMeta(builtinTypes, errors, ty, name, ValueContext::RValue, location, useNewSolver);
}

std::optional<TypeId> findTablePropertyRespectingMeta(
    NotNull<BuiltinTypes> builtinTypes,
    ErrorVec& errors,
    TypeId ty,
    const std::string& name,
    ValueContext context,
    Location location,
    bool useNewSolver
)
{
    if (get<AnyType>(ty))
        return ty;

    if (const TableType* tableType = getTableType(ty))
    {
        const auto& it = tableType->props.find(name);
        if (it != tableType->props.end())
        {
            switch (context)
            {
            case ValueContext::RValue:
                return it->second.readTy;
            case ValueContext::LValue:
                return it->second.writeTy;
            }
        }
    }

    std::optional<TypeId> mtIndex = findMetatableEntry(builtinTypes, errors, ty, "__index", location);
    int count = 0;
    while (mtIndex)
    {
        TypeId index = follow(*mtIndex);

        if (count >= 100)
            return std::nullopt;

        ++count;

        if (const auto& itt = getTableType(index))
        {
            const auto& fit = itt->props.find(name);
            if (fit != itt->props.end())
            {

                if (useNewSolver)
                {
                    switch (context)
                    {
                    case ValueContext::RValue:
                        return fit->second.readTy;
                    case ValueContext::LValue:
                        return fit->second.writeTy;
                    }
                }
                else
                {
                    return fit->second.readTy;
                }
            }
        }
        else if (const auto& itf = get<FunctionType>(index))
        {
            std::optional<TypeId> r = first(follow(itf->retTypes));
            if (!r)
                return builtinTypes->nilType;
            else
                return *r;
        }
        else if (get<AnyType>(index))
            return builtinTypes->anyType;
        else
            errors.emplace_back(location, GenericError{"__index should either be a function or table. Got " + toString(index)});

        mtIndex = findMetatableEntry(builtinTypes, errors, *mtIndex, "__index", location);
    }

    return std::nullopt;
}

std::pair<size_t, std::optional<size_t>> getParameterExtents(const TxnLog* log, TypePackId tp, bool includeHiddenVariadics)
{
    size_t minCount = 0;
    size_t optionalCount = 0;

    auto it = begin(tp, log);
    auto endIter = end(tp);

    while (it != endIter)
    {
        TypeId ty = *it;
        if (isOptional(ty))
            ++optionalCount;
        else
        {
            minCount += optionalCount;
            optionalCount = 0;
            minCount++;
        }

        ++it;
    }

    if (it.tail() && isVariadicTail(*it.tail(), *log, includeHiddenVariadics))
        return {minCount, std::nullopt};
    else
        return {minCount, minCount + optionalCount};
}

TypePack extendTypePack(
    TypeArena& arena,
    NotNull<BuiltinTypes> builtinTypes,
    TypePackId pack,
    size_t length,
    std::vector<std::optional<TypeId>> overrides
)
{
    TypePack result;

    while (true)
    {
        pack = follow(pack);

        if (const TypePack* p = get<TypePack>(pack))
        {
            size_t i = 0;
            while (i < p->head.size() && result.head.size() < length)
            {
                result.head.push_back(p->head[i]);
                ++i;
            }

            if (result.head.size() == length)
            {
                if (i == p->head.size())
                    result.tail = p->tail;
                else
                {
                    TypePackId newTail = arena.addTypePack(TypePack{});
                    TypePack* newTailPack = getMutable<TypePack>(newTail);

                    newTailPack->head.insert(newTailPack->head.begin(), p->head.begin() + i, p->head.end());
                    newTailPack->tail = p->tail;

                    result.tail = newTail;
                }

                return result;
            }
            else if (p->tail)
            {
                pack = *p->tail;
                continue;
            }
            else
            {
                // There just aren't enough types in this pack to satisfy the request.
                return result;
            }
        }
        else if (const VariadicTypePack* vtp = get<VariadicTypePack>(pack))
        {
            while (result.head.size() < length)
                result.head.push_back(vtp->ty);
            result.tail = pack;
            return result;
        }
        else if (FreeTypePack* ftp = getMutable<FreeTypePack>(pack))
        {
            // If we need to get concrete types out of a free pack, we choose to
            // interpret this as proof that the pack must have at least 'length'
            // elements.  We mint fresh types for each element we're extracting
            // and rebind the free pack to be a TypePack containing them. We
            // also have to create a new tail.

            TypePack newPack;
            newPack.tail = arena.freshTypePack(ftp->scope, ftp->polarity);

            trackInteriorFreeTypePack(ftp->scope, *newPack.tail);

            result.tail = newPack.tail;
            size_t overridesIndex = 0;
            while (result.head.size() < length)
            {
                TypeId t;
                if (overridesIndex < overrides.size() && overrides[overridesIndex])
                {
                    t = *overrides[overridesIndex];
                }
                else
                {
                    FreeType ft{ftp->scope, builtinTypes->neverType, builtinTypes->unknownType, ftp->polarity};
                    t = arena.addType(ft);
                    trackInteriorFreeType(ftp->scope, t);
                }

                newPack.head.push_back(t);
                result.head.push_back(newPack.head.back());
                overridesIndex++;
            }

            asMutable(pack)->ty.emplace<TypePack>(std::move(newPack));

            return result;
        }
        else if (getMutable<ErrorTypePack>(pack))
        {
            while (result.head.size() < length)
                result.head.push_back(builtinTypes->errorType);

            result.tail = pack;
            return result;
        }
        else
        {
            // If the pack is blocked or generic, we can't extract.
            // Return whatever we've got with this pack as the tail.
            result.tail = pack;
            return result;
        }
    }
}

std::vector<TypeId> reduceUnion(const std::vector<TypeId>& types)
{
    std::vector<TypeId> result;
    for (TypeId t : types)
    {
        t = follow(t);
        if (get<NeverType>(t))
            continue;

        if (get<ErrorType>(t) || get<AnyType>(t))
            return {t};

        if (const UnionType* utv = get<UnionType>(t))
        {
            for (TypeId ty : utv)
            {
                ty = follow(ty);
                if (get<NeverType>(ty))
                    continue;
                if (get<ErrorType>(ty) || get<AnyType>(ty))
                    return {ty};

                if (result.end() == std::find(result.begin(), result.end(), ty))
                    result.push_back(ty);
            }
        }
        else if (std::find(result.begin(), result.end(), t) == result.end())
            result.push_back(t);
    }

    return result;
}

static std::optional<TypeId> tryStripUnionFromNil(TypeArena& arena, TypeId ty)
{
    if (const UnionType* utv = get<UnionType>(ty))
    {
        if (!std::any_of(begin(utv), end(utv), isNil))
            return ty;

        std::vector<TypeId> result;

        for (TypeId option : utv)
        {
            if (!isNil(option))
                result.push_back(option);
        }

        if (result.empty())
            return std::nullopt;

        return result.size() == 1 ? result[0] : arena.addType(UnionType{std::move(result)});
    }

    return std::nullopt;
}

TypeId stripNil(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId ty)
{
    ty = follow(ty);

    if (get<UnionType>(ty))
    {
        std::optional<TypeId> cleaned = tryStripUnionFromNil(arena, ty);

        // If there is no union option without 'nil'
        if (!cleaned)
            return builtinTypes->nilType;

        return follow(*cleaned);
    }

    return follow(ty);
}

std::optional<TypeId> mergeUnionMethods(NotNull<BuiltinTypes> builtinTypes, NotNull<TypeArena> arena, TypeId fn)
{
    const UnionType* methods = get<UnionType>(follow(fn));
    if (!methods || methods->options.size() < 2)
        return std::nullopt;

    // Each member declares its own copy of a shared method's signature, so the same type comes once per member (twelve
    // copies of `Metadata` for `type:metadata()`); keep one of each
    auto distinct = [](const std::vector<TypeId>& types)
    {
        std::vector<TypeId> result;
        for (TypeId ty : types)
        {
            ty = follow(ty);
            bool seen = std::any_of(
                result.begin(),
                result.end(),
                [&](TypeId kept)
                {
                    return kept == ty || *kept == *ty;
                }
            );
            if (!seen)
                result.push_back(ty);
        }
        return result;
    };

    auto unionOf = [&](const std::vector<TypeId>& alternatives) -> TypeId
    {
        std::vector<TypeId> types = distinct(alternatives);
        TypeId result = types[0];
        for (size_t i = 1; i < types.size(); ++i)
            result = simplifyUnion(builtinTypes, arena, result, types[i]).result;
        return follow(result);
    };

    // equal variadic tails (`...any` in two signatures is two packs)
    auto samePack = [](TypePackId a, TypePackId b)
    {
        a = follow(a);
        b = follow(b);
        return a == b || *a == *b;
    };

    const FunctionType* first = nullptr;
    std::vector<TypeId> firstParams;
    std::optional<TypePackId> firstParamTail;
    // A member that takes no extra arguments decides for all: a class method's `...any` meets a table's `(N) -> none`
    // whenever a union mixes the two
    bool anyWithoutParamTail = false;
    std::vector<TypeId> firstReturns;
    std::optional<TypePackId> firstReturnTail;

    std::vector<TypeId> selves;
    // every member's type for each parameter after `self`, which an argument has to satisfy all of
    std::vector<std::vector<TypeId>> params;
    std::vector<std::vector<TypeId>> returns;

    for (TypeId option : methods->options)
    {
        const FunctionType* method = get<FunctionType>(follow(option));
        if (!method || !method->generics.empty() || !method->genericPacks.empty())
            return std::nullopt;

        auto [methodParams, paramTail] = flatten(method->argTypes);
        auto [rets, retTail] = flatten(method->retTypes);
        if (methodParams.empty())
            return std::nullopt;

        if (!first)
        {
            first = method;
            firstParams = methodParams;
            firstParamTail = paramTail;
            firstReturns = rets;
            firstReturnTail = retTail;
            params.resize(methodParams.size());
            returns.resize(rets.size());
        }
        else
        {
            // as many parameters and returns, and the same variadic tails where each member has one
            bool sameShape = methodParams.size() == firstParams.size() && rets.size() == firstReturns.size() &&
                             retTail.has_value() == firstReturnTail.has_value();
            bool differentParamTails = paramTail && firstParamTail && !samePack(*paramTail, *firstParamTail);
            if (!sameShape || differentParamTails || (retTail && !samePack(*retTail, *firstReturnTail)))
                return std::nullopt;
        }

        if (!paramTail)
            anyWithoutParamTail = true;
        else if (!firstParamTail)
            firstParamTail = paramTail;

        selves.push_back(methodParams[0]);
        for (size_t i = 1; i < methodParams.size(); ++i)
            params[i].push_back(methodParams[i]);
        for (size_t i = 0; i < rets.size(); ++i)
            returns[i].push_back(rets[i]);
    }

    // an argument every member accepts
    auto intersectionOf = [&](const std::vector<TypeId>& required) -> TypeId
    {
        std::vector<TypeId> types = distinct(required);
        TypeId result = types[0];
        for (size_t i = 1; i < types.size(); ++i)
            result = simplifyIntersection(builtinTypes, arena, result, types[i]).result;
        return follow(result);
    };

    std::vector<TypeId> mergedParams{unionOf(selves)};
    for (size_t i = 1; i < params.size(); ++i)
        mergedParams.push_back(intersectionOf(params[i]));

    std::vector<TypeId> mergedReturns;
    for (const std::vector<TypeId>& alternatives : returns)
        mergedReturns.push_back(unionOf(alternatives));

    std::optional<TypePackId> mergedParamTail = anyWithoutParamTail ? std::nullopt : firstParamTail;
    FunctionType merged{arena->addTypePack(std::move(mergedParams), mergedParamTail), arena->addTypePack(std::move(mergedReturns), firstReturnTail)};
    merged.argNames = first->argNames;
    merged.hasSelf = true;
    return arena->addType(std::move(merged));
}

TypeId expectedTraitFunction(TypeId ty)
{
    ty = follow(ty);

    if (const UnionType* options = get<UnionType>(ty))
    {
        for (TypeId option : options->options)
        {
            if (!isNil(option))
                return follow(option);
        }
    }

    return ty;
}

ErrorSuppression shouldSuppressErrors(NotNull<Normalizer> normalizer, TypeId ty)
{
    if (auto tfit = get<TypeFunctionInstanceType>(follow(ty)))
    {
        // Luwu Negation Types
        if (isInvalidNegation(ty))
            return ErrorSuppression::Suppress;

        for (auto ty : tfit->typeArguments)
        {
            std::shared_ptr<const NormalizedType> normType = normalizer->normalize(ty);

            if (!normType)
                return ErrorSuppression::NormalizationFailed;

            if (normType->shouldSuppressErrors())
                return ErrorSuppression::Suppress;
        }

        return ErrorSuppression::DoNotSuppress;
    }

    std::shared_ptr<const NormalizedType> normType = normalizer->normalize(ty);

    if (!normType)
        return ErrorSuppression::NormalizationFailed;

    return (normType->shouldSuppressErrors()) ? ErrorSuppression::Suppress : ErrorSuppression::DoNotSuppress;
}

ErrorSuppression shouldSuppressErrors(NotNull<Normalizer> normalizer, TypePackId tp)
{
    // Flatten t where t = ...any will produce a type pack [ {}, t]
    // which trivially fails the tail check below, which is why we need to special case here
    if (auto tpId = get<VariadicTypePack>(follow(tp)))
    {
        if (get<AnyType>(follow(tpId->ty)))
            return ErrorSuppression::Suppress;
    }

    auto [tys, tail] = flatten(tp);

    // check the head, one type at a time
    for (TypeId ty : tys)
    {
        auto result = shouldSuppressErrors(normalizer, ty);
        if (result != ErrorSuppression::DoNotSuppress)
            return result;
    }

    // check the tail if we have one and it's finite
    if (tail && tp != tail && finite(*tail))
        return shouldSuppressErrors(normalizer, *tail);

    return ErrorSuppression::DoNotSuppress;
}

// This is a useful helper because it is often the case that we are looking at specifically a pair of types that might suppress.
ErrorSuppression shouldSuppressErrors(NotNull<Normalizer> normalizer, TypeId ty1, TypeId ty2)
{
    auto result = shouldSuppressErrors(normalizer, ty1);

    // if ty1 is do not suppress, ty2 determines our overall behavior
    if (result == ErrorSuppression::DoNotSuppress)
        return shouldSuppressErrors(normalizer, ty2);

    // otherwise, ty1 is either suppress or normalization failure which are both the appropriate overarching result
    return result;
}

ErrorSuppression shouldSuppressErrors(NotNull<Normalizer> normalizer, TypePackId tp1, TypePackId tp2)
{
    auto result = shouldSuppressErrors(normalizer, tp1);

    // if tp1 is do not suppress, tp2 determines our overall behavior
    if (result == ErrorSuppression::DoNotSuppress)
        return shouldSuppressErrors(normalizer, tp2);

    // otherwise, tp1 is either suppress or normalization failure which are both the appropriate overarching result
    return result;
}

bool isLiteral(const AstExpr* expr)
{
    return (
        expr->is<AstExprTable>() || expr->is<AstExprFunction>() || expr->is<AstExprConstantNumber>() || expr->is<AstExprConstantString>() ||
        expr->is<AstExprConstantBool>() || expr->is<AstExprConstantNil>()
    );
}
/**
 * Visitor which, given an expression and a mapping from expression to TypeId,
 * determines if there are any literal expressions that contain blocked types.
 * This is used for bi-directional inference: we want to "apply" a type from
 * a function argument or a type annotation to a literal.
 */
class BlockedTypeInLiteralVisitor : public AstVisitor
{
public:
    explicit BlockedTypeInLiteralVisitor(NotNull<DenseHashMap<const AstExpr*, TypeId>> astTypes, NotNull<std::vector<TypeId>> toBlock)
        : astTypes_{astTypes}
        , toBlock_{toBlock}
    {
    }
    bool visit(AstNode*) override
    {
        return false;
    }

    bool visit(AstExpr* e) override
    {
        auto ty = astTypes_->find(e);
        if (ty && (get<BlockedType>(follow(*ty)) != nullptr))
        {
            toBlock_->push_back(*ty);
        }
        return isLiteral(e) || e->is<AstExprGroup>();
    }

private:
    NotNull<DenseHashMap<const AstExpr*, TypeId>> astTypes_;
    NotNull<std::vector<TypeId>> toBlock_;
};

std::vector<TypeId> findBlockedArgTypesIn_DEPRECATED(AstExprCall* expr, NotNull<DenseHashMap<const AstExpr*, TypeId>> astTypes)
{
    std::vector<TypeId> toBlock;
    BlockedTypeInLiteralVisitor v{astTypes, NotNull{&toBlock}};
    for (auto arg : expr->args)
    {
        if (isLiteral(arg) || arg->is<AstExprGroup>())
        {
            arg->visit(&v);
        }
    }
    return toBlock;
}

void trackInteriorFreeType(Scope* scope, TypeId ty)
{
    for (; scope; scope = scope->parent.get())
    {
        if (scope->interiorFreeTypes)
        {
            scope->interiorFreeTypes->push_back(ty);
            return;
        }
    }
    // There should at least be *one* generalization constraint per module
    // where `interiorFreeTypes` is present, which would be the one made
    // by ConstraintGenerator::visitModuleRoot.
    LUAU_ASSERT(!"No scopes in parent chain had a present `interiorFreeTypes` member.");
}

void trackInteriorFreeTypePack(Scope* scope, TypePackId tp)
{
    LUAU_ASSERT(tp);

    for (; scope; scope = scope->parent.get())
    {
        if (scope->interiorFreeTypePacks)
        {
            scope->interiorFreeTypePacks->push_back(tp);
            return;
        }
    }
    // There should at least be *one* generalization constraint per module
    // where `interiorFreeTypes` is present, which would be the one made
    // by ConstraintGenerator::visitModuleRoot.
    LUAU_ASSERT(!"No scopes in parent chain had a present `interiorFreeTypePacks` member.");
}

bool fastIsSubtype(TypeId subTy, TypeId superTy)
{
    Relation r = relate(superTy, subTy);
    return r == Relation::Coincident || r == Relation::Superset;
}

/**
 * There is a tension with how we encode tables and how we _want_ them to be
 * typechecked. The classic example is:
 *
 * local tbl: { x: number? } = { x = 42 }
 *
 * Obviously, this _should_ work, but the type checker would tell us correctly
 * that `{ x: number } </: { x: number? }`. This is what bidirectional
 * inference is meant to resolve.
 *
 * However, because of this fact, we _cannot_ really use subtyping when trying
 * to resolve bidirectional inference, otherwise we'd get a pretty poor UX when
 * the user has written incorrect code. For example:
 *
 *  local tbl: { foo: number, bar: string } | { baz: string, quxx: boolean } = { foo = 42, | }
 *
 * For autocomplete at `|`, the user _wants_ `bar` to show up, but there's no
 * world in which subtyping selects the correct union member here. We must use
 * mechanical heuristics.
 */
std::optional<TypeId> extractMatchingTableType_DEPRECATED(const UnionType* expectedUnion, TypeId exprType, NotNull<BuiltinTypes> builtinTypes)
{
    const TableType* exprTable = get<TableType>(follow(exprType));
    if (!exprTable)
        return std::nullopt;

    // Try to filter out tables based on property names, for example
    // if we are considering the type ...
    //
    //  { foo: number, bar: string } | { foo: number, baz: boolean }
    //
    // ... and the table in question looks like ...
    //
    //  { baz = true }
    //
    // ... the user probably intends the second definition.
    TypeIds potentialTables;

    for (TypeId ty : expectedUnion)
    {
        if (auto tt = get<TableType>(ty))
        {
            bool isDisjoint = false;
            // NOTE: We iterate over the expected properties for structural subtyping reasons,
            // consider:
            //
            //  local t: { foo: number? } = {
            //      foo = 42,
            //      -- 10,000 properties not shown.
            //  }
            //
            // Those 10k properties do not matter here.
            for (const auto& [name, expectedProp] : tt->props)
            {
                // If the property from the expected type is not in the
                // expression, skip it.
                auto propInTableExpr = exprTable->props.find(name);
                if (propInTableExpr == exprTable->props.end())
                    continue;

                // Also, if the expected type does not have a read component, skip this.
                if (!expectedProp.readTy)
                    continue;

                const auto& [_, exprProp] = *propInTableExpr;

                // If the expression property doesn't have a read type, then
                // we cannot reasonably check this against the read type of
                // the expected property.
                if (!exprProp.readTy)
                {
                    // Also assert here: we should never encounter an inferred
                    // write-only type from an expression.
                    LUAU_ASSERT(!"Unexpected write-only property inside table literal.");
                    continue;
                }

                const TypeId expectedPropType = follow(*expectedProp.readTy);
                const TypeId exprPropType = follow(*exprProp.readTy);

                if (relate(expectedPropType, exprPropType) == Relation::Disjoint)
                {
                    isDisjoint = true;
                    break;
                }

                auto ft = get<FreeType>(exprPropType);
                if (ft && relate(ft->lowerBound, expectedPropType) == Relation::Disjoint)
                {
                    isDisjoint = true;
                    break;
                }
            }

            if (!isDisjoint)
                potentialTables.insert(ty);
        }
    }

    if (potentialTables.size() == 1)
        return {*potentialTables.begin()};

    return std::nullopt;
}

std::optional<TypeId> extractMatchingTableType(
    const UnionType* expectedUnion,
    TypeId exprType,
    NotNull<BuiltinTypes> builtinTypes,
    NotNull<TypeArena> arena
)
{
    const TableType* exprTable = get<TableType>(follow(exprType));
    if (!exprTable)
        return std::nullopt;

    // Try to filter out tables based on property names, for example
    // if we are considering the type ...
    //
    //  { foo: number, bar: string } | { foo: number, baz: boolean }
    //
    // ... and the table in question looks like ...
    //
    //  { baz = true }
    //
    // ... the user probably intends the second definition.
    TypeIds potentialTables;

    for (TypeId ty : expectedUnion)
    {
        // NOTE: This probably should just be replaced with normalization.
        if (auto itv = get<IntersectionType>(ty))
        {
            TypeIds parts;
            parts.insert(begin(itv), end(itv));
            ty = simplifyIntersection(builtinTypes, arena, std::move(parts)).result;
        }

        if (auto tt = get<TableType>(ty))
        {
            bool isDisjoint = false;
            // NOTE: We iterate over the expected properties for structural subtyping reasons,
            // consider:
            //
            //  local t: { foo: number? } = {
            //      foo = 42,
            //      -- 10,000 properties not shown.
            //  }
            //
            // Those 10k properties do not matter here.
            for (const auto& [name, expectedProp] : tt->props)
            {
                // If the property from the expected type is not in the
                // expression, skip it.
                auto propInTableExpr = exprTable->props.find(name);
                if (propInTableExpr == exprTable->props.end())
                    continue;

                // Also, if the expected type does not have a read component, skip this.
                if (!expectedProp.readTy)
                    continue;

                const auto& [_, exprProp] = *propInTableExpr;

                // If the expression property doesn't have a read type, then
                // we cannot reasonably check this against the read type of
                // the expected property.
                if (!exprProp.readTy)
                {
                    // Also assert here: we should never encounter an inferred
                    // write-only type from an expression.
                    LUAU_ASSERT(!"Unexpected write-only property inside table literal.");
                    continue;
                }

                const TypeId expectedPropType = follow(*expectedProp.readTy);
                const TypeId exprPropType = follow(*exprProp.readTy);

                if (relate(expectedPropType, exprPropType) == Relation::Disjoint)
                {
                    isDisjoint = true;
                    break;
                }

                auto ft = get<FreeType>(exprPropType);
                if (ft && relate(ft->lowerBound, expectedPropType) == Relation::Disjoint)
                {
                    isDisjoint = true;
                    break;
                }
            }

            if (!isDisjoint)
                potentialTables.insert(ty);
        }
    }

    if (potentialTables.size() == 1)
        return {*potentialTables.begin()};

    return std::nullopt;
}

bool isRecord(const AstExprTable::Item& item)
{
    if (item.kind == AstExprTable::Item::Kind::Record)
        return true;
    else if (item.kind == AstExprTable::Item::Kind::General && item.key->is<AstExprConstantString>())
        return true;
    else
        return false;
}

std::optional<std::string_view> runtimeTypeName(TypeId ty)
{
    ty = follow(ty);

    if (const PrimitiveType* pt = get<PrimitiveType>(ty))
    {
        switch (pt->type)
        {
        case PrimitiveType::NilType:
            return "nil";
        case PrimitiveType::Boolean:
            return "boolean";
        case PrimitiveType::Number:
            return "number";
        case PrimitiveType::String:
            return "string";
        case PrimitiveType::Thread:
            return "thread";
        case PrimitiveType::Function:
            return "function";
        case PrimitiveType::Buffer:
            return "buffer";
        case PrimitiveType::Integer:
        case PrimitiveType::Table:
        case PrimitiveType::NoneType:
            return std::nullopt;
        }
    }
    if (const SingletonType* st = get<SingletonType>(ty))
        return get<BooleanSingleton>(st) ? "boolean" : "string";
    if (get<FunctionType>(ty))
        return "function";
    return std::nullopt;
}

std::optional<TypeId> rawArrayElement(const TableType& table, NotNull<BuiltinTypes> builtinTypes)
{
    if (table.indexer && isNumber(follow(table.indexer->indexType)))
        return table.indexer->indexResultType;

    if (!table.indexer && table.props.empty())
        return builtinTypes->neverType;

    return std::nullopt;
}

bool isOptionalType(TypeId ty, NotNull<BuiltinTypes> builtinTypes)
{
    ty = follow(ty);

    if (ty == builtinTypes->nilType || ty == builtinTypes->anyType || ty == builtinTypes->unknownType)
        return true;
    else if (const PrimitiveType* pt = get<PrimitiveType>(ty))
        return pt->type == PrimitiveType::NilType;
    else if (const UnionType* ut = get<UnionType>(ty))
    {
        for (TypeId option : ut)
        {
            option = follow(option);

            if (option == builtinTypes->nilType || option == builtinTypes->anyType || option == builtinTypes->unknownType)
                return true;
            else if (const PrimitiveType* pt = get<PrimitiveType>(option); pt && pt->type == PrimitiveType::NilType)
                return true;
        }

        return false;
    }

    return false;
}

bool isApproximatelyFalsyType(TypeId ty)
{
    ty = follow(ty);
    bool seenNil = false;
    bool seenFalse = false;
    // none is also falsy, alongside false and nil
    bool seenNone = false;
    if (auto ut = get<UnionType>(ty))
    {
        for (auto option : ut)
        {
            if (auto pt = get<PrimitiveType>(option); pt && pt->type == PrimitiveType::NilType)
                seenNil = true;
            else if (auto pt = get<PrimitiveType>(option); pt && pt->type == PrimitiveType::NoneType)
                seenNone = true;
            else if (auto st = get<SingletonType>(option); st && st->variant == BooleanSingleton{false})
                seenFalse = true;
            else
                return false;
        }
    }
    return seenFalse && seenNil && seenNone;
}

bool isApproximatelyTruthyType(TypeId ty)
{
    ty = follow(ty);
    if (auto nt = get<NegationType>(ty))
        return isApproximatelyFalsyType(nt->ty);
    return false;
}

UnionBuilder::UnionBuilder(NotNull<TypeArena> arena, NotNull<BuiltinTypes> builtinTypes)
    : arena(arena)
    , builtinTypes(builtinTypes)
{
}

std::vector<TypeId> enumVariants(NotNull<TypeArena> arena, TypeId ty)
{
    const ExternType* type = get<ExternType>(follow(ty));
    if (!type || !type->traitInfo)
        return {};

    if (!type->genericTemplate)
        return type->traitInfo->variants;

    const ExternType* enumTemplate = get<ExternType>(follow(*type->genericTemplate));
    if (!enumTemplate || !enumTemplate->traitInfo)
        return {};

    // The argument that `type` gives the enum's parameter `param`
    auto argumentFor = [](const auto& params, const auto& arguments, auto param)
    {
        for (size_t i = 0; i < params.size() && i < arguments.size(); ++i)
        {
            if (follow(params[i]) == follow(param))
                return arguments[i];
        }
        return param;
    };

    std::vector<TypeId> variants;
    for (TypeId variantTemplate : enumTemplate->traitInfo->variants)
    {
        const ExternType* variant = get<ExternType>(follow(variantTemplate));
        if (!variant || !variant->isGenericTemplate())
        {
            variants.push_back(variantTemplate);
            continue;
        }

        std::vector<TypeId> typeArguments;
        for (TypeId param : variant->instantiatedTypeParams)
            typeArguments.push_back(argumentFor(enumTemplate->instantiatedTypeParams, type->instantiatedTypeParams, param));

        std::vector<TypePackId> packArguments;
        for (TypePackId param : variant->instantiatedTypePackParams)
            packArguments.push_back(argumentFor(enumTemplate->instantiatedTypePackParams, type->instantiatedTypePackParams, param));

        std::vector<TypeId> copiedReferences;
        variants.push_back(
            instantiateGenericNominal(arena, variantTemplate, std::move(typeArguments), std::move(packArguments), copiedReferences)
        );
    }
    return variants;
}

AstArray<AstTypeOrPack> typeArgumentsFor(
    const Scope& scope,
    const AstTypeReference& ref,
    const TypeFun& alias,
    std::vector<AstTypeOrPack>& storage
)
{
    AstArray<AstTypeOrPack> all = ref.allParameters(storage);

    if (ref.qualifiers.size == 0 || !get<ExternType>(follow(alias.type)))
        return all;

    // the enum is the last qualifier, and the ones before it are its prefix
    const AstTypeReferenceQualifier& last = ref.qualifiers.data[ref.qualifiers.size - 1];
    std::string prefix;
    for (size_t i = 0; i + 1 < ref.qualifiers.size; ++i)
        prefix += (i > 0 ? "." : "") + std::string(ref.qualifiers.data[i].name.value);

    std::optional<TypeFun> enumAlias = prefix.empty() ? scope.lookupType(last.name.value) : scope.lookupImportedType(prefix, last.name.value);
    if (!enumAlias)
        return all;

    auto takesType = [&](size_t index)
    {
        auto isParam = [&](const GenericTypeDefinition& param)
        {
            return follow(param.ty) == follow(enumAlias->typeParams[index].ty);
        };
        return index >= enumAlias->typeParams.size() || std::any_of(alias.typeParams.begin(), alias.typeParams.end(), isParam);
    };
    auto takesPack = [&](size_t index)
    {
        auto isParam = [&](const GenericTypePackDefinition& param)
        {
            return follow(param.tp) == follow(enumAlias->typePackParams[index].tp);
        };
        return index >= enumAlias->typePackParams.size() || std::any_of(alias.typePackParams.begin(), alias.typePackParams.end(), isParam);
    };

    size_t types = 0;
    size_t packs = 0;
    std::vector<AstTypeOrPack> taken;
    for (size_t i = 0; i < all.size; ++i)
    {
        const AstTypeOrPack& argument = all.data[i];
        const bool fromQualifier = i < all.size - ref.parameters.size;
        if (!fromQualifier || (argument.type ? takesType(types++) : takesPack(packs++)))
            taken.push_back(argument);
    }

    storage = std::move(taken);
    return AstArray<AstTypeOrPack>{storage.data(), storage.size()};
}

void UnionBuilder::add(TypeId ty)
{
    ty = follow(ty);

    if (is<NeverType>(ty) || isTop)
        return;

    if (is<UnknownType>(ty))
    {
        isTop = true;
        return;
    }

    if (auto utv = get<UnionType>(ty))
    {
        for (auto option : utv)
            addOption(follow(option));
    }
    else
        addOption(ty);
}

// Luwu: one member per singleton value. Upstream compares members by TypeId only, so two separate `"a"` types both
// stay: intersecting `"a" | "b" | string` with `"a"` gave `"a" | "a"`.
void UnionBuilder::addOption(TypeId option)
{
    const SingletonType* singleton = get<SingletonType>(option);
    const StringSingleton* string = singleton ? get<StringSingleton>(singleton) : nullptr;
    const BooleanSingleton* boolean = singleton ? get<BooleanSingleton>(singleton) : nullptr;

    if (string && !strings.insert(string->value).second)
        return;

    if (boolean)
    {
        bool& seen = boolean->value ? hasTrue : hasFalse;
        if (seen)
            return;
        seen = true;
    }

    options.insert(option);
}

TypeId UnionBuilder::build()
{
    if (isTop)
        return builtinTypes->unknownType;

    if (options.empty())
        return builtinTypes->neverType;

    if (options.size() == 1)
        return options.front();

    return arena->addType(UnionType{options.take()});
}

size_t UnionBuilder::size() const
{
    return options.size();
}

void UnionBuilder::reserve(size_t size)
{
    options.reserve(size);
}

IntersectionBuilder::IntersectionBuilder(NotNull<TypeArena> arena, NotNull<BuiltinTypes> builtinTypes)
    : arena(arena)
    , builtinTypes(builtinTypes)
{
}

void IntersectionBuilder::add(TypeId ty)
{
    ty = follow(ty);

    if (is<NeverType>(ty))
    {
        isBottom = true;
        return;
    }

    if (is<UnknownType>(ty))
        return;

    if (auto itv = get<IntersectionType>(ty))
    {
        for (auto part : itv)
            parts.insert(part);
    }
    else
        parts.insert(ty);
}

TypeId IntersectionBuilder::build()
{
    if (isBottom)
        return builtinTypes->neverType;

    if (parts.empty())
        return builtinTypes->unknownType;

    if (parts.size() == 1)
        return parts.front();

    return arena->addType(IntersectionType{parts.take()});
}

size_t IntersectionBuilder::size() const
{
    return parts.size();
}

void IntersectionBuilder::reserve(size_t size)
{
    parts.reserve(size);
}


TypeId addIntersection(NotNull<TypeArena> arena, NotNull<BuiltinTypes> builtinTypes, std::initializer_list<TypeId> list)
{
    IntersectionBuilder ib(arena, builtinTypes);
    ib.reserve(list.size());
    for (TypeId part : list)
        ib.add(part);

    return ib.build();
}

TypeId addUnion(NotNull<TypeArena> arena, NotNull<BuiltinTypes> builtinTypes, std::initializer_list<TypeId> list)
{
    UnionBuilder ub(arena, builtinTypes);
    ub.reserve(list.size());
    for (TypeId option : list)
        ub.add(option);
    return ub.build();
}

struct ContainsGenerics : public IterativeTypeVisitor
{
    NotNull<DenseHashSet<const void*>> generics;

    explicit ContainsGenerics(NotNull<DenseHashSet<const void*>> generics)
        : IterativeTypeVisitor("ContainsGenerics", /* skipBoundTypes */ true)
        , generics{generics}
    {
        ignoresCycles = true;
    }

    bool found = false;

    bool visit(TypeId ty) override
    {
        return !found;
    }

    bool visit(TypeId ty, const GenericType&) override
    {
        found |= generics->contains(ty);
        return true;
    }

    bool visit(TypeId ty, const TypeFunctionInstanceType&) override
    {
        return !found;
    }

    bool visit(TypePackId tp, const GenericTypePack&) override
    {
        found |= generics->contains(tp);
        return !found;
    }
};

bool containsGeneric(TypeId ty, NotNull<DenseHashSet<const void*>> generics)
{
    ContainsGenerics cg{generics};
    cg.run(ty);
    return cg.found;
}

bool containsGeneric(TypePackId ty, NotNull<DenseHashSet<const void*>> generics)
{
    ContainsGenerics cg{generics};
    cg.run(ty);
    return cg.found;
}

bool isBlocked(TypeId ty)
{
    ty = follow(ty);

    if (auto tfit = get<TypeFunctionInstanceType>(ty))
        return tfit->state == TypeFunctionInstanceState::Unsolved;

    return is<BlockedType, PendingExpansionType>(ty);
}

std::optional<TypePackId> getApproximateReturnTypeForFunctionCall(TypeId ty, DenseHashSet<TypeId>& seen)
{
    ty = follow(ty);
    if (seen.contains(ty))
        return std::nullopt;

    seen.insert(ty);

    if (auto ftv = get<FunctionType>(ty))
        return {ftv->retTypes};

    if (auto utv = get<UnionType>(ty); utv && begin(utv) != end(utv))
        return getApproximateReturnTypeForFunctionCall(*begin(utv), seen);

    return std::nullopt;
}

std::optional<TypePackId> getApproximateReturnTypeForFunctionCall(TypeId ty)
{
    DenseHashSet<TypeId> seen{nullptr};
    return getApproximateReturnTypeForFunctionCall(ty, seen);
}

OccursCheckResult occursCheck(TypePackId needle, TypePackId haystack)
{
    needle = follow(needle);
    haystack = follow(haystack);

    LUAU_ASSERT((is<FreeTypePack, BlockedTypePack>(needle)));

    if (is<ErrorTypePack>(needle))
        return OccursCheckResult::Pass;

    while (!get<ErrorTypePack>(haystack))
    {
        if (needle == haystack)
            return OccursCheckResult::Fail;

        if (auto a = get<TypePack>(haystack); a && a->tail)
        {
            haystack = follow(*a->tail);
            continue;
        }

        break;
    }

    return OccursCheckResult::Pass;
}

// Deliberately narrower than `isOptional`, which also answers true for `any` and `unknown`: "could be
// `nil`" is misleading for those, and what we are after here is the `T?` the reader actually wrote.
static bool couldBeNil(TypeId ty)
{
    ty = follow(ty);

    if (const UnionType* utv = get<UnionType>(ty))
        return std::any_of(begin(utv), end(utv), isNil);

    return isNil(ty);
}

std::optional<std::string> describeOptionalOperands(TypeId left, std::optional<TypeId> right)
{
    const bool leftCouldBeNil = couldBeNil(left);

    if (!right)
        return leftCouldBeNil ? std::make_optional<std::string>("the operand could be `nil`") : std::nullopt;

    const bool rightCouldBeNil = couldBeNil(*right);

    if (leftCouldBeNil && rightCouldBeNil)
        return std::string{"one or both operands could be `nil`"};
    if (leftCouldBeNil)
        return std::string{"the left operand could be `nil`"};
    if (rightCouldBeNil)
        return std::string{"the right operand could be `nil`"};

    return std::nullopt;
}

bool isInsideClassDeclaration(const ExternType* cls, const ModuleName& moduleName, const Location& location)
{
    if (!cls->definitionLocation || cls->definitionModuleName != moduleName || !cls->definitionLocation->encloses(location))
        return false;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a class nested in this one reads none of its private members
    for (const Location& nested : cls->nestedDefinitionLocations)
    {
        if (nested.encloses(location))
            return false;
    }

    return true;
}

bool canReadPrivateMember(const ExternType* cls, const Property& prop, const ModuleName& moduleName, const Location& location)
{
    if (isInsideClassDeclaration(cls, moduleName, location))
        return true;

    if (!prop.location || !cls->definitionLocation || cls->definitionModuleName != moduleName || !cls->definitionLocation->encloses(location))
        return false;

    for (const Location& nested : cls->nestedDefinitionLocations)
    {
        if (nested.encloses(*prop.location))
            return true;
    }

    return false;
}

// The roots, `object`, `tag`, `class`, `trait` and `vector`, have no root of their own
static std::optional<LuwuNominalKind> luwuNominalKindOfExternType(const ExternType* etv)
{
    const ExternType* rootEtv = etv->root ? get<ExternType>(follow(*etv->root)) : etv;
    if (!rootEtv)
        return std::nullopt;

    static const std::pair<const char*, LuwuNominalKind> kRoots[] = {
        {"object", LuwuNominalKind::Object},
        {"tag", LuwuNominalKind::Tag},
        {"class", LuwuNominalKind::Class},
        {"trait", LuwuNominalKind::Trait},
        {"vector", LuwuNominalKind::Vector},
    };
    for (const auto& [name, kind] : kRoots)
    {
        if (rootEtv->name != name)
            continue;

        // Luwu Tags (rfcs/tags.md): a declaration's value links to the type of what it makes with `Obj`
        bool makesTags = kind == LuwuNominalKind::Tag && etv->relation && etv->relation->get_if<Obj>();
        return makesTags ? LuwuNominalKind::TagConstructor : kind;
    }
    return std::nullopt;
}

bool isLuwuNominalValue(TypeId ty)
{
    const ExternType* etv = get<ExternType>(follow(ty));
    return etv && luwuNominalKindOfExternType(etv);
}

std::optional<LuwuNominalKind> luwuNominalKindOf(TypeId ty)
{
    ty = follow(ty);

    if (const ExternType* etv = get<ExternType>(ty))
        return luwuNominalKindOfExternType(etv);

    const UnionType* utv = get<UnionType>(ty);
    if (!utv)
        return std::nullopt;

    // UnionTypeIterator follows and flattens nested unions, and stops on cycles.
    std::optional<LuwuNominalKind> kind;
    for (TypeId option : utv)
    {
        const ExternType* etv = get<ExternType>(option);
        std::optional<LuwuNominalKind> optionKind = etv ? luwuNominalKindOfExternType(etv) : std::nullopt;
        if (!optionKind || (kind && *kind != *optionKind))
            return std::nullopt;

        kind = optionKind;
    }

    return kind;
}

const char* luwuNominalKindName(LuwuNominalKind kind)
{
    switch (kind)
    {
    case LuwuNominalKind::Object:
        return "object";
    case LuwuNominalKind::Tag:
    case LuwuNominalKind::TagConstructor:
        return "tag";
    case LuwuNominalKind::Class:
        return "class";
    case LuwuNominalKind::Trait:
        return "trait";
    case LuwuNominalKind::Vector:
        return "vector";
    }
    LUAU_UNREACHABLE();
}

bool isMadeByClass(LuwuNominalKind kind)
{
    return kind == LuwuNominalKind::Object || kind == LuwuNominalKind::Tag;
}

bool isMadeByClass(TypeId ty)
{
    std::optional<LuwuNominalKind> kind = luwuNominalKindOf(ty);
    return kind && isMadeByClass(*kind);
}

bool isMadeByClassRoot(NotNull<BuiltinTypes> builtinTypes, TypeId root)
{
    return root == builtinTypes->objectType || root == builtinTypes->tagType;
}

TypeId anyMadeByClassType(NotNull<BuiltinTypes> builtinTypes, NotNull<TypeArena> arena)
{
    if (!FFlag::DebugLuwuTags)
        return builtinTypes->objectType;

    return arena->addType(UnionType{{builtinTypes->objectType, builtinTypes->tagType}});
}

std::optional<LuwuNominalKind> luwuNominalKindOfMade(TypeId declaration)
{
    const ExternType* etv = get<ExternType>(follow(declaration));
    const Obj* made = etv && etv->relation ? etv->relation->get_if<Obj>() : nullptr;
    return made ? luwuNominalKindOf(made->ty) : std::nullopt;
}

std::string describeLuwuNominalValue(TypeId ty)
{
    ty = follow(ty);
    const ExternType* etv = get<ExternType>(ty);
    std::optional<LuwuNominalKind> kind = etv ? luwuNominalKindOfExternType(etv) : std::nullopt;
    if (!kind)
        return "'" + toString(ty) + "'";

    if (*kind == LuwuNominalKind::Vector)
        return "a vector";

    // toString keeps a generic class's type arguments (`Box<number>`, `Some<number>`)
    if (*kind == LuwuNominalKind::Tag)
        return "tag '" + toString(ty) + "'";

    if (*kind != LuwuNominalKind::Object)
        return std::string(luwuNominalKindName(*kind)) + " '" + etv->name + "'";

    // An object's type points at its declaration (a class or a trait) through a `Klass` relation.
    std::optional<TypeId> declaration = declaringValueOf(ty);
    std::optional<LuwuNominalKind> declarationKind = declaration ? luwuNominalKindOf(*declaration) : std::nullopt;
    if (declarationKind == LuwuNominalKind::Trait)
        return "an object implementing '" + etv->name + "'";

    return "an object of class '" + toString(ty) + "'";
}

std::string nominalPath(const ExternType& etv)
{
    return etv.path.empty() ? etv.name : etv.path;
}

std::string luwuNominalCheckSuggestion(const ExternType& declaration, bool isTrait)
{
    const std::string path = nominalPath(declaration);
    if (isTrait)
        return "to check whether a value implements '" + declaration.name + "', use 'class.implements(value, " + path + ")'";

    bool isTag = luwuNominalKindOfExternType(&declaration) == LuwuNominalKind::Tag;
    const std::string made = isTag ? "a tag made by" : "an object of class";
    return "to check whether a value is " + made + " '" + declaration.name + "', use 'class.isinstance(value, " + path + ")'";
}

void applyDeprecatedAttribute(Property& prop, const AstArray<AstAttr*>& attributes)
{
    if (std::optional<AstAttr::DeprecatedInfo> info = findDeprecatedInfo(attributes))
        applyDeprecation(prop, *info);
}

void applyDeprecation(Property& prop, const AstAttr::DeprecatedInfo& info)
{
    prop.deprecated = true;
    if (info.use)
        prop.deprecatedSuggestion = *info.use;
    if (info.reason)
        prop.deprecatedReason = std::make_shared<const std::string>(*info.reason);
}

std::shared_ptr<const AstAttr::DeprecatedInfo> shareDeprecatedInfo(const AstArray<AstAttr*>& attributes)
{
    if (std::optional<AstAttr::DeprecatedInfo> info = findDeprecatedInfo(attributes))
        return std::make_shared<const AstAttr::DeprecatedInfo>(std::move(*info));

    return nullptr;
}

std::optional<TypeId> genericClassValueType(const Scope& scope, const AstType* argument)
{
    const AstTypeReference* ref = argument->as<AstTypeReference>();
    if (!ref || ref->hasParameterList)
        return std::nullopt;

    std::optional<TypeFun> alias;
    if (ref->prefix)
        alias = scope.lookupImportedType(ref->prefix->value, ref->name.value);
    else
        alias = scope.lookupType(ref->name.value);

    if (!alias || (alias->typeParams.empty() && alias->typePackParams.empty()))
        return std::nullopt;

    return declaringValueOf(alias->type);
}

static const Klass* klassOf(const ExternType* objectType)
{
    return objectType && objectType->relation ? objectType->relation->get_if<Klass>() : nullptr;
}

std::optional<TypeId> declaringValueOf(TypeId objectType)
{
    const Klass* klass = klassOf(get<ExternType>(follow(objectType)));
    return klass ? std::optional<TypeId>{follow(klass->ty)} : std::nullopt;
}

const ExternType* declaringValueOf(const ExternType* objectType)
{
    const Klass* klass = klassOf(objectType);
    return klass ? get<ExternType>(follow(klass->ty)) : nullptr;
}

ExternType* declaringValueOf(ExternType* objectType)
{
    const Klass* klass = klassOf(objectType);
    return klass ? getMutable<ExternType>(follow(klass->ty)) : nullptr;
}

TypeId typeOfDefaultValue(NotNull<TypeArena> arena, NotNull<BuiltinTypes> builtinTypes, TypeId defaultType)
{
    defaultType = follow(defaultType);

    const ExternType* object = get<ExternType>(defaultType);
    if (object && object->isVariant && !object->implementedTraits.empty())
        return follow(object->implementedTraits.front());

    const UnionType* options = get<UnionType>(defaultType);
    if (!options)
        return defaultType;

    bool hasVariant = false;
    for (TypeId option : options)
    {
        const ExternType* variant = get<ExternType>(follow(option));
        hasVariant = hasVariant || (variant && variant->isVariant);
    }

    if (!hasVariant)
        return defaultType;

    TypeId result = builtinTypes->neverType;
    for (TypeId option : options)
        result = simplifyUnion(builtinTypes, arena, result, typeOfDefaultValue(arena, builtinTypes, option)).result;
    return result;
}

std::optional<TypeId> classValueOfObjectType(NotNull<BuiltinTypes> builtinTypes, TypeId objectType)
{
    objectType = follow(objectType);

    // An uninhabited object type was produced by no class, so `class<never>` is vacuously never.
    if (is<NeverType>(objectType))
        return builtinTypes->neverType;

    // `object` is the top of the object lattice, so the class that produced such a value could be
    // any class at all -- which is exactly `class`, the top of the class lattice.
    if (objectType == builtinTypes->objectType || objectType == builtinTypes->tagType)
        return builtinTypes->classType;

    const ExternType* obj = get<ExternType>(objectType);

    // Luwu Traits (rfcs/classes/traits.md): an object known only by a trait was made by some class implementing it
    if (obj && obj->traitInfo && obj->traitInfo->implementorClass)
        return *obj->traitInfo->implementorClass;

    const Klass* klass = obj && obj->root && isMadeByClassRoot(builtinTypes, *obj->root) ? klassOf(obj) : nullptr;
    return klass ? std::optional<TypeId>{klass->ty} : std::nullopt;
}

std::optional<TypeId> classValueCallType(NotNull<BuiltinTypes> builtinTypes, TypeId ty)
{
    return classValueCallType(builtinTypes, get<ExternType>(follow(ty)));
}

std::optional<TypeId> classValueCallType(NotNull<BuiltinTypes> builtinTypes, const ExternType* etv)
{
    // Luwu Tags (rfcs/tags.md): or the constructor of a tag
    bool isClassOrTraitValue = etv && (etv->root == builtinTypes->classType || etv->root == builtinTypes->traitType);
    bool isDeclarationValue = isClassOrTraitValue || (etv && nominalValueKind(*etv));
    if (!isDeclarationValue || !etv->metatable)
        return std::nullopt;

    const TableType* metatable = get<TableType>(follow(*etv->metatable));
    auto call = metatable ? metatable->props.find("__call") : TableType::Props::const_iterator{};
    if (!metatable || call == metatable->props.end() || !call->second.readTy)
        return std::nullopt;

    return *call->second.readTy;
}

TypeId constructorFromSignature(
    TypeArena& arena,
    NotNull<BuiltinTypes> builtinTypes,
    const FunctionType& signature,
    bool replacesObject,
    TypePackId returns,
    std::vector<TypeId> generics,
    std::vector<TypePackId> genericPacks
)
{
    auto [params, tail] = flatten(signature.argTypes);
    size_t skipped = replacesObject ? std::min<size_t>(1, params.size()) : 0;

    std::vector<TypeId> ctorParams{builtinTypes->unknownType};
    ctorParams.insert(ctorParams.end(), params.begin() + skipped, params.end());
    TypePackId ctorParamPack = tail ? arena.addTypePack(std::move(ctorParams), *tail) : arena.addTypePack(std::move(ctorParams));

    TypeId ctor = arena.addType(
        FunctionType{std::move(generics), std::move(genericPacks), ctorParamPack, returns, /* defn */ std::nullopt, /* hasSelf */ true}
    );

    // the class value is where the object was, or comes first
    FunctionType* ctorFtv = getMutable<FunctionType>(ctor);
    if (!replacesObject)
        ctorFtv->argNames.push_back(std::nullopt);
    ctorFtv->argNames.insert(ctorFtv->argNames.end(), signature.argNames.begin(), signature.argNames.end());

    return ctor;
}

TypeId withoutFirstParameter(TypeArena& arena, TypeId fnTy)
{
    const FunctionType* fn = get<FunctionType>(follow(fnTy));
    if (!fn)
        return fnTy;

    auto [args, tail] = flatten(fn->argTypes);
    if (args.empty())
        return fnTy;

    args.erase(args.begin());
    FunctionType copy = *fn;
    copy.argTypes = arena.addTypePack(TypePack{std::move(args), tail});
    if (!copy.argNames.empty())
        copy.argNames.erase(copy.argNames.begin());
    copy.hasSelf = false;
    return arena.addType(std::move(copy));
}

bool containsErrorType(TypeId ty)
{
    // TypeOnceVisitor visits each type once, so a cyclic type ends
    struct ErrorTypeFinder : TypeOnceVisitor
    {
        bool found = false;

        ErrorTypeFinder()
            : TypeOnceVisitor("ErrorTypeFinder", /* skipBoundTypes */ true)
        {
        }

        bool visit(TypeId ty) override
        {
            return !found;
        }

        bool visit(TypeId ty, const ErrorType&) override
        {
            found = true;
            return false;
        }

        // A nominal type's members were checked where it is declared; only its type arguments are part of `ty`
        bool visit(TypeId ty, const ExternType& etv) override
        {
            for (TypeId arg : etv.instantiatedTypeParams)
                traverse(arg);
            for (TypePackId arg : etv.instantiatedTypePackParams)
                traverse(arg);
            return false;
        }

        bool visit(TypePackId tp) override
        {
            return !found;
        }

        bool visit(TypePackId tp, const ErrorTypePack&) override
        {
            found = true;
            return false;
        }
    };

    ErrorTypeFinder finder;
    finder.traverse(ty);
    return finder.found;
}

const ClassFieldUserData* getClassFieldUserData(TypeId ty)
{
    if (const ExternType* etv = get<ExternType>(follow(ty)))
        return dynamic_cast<const ClassFieldUserData*>(etv->userData.get());

    return nullptr;
}

bool isLiteralTypeReference(const Scope& scope, const AstTypeReference* ref)
{
    if (!FFlag::DebugLuwuLiteralTypes || ref->prefix.has_value() || ref->name != "literal" || !ref->hasParameterList)
        return false;

    return !scope.lookupType("literal");
}

const FunctionType::LiteralParameter* findLiteralParameter(const FunctionType& fty, size_t paramIndex)
{
    for (const FunctionType::LiteralParameter& literal : fty.literalParameters)
    {
        bool covers = literal.variadic ? paramIndex >= literal.argIndex : paramIndex == literal.argIndex;
        if (covers)
            return &literal;
    }

    return nullptr;
}

std::optional<TypeId> undecidedLiteral(TypeId ty)
{
    const FreeType* ft = get<FreeType>(follow(ty));
    if (!ft || !ft->primitiveType || !get<SingletonType>(follow(ft->lowerBound)))
        return std::nullopt;

    return ft->lowerBound;
}

TypeId positionalObjectType(TypeId ty)
{
    ty = follow(ty);
    const IntersectionType* intersection = get<IntersectionType>(ty);
    if (!intersection)
        return ty;

    for (TypeId part : intersection->parts)
        if (getClassFieldUserData(part))
            return follow(part);

    return ty;
}

TypeId enumAsUnion(NotNull<TypeArena> arena, TypeId ty)
{
    std::vector<TypeId> variants = enumVariants(arena, ty);
    if (variants.empty())
        return follow(ty);
    if (variants.size() == 1)
        return follow(variants[0]);
    return arena->addType(UnionType{std::move(variants)});
}

void applyDeprecatedAttribute(TypeFun& typeFun, const AstArray<AstAttr*>& attributes)
{
    typeFun.deprecatedInfo = shareDeprecatedInfo(attributes);
}

static bool mayHaveAnyKey(TypeId ty, DenseHashSet<TypeId>& seen)
{
    ty = follow(ty);
    if (seen.contains(ty))
        return false;
    seen.insert(ty);

    if (const UnionType* options = get<UnionType>(ty))
    {
        return std::any_of(
            begin(options),
            end(options),
            [&](TypeId option)
            {
                return mayHaveAnyKey(option, seen);
            }
        );
    }

    // each part of an intersection adds what it knows
    if (const IntersectionType* parts = get<IntersectionType>(ty))
    {
        return std::all_of(
            begin(parts),
            end(parts),
            [&](TypeId part)
            {
                return mayHaveAnyKey(part, seen);
            }
        );
    }

    if (const TableType* table = get<TableType>(ty))
        return table->state == TableState::Free || table->state == TableState::Generic;
    if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
        return primitive->type == PrimitiveType::Table;

    return !is<MetatableType, ExternType, FunctionType, SingletonType, NeverType>(ty);
}

bool mayHaveAnyKey(TypeId ty)
{
    DenseHashSet<TypeId> seen{nullptr};
    return mayHaveAnyKey(ty, seen);
}

} // namespace Luau
