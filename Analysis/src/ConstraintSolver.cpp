// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/ConstraintSolver.h"

#include "Luau/BuiltinDefinitions.h"

#include "Luau/Anyification.h"
#include "Luau/ApplyTypeFunction.h"
#include "Luau/AstUtils.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/Clone.h"
#include "Luau/Common.h"
#include "Luau/DcrLogger.h"
#include "Luau/DenseHash.h"
#include "Luau/Generalization.h"
#include "Luau/HashUtil.h"
#include "Luau/Instantiation.h"
#include "Luau/Instantiation2.h"
#include "Luau/IterativeTypeVisitor.h"
#include "Luau/Location.h"
#include "Luau/ModuleResolver.h"
#include "Luau/OverloadResolver.h"
#include "Luau/RecursionCounter.h"
#include "Luau/ScopedSeenSet.h"
#include "Luau/Simplify.h"
#include "Luau/SubtypingUnifier.h"
#include "Luau/TableLiteralInference.h"
#include "Luau/TimeTrace.h"
#include "Luau/ToString.h"
#include "Luau/Type.h"
#include "Luau/TypeFunction.h"
#include "Luau/TypeFwd.h"
#include "Luau/TypePack.h"
#include "Luau/TypeUtils.h"
#include "Luau/Unifier2.h"
#include "Luau/VisitType.h"

#include <algorithm>
#include <memory>
#include <utility>

LUAU_FASTINTVARIABLE(LuauSolverConstraintLimit, 1000)
LUAU_FASTINTVARIABLE(LuauSolverRecursionLimit, 500)

LUAU_FASTFLAGVARIABLE(DebugLuauAssertOnForcedConstraint)
LUAU_FASTFLAG(DebugLuwuUserDefinedRefinements)
LUAU_FASTFLAGVARIABLE(LuauRelaxConstraintOrderingForFunctionCheck)
LUAU_FASTFLAGVARIABLE(DebugLuauLogSolver)
LUAU_FASTFLAGVARIABLE(DebugLuauLogBindings)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuauBidirectionalInferenceVariadics)
LUAU_FASTFLAG(LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
LUAU_FASTFLAG(DebugLuauCyclicRequireTypeInference)
LUAU_FASTFLAGVARIABLE(LuauIndexingIntoErrorGivesError)

namespace Luau
{

bool SubtypeConstraintRecord::operator==(const SubtypeConstraintRecord& other) const
{
    return (subTy == other.subTy) && (superTy == other.superTy) && (variance == other.variance);
}

size_t HashSubtypeConstraintRecord::operator()(const SubtypeConstraintRecord& c) const
{
    size_t result = 0;
    hashCombine(result, intptr_t(c.subTy));
    hashCombine(result, intptr_t(c.superTy));
    hashCombine(result, intptr_t(c.variance));
    return result;
}

static void dump(ConstraintSolver* cs, ToStringOptions& opts);

[[maybe_unused]] static void dumpBindings(NotNull<Scope> scope, ToStringOptions& opts)
{
    for (const auto& [k, v] : scope->bindings)
    {
        auto d = toString(v.typeId, opts);
        printf("\t%s : %s\n", k.c_str(), d.c_str());
    }

    for (NotNull<Scope> child : scope->children)
        dumpBindings(child, opts);
}

// used only in asserts
[[maybe_unused]] static bool canMutate(TypeId ty, NotNull<const Constraint> constraint)
{
    if (auto blocked = get<BlockedType>(ty))
    {
        const Constraint* owner = blocked->getOwner();
        LUAU_ASSERT(owner);
        return owner == constraint;
    }

    return true;
}

// used only in asserts
[[maybe_unused]] static bool canMutate(TypePackId tp, NotNull<const Constraint> constraint)
{
    if (auto blocked = get<BlockedTypePack>(tp))
    {
        Constraint* owner = blocked->owner;
        LUAU_ASSERT(owner);
        return owner == constraint;
    }

    return true;
}

std::pair<std::vector<TypeId>, std::vector<TypePackId>> saturateArguments(
    TypeArena* arena,
    NotNull<BuiltinTypes> builtinTypes,
    const TypeFun& fn,
    const std::vector<TypeId>& rawTypeArguments,
    const std::vector<TypePackId>& rawPackArguments
)
{
    std::vector<TypeId> saturatedTypeArguments;
    std::vector<TypeId> extraTypes;
    std::vector<TypePackId> saturatedPackArguments;

    for (size_t i = 0; i < rawTypeArguments.size(); ++i)
    {
        TypeId ty = rawTypeArguments[i];

        if (i < fn.typeParams.size())
            saturatedTypeArguments.push_back(ty);
        else
            extraTypes.push_back(ty);
    }

    // If we collected extra types, put them in a type pack now. This case is
    // mutually exclusive with the type pack -> type conversion we do below:
    // extraTypes will only have elements in it if we have more types than we
    // have parameter slots for them to go into.
    size_t firstRawPack = 0;
    if (!extraTypes.empty() && !fn.typePackParams.empty())
    {
        // Luwu: a pack after the extra types is the rest of theirs when the function has one pack parameter, so
        // `F<number, ...string>` for `type F<T...>` passes `(number, ...string)`, and `.(number, T...)` is a bundle of
        // a number and then `T...`. Upstream drops the pack: `F<number, ...string>` is `F<number>`.
        std::optional<TypePackId> rest;
        if (fn.typePackParams.size() == 1 && !rawPackArguments.empty())
        {
            rest = rawPackArguments[0];
            firstRawPack = 1;
        }
        saturatedPackArguments.push_back(arena->addTypePack(TypePack{extraTypes, rest}));
    }

    for (size_t i = firstRawPack; i < rawPackArguments.size(); ++i)
    {
        TypePackId tp = rawPackArguments[i];

        // If we are short on regular type saturatedTypeArguments and we have a single
        // element type pack, we can decompose that to the type it contains and
        // use that as a type parameter.
        if (saturatedTypeArguments.size() < fn.typeParams.size() && size(tp) == 1 && finite(tp) && first(tp) && saturatedPackArguments.empty())
        {
            saturatedTypeArguments.push_back(*first(tp));
        }
        else if (saturatedPackArguments.size() < fn.typePackParams.size())
        {
            saturatedPackArguments.push_back(tp);
        }
    }

    size_t typesProvided = saturatedTypeArguments.size();
    size_t typesRequired = fn.typeParams.size();

    size_t packsProvided = saturatedPackArguments.size();
    size_t packsRequired = fn.typePackParams.size();

    // Extra types should be accumulated in extraTypes, not saturatedTypeArguments. Extra
    // packs will be accumulated in saturatedPackArguments, so we don't have an
    // assertion for that.
    LUAU_ASSERT(typesProvided <= typesRequired);

    // If we didn't provide enough types, but we did provide a type pack, we
    // don't want to use defaults. The rationale for this is that if the user
    // provides a pack but doesn't provide enough types, we want to report an
    // error, rather than simply using the default saturatedTypeArguments, if they exist. If
    // they did provide enough types, but not enough packs, we of course want to
    // use the default packs.
    bool needsDefaults = (typesProvided < typesRequired && packsProvided == 0) || (typesProvided == typesRequired && packsProvided < packsRequired);

    if (needsDefaults)
    {
        // Default types can reference earlier types. It's legal to write
        // something like
        // type T<A, B = A> = (A, B) -> number
        // and we need to respect that. We use an ApplyTypeFunction for this.
        ApplyTypeFunction atf{arena};

        for (size_t i = 0; i < typesProvided; ++i)
            atf.typeArguments[fn.typeParams[i].ty] = saturatedTypeArguments[i];

        for (size_t i = typesProvided; i < typesRequired; ++i)
        {
            TypeId defaultTy = fn.typeParams[i].defaultValue.value_or(nullptr);

            // We will fill this in with the error type later.
            if (!defaultTy)
                break;

            TypeId instantiatedDefault = atf.substitute(defaultTy).value_or(builtinTypes->errorType);
            atf.typeArguments[fn.typeParams[i].ty] = instantiatedDefault;
            saturatedTypeArguments.push_back(instantiatedDefault);
        }

        for (size_t i = 0; i < packsProvided; ++i)
        {
            atf.typePackArguments[fn.typePackParams[i].tp] = saturatedPackArguments[i];
        }

        for (size_t i = packsProvided; i < packsRequired; ++i)
        {
            TypePackId defaultTp = fn.typePackParams[i].defaultValue.value_or(nullptr);

            // We will fill this in with the error type pack later.
            if (!defaultTp)
                break;

            TypePackId instantiatedDefault = atf.substitute(defaultTp).value_or(builtinTypes->errorTypePack);
            atf.typePackArguments[fn.typePackParams[i].tp] = instantiatedDefault;
            saturatedPackArguments.push_back(instantiatedDefault);
        }
    }

    // If we didn't create an extra type pack from overflowing parameter packs,
    // and we're still missing a type pack, plug in an empty type pack as the
    // value of the empty packs.
    if (extraTypes.empty() && saturatedPackArguments.size() + 1 == fn.typePackParams.size())
    {
        saturatedPackArguments.push_back(arena->addTypePack({}));
    }

    // We need to have _something_ when we substitute the generic saturatedTypeArguments,
    // even if they're missing, so we use the error type as a filler.
    for (size_t i = saturatedTypeArguments.size(); i < typesRequired; ++i)
    {
        saturatedTypeArguments.push_back(builtinTypes->errorType);
    }

    for (size_t i = saturatedPackArguments.size(); i < packsRequired; ++i)
    {
        saturatedPackArguments.push_back(builtinTypes->errorTypePack);
    }

    for (TypeId& arg : saturatedTypeArguments)
        arg = follow(arg);

    for (TypePackId& pack : saturatedPackArguments)
        pack = follow(pack);

    // At this point, these two conditions should be true. If they aren't we
    // will run into access violations.
    LUAU_ASSERT(saturatedTypeArguments.size() == fn.typeParams.size());
    LUAU_ASSERT(saturatedPackArguments.size() == fn.typePackParams.size());

    return {saturatedTypeArguments, saturatedPackArguments};
}

bool InstantiationSignature::operator==(const InstantiationSignature& rhs) const
{
    return fn == rhs.fn && arguments == rhs.arguments && packArguments == rhs.packArguments;
}

size_t HashInstantiationSignature::operator()(const InstantiationSignature& signature) const
{
    size_t hash = std::hash<TypeId>{}(signature.fn.type);
    for (const GenericTypeDefinition& p : signature.fn.typeParams)
    {
        hash ^= (std::hash<TypeId>{}(p.ty) << 1);
    }

    for (const GenericTypePackDefinition& p : signature.fn.typePackParams)
    {
        hash ^= (std::hash<TypePackId>{}(p.tp) << 1);
    }

    for (const TypeId a : signature.arguments)
    {
        hash ^= (std::hash<TypeId>{}(a) << 1);
    }

    for (const TypePackId a : signature.packArguments)
    {
        hash ^= (std::hash<TypePackId>{}(a) << 1);
    }

    return hash;
}

struct InstantiationQueuer : IterativeTypeVisitor
{
    ConstraintSolver* solver;
    NotNull<Scope> scope;
    Location location;

    explicit InstantiationQueuer(NotNull<Scope> scope, const Location& location, ConstraintSolver* solver)
        : IterativeTypeVisitor("InstantiationQueuer", /* skipBoundTypes */ true)
        , solver(solver)
        , scope(scope)
        , location(location)
    {
    }

    // Luwu: skip types that another module's solver made. That module finished solving, and this solver can't expand
    // or reduce its types. Upstream walks them on every call. On large imported types that walk dominated solving.
    // Persistent types are still walked: global definitions (the type function `types` library among them) hold
    // aliases that are expanded where they're used.
    bool isLocal(TypeId ty) const
    {
        return ty->owningArena == solver->arena || ty->persistent;
    }

    bool visit(TypeId ty) override
    {
        return isLocal(ty);
    }

    bool visit(TypeId ty, const PendingExpansionType& petv) override
    {
        if (!isLocal(ty))
            return false;

        if (FFlag::LuwuGenericNominals)
            solver->queueExpansion(ty, scope, location);
        else
            solver->pushConstraint(scope, location, TypeAliasExpansionConstraint{ty});
        return false;
    }

    bool visit(TypeId ty, const TypeFunctionInstanceType&) override
    {
        if (!isLocal(ty))
            return false;

        if (!solver->typeFunctionsToFinalize.contains(ty))
            solver->typeFunctionsToFinalize[ty] = solver->pushConstraint(scope, location, ReduceConstraint{ty});
        return true;
    }

    bool visit(TypeId ty, const ExternType& etv) override
    {
        // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an instantiation is walked through its type arguments, where a pending alias
        // reference can be. A class's template is not: its own references were queued when it was declared.
        if (FFlag::LuwuGenericNominals && etv.genericTemplate && etv.hasUnresolvedGenerics)
            return isLocal(ty);

        return false;
    }
};

struct InfiniteTypeFinder : IterativeTypeVisitor
{
    NotNull<ConstraintSolver> solver;
    const InstantiationSignature& signature;
    NotNull<Scope> scope;
    bool foundInfiniteType = false;
    // Luwu Classes (rfcs/classes): the reference that makes a generic class infinite, when
    // `signature.fn` is one (see isInfiniteSelfReference).
    std::optional<TypeId> infiniteSelfReference;

    explicit InfiniteTypeFinder(ConstraintSolver* solver, const InstantiationSignature& signature, NotNull<Scope> scope)
        : IterativeTypeVisitor("InfiniteTypeFinder", /* skipBoundTypes */ true)
        , solver(solver)
        , signature(signature)
        , scope(scope)
    {
    }

    bool visit(TypeId ty) override
    {
        return !foundInfiniteType;
    }

    bool visit(TypeId ty, const PendingExpansionType& petv) override
    {
        if (foundInfiniteType)
            return false;

        const std::optional<TypeFun> tf =
            petv.prefix ? scope->lookupImportedType(petv.prefix->value, petv.name.value) : scope->lookupType(petv.name.value);

        if (!tf)
            return true;

        // If `tf->type` is different from `signature.fn.type` then we
        // have two different type aliases.
        if (follow(tf->type) != follow(signature.fn.type))
            return true;

        if (isGenericNominalTemplate())
        {
            if (isInfiniteSelfReference(petv))
            {
                foundInfiniteType = true;
                infiniteSelfReference = ty;
                return false;
            }

            return true;
        }

        // We want to check that the arguments to this pending expansion
        // type are exactly the generic arguments provided.
        for (size_t i = 0; i < std::min(petv.typeArguments.size(), tf->typeParams.size()); ++i)
        {
            auto pendingTypeArg = follow(petv.typeArguments[i]);
            auto tfTypeParam = follow(tf->typeParams[i].ty);
            if (is<ErrorType>(pendingTypeArg) || is<ErrorType>(tfTypeParam))
                continue;

            if (pendingTypeArg != tfTypeParam)
            {
                foundInfiniteType = true;
                return false;
            }
        }

        // Ditto with packs.
        for (size_t i = 0; i < std::min(petv.packArguments.size(), tf->typePackParams.size()); ++i)
        {
            if (petv.packArguments[i] != tf->typePackParams[i].tp)
            {
                foundInfiniteType = true;
                return false;
            }
        }

        return false;
    }

    bool isGenericNominalTemplate() const
    {
        return FFlag::LuwuGenericNominals && get<ExternType>(follow(signature.fn.type));
    }

    // Luwu Classes (rfcs/classes): a class is nominal, so a reference to itself inside its own
    // body is only infinite when a type argument wraps one of the class's parameters (`A<{T}>`,
    // `A<A<T>>`): each instantiation then mentions a new one. `A<string>` and `Pair<B, A>` reach
    // finitely many instantiations and expand normally. Upstream rejects every self-reference with
    // different arguments, which is right for structural aliases.
    //
    // `petv` must be a reference to this class (`signature.fn`).
    bool isInfiniteSelfReference(const PendingExpansionType& petv) const
    {
        DenseHashSet<const void*> classParams{nullptr};
        for (const GenericTypeDefinition& param : signature.fn.typeParams)
            classParams.insert(follow(param.ty));
        for (const GenericTypePackDefinition& param : signature.fn.typePackParams)
            classParams.insert(follow(param.tp));

        for (TypeId arg : petv.typeArguments)
        {
            arg = follow(arg);
            bool wrapsClassParam = !classParams.contains(arg) && containsGeneric(arg, NotNull{&classParams});
            if (wrapsClassParam)
                return true;
        }

        for (TypePackId arg : petv.packArguments)
        {
            arg = follow(arg);
            bool wrapsClassParam = !classParams.contains(arg) && containsGeneric(arg, NotNull{&classParams});
            if (wrapsClassParam)
                return true;
        }

        return false;
    }

    bool visit(TypeId ty, const FunctionType& ftv) override
    {
        if (foundInfiniteType)
            return false;

        // A method that declares its own generics (e.g. `function map<To>(self): Option<To>`
        // on `extern type Option<T>`) is not eagerly expanded the way a table type alias body
        // is: `To` is bound fresh at each call site, not at Option's own definition. Without
        // this carve-out, this reference to `Option<To>` looks identical to the genuinely
        // infinite `type Foo<T> = { x: Foo<SomeOtherType> }` case, since `To != T`.
        if (FFlag::LuwuGenericNominals && (!ftv.generics.empty() || !ftv.genericPacks.empty()))
            return false;

        return true;
    }
};


ConstraintSolver::ConstraintSolver(
    NotNull<Normalizer> normalizer,
    NotNull<TypeFunctionRuntime> typeFunctionRuntime,
    ModulePtr module,
    NotNull<ModuleResolver> moduleResolver,
    std::vector<RequireCycle> requireCycles,
    DcrLogger* logger,
    NotNull<const DataFlowGraph> dfg,
    TypeCheckLimits limits,
    ConstraintSet constraintSet_,
    NotNull<ConstraintGraph> cgraph,
    NotNull<Subtyping> subtyping
)
    : arena(normalizer->arena)
    , builtinTypes(normalizer->builtinTypes)
    , normalizer(normalizer)
    , typeFunctionRuntime(typeFunctionRuntime)
    , constraintSet(std::move(constraintSet_))
    , constraints(borrowConstraints(FFlag::DebugLuauCyclicRequireTypeInference ? cgraph->constraints : constraintSet.constraints))
    , scopeToFunction(FFlag::DebugLuauCyclicRequireTypeInference ? NotNull{&cgraph->scopeToFunction} : NotNull{&constraintSet.scopeToFunction})
    , rootScope(constraintSet.rootScope)
    , module(std::move(module))
    , dfg(dfg)
    , solverConstraintLimit(FInt::LuauSolverConstraintLimit)
    , moduleResolver(moduleResolver)
    , requireCycles(std::move(requireCycles))
    , logger(logger)
    , limits(std::move(limits))
    , opts{/*exhaustive*/ true}
    , cgraph(cgraph)
    , subtyping(subtyping)
{
    initFreeTypeTracking();
}

ConstraintSolver::ConstraintSolver(
    NotNull<Normalizer> normalizer,
    NotNull<TypeFunctionRuntime> typeFunctionRuntime,
    NotNull<Scope> rootScope,
    std::vector<NotNull<Constraint>> constraints,
    NotNull<DenseHashMap<Scope*, TypeId>> scopeToFunction,
    ModulePtr module,
    NotNull<ModuleResolver> moduleResolver,
    std::vector<RequireCycle> requireCycles,
    DcrLogger* logger,
    NotNull<const DataFlowGraph> dfg,
    TypeCheckLimits limits,
    NotNull<ConstraintGraph> cgraph,
    NotNull<Subtyping> subtyping
)
    : arena(normalizer->arena)
    , builtinTypes(normalizer->builtinTypes)
    , normalizer(normalizer)
    , typeFunctionRuntime(typeFunctionRuntime)
    , constraintSet{rootScope}
    , constraints(std::move(constraints))
    , scopeToFunction(scopeToFunction)
    , rootScope(rootScope)
    , module(std::move(module))
    , dfg(dfg)
    , solverConstraintLimit(FInt::LuauSolverConstraintLimit)
    , moduleResolver(moduleResolver)
    , requireCycles(std::move(requireCycles))
    , logger(logger)
    , limits(std::move(limits))
    , opts{/*exhaustive*/ true}
    , cgraph(cgraph)
    , subtyping(subtyping)
{
    initFreeTypeTracking();
}

void ConstraintSolver::randomize(unsigned seed)
{
    if (unsolvedConstraints.empty())
        return;

    unsigned int rng = seed;

    for (size_t i = unsolvedConstraints.size() - 1; i > 0; --i)
    {
        // Fisher-Yates shuffle
        size_t j = rng % (i + 1);

        std::swap(unsolvedConstraints[i], unsolvedConstraints[j]);

        // LCG RNG, constants from Numerical Recipes
        // This may occasionally result in skewed shuffles due to distribution properties, but this is a debugging tool so it should be good enough
        rng = rng * 1664525 + 1013904223;
    }
}

void ConstraintSolver::run()
{
    LUAU_TIMETRACE_SCOPE("ConstraintSolver::run", "Typechecking");

    if (isDone())
        return;

    if (FFlag::DebugLuauLogSolver)
    {
        printf("Starting solver for module %s (%s)\n", module->humanReadableName.c_str(), module->name.c_str());
        dump(this, opts);
        printf("Bindings:\n");
        dumpBindings(rootScope, opts);
    }

    if (logger)
    {
        logger->captureInitialSolverState(rootScope, unsolvedConstraints);
    }

    // Free types that have no constraints at all can be generalized right away.
    // TODO CLI-206649: We can fold constraint set into constraint graph.
    TypeIds& freeTypesToProcess = FFlag::DebugLuauCyclicRequireTypeInference ? cgraph->freeTypes : constraintSet.freeTypes;
    for (TypeId ty : freeTypesToProcess)
    {
        if (!cgraph->hasUnsolvedDependencies(ty))
            generalizeOneType(ty);
    }
    freeTypesToProcess.clear();

    auto runSolverPass = [&](bool force)
    {
        bool progress = false;


        size_t i = 0;
        while (i < unsolvedConstraints.size())
        {
            NotNull<const Constraint> c = unsolvedConstraints[i];
            if (!force && cgraph->hasUnsolvedDependencies(c.get()))
            {
                i++;
                continue;
            }
            if (limits.finishTime && TimeTrace::getClock() > *limits.finishTime)
                throwTimeLimitError();
            if (limits.cancellationToken && limits.cancellationToken->requested())
                throwUserCancelError();

            // If we were _given_ a limit, and the current limit has hit zero, ]
            // then early exit from constraint solving.
            if (FInt::LuauSolverConstraintLimit > 0 && solverConstraintLimit == 0)
                break;

            std::string saveMe = FFlag::DebugLuauLogSolver ? toString(*c, opts) : std::string{};
            ConstraintStepSnapshot snapshot;

            if (logger)
            {
                snapshot = logger->prepareStepSnapshot(rootScope, c, force, unsolvedConstraints);
            }

            if (FFlag::DebugLuauAssertOnForcedConstraint)
                LUAU_ASSERT(!force);

            bool success = tryDispatch(c, force);

            progress |= success;

            if (success)
            {
                if (logger)
                    logger->commitStepSnapshot(snapshot);

                auto unblockResult = cgraph->unblockConstraint(c);

                // We need to handle the logger here.
                if (logger)
                    logger->popBlock(c);

                unsolvedConstraints.erase(unsolvedConstraints.begin() + ptrdiff_t(i));

                for (TypeId ty : unblockResult.types)
                {
                    if (!cgraph->hasUnsolvedDependencies(ty))
                    {
                        std::optional<GeneralizeStepSnapshot> snap;
                        if (logger)
                            snap = logger->prepareGeneralizationSnapshot(toString(ty), rootScope, unsolvedConstraints);

                        generalizeOneType(ty);

                        if (logger)
                        {
                            snap->after = toString(ty);
                            logger->commitStepSnapshot(std::move(*snap));
                        }

                        unblock(ty, Location{});
                    }
                }

                // TODO CLI-206534: We never eagerly generalize free type
                // packs. Maybe we should.
                if (FFlag::DebugLuauLogSolver)
                {
                    if (force)
                        printf("Force ");
                    printf("Dispatched\n\t%s\n", saveMe.c_str());

                    if (force)
                    {
                        cgraph->dumpBlocked(c, opts);
                    }

                    dump(this, opts);
                }
            }
            else
                ++i;

            if (force && success)
                return true;
        }

        return progress;
    };

    bool progress = false;
    do
    {
        progress = runSolverPass(false);
        if (!progress)
            progress = reduceRecursiveReturnsWithLowerBounds();
        if (!progress)
            progress |= runSolverPass(true);
    } while (progress);

    if (!unsolvedConstraints.empty())
        reportError(ConstraintSolvingIncompleteError{}, Location{});

    // After we have run all the constraints, type functions should be generalized
    // At this point, we can try to perform one final simplification to suss out
    // whether type functions are truly uninhabited or if they can reduce

    finalizeTypeFunctions();

    if (FFlag::DebugLuauLogSolver || FFlag::DebugLuauLogBindings)
        dumpBindings(rootScope, opts);

    if (logger)
    {
        logger->captureFinalSolverState(rootScope, unsolvedConstraints);
    }
}

// Luwu: a recursive call gives the function's inferred return values. `return fact(n - 1) * n` makes the return value
// `'r` hold `mul<'r, number>`, and the reduction and `'r` wait for each other. Once nothing else can make progress,
// `'r`'s lower bound holds what the function's other returns give (the `1` of `if n <= 1 then return 1 end`). The type
// function reduces with that. A function whose every return recurses has `never` there and returns `never`.
// Upstream never meets this because its first `return` binds the return pack to a concrete type. When the recursive
// `return` comes first, upstream's function returns `never`.
bool ConstraintSolver::reduceRecursiveReturnsWithLowerBounds()
{
    bool unblocked = false;

    for (NotNull<const Constraint> c : unsolvedConstraints)
    {
        const ReduceConstraint* reduce = get<ReduceConstraint>(*c);
        if (!reduce)
            continue;

        TypeFunctionInstanceType* instance = getMutable<TypeFunctionInstanceType>(follow(reduce->ty));
        if (!instance)
            continue;

        for (TypeId& argument : instance->typeArguments)
        {
            TypeId slot = follow(argument);
            const FreeType* free = get<FreeType>(slot);
            if (!free || !inferredReturnSlots.contains(slot))
                continue;

            // A lower bound that leads back to this or another return slot gives the reduction nothing new. Taking it
            // would count as progress on every pass and keep the solver from ever stopping.
            TypeId bound = follow(free->lowerBound);
            DenseHashSet<TypeId> visited{nullptr};
            visited.insert(slot);
            while (const FreeType* boundFree = get<FreeType>(bound))
            {
                if (!inferredReturnSlots.contains(bound) || visited.contains(bound))
                    break;
                visited.insert(bound);
                bound = follow(boundFree->lowerBound);
            }

            const bool boundIsReturnSlot = get<FreeType>(bound) && inferredReturnSlots.contains(bound);
            if (boundIsReturnSlot)
                continue;

            argument = bound;
            cgraph->removeDependencyOf(slot, c.get());
            unblocked = true;
        }
    }

    return unblocked;
}

void ConstraintSolver::finalizeTypeFunctions()
{
    // At this point, we've generalized. Let's try to finish reducing as much as we can, we'll leave warning to the typechecker

    // Luwu: this loops over a copy because reducing a type function can add another one to the map.
    const InsertionOrderedMap<TypeId, const Constraint*> toFinalize = typeFunctionsToFinalize;
    for (const auto& [t, constraint] : toFinalize)
    {
        TypeId ty = follow(t);
        if (get<TypeFunctionInstanceType>(ty))
        {
            TypeFunctionContext context{NotNull{this}, constraint->scope, NotNull{constraint}, subtyping};
            FunctionGraphReductionResult result = reduceTypeFunctions(t, constraint->location, NotNull{&context}, true);

            for (TypeId r : result.reducedTypes)
                unblock(r, constraint->location);
            for (TypePackId r : result.reducedPacks)
                unblock(r, constraint->location);
        }
    }
}

bool ConstraintSolver::isDone() const
{
    return unsolvedConstraints.empty();
}

struct TypeSearcher : TypeVisitor
{
    TypeId needle;
    Polarity current = Polarity::Positive;

    size_t count = 0;
    Polarity result = Polarity::None;

    explicit TypeSearcher(TypeId needle)
        : TypeSearcher(needle, Polarity::Positive)
    {
    }

    explicit TypeSearcher(TypeId needle, Polarity initialPolarity)
        : TypeVisitor("TypeSearcher", /* skipBoundTypes */ true)
        , needle(needle)
        , current(initialPolarity)
    {
    }

    bool visit(TypeId ty) override
    {
        if (ty == needle)
        {
            ++count;
            result = Polarity(size_t(result) | size_t(current));
        }

        return true;
    }

    void flip()
    {
        switch (current)
        {
        case Polarity::Positive:
            current = Polarity::Negative;
            break;
        case Polarity::Negative:
            current = Polarity::Positive;
            break;
        default:
            break;
        }
    }

    bool visit(TypeId ty, const FunctionType& ft) override
    {
        flip();
        traverse(ft.argTypes);

        flip();
        traverse(ft.retTypes);

        return false;
    }

    // bool visit(TypeId ty, const TableType& tt) override
    // {

    // }

    bool visit(TypeId ty, const ExternType&) override
    {
        return false;
    }
};

void ConstraintSolver::initFreeTypeTracking()
{
    for (auto c : this->constraints)
    {
        unsolvedConstraints.emplace_back(c);
        NotNull<const Constraint> borrow{c.get()};

        auto [types, typePacks] = c->getMaybeMutatedTypes(arena);

        for (auto ty : types)
        {
            cgraph->addDependencyOf(borrow.get(), ty);
            if (FFlag::DebugLuauLogSolver)
                printf("Type %s depends on constraint %s\n", toString(ty, opts).c_str(), toString(*c, opts).c_str());
        }

        for (auto tp : typePacks)
        {
            cgraph->addDependencyOf(borrow.get(), tp);
            if (FFlag::DebugLuauLogSolver)
                printf("Type pack %s depends on constraint %s\n", toString(tp, opts).c_str(), toString(*c, opts).c_str());
        }
    }
}

namespace
{

std::optional<TypeId> resolvePrimitiveLiteral(const FreeType& ft)
{
    if (!ft.primitiveType)
        return std::nullopt;

    TypeId bindTo = *ft.primitiveType;
    LUAU_ASSERT(is<PrimitiveType>(bindTo));
    TypeId upper = follow(ft.upperBound);

    if (upper != bindTo && maybeSingleton(upper))
        return follow(ft.lowerBound);

    return bindTo;
}

} // namespace


void ConstraintSolver::generalizeOneType(TypeId ty)
{
    ty = follow(ty);
    const FreeType* freeTy = get<FreeType>(ty);

    std::string saveme = FFlag::DebugLuauLogSolver ? toString(ty, opts) : "[FFlag::DebugLuauLogSolver Off]";

    // Some constraints (like prim) will also replace a free type with something
    // concrete. If so, our work is already done.
    if (!freeTy)
        return;

    if (FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
    {
        if (auto bindTo = resolvePrimitiveLiteral(*freeTy); bindTo && ty != *bindTo)
        {
            emplaceType<BoundType>(asMutable(ty), *bindTo);

            if (FFlag::DebugLuauLogSolver)
                printf("Eagerly generalized literal %s (now %s)\n", saveme.c_str(), toString(ty, opts).c_str());

            return;
        }
    }

    TypeId* functionType = scopeToFunction->find(freeTy->scope);
    if (!functionType)
        return;

    std::optional<TypeId> resultTy = generalize(arena, builtinTypes, NotNull{freeTy->scope}, generalizedTypes, *functionType, ty);

    if (FFlag::DebugLuauLogSolver)
    {
        printf(
            "Eagerly generalized %s (now %s)\n\tin function %s\n",
            saveme.c_str(),
            toString(ty, opts).c_str(),
            toString(resultTy.value_or(*functionType), opts).c_str()
        );
    }
}

void ConstraintSolver::bind(NotNull<const Constraint> constraint, TypeId ty, TypeId boundTo)
{
    LUAU_ASSERT(get<BlockedType>(ty) || get<FreeType>(ty) || get<PendingExpansionType>(ty));
    LUAU_ASSERT(canMutate(ty, constraint));

    boundTo = follow(boundTo);

    // This follow shouldn't be needed, but if for some reason we end up
    // with a bound type, we want to also follow it when doing this
    // occurence check.
    if (follow(ty) == boundTo)
    {
        auto freshTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        emplaceType<BoundType>(asMutable(ty), freshTy);
        trackInteriorFreeType(constraint->scope, freshTy);
        unblock(ty, constraint->location);
        return;
    }

    emplaceType<BoundType>(asMutable(ty), boundTo);

    unblock(ty, constraint->location);
}

void ConstraintSolver::bind(NotNull<const Constraint> constraint, TypePackId tp, TypePackId boundTo)
{
    LUAU_ASSERT(get<BlockedTypePack>(tp) || get<FreeTypePack>(tp));
    LUAU_ASSERT(canMutate(tp, constraint));

    boundTo = follow(boundTo);
    LUAU_ASSERT(tp != boundTo);

    if (occursCheck(tp, boundTo) == OccursCheckResult::Fail)
    {
        reportError(InternalError{"Attempted to create a type pack cycle"}, constraint->location);
        emplaceTypePack<BoundTypePack>(asMutable(tp), builtinTypes->errorTypePack);
    }
    else
    {
        emplaceTypePack<BoundTypePack>(asMutable(tp), boundTo);
    }

    unblock(tp, constraint->location);
}

bool ConstraintSolver::tryDispatch(NotNull<const Constraint> constraint, bool force)
{

    LUAU_ASSERT(force || !cgraph->hasUnsolvedDependencies(constraint.get()));
    bool success = false;

    if (auto sc = get<SubtypeConstraint>(*constraint))
        success = tryDispatch(*sc, constraint);
    else if (auto psc = get<PackSubtypeConstraint>(*constraint))
        success = tryDispatch(*psc, constraint);
    else if (auto gc = get<GeneralizationConstraint>(*constraint))
        success = tryDispatch(*gc, constraint);
    else if (auto ic = get<IterableConstraint>(*constraint))
        success = tryDispatch(*ic, constraint, force);
    else if (auto nc = get<NameConstraint>(*constraint))
        success = tryDispatch(*nc, constraint);
    else if (auto taec = get<TypeAliasExpansionConstraint>(*constraint))
        success = tryDispatch(*taec, constraint, force);
    else if (auto fcc = get<FunctionCallConstraint>(*constraint))
        success = tryDispatch(*fcc, constraint, force);
    else if (auto fcc = get<FunctionCheckConstraint>(*constraint))
        success = tryDispatch(*fcc, constraint, force);
    else if (auto fcc = get<DEPRECATED_PrimitiveTypeConstraint>(*constraint); !FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier && fcc)
    {
        success = DEPRECATED_tryDispatch(*fcc, constraint);
    }
    else if (auto hpc = get<HasPropConstraint>(*constraint))
        success = tryDispatch(*hpc, constraint);
    else if (auto spc = get<HasIndexerConstraint>(*constraint))
        success = tryDispatch(*spc, constraint);
    else if (auto uc = get<AssignPropConstraint>(*constraint))
        success = tryDispatch(*uc, constraint);
    else if (auto uc = get<AssignIndexConstraint>(*constraint))
        success = tryDispatch(*uc, constraint);
    else if (auto pc = get<PushConstraint>(*constraint))
        success = tryDispatch(*pc, constraint);
    else if (auto uc = get<UnpackConstraint>(*constraint))
        success = tryDispatch(*uc, constraint);
    else if (auto rc = get<ReduceConstraint>(*constraint))
        success = tryDispatch(*rc, constraint, force);
    else if (auto rpc = get<ReducePackConstraint>(*constraint))
        success = tryDispatch(*rpc, constraint, force);
    else if (auto eqc = get<EqualityConstraint>(*constraint))
        success = tryDispatch(*eqc, constraint);
    else if (auto sc = get<SimplifyConstraint>(*constraint))
        success = tryDispatch(*sc, constraint, force);
    else if (auto pftc = get<PushFunctionTypeConstraint>(*constraint))
        success = tryDispatch(*pftc, constraint);
    else if (auto esgc = get<TypeInstantiationConstraint>(*constraint))
        success = tryDispatch(*esgc, constraint);
    else if (auto ptc = get<PushTypeConstraint>(*constraint))
        success = tryDispatch(*ptc, constraint, force);
    else if (auto inpc = get<InstantiateNominalPropConstraint>(*constraint))
        success = tryDispatch(*inpc, constraint, force);
    else if (auto dvc = get<DefaultValueConstraint>(*constraint))
        success = tryDispatch(*dvc, constraint, force);
    else
        LUAU_ASSERT(false);

    return success;
}

bool ConstraintSolver::tryDispatch(const SubtypeConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.subType))
        return block(c.subType, constraint);
    else if (isBlocked(c.superType))
        return block(c.superType, constraint);

    unify(constraint, c.subType, c.superType);

    return true;
}

bool ConstraintSolver::tryDispatch(const PackSubtypeConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.subPack))
        return block(c.subPack, constraint);
    else if (isBlocked(c.superPack))
        return block(c.superPack, constraint);

    if (c.inferredReturn)
    {
        size_t firstPushed = unsolvedConstraints.size();
        bool dispatched = dispatchInferredReturn(c, constraint);
        blockReturnSlotsOnPushedConstraints(c.superPack, firstPushed);
        return dispatched;
    }

    unify(constraint, c.subPack, c.superPack);

    return true;
}

// Luwu: a function with no return annotation returns what its `return` statements give, joined value by value:
// `return i` and `return nil` make `number?`. Upstream binds the free return pack to the first `return` that dispatches
// and dispatches the returns in source order. The first `return` decides the type there, and every other one has to
// match it. Here the pack holds one free type per value. The first `return` to dispatch makes the pack, a `return` with
// more values adds to it, and every `return` widens the free types like any lower bound. An expected type (a lambda
// passed to a call, a method of an annotated table) binds the pack before any `return` dispatches and decides the type
// as it does upstream.
bool ConstraintSolver::dispatchInferredReturn(const PackSubtypeConstraint& c, NotNull<const Constraint> constraint)
{
    TypePackId returnPack = follow(c.superPack);

    // The pack starts with no values. Each `return` adds the slots it needs.
    if (const FreeTypePack* free = get<FreeTypePack>(returnPack))
    {
        TypePackId slotPack = arena->addTypePack(TypePack{});
        bind(constraint, returnPack, slotPack);
        module->inferredReturnPacks.insert(slotPack);
        inferredReturns[slotPack] = InferredReturn{free->scope};
        returnPack = slotPack;
    }

    InferredReturn* inferred = inferredReturns.find(returnPack);
    TypePack* slots = getMutable<TypePack>(returnPack);
    if (!inferred || !slots)
    {
        unify(constraint, c.subPack, c.superPack);
        return true;
    }

    auto [values, valuesTail] = flatten(c.subPack);
    const VariadicTypePack* variadic = valuesTail ? get<VariadicTypePack>(follow(*valuesTail)) : nullptr;

    // A generic or free pack at the end gives a number of values known only later. It goes to a tail bound once, as
    // upstream binds the whole return pack.
    if (valuesTail && !variadic)
    {
        if (!slots->tail)
            slots->tail = arena->freshTypePack(inferred->scope, Polarity::Positive);
        unify(constraint, c.subPack, returnPack);
        inferred->fewestValues = std::min(inferred->fewestValues, values.size());
        return true;
    }

    // A `return` with more values than there are slots adds slots. A `return` that gave fewer values before gave `nil`
    // there, and one that ended in a variadic tail may have given one of its values.
    const VariadicTypePack* slotsTail = slots->tail ? get<VariadicTypePack>(follow(*slots->tail)) : nullptr;
    while (slots->head.size() < values.size())
    {
        TypeId slot = freshReturnSlot(inferred->scope);
        if (inferred->fewestValues <= slots->head.size())
            unify(constraint, builtinTypes->nilType, slot);
        if (slotsTail)
            unify(constraint, slotsTail->ty, slot);
        slots->head.push_back(slot);
    }

    // Past its values, a `return` gives `nil`, or the values of its variadic tail.
    for (size_t i = 0; i < slots->head.size(); ++i)
    {
        if (i < values.size())
        {
            unify(constraint, values[i], slots->head[i]);
            continue;
        }

        unify(constraint, builtinTypes->nilType, slots->head[i]);
        if (variadic)
            unify(constraint, variadic->ty, slots->head[i]);
    }

    if (variadic)
    {
        if (!slots->tail)
            slots->tail = arena->addTypePack(VariadicTypePack{freshReturnSlot(inferred->scope)});

        if (const VariadicTypePack* tail = get<VariadicTypePack>(follow(*slots->tail)))
            unify(constraint, variadic->ty, tail->ty);
        else
            unify(constraint, *valuesTail, *slots->tail);
    }

    inferred->fewestValues = std::min(inferred->fewestValues, values.size());
    return true;
}

TypeId ConstraintSolver::freshReturnSlot(Scope* scope)
{
    TypeId slot = freshType(arena, builtinTypes, scope, Polarity::Positive);
    inferredReturnSlots.insert(slot);
    return slot;
}

// Luwu: the constraints a `return` pushed (`C <: 'r`, for a value still being solved) give its return slots their
// bounds, but the constraint graph doesn't know that: the slots are made while solving. Without the dependency, a slot is
// generalized when another `return` finishes, with none of the bounds those constraints were about to give it, and the
// function returns `unknown` (a static method whose recursive `return C.f()` dispatches first).
void ConstraintSolver::blockReturnSlotsOnPushedConstraints(TypePackId returnPack, size_t firstPushed)
{
    const TypePack* slots = get<TypePack>(follow(returnPack));
    if (!slots)
        return;

    for (size_t i = firstPushed; i < unsolvedConstraints.size(); ++i)
    {
        for (TypeId slot : slots->head)
        {
            slot = follow(slot);
            if (get<FreeType>(slot) && inferredReturnSlots.contains(slot))
                cgraph->addDependencyOf(unsolvedConstraints[i].get(), slot);
        }
    }
}

// Luwu: a free tail no `return` filled is empty. Generalized as it is, it would be `...unknown`.
void ConstraintSolver::finishInferredReturn(NotNull<const Constraint> constraint, TypeId functionTy)
{
    const FunctionType* fn = get<FunctionType>(follow(functionTy));
    if (!fn)
        return;

    TypePackId returnPack = follow(fn->retTypes);
    const TypePack* slots = get<TypePack>(returnPack);
    if (!slots || !slots->tail || !inferredReturns.find(returnPack))
        return;

    TypePackId tail = follow(*slots->tail);
    if (get<FreeTypePack>(tail))
        bind(constraint, tail, builtinTypes->emptyTypePack);
}

// Luwu Classes (rfcs/classes): a generic class's method as read through the class value, where
// nothing instantiates the class's generics, so the method is generic over them itself.
TypeId ConstraintSolver::quantifyOverClassGenerics(TypeId methodTy, const GeneralizationConstraint& c)
{
    const FunctionType* ftv = get<FunctionType>(methodTy);
    if (!ftv)
        return methodTy;

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): after the method's own, so explicit type arguments
    // (`Box.with<<number>>(1)` for `function with<N>(v: N)`) still go to the generics written in its signature
    FunctionType quantified = *ftv;
    quantified.generics.insert(quantified.generics.end(), c.classGenerics.begin(), c.classGenerics.end());
    quantified.genericPacks.insert(quantified.genericPacks.end(), c.classGenericPacks.begin(), c.classGenericPacks.end());
    return arena->addType(std::move(quantified));
}

bool ConstraintSolver::tryDispatch(const GeneralizationConstraint& c, NotNull<const Constraint> constraint)
{
    TypeId generalizedType = follow(c.generalizedType);

    if (isBlocked(c.sourceType))
        return block(c.sourceType, constraint);
    else if (get<PendingExpansionType>(generalizedType))
        return block(generalizedType, constraint);

    finishInferredReturn(constraint, c.sourceType);

    std::optional<TypeId> generalizedTy = generalize(NotNull{arena}, builtinTypes, constraint->scope, generalizedTypes, c.sourceType);
    if (!generalizedTy)
        reportError(CodeTooComplex{}, constraint->location);

    if (generalizedTy)
    {
        pruneUnnecessaryGenerics(arena, builtinTypes, constraint->scope, generalizedTypes, *generalizedTy);
        if (get<BlockedType>(generalizedType))
            bind(constraint, generalizedType, *generalizedTy);
        else
            unify(constraint, generalizedType, *generalizedTy);

        if (FunctionType* fty = getMutable<FunctionType>(follow(generalizedType)))
        {
            if (c.hasDeprecatedAttribute)
            {
                fty->isDeprecatedFunction = true;
                fty->deprecatedInfo = std::make_shared<AstAttr::DeprecatedInfo>(c.deprecatedInfo);
            }

            // Luwu: `@nodiscard`
            if (c.hasNodiscardAttribute)
            {
                fty->isNodiscard = true;
                fty->nodiscardReason = c.nodiscardReason;
            }
        }

        if (c.classValueMethodType)
            bind(constraint, *c.classValueMethodType, quantifyOverClassGenerics(follow(generalizedType), c));

        const FunctionType* create = c.traitCallType ? get<FunctionType>(follow(generalizedType)) : nullptr;
        FunctionType* traitCall = create ? getMutable<FunctionType>(follow(*c.traitCallType)) : nullptr;
        if (traitCall)
        {
            traitCall->generics = create->generics;
            traitCall->genericPacks = create->genericPacks;
        }
    }
    else
    {
        reportError(CodeTooComplex{}, constraint->location);
        bind(constraint, c.generalizedType, builtinTypes->errorType);
        if (c.classValueMethodType)
            bind(constraint, *c.classValueMethodType, builtinTypes->errorType);
    }

    // We check if this member is initialized and then access it, but
    // clang-tidy doesn't understand this is safe.
    if (constraint->scope->interiorFreeTypes)
    {
        for (TypeId ty : *constraint->scope->interiorFreeTypes) // NOLINT(bugprone-unchecked-optional-access)
        {
            ty = follow(ty);
            if (auto freeTy = get<FreeType>(ty))
            {
                GeneralizationParams<TypeId> params;
                params.foundOutsideFunctions = true;
                params.useCount = 1;
                params.polarity = freeTy->polarity;
                GeneralizationResult<TypeId> res = generalizeType(arena, builtinTypes, constraint->scope, ty, params);
                if (res.resourceLimitsExceeded)
                    reportError(CodeTooComplex{}, constraint->scope->location); // FIXME: We don't have a very good location for this.
            }
            else if (get<TableType>(ty))
                sealTable(constraint->scope, ty);

            unblock(ty, constraint->location);
        }
    }

    if (constraint->scope->interiorFreeTypePacks)
    {
        for (TypePackId tp : *constraint->scope->interiorFreeTypePacks) // NOLINT(bugprone-unchecked-optional-access)
        {
            tp = follow(tp);
            if (auto freeTp = get<FreeTypePack>(tp))
            {
                GeneralizationParams<TypePackId> params;
                params.foundOutsideFunctions = true;
                params.useCount = 1;
                params.polarity = freeTp->polarity;
                LUAU_ASSERT(isKnown(params.polarity));
                generalizeTypePack(arena, builtinTypes, constraint->scope, tp, params);
            }
        }
    }

    if (c.noGenerics)
    {
        if (auto ft = getMutable<FunctionType>(c.sourceType))
        {
            for (TypeId gen : ft->generics)
                asMutable(gen)->ty.emplace<BoundType>(builtinTypes->unknownType);
            ft->generics.clear();

            for (TypePackId gen : ft->genericPacks)
                asMutable(gen)->ty.emplace<BoundTypePack>(builtinTypes->unknownTypePack);
            ft->genericPacks.clear();
        }
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const IterableConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    /*
     * for .. in loops can play out in a bunch of different ways depending on
     * the shape of iteratee.
     *
     * iteratee might be:
     *  * (nextFn)
     *  * (nextFn, table)
     *  * (nextFn, table, firstIndex)
     *  * table with a metatable and __index
     *  * table with a metatable and __call but no __index (if the metatable has
     *    both, __index takes precedence)
     *  * table with an indexer but no __index or __call (or no metatable)
     *
     * To dispatch this constraint, we need first to know enough about iteratee
     * to figure out which of the above shapes we are actually working with.
     *
     * If `force` is true and we still do not know, we must flag a warning. Type
     * functions are the fix for this.
     *
     * Since we need to know all of this stuff about the types of the iteratee,
     * we have no choice but for ConstraintSolver to also be the thing that
     * applies constraints to the types of the iterators.
     */

    auto block_ = [&](auto&& t)
    {
        if (force)
        {
            // If we haven't figured out the type of the iteratee by now,
            // there's nothing we can do.
            return true;
        }

        block(t, constraint);
        return false;
    };

    TypePack iterator = extendTypePack(*arena, builtinTypes, c.iterator, 3);
    if (iterator.head.size() < 3 && iterator.tail && isBlocked(*iterator.tail))
        return block_(*iterator.tail);

    {
        bool blocked = false;
        for (TypeId t : iterator.head)
        {
            if (isBlocked(t))
            {
                block(t, constraint);
                blocked = true;
            }
        }

        if (blocked)
            return false;
    }

    if (0 == iterator.head.size())
    {
        for (TypeId ty : c.variables)
            bind(constraint, ty, builtinTypes->errorType);
        return true;
    }

    TypeId nextTy = follow(iterator.head[0]);
    if (get<FreeType>(nextTy))
    {
        TypeId keyTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        TypeId valueTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        trackInteriorFreeType(constraint->scope, keyTy);
        trackInteriorFreeType(constraint->scope, valueTy);
        TypeId tableTy =
            arena->addType(TableType{TableType::Props{}, TableIndexer{keyTy, valueTy}, TypeLevel{}, constraint->scope, TableState::Free});

        trackInteriorFreeType(constraint->scope, tableTy);

        unify(constraint, nextTy, tableTy);

        auto it = begin(c.variables);
        auto endIt = end(c.variables);

        if (it != endIt)
        {
            bind(constraint, *it, keyTy);
            ++it;
        }
        if (it != endIt)
        {
            bind(constraint, *it, valueTy);
            ++it;
        }

        while (it != endIt)
        {
            bind(constraint, *it, builtinTypes->nilType);
            ++it;
        }

        return true;
    }

    if (get<FunctionType>(nextTy))
    {
        TypeId tableTy = builtinTypes->nilType;
        if (iterator.head.size() >= 2)
            tableTy = iterator.head[1];

        return tryDispatchIterableFunction(nextTy, tableTy, c, constraint);
    }

    else
        return tryDispatchIterableTable(iterator.head[0], c, constraint, force);

    return true;
}

bool ConstraintSolver::tryDispatch(const NameConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.namedType))
        return block(c.namedType, constraint);

    TypeId target = follow(c.namedType);

    if (target->persistent || target->owningArena != arena)
        return true;

    if (std::optional<TypeFun> tf = constraint->scope->lookupType(c.name))
    {
        // We check to see if this type alias violates the recursion restriction
        InstantiationSignature signature{
            *tf,
            c.typeParameters,
            c.typePackParameters,
        };

        InfiniteTypeFinder itf{this, signature, constraint->scope};
        itf.run(target);

        if (itf.foundInfiniteType)
        {
            constraint->scope->invalidTypeAliases[c.name] = constraint->location;
            if (get<BlockedType>(target) || get<FreeType>(target) || get<PendingExpansionType>(target))
                bind(constraint, target, builtinTypes->errorType);
            return true;
        }
    }

    if (TableType* ttv = getMutable<TableType>(target))
    {
        if (c.synthetic && !ttv->name)
            ttv->syntheticName = c.name;
        else
        {
            ttv->name = c.name;
            ttv->instantiatedTypeParams = c.typeParameters;
            ttv->instantiatedTypePackParams = c.typePackParameters;
        }
    }
    else if (MetatableType* mtv = getMutable<MetatableType>(target))
        mtv->syntheticName = c.name;
    else if (UnionType* utv = getMutable<UnionType>(target))
    {
        if (c.synthetic && !utv->name)
            utv->syntheticName = c.name;
        else
        {
            utv->name = c.name;
            utv->instantiatedTypeParams = c.typeParameters;
            utv->instantiatedTypePackParams = c.typePackParameters;
        }
    }
    else if (IntersectionType* itv = getMutable<IntersectionType>(target))
    {
        if (c.synthetic && !itv->name)
            itv->syntheticName = c.name;
        else
        {
            itv->name = c.name;
            itv->instantiatedTypeParams = c.typeParameters;
            itv->instantiatedTypePackParams = c.typePackParameters;
        }
    }
    else if (FunctionType* ftv = getMutable<FunctionType>(target))
    {
        if (c.synthetic && !ftv->name)
            ftv->syntheticName = c.name;
        else
            ftv->name = c.name;
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const TypeAliasExpansionConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    const PendingExpansionType* petv = get<PendingExpansionType>(follow(c.target));
    if (!petv)
    {
        unblock(c.target, constraint->location); // TODO: do we need this? any re-entrancy?
        return true;
    }

    auto bindResult = [this, &c, constraint](TypeId result)
    {
        auto cTarget = follow(c.target);
        LUAU_ASSERT(get<PendingExpansionType>(cTarget));
        // We do this check here to ensure that we don't bind an alias to itself
        if (occursCheck(cTarget, result))
        {
            reportError(OccursCheckFailed{}, constraint->location);
            bind(constraint, cTarget, builtinTypes->errorType);
        }
        else
        {
            bind(constraint, cTarget, result);
        }
    };

    std::optional<TypeFun> tf = (petv->prefix) ? constraint->scope->lookupImportedType(petv->prefix->value, petv->name.value)
                                               : constraint->scope->lookupType(petv->name.value);

    if (!tf.has_value())
    {
        reportError(UnknownSymbol{petv->name.value, UnknownSymbol::Context::Type}, constraint->location);
        bindResult(builtinTypes->errorType);
        return true;
    }

    // Luwu try expressions: a function's return type that names an alias with a hint raises that hint, expanded with the
    // same arguments (ConstraintGenerator::returnErrorHint)
    if (petv->errorHint)
        tf = TypeFun{tf->typeParams, tf->typePackParams, tf->errorHint.value_or(builtinTypes->neverType), tf->definitionLocation};

    // Adding ReduceConstraint on type function for the constraint solver
    if (get<TypeFunctionInstanceType>(follow(tf->type)))
        pushConstraint(NotNull(constraint->scope.get()), constraint->location, ReduceConstraint{tf->type});

    // Due to how pending expansion types and TypeFun's are created
    // If this check passes, we have created a cyclic / corecursive type alias
    // of size 0
    TypeId lhs = follow(c.target);
    TypeId rhs = tf->type;
    if (occursCheck(lhs, rhs))
    {
        reportError(OccursCheckFailed{}, constraint->location);
        bindResult(builtinTypes->errorType);
        return true;
    }

    // If there are no parameters to the type function we can just use the type directly
    if (tf->typeParams.empty() && tf->typePackParams.empty())
    {
        bindResult(tf->type);
        return true;
    }

    auto [typeArguments, packArguments] = saturateArguments(arena, builtinTypes, *tf, petv->typeArguments, petv->packArguments);

    // If we're instantiating the type with its generic saturatedTypeArguments we are
    // performing the identity substitution. We can just short-circuit and bind
    // to the TypeFun's type.
    // Luwu: the check is shared with bindCachedExpansion, and follows the arguments where upstream compares them as is
    if (isIdentityInstantiation(*tf, typeArguments, packArguments))
    {
        bindResult(tf->type);
        return true;
    }

    InstantiationSignature signature{
        *tf,
        typeArguments,
        packArguments,
    };

    // If we use the same signature, we don't need to bother trying to
    // instantiate the alias again, since the instantiation should be
    // deterministic.
    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an alias's body gets an instantiation of its own (below)
    bool namesInstantiation = petv->aliasName && FFlag::LuwuGenericNominals && get<ExternType>(follow(tf->type));
    if (TypeId* cached = namesInstantiation ? nullptr : instantiatedAliases.find(signature))
    {
        bindResult(*cached);
        return true;
    }

    // In order to prevent infinite types from being expanded and causing us to
    // cycle infinitely, we need to scan the type function for cases where we
    // expand the same alias with different type saturatedTypeArguments. See
    // https://github.com/luau-lang/luau/pull/68 for the RFC responsible for
    // this. This is a little nicer than using a recursion limit because we can
    // catch the infinite expansion before actually trying to expand it.
    InfiniteTypeFinder itf{this, signature, constraint->scope};
    itf.run(tf->type);

    if (itf.foundInfiniteType)
    {
        // Luwu Classes (rfcs/classes): upstream reports a type alias's violation from the alias
        // statement (TypeChecker2, `invalidTypeAliases`); a class has no such statement to hang it on,
        // so the solver reports the reference that causes it. The expansion that ran into it gets the
        // error type, like a use of an invalid alias.
        if (itf.infiniteSelfReference)
            reportInfiniteSelfReference(*itf.infiniteSelfReference, follow(tf->type), constraint->location);

        bindResult(builtinTypes->errorType);
        constraint->scope->invalidTypeAliases[petv->name.value] = constraint->location;
        return true;
    }

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an instantiation of a generic class is its template plus these arguments. Its members
    // are built on first read, so nothing here copies them or waits for the template's to be solved: a read of a member
    // the template hasn't finished waits for that member alone (see lookupTableProp).
    if (FFlag::LuwuGenericNominals && get<ExternType>(follow(tf->type)))
    {
        std::vector<TypeId> copiedReferences;
        TypeId instantiation = instantiateGenericNominal(arena, tf->type, typeArguments, packArguments, copiedReferences);
        for (TypeId reference : copiedReferences)
            queueExpansion(reference, constraint->scope, constraint->location);

        // A type argument is resolved without being expanded (`Box<Box<string>>`'s `Box<string>`)
        InstantiationQueuer queuer{constraint->scope, constraint->location, this};
        for (TypeId argument : typeArguments)
            queuer.run(argument);
        for (TypePackId argument : packArguments)
            queuer.run(argument);

        // The body of `type Nums = Vec<number>` prints as `Nums`. Every other `Vec<number>` shares the cached instantiation,
        // so this one isn't cached.
        if (namesInstantiation)
            getMutable<ExternType>(instantiation)->aliasName = petv->aliasName;
        else
            instantiatedAliases[signature] = instantiation;
        bindResult(instantiation);
        return true;
    }

    // FIXME: this does not actually implement instantiation properly, it puts
    // the values into the _binders_ as well, which is a mess.
    // e.g. `<T...>(T...) -> T...` instantiated with `any` for `T...` becomes
    // `<any>(any) -> any`, where none of these things are _generics_.
    ApplyTypeFunction applyTypeFunction{arena};
    for (size_t i = 0; i < typeArguments.size(); ++i)
    {
        applyTypeFunction.typeArguments[tf->typeParams[i].ty] = typeArguments[i];
    }

    for (size_t i = 0; i < packArguments.size(); ++i)
    {
        applyTypeFunction.typePackArguments[tf->typePackParams[i].tp] = packArguments[i];
    }

    std::optional<TypeId> maybeInstantiated = applyTypeFunction.substitute(tf->type);
    // Note that ApplyTypeFunction::encounteredForwardedType is never set in
    // DCR, because we do not use free types for forward-declared generic
    // aliases.

    if (!maybeInstantiated.has_value())
    {
        // TODO (CLI-56761): Report an error unconditionally, not just under this flag.
        if (FFlag::LuwuGenericNominals)
            reportError(CodeTooComplex{}, constraint->location);
        bindResult(builtinTypes->errorType);
        return true;
    }

    TypeId instantiated = *maybeInstantiated;
    TypeId target = follow(instantiated);

    // The application is not recursive, so we need to queue up application of
    // any child type function instantiations within the result in order for it
    // to be complete.
    InstantiationQueuer queuer{constraint->scope, constraint->location, this};
    queuer.run(target);
    if (target->persistent || target->owningArena != arena)
    {
        bindResult(target);
        return true;
    }
    // Luwu try expressions: a hint isn't an instance of the alias, so it doesn't take the alias's name and arguments
    if (petv->errorHint)
    {
        bindResult(target);
        return true;
    }

    // Type function application will happily give us the exact same type if
    // there are e.g. generic saturatedTypeArguments that go unused.
    const TableType* tfTable = getTableType(tf->type);

    bool needsClone = follow(tf->type) == target || (tfTable != nullptr && tfTable == getTableType(target)) ||
                      std::any_of(
                          typeArguments.begin(),
                          typeArguments.end(),
                          [&](const auto& other)
                          {
                              return other == target;
                          }
                      );

    // Only tables have the properties we're trying to set.
    TableType* ttv = getMutableTableType(target);

    if (ttv)
    {
        if (needsClone)
        {
            if (get<MetatableType>(target))
            {
                CloneState cloneState{builtinTypes};
                instantiated = shallowClone(target, *arena.get(), cloneState, true);
                MetatableType* mtv = getMutable<MetatableType>(instantiated);
                mtv->table = shallowClone(mtv->table, *arena.get(), cloneState, true);
                ttv = getMutable<TableType>(mtv->table);
            }
            else if (get<TableType>(target))
            {
                CloneState cloneState{builtinTypes};
                instantiated = shallowClone(target, *arena.get(), cloneState, true);
                ttv = getMutable<TableType>(instantiated);
            }

            target = follow(instantiated);
        }

        // This is a new type - redefine the location.
        ttv->definitionLocation = constraint->location;
        ttv->definitionModuleName = module->name;

        ttv->instantiatedTypeParams = typeArguments;
        ttv->instantiatedTypePackParams = packArguments;

        // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the type arguments a table keeps for display are resolved without being expanded,
        // and a class member that holds one (`r: R<A<T>>`, where `type R<T> = { R<T> }` never uses `T`) is built only
        // once they are (see buildNominalMembers). Upstream leaves them unexpanded: nothing reads them but ToString.
        if (FFlag::LuwuGenericNominals)
        {
            for (TypeId argument : typeArguments)
                queuer.run(argument);
        }
    }

    bindResult(target);

    instantiatedAliases[signature] = target;

    return true;
}

// Luwu user-defined refinements: a generic function's refinement target with each of its generics that annotates a
// parameter replaced by that argument's type. `@[truthy(p, AsFile<T>)] function f<T>(p: T)` is how a type function gets
// to see the argument.
TypeId ConstraintSolver::instantiateTruthyRefinement(const FunctionType& fn, TypePackId arguments)
{
    TypeId target = fn.truthyRefinement->type;
    if (fn.generics.empty())
        return target;

    const auto& [params, paramsTail] = flatten(fn.argTypes);
    const auto& [args, argsTail] = flatten(arguments);

    ApplyTypeFunction applyTypeFunction{arena};
    for (size_t i = 0; i < params.size() && i < args.size(); ++i)
    {
        TypeId param = follow(params[i]);
        bool isOwnGeneric = get<GenericType>(param) && std::find(fn.generics.begin(), fn.generics.end(), param) != fn.generics.end();
        if (isOwnGeneric)
            applyTypeFunction.typeArguments[param] = args[i];
    }

    if (applyTypeFunction.typeArguments.empty())
        return target;

    return applyTypeFunction.substitute(target).value_or(target);
}

// Luwu user-defined refinements: the type a `@[truthy(param, Type)]` refines to, with its type functions reduced now. A
// refinement bound to a type function that is still unreduced is lost, so the call's own solving reduces it: its inputs
// are as solved as the call's arguments by then.
TypeId ConstraintSolver::reduceTruthyRefinement(TypeId target, NotNull<const Constraint> constraint)
{
    TypeFunctionContext context{NotNull{this}, constraint->scope, constraint, subtyping};
    FunctionGraphReductionResult result = reduceTypeFunctions(target, constraint->location, NotNull{&context}, /* force */ false);

    for (TypeId reduced : result.reducedTypes)
        unblock(reduced, constraint->location);
    for (TypePackId reduced : result.reducedPacks)
        unblock(reduced, constraint->location);

    return follow(target);
}

void ConstraintSolver::fillInDiscriminantTypes(
    NotNull<const Constraint> constraint,
    const FunctionCallConstraint& call,
    std::optional<size_t> oneWayArgument
)
{
    for (std::optional<TypeId> ty : call.discriminantTypes)
    {
        if (!ty)
            continue;

        if (isBlocked(*ty))
            // We bind any unused discriminants to the `*no-refine*` type indicating that it can be safely ignored.
            emplaceType<BoundType>(asMutable(follow(*ty)), builtinTypes->noRefineType);

        // We also need to unconditionally unblock these types, otherwise
        // you end up with funky looking "Blocked on *no-refine*."
        unblock(*ty, constraint->location);
    }

    // Luwu user-defined refinements: a falsy call refines each argument to the negation of its discriminant, as
    // upstream does, except the argument `@[truthy]` refines: a falsy result says nothing about it.
    for (size_t i = 0; i < call.negativeDiscriminantTypes.size(); ++i)
    {
        std::optional<TypeId> negative = call.negativeDiscriminantTypes[i];
        if (!negative)
            continue;

        if (isBlocked(*negative))
        {
            std::optional<TypeId> positive = i < call.discriminantTypes.size() ? call.discriminantTypes[i] : std::nullopt;
            TypeId refined = builtinTypes->noRefineType;
            // Luwu Tags (rfcs/tags.md): the value can still hold the tag another run of the declaration made
            const ExternType* tag = positive ? get<ExternType>(follow(*positive)) : nullptr;
            bool mayBeAnotherRuns = tag && tag->isNewEachRun;
            if (positive && oneWayArgument != i && !mayBeAnotherRuns)
                refined = arena->addType(NegationType{*positive});

            emplaceType<BoundType>(asMutable(follow(*negative)), refined);
        }

        unblock(*negative, constraint->location);
    }
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the nominal a function returns first, if it returns one
static const ExternType* returnedNominal(const FunctionType* ftv)
{
    if (!ftv)
        return nullptr;

    TypePackId retPack = follow(ftv->retTypes);
    auto it = begin(retPack);
    if (it == end(retPack))
        return nullptr;

    return get<ExternType>(follow(*it));
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): whether two nominals are the same generic class or extern type,
// whatever their type arguments: the same declaration (name and definition site) and arity
static bool namesSameNominal(const ExternType* a, const ExternType* b)
{
    return a && b && a->name == b->name && a->definitionModuleName == b->definitionModuleName &&
           a->definitionLocation == b->definitionLocation && a->instantiatedTypeParams.size() == b->instantiatedTypeParams.size() &&
           a->instantiatedTypePackParams.size() == b->instantiatedTypePackParams.size();
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): whether `ty` is a nominal with type arguments, a union with
// one, or an alias that isn't expanded yet and could be either
static bool mayNameGenericNominal(TypeId ty)
{
    ty = follow(ty);

    if (const UnionType* options = get<UnionType>(ty))
        return std::any_of(begin(options), end(options), mayNameGenericNominal);

    const ExternType* nominal = get<ExternType>(ty);
    return get<PendingExpansionType>(ty) || (nominal && !nominal->instantiatedTypeParams.empty());
}

void ConstraintSolver::expectArgumentCall(
    const AstExprCall* call,
    TypeId expectedType,
    NotNull<DenseHashSet<const void*>> calleeGenerics
)
{
    if (FFlag::LuwuGenericNominals && mayNameGenericNominal(expectedType) && !containsGeneric(expectedType, calleeGenerics))
        expectedArgumentCalls[call] = expectedType;
}

std::optional<TypeId> ConstraintSolver::expectedTypeOfCall(const AstExprCall* call, std::optional<TypeId> written) const
{
    if (written || !call)
        return written;

    const TypeId* expected = expectedArgumentCalls.find(call);
    return expected ? std::optional<TypeId>{*expected} : std::nullopt;
}

bool ConstraintSolver::blockOnExpectedNominal(TypeId expectedType, NotNull<const Constraint> constraint)
{
    expectedType = follow(expectedType);

    if (get<PendingExpansionType>(expectedType))
    {
        block(expectedType, constraint);
        return true;
    }

    bool blocked = false;

    if (const UnionType* options = get<UnionType>(expectedType))
    {
        for (TypeId option : options)
            blocked |= blockOnExpectedNominal(option, constraint);
    }
    else if (const ExternType* nominal = get<ExternType>(expectedType))
    {
        for (TypeId argument : nominal->instantiatedTypeParams)
        {
            if (get<PendingExpansionType>(follow(argument)))
            {
                block(argument, constraint);
                blocked = true;
            }
        }
    }

    return blocked;
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): whether `sub` fits in `super` for patchUnconstrainedGenericsFromExpectedType. A table
// literal's type is unsealed and its fields are read-write, which subtyping compares invariantly: `{ kind = "NotFound" }`
// would not fit `{ kind: "NotFound" | "Denied" }`. Nothing else refers to a fresh literal, so its fields are compared as
// read-only, nested literals included.
static bool fitsExpectedType(NotNull<Subtyping> subtyping, NotNull<Scope> scope, TypeId sub, TypeId super, int depth = 0)
{
    // A literal nested this deep is checked by plain subtyping, which only gets stricter
    constexpr int kMaxLiteralDepth = 16;

    sub = follow(sub);
    super = follow(super);

    const TableType* literal = get<TableType>(sub);
    const TableType* expected = get<TableType>(super);
    const bool isFreshLiteral = literal && literal->state == TableState::Unsealed && expected && depth < kMaxLiteralDepth;
    if (!isFreshLiteral)
        return subtyping->isSubtype(sub, super, scope).isSubtype;

    for (const auto& [name, prop] : literal->props)
    {
        auto expectedProp = expected->props.find(name);
        if (expectedProp == expected->props.end() || !prop.readTy || !expectedProp->second.readTy)
            return false;

        if (!fitsExpectedType(subtyping, scope, *prop.readTy, *expectedProp->second.readTy, depth + 1))
            return false;
    }

    // A field the literal leaves out must accept nil
    for (const auto& [name, expectedProp] : expected->props)
    {
        const bool missing = literal->props.find(name) == literal->props.end();
        if (missing && expectedProp.readTy && !subtyping->isSubtype(subtyping->builtinTypes->nilType, *expectedProp.readTy, scope).isSubtype)
            return false;
    }

    if (literal->indexer)
    {
        if (!expected->indexer)
            return false;

        if (!subtyping->isSubtype(literal->indexer->indexType, expected->indexer->indexType, scope).isSubtype)
            return false;

        if (!fitsExpectedType(subtyping, scope, literal->indexer->indexResultType, expected->indexer->indexResultType, depth + 1))
            return false;
    }

    return true;
}

static std::optional<TypeId> selectExpectedNominal(const FunctionType* ftv, TypeId expectedType);

// Argument matching alone often leaves a generic nominal type's type argument totally
// unconstrained (e.g. `E` in `function ok<T, E>(value: T): Result<T, E>` -- nothing about the
// call site's arguments says anything about `E`). Left alone, that generic defaults to
// `unknown` (see Instantiation2.cpp's `pickBound`), which then fails a subtype check against
// whatever the call site actually expected. If the call has a known expected type shaped like
// the same generic nominal type, and a given generic is otherwise completely unconstrained,
// prefer binding it directly to the expected type's corresponding argument instead of
// defaulting it -- this is the return-type-directed half of bidirectional inference that
// already exists for lambda arguments and table literals, extended to generic nominal types.
static void patchUnconstrainedGenericsFromExpectedType(
    TypeId overloadFn,
    TypeId expectedType,
    DenseHashMap<TypeId, TypeId>& genericSubstitutions,
    NotNull<Subtyping> subtyping,
    NotNull<Scope> scope
)
{
    // `Ok(nil)` returned as an `Ok<T?> | Err<E>` takes the union's `Ok<T?>`
    const FunctionType* overload = get<FunctionType>(overloadFn);
    std::optional<TypeId> expected = selectExpectedNominal(overload, expectedType);
    if (!expected)
        return;

    const ExternType* retEt = returnedNominal(overload);
    const ExternType* expectedEt = get<ExternType>(*expected);

    for (size_t i = 0; i < retEt->instantiatedTypeParams.size(); ++i)
    {
        TypeId param = follow(retEt->instantiatedTypeParams[i]);
        if (!get<GenericType>(param))
            continue;

        TypeId* subst = genericSubstitutions.find(param);
        if (!subst)
            continue;

        // The instantiation machinery (Instantiation2_DEPRECATED::clean in particular) asserts
        // that a generic's substitution entry is always a FreeType, so we pin its bounds rather
        // than replacing the entry outright -- that keeps the invariant intact while still
        // making `pickBound` (Instantiation2.cpp) resolve to the expected type.
        FreeType* ft = getMutable<FreeType>(follow(*subst));
        if (!ft)
            continue;

        // Only patch generics that argument matching left completely unconstrained; if
        // arguments already pinned a lower bound, trust that over the expected type.
        //
        // Widening a pinned bound to the expected type here is NOT sound: argument matching has
        // already run against the old bound by this point, so overriding it discards that check --
        // `Exception("hello")` against an annotated `Exception<number>` stops erroring entirely.
        // Making the expected type win has to happen before arguments are matched, not here.
        //
        // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a bound the arguments did pin still takes the expected type when it fits inside
        // it, which keeps the check. `Exception({ kind = "NotFound" })` against `Exception<Data>` pins `T` to the
        // literal's type, and a nominal's type arguments are invariant, so without this the call can never produce the
        // `Exception<Data>` the literal was written to make. A literal that doesn't fit `Data` gets its own type
        // and is reported against the annotation.
        TypeId expectedArg = expectedEt->instantiatedTypeParams[i];
        const bool unconstrained = is<NeverType>(follow(ft->lowerBound)) && is<UnknownType>(follow(ft->upperBound));
        if (!unconstrained)
        {
            const bool fitsBelow = fitsExpectedType(subtyping, scope, ft->lowerBound, expectedArg);
            const bool fitsAbove = subtyping->isSubtype(expectedArg, ft->upperBound, scope).isSubtype;
            if (!fitsBelow || !fitsAbove)
                continue;
        }

        ft->lowerBound = expectedArg;
        ft->upperBound = expectedArg;
    }
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a type argument of the nominal a call returns that nothing
// constrains takes the default its declaration gives it: `Box()` for `class Box<T = string>(value: T? = nil)` is a
// `Box<string>`, not a `Box<unknown>`. Runs after patchUnconstrainedGenericsFromExpectedType, so an expected type wins.
static void patchUnconstrainedGenericsFromDefaults(TypeId overloadFn, NotNull<Scope> scope, DenseHashMap<TypeId, TypeId>& genericSubstitutions)
{
    const ExternType* retEt = returnedNominal(get<FunctionType>(overloadFn));
    if (!retEt || retEt->instantiatedTypeParams.empty())
        return;

    // the declaration's own type parameters, which carry the defaults, found by the name it is declared under
    std::optional<TypeFun> declaration = scope->lookupType(retEt->name);
    const ExternType* declared = declaration ? get<ExternType>(follow(declaration->type)) : nullptr;
    bool sameDeclaration = declared && declared->definitionModuleName == retEt->definitionModuleName &&
                           declared->definitionLocation == retEt->definitionLocation && declared->root == retEt->root;
    if (!sameDeclaration || declaration->typeParams.size() != retEt->instantiatedTypeParams.size())
        return;

    for (size_t i = 0; i < retEt->instantiatedTypeParams.size(); ++i)
    {
        const std::optional<TypeId>& defaultValue = declaration->typeParams[i].defaultValue;
        TypeId param = follow(retEt->instantiatedTypeParams[i]);
        // a default naming another parameter (`U = T`) means that parameter's argument, which this doesn't resolve
        if (!defaultValue || get<GenericType>(follow(*defaultValue)) || !get<GenericType>(param))
            continue;

        TypeId* subst = genericSubstitutions.find(param);
        FreeType* ft = subst ? getMutable<FreeType>(follow(*subst)) : nullptr;
        if (!ft || !is<NeverType>(follow(ft->lowerBound)) || !is<UnknownType>(follow(ft->upperBound)))
            continue;

        // pinned rather than replaced, for the reason patchUnconstrainedGenericsFromExpectedType gives
        ft->lowerBound = *defaultValue;
        ft->upperBound = *defaultValue;
    }
}


// Luwu: the first type function in an argument the solver hasn't reduced yet (`Same<'a>` in `Box<Same<'a>>`)
struct PendingTypeFunctionFinder : TypeOnceVisitor
{
    NotNull<const ConstraintSolver> solver;
    std::optional<TypeId> found;

    explicit PendingTypeFunctionFinder(NotNull<const ConstraintSolver> solver)
        : TypeOnceVisitor("PendingTypeFunctionFinder", /* skipBoundTypes */ true)
        , solver(solver)
    {
    }

    bool visit(TypeId ty) override
    {
        return !found;
    }

    bool visit(TypeId ty, const TypeFunctionInstanceType&) override
    {
        if (solver->isBlocked(ty))
            found = ty;
        return false;
    }

    // Only an instantiation's type arguments relate it to a parameter. Walking a class's members would only cost time.
    bool visit(TypeId ty, const ExternType& etv) override
    {
        if (etv.genericTemplate)
        {
            for (TypeId argument : etv.instantiatedTypeParams)
                traverse(argument);
        }
        return false;
    }
};

bool ConstraintSolver::mustWaitForArgument(const FunctionType& callee, TypePackId arguments, bool force) const
{
    return !force && callee.magic && callee.magic->unfilledArgument(arguments);
}

std::optional<TypeId> ConstraintSolver::magicSignature(const FunctionType& callee, TypePackId arguments)
{
    if (!callee.magic)
        return std::nullopt;

    return callee.magic->signatureFor(NotNull{this}, arguments);
}

bool ConstraintSolver::tryDispatch(const FunctionCallConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId fn = follow(c.fn);
    TypePackId argsPack = follow(c.argsPack);
    TypePackId result = follow(c.result);

    if (isBlocked(fn))
        return block(c.fn, constraint);

    if (get<AnyType>(fn))
    {
        emplaceTypePack<BoundTypePack>(asMutable(c.result), builtinTypes->anyTypePack);
        unblock(c.result, constraint->location);
        fillInDiscriminantTypes(constraint, c);
        return true;
    }

    // if we're calling an error type, the result is an error type, and that's that.
    if (get<ErrorType>(fn))
    {
        bind(constraint, c.result, builtinTypes->errorTypePack);
        fillInDiscriminantTypes(constraint, c);
        return true;
    }

    if (get<NeverType>(fn))
    {
        bind(constraint, c.result, builtinTypes->neverTypePack);
        fillInDiscriminantTypes(constraint, c);
        return true;
    }

    auto [argsHead, argsTail] = flatten(argsPack);

    bool blocked = false;
    for (TypeId t : argsHead)
    {
        if (isBlocked(t))
        {
            block(t, constraint);
            blocked = true;
        }
    }

    if (argsTail && isBlocked(*argsTail))
    {
        block(*argsTail, constraint);
        blocked = true;
    }

    if (blocked)
        return false;

    // Luwu: a generic callee's type arguments are fixed from the arguments' types when the call is dispatched. One
    // still holding an unreduced type function (`Wrap(box)` with `box: Box<Same<'a>>`) would fix `T` before it says
    // anything, and `T` would come out `unknown`, so the call waits for it. Upstream dispatches the call anyway.
    const FunctionType* fnType = get<FunctionType>(fn);
    bool mayInstantiate = !fnType || !fnType->generics.empty() || !fnType->genericPacks.empty();
    if (mayInstantiate && !force)
    {
        PendingTypeFunctionFinder finder{NotNull{this}};
        for (TypeId t : argsHead)
            finder.traverse(t);

        if (finder.found)
            return block(*finder.found, constraint);
    }

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): whether an argument fits the expected type argument can't
    // be told from an alias that isn't expanded
    const std::optional<TypeId> expectedType = expectedTypeOfCall(c.callSite, c.expectedType);
    if (FFlag::LuwuGenericNominals && !force && expectedType && blockOnExpectedNominal(*expectedType, constraint))
        return false;

    auto collapse = [](const auto* t) -> std::optional<TypeId>
    {
        auto it = begin(t);
        auto endIt = end(t);

        if (it == endIt)
            return std::nullopt;

        TypeId fst = follow(*it);
        while (it != endIt)
        {
            if (follow(*it) != fst)
                return std::nullopt;
            ++it;
        }

        return fst;
    };

    // Sometimes the `fn` type is a union/intersection, but whose constituents are all the same pointer.
    if (auto ut = get<UnionType>(fn))
        fn = collapse(ut).value_or(fn);
    else if (auto it = get<IntersectionType>(fn))
        fn = collapse(it).value_or(fn);

    // Luwu: `v:m()` on a union whose members each have their own `m`, differing only in `self`
    if (c.callSite && c.callSite->self)
    {
        if (std::optional<TypeId> merged = mergeUnionMethods(builtinTypes, NotNull{arena}, fn))
            fn = *merged;
    }

    bool usedMagic = false;
    // Luwu user-defined refinements: the argument `@[truthy]` refines, if any
    std::optional<size_t> oneWayArgument;

    const FunctionType* ftv = get<FunctionType>(fn);
    if (ftv)
    {
        // Luwu: the solver retries an unblocked constraint on every pass. A write to a table never unblocks a blocked one.
        if (mustWaitForArgument(*ftv, argsPack, force))
            return false;

        if (std::optional<TypeId> signature = magicSignature(*ftv, argsPack))
        {
            fn = *signature;
            ftv = get<FunctionType>(fn);
        }

        if (ftv->magic && c.callSite)
        {
            usedMagic = ftv->magic->infer(MagicFunctionCallContext{NotNull{this}, constraint, NotNull{c.callSite}, c.argsPack, result});
            ftv->magic->refine(
                MagicRefinementContext{constraint->scope, c.callSite, c.discriminantTypes, NotNull{this}, argsPack, c.negativeDiscriminantTypes}
            );
        }

        // Luwu user-defined refinements: `@[truthy(param, Type)]` refines the argument for `param` when the call
        // returns a truthy value. `self` counts as a parameter, and a method call's receiver is its first discriminant,
        // so the index lines up for `obj:m()` and `Cls.m(obj)` alike.
        bool refinesArgument = FFlag::DebugLuwuUserDefinedRefinements && ftv->truthyRefinement &&
                               ftv->truthyRefinement->argIndex < c.discriminantTypes.size();
        if (refinesArgument)
        {
            std::optional<TypeId> discriminant = c.discriminantTypes[ftv->truthyRefinement->argIndex];
            oneWayArgument = ftv->truthyRefinement->argIndex;
            if (discriminant && isBlocked(*discriminant))
            {
                TypeId target = instantiateTruthyRefinement(*ftv, argsPack);
                emplaceType<BoundType>(asMutable(follow(*discriminant)), reduceTruthyRefinement(target, constraint));
            }
        }
    }

    if (!c.typeArguments.empty() || !c.typePackArguments.empty())
    {
        fn = instantiateFunctionType(c.fn, c.typeArguments, c.typePackArguments, constraint->scope, constraint->location);
    }

    fillInDiscriminantTypes(constraint, c, oneWayArgument);

    OverloadResolver resolver{
        builtinTypes,
        NotNull{arena},
        normalizer,
        typeFunctionRuntime,
        constraint->scope,
        NotNull{&iceReporter},
        NotNull{&limits},
        constraint->location
    };

    DenseHashSet<TypeId> uniqueTypes{nullptr};
    if (c.callSite)
        findUniqueTypes(NotNull{&uniqueTypes}, c.callSite->args, NotNull{&module->astTypes});

    TypeId overloadToUse = fn;

    // Luwu: a callee with one `__call` signature (a class, or a table with a single `__call`) has no overload to choose
    // either. Upstream resolves it like an overload set, which subtype-tests every argument against the parameters on
    // every call: a call passing a table literal to a wide record pays for all of its properties. Argument errors are
    // TypeChecker2's to report, as they are for a function type.
    std::optional<TypeId> onlyCallSignature;
    if (!is<FunctionType>(fn))
    {
        ErrorVec ignored;
        std::optional<TypeId> callMetamethod = findMetatableEntry(builtinTypes, ignored, fn, "__call", constraint->location);
        if (callMetamethod && is<FunctionType>(follow(*callMetamethod)))
            onlyCallSignature = follow(*callMetamethod);
    }

    if (onlyCallSignature)
    {
        overloadToUse = *onlyCallSignature;
        argsPack = arena->addTypePack(TypePack{{fn}, argsPack});
    }
    // If the function we have is already a function type, then there's no
    // point in trying to do overload selection: we're just wasting CPU.
    else if (!is<FunctionType>(fn))
    {
        auto res = resolver.resolveOverload(
            fn,
            argsPack,
            c.callSite ? c.callSite->func->location : Location{},
            NotNull{&uniqueTypes},
            /* useFreeTypeBounds */ true
        );

        // For now we never retry as it's prohibitively expensive.
        auto [overload, _constraints, _shouldRetry] = res.getUnambiguousOverload();

        if (overload)
        {
            // NOTE: We may need to enqueue constraints here.
            overloadToUse = *overload;
        }
        else
        {
            // If we fail to select an unambiguous overload then unify the
            // result with error and move on.
            bind(constraint, c.result, builtinTypes->errorTypePack);
            return true;
        }

        if (res.metamethods.contains(overloadToUse))
            argsPack = arena->addTypePack(TypePack{{fn}, argsPack});
    }


    TypePackId retTp = arena->freshTypePack(constraint->scope, Polarity::Positive);
    trackInteriorFreeTypePack(constraint->scope, retTp);

    TypeId inferredTy = arena->addType(FunctionType{TypeLevel{}, argsPack, retTp});

    Unifier2 u2{NotNull{arena}, builtinTypes, constraint->scope, NotNull{&iceReporter}};

    // TODO: This should probably use ConstraintSolver::unify
    const UnifyResult unifyResult = u2.unify(overloadToUse, inferredTy);

    for (TypeId freeTy : u2.newFreshTypes)
        trackInteriorFreeType(constraint->scope, freeTy);
    for (TypePackId freeTp : u2.newFreshTypePacks)
        trackInteriorFreeTypePack(constraint->scope, freeTp);

    if (FFlag::LuwuGenericNominals && expectedType)
        patchUnconstrainedGenericsFromExpectedType(overloadToUse, follow(*expectedType), u2.genericSubstitutions, subtyping, constraint->scope);

    if (FFlag::LuwuGenericNominals)
        patchUnconstrainedGenericsFromDefaults(overloadToUse, constraint->scope, u2.genericSubstitutions);

    if (!u2.genericSubstitutions.empty() || !u2.genericPackSubstitutions.empty())
    {
        // FIXME CLI-191965: Consider:
        //
        //  local tbl = {}
        //  for _ in 0..3 do
        //      table.insert(tbl, i)
        //  end
        //  return table.unpack(tbl)
        //
        // When we resolve the constraints for table.unpack, whose
        // type is `<T>( { T } ) -> ...T`, we may not end up with any
        // bounds for `T`. We will create an indexer on `tbl` but not
        // unify it with anything. This is incorrect, and causes
        // us to store a resolved overloaded type of
        // `( { unknown } ) -> ...unknown`, which errors in type checking.
        //
        // Our solution for now is, if there are no bounds on any
        // generics, we do not store the resolved overload.
        bool hasNonTrivialSubstitution = false;
        for (auto& [_, ty] : u2.genericSubstitutions)
            if (auto ft = get<FreeType>(ty))
                hasNonTrivialSubstitution |= !is<NeverType>(follow(ft->lowerBound)) || !is<UnknownType>(follow(ft->upperBound));

        // If we have generics we can bind *and*
        if (auto overloadAsFn = get<FunctionType>(overloadToUse); overloadAsFn && hasNonTrivialSubstitution)
        {
            CloneState cs{builtinTypes};
            // We want to clone persistent types here, for example if we try to instantiate
            // `table.insert`
            auto clonedTy = shallowClone(overloadToUse, *arena, cs, true);
            auto clonedFn = getMutable<FunctionType>(clonedTy);
            LUAU_ASSERT(clonedFn);
            clonedFn->generics.clear();
            clonedFn->genericPacks.clear();
            if (auto inst = instantiate2(
                    arena,
                    // Intentional copy, could be by reference.
                    std::move(u2.genericSubstitutions),
                    // Intentional copy, could be by reference.
                    std::move(u2.genericPackSubstitutions),
                    subtyping,
                    constraint->scope,
                    clonedTy
                ))
            {
                auto instantiatedFn = get<FunctionType>(inst);
                LUAU_ASSERT(instantiatedFn);
                overloadToUse = *inst;
                retTp = follow(instantiatedFn->retTypes);
            }
            else
            {
                reportError(CodeTooComplex{}, constraint->location);
                result = builtinTypes->errorTypePack;
            }
        }
        else
        {
            auto newRetTp = getApproximateReturnTypeForFunctionCall(overloadToUse).value_or(builtinTypes->errorTypePack);

            std::optional<TypePackId> subst = instantiate2(
                arena,
                std::move(u2.genericSubstitutions),
                std::move(u2.genericPackSubstitutions),
                subtyping,
                constraint->scope,
                newRetTp
            );

            if (subst)
                retTp = *subst;
            else
                reportError(CodeTooComplex{}, constraint->location);
        }
    }

    if (!usedMagic)
        bind(constraint, c.result, retTp);

    for (const auto& [expanded, additions] : u2.expandedFreeTypes)
    {
        for (TypeId addition : additions)
            upperBoundContributors[expanded].emplace_back(constraint->location, addition);
    }

    switch (unifyResult)
    {
    case UnifyResult::Ok:
        if (c.callSite)
        {
            // FIXME CLI-192090
            // For now, due to how bidirectional inference of function
            // arguments is implemented, magic functions rely on getting
            // the "inferred" type here.
            (*c.astOverloadResolvedTypes)[c.callSite] = usedMagic ? inferredTy : overloadToUse;
        }
        break;
    case UnifyResult::TooComplex:
        reportError(UnificationTooComplex{}, constraint->location);
        break;
    case UnifyResult::OccursCheckFailed:
        reportError(OccursCheckFailed{}, constraint->location);
        break;
    }

    InstantiationQueuer queuer{constraint->scope, constraint->location, this};
    queuer.run(overloadToUse);
    queuer.run(argsPack);
    queuer.run(result);

    return true;
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the option of `expectedType` that names the
// same generic nominal as `ftv` returns, if there is exactly one. `expectedType` may be a union: for
// example, a function declared `(): string | Exception<Info>` that returns `Exception(...)`. The single
// option naming that class is the one this call is expected to produce. More than one such option is
// ambiguous and yields nothing, and so does an expectation that names a different class.
//
// This is deliberately an identity check on the class itself (name + definition site + arity) and
// never looks at the type arguments: matching them is the caller's business, and pairing two
// unrelated nominals would be exactly the confusion nominality exists to prevent.
static std::optional<TypeId> selectExpectedNominal(const FunctionType* ftv, TypeId expectedType)
{
    const ExternType* retEt = returnedNominal(ftv);
    if (!retEt)
        return std::nullopt;


    expectedType = follow(expectedType);

    if (namesSameNominal(retEt, get<ExternType>(expectedType)))
        return expectedType;

    if (const UnionType* utv = get<UnionType>(expectedType))
    {
        std::optional<TypeId> found;
        for (TypeId option : utv)
        {
            option = follow(option);
            if (!namesSameNominal(retEt, get<ExternType>(option)))
                continue;

            if (found)
                return std::nullopt; // ambiguous
            found = option;
        }
        return found;
    }

    return std::nullopt;
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): pair each still-generic type parameter of
// the nominal `ftv` returns with the corresponding type argument of the expectation, for pushing into
// the call's arguments.
static void collectNominalGenericBindings(const FunctionType* ftv, TypeId expectedType, DenseHashMap<TypeId, TypeId>& bindings)
{
    std::optional<TypeId> expected = selectExpectedNominal(ftv, expectedType);
    if (!expected)
        return;

    const ExternType* retEt = returnedNominal(ftv);
    const ExternType* expectedEt = get<ExternType>(*expected);
    LUAU_ASSERT(retEt && expectedEt);

    for (size_t i = 0; i < retEt->instantiatedTypeParams.size(); ++i)
    {
        TypeId param = follow(retEt->instantiatedTypeParams[i]);
        if (get<GenericType>(param))
            bindings[param] = follow(expectedEt->instantiatedTypeParams[i]);
    }
}

bool ConstraintSolver::tryDispatch(const FunctionCheckConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId fn = follow(c.fn);
    const TypePackId argsPack = follow(c.argsPack);

    if (isBlocked(fn))
        return block(fn, constraint);

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the argument pack of `f(Box(1))` is the unsolved result of
    // `Box(1)`. That call still takes the parameter's type.
    const bool onlyArgumentIsCall =
        FFlag::LuwuGenericNominals && c.callSite->args.size == 1 && unwrapGroup(c.callSite->args.data[0])->is<AstExprCall>();
    if (isBlocked(argsPack) && !onlyArgumentIsCall)
        return true;

    const std::optional<TypeId> expectedType = expectedTypeOfCall(c.callSite, c.expectedType);
    if (FFlag::LuwuGenericNominals && !force && expectedType && blockOnExpectedNominal(*expectedType, constraint))
        return false;

    if (!FFlag::LuauRelaxConstraintOrderingForFunctionCheck)
    {
        // This is expensive as we need to traverse a (potentially large)
        // literal up front in order to determine if there are any blocked
        // types, otherwise we may run `matchTypeLiteral` multiple times,
        // which right now may fail due to being non-idempotent (it
        // destructively updates the underlying literal type).
        auto blockedTypes = findBlockedArgTypesIn_DEPRECATED(c.callSite, c.astTypes);
        for (TypeId ty : blockedTypes)
        {
            block(ty, constraint);
        }
        if (!blockedTypes.empty())
            return false;
    }

    // We know the type of the function and the arguments it expects to receive.
    // We also know the TypeIds of the actual arguments that will be passed.
    //
    // Bidirectional type checking: Force those TypeIds to be the expected
    // arguments. If something is incoherent, we'll spot it in type checking.
    //
    // Most important detail: If a function argument is a lambda, we also want
    // to force unannotated argument types of that lambda to be the expected
    // types.

    // FIXME: Bidirectional type checking of overloaded functions is not yet supported.
    const FunctionType* ftv = get<FunctionType>(fn);

    // `fn` may not be a function directly but instead something callable via a `__call`
    // metamethod (e.g. a class value being invoked as its own constructor: `Cat { ... }`).
    // Unwrap that so bidirectional inference still pushes expected types into the arguments --
    // see OverloadResolver::testFunctionOrCallMetamethod for the equivalent unwrapping done
    // during actual call resolution.
    bool viaCallMetamethod = false;
    if (!ftv)
    {
        ErrorVec dummyErrors;
        if (auto callMetamethod = findMetatableEntry(builtinTypes, dummyErrors, fn, "__call", constraint->location))
        {
            // The `__call` metamethod can itself be overloaded (an intersection); bidirectional
            // inference doesn't support overloaded functions in general (see FIXME above), so we
            // only handle the simple, non-overloaded case here.
            ftv = get<FunctionType>(follow(*callMetamethod));
            viaCallMetamethod = ftv != nullptr;
        }
    }

    if (!ftv)
        return true;

    // Luwu: a comparator's parameters get their types here. This constraint has to wait for the same argument as the call.
    if (mustWaitForArgument(*ftv, argsPack, force))
        return false;

    if (std::optional<TypeId> signature = magicSignature(*ftv, argsPack))
        ftv = get<FunctionType>(*signature);

    DenseHashMap<TypeId, TypeId> replacements{nullptr};
    DenseHashMap<TypePackId, TypePackId> replacementPacks{nullptr};

    DenseHashSet<const void*> genericTypesAndPacks{nullptr};

    Unifier2 u2{arena, builtinTypes, constraint->scope, NotNull{&iceReporter}};

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a call that constructs a nominal (`Exception(...)`) against a known expected type
    // (`: Exception<Info>`) can solve that nominal's generics from the expectation before its
    // arguments are checked. Without this they become `never`/`unknown` below, a table literal
    // argument has nothing to check against and widens -- `{ kind = "InvalidInput" }` infers
    // `{ kind: string }` -- and the resulting `Exception<{ kind: string }>` is then rejected against
    // the annotation. A nominal's type parameters are invariant, so there is no recovering from that
    // afterwards; the writer's only workaround is to restate the annotation on a temporary.
    DenseHashMap<TypeId, TypeId> nominalBindings{nullptr};
    if (FFlag::LuwuGenericNominals && expectedType)
        collectNominalGenericBindings(ftv, follow(*expectedType), nominalBindings);

    for (auto generic : ftv->generics)
    {
        // We may see non-generic types here, for example when evaluating a
        // recursive function call.
        if (auto gty = get<GenericType>(follow(generic)))
        {
            if (TypeId* bound = nominalBindings.find(follow(generic)))
                replacements[generic] = *bound;
            else
                replacements[generic] = gty->polarity == Polarity::Negative ? builtinTypes->neverType : builtinTypes->unknownType;
            genericTypesAndPacks.insert(generic);
        }
    }

    for (auto genericPack : ftv->genericPacks)
    {
        replacementPacks[genericPack] = builtinTypes->unknownTypePack;
        genericTypesAndPacks.insert(genericPack);
    }

    // If this is a self call, the types will have more elements than the AST call.
    // We don't attempt to perform bidirectional inference on the self type.
    const size_t typeOffset = c.callSite->self ? 1 : 0;

    // When calling through a `__call` metamethod, `ftv->argTypes` has an extra leading parameter
    // for the callable value forwarded as its own "self" (see
    // OverloadResolver::testFunctionOrCallMetamethod) that isn't present in `argsPack`/the AST
    // call's arguments -- so skip it when indexing into `expectedArgs`, but not when indexing into
    // `argPackHead` (which has no such extra entry).
    const size_t expectedArgOffset = typeOffset + (viaCallMetamethod ? 1 : 0);

    const std::vector<TypeId> expectedArgs =
        FFlag::LuauBidirectionalInferenceVariadics
            ? extendTypePack(*arena, builtinTypes, ftv->argTypes, c.callSite->args.size + expectedArgOffset).head
            : flatten(ftv->argTypes).first;
    const std::vector<TypeId> argPackHead = flatten(argsPack).first;

    for (size_t i = 0; i < c.callSite->args.size && i + expectedArgOffset < expectedArgs.size(); ++i)
    {
        AstExpr* expr = unwrapGroup(c.callSite->args.data[i]);

        // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the values of a call written as the last argument are
        // the pack's tail and aren't in the head. That call still takes the parameter's type.
        const AstExprCall* tailCall = i + typeOffset >= argPackHead.size() ? expr->as<AstExprCall>() : nullptr;
        if (i + typeOffset >= argPackHead.size() && !tailCall)
            break;

        TypeId expectedArgTy = follow(expectedArgs[i + expectedArgOffset]);

        // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a parameter whose type is one of the nominal's generics has a real expected type
        // once that generic is solved from the call's own expected type -- push that in, rather
        // than the bare generic, so a literal argument is checked against it instead of widening.
        if (TypeId* bound = nominalBindings.find(expectedArgTy))
            expectedArgTy = follow(*bound);
        // The same goes for a parameter that has the generic inside its type, like `next: Node<T>?`
        else if (!nominalBindings.empty() && containsGeneric(expectedArgTy, NotNull{&genericTypesAndPacks}))
        {
            DenseHashMap<TypePackId, TypePackId> noPacks{nullptr};
            Replacer replacer{arena, NotNull{&nominalBindings}, NotNull{&noPacks}};
            if (std::optional<TypeId> replaced = replacer.substitute(expectedArgTy))
            {
                expectedArgTy = follow(*replaced);
                InstantiationQueuer queuer{constraint->scope, constraint->location, this};
                queuer.run(expectedArgTy);
            }
        }

        if (tailCall)
        {
            expectArgumentCall(tailCall, expectedArgTy, NotNull{&genericTypesAndPacks});
            break;
        }

        // Luwu literal types: an argument for a `literal<B>` parameter is given its literal type, which also solves a generic
        // `literal<S>` to it
        if (findLiteralParameter(*ftv, i + expectedArgOffset))
        {
            TypeId argTy = follow(argPackHead[i + typeOffset]);
            if (std::optional<TypeId> literal = undecidedLiteral(argTy))
                bind(constraint, argTy, *literal);
        }

        PushTypeResult result = pushTypeInto(
            c.astTypes,
            c.astExpectedTypes,
            NotNull{this},
            constraint,
            NotNull{&genericTypesAndPacks},
            NotNull{&u2},
            subtyping,
            expectedArgTy,
            expr
        );

        // Consider:
        //
        //  local Direction = { Left = 1, Right = 2 }
        //  type Direction = keyof<Direction>
        //
        //  local function move(dirs: { Direction }) --[[...]] end
        //
        //  move({ "Left", "Right", "Left", "Right" })
        //
        // We need `keyof<Direction>` to reduce prior to inferring that the
        // arguments to `move` must generalize to their lower bounds. This
        // is how we ensure that ordering.
        if (!force && !result.incompleteTypes.empty())
        {
            for (const auto& [newExpectedTy, newTargetTy, newExpr] : result.incompleteTypes)
            {
                auto addition = pushConstraint(
                    constraint->scope,
                    constraint->location,
                    PushTypeConstraint{
                        newExpectedTy,
                        newTargetTy,
                        /* astTypes */ c.astTypes,
                        /* astExpectedTypes */ c.astExpectedTypes,
                        /* expr */ NotNull{newExpr},
                    }
                );
                inheritBlocks(constraint, addition);
            }
        }
    }

    // Consider:
    //
    //  local Direction = { Left = 1, Right = 2 }
    //  type Direction = keyof<Direction>
    //
    //  local function move(dirs: { Direction }) --[[...]] end
    //
    //  move({ "Left", "Right", "Left", "Right" })
    //
    // We need `keyof<Direction>` to reduce prior to inferring that the
    // arguments to `move` must generalize to their lower bounds. This
    // is how we ensure that ordering.
    for (auto& c : u2.incompleteSubtypes)
    {
        NotNull<Constraint> addition = pushConstraint(constraint->scope, constraint->location, std::move(c));
        inheritBlocks(constraint, addition);
    }

    return true;
}

bool ConstraintSolver::DEPRECATED_tryDispatch(const DEPRECATED_PrimitiveTypeConstraint& c, NotNull<const Constraint> constraint)
{
    LUAU_ASSERT(!FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier);
    std::optional<TypeId> expectedType = c.expectedType ? std::make_optional<TypeId>(follow(*c.expectedType)) : std::nullopt;
    if (expectedType && (isBlocked(*expectedType) || get<PendingExpansionType>(*expectedType)))
        return block(*expectedType, constraint);

    const FreeType* freeType = get<FreeType>(follow(c.freeType));

    // if this is no longer a free type, then we're done.
    if (!freeType)
        return true;

    // We will wait if there are any other references to the free type mentioned here.
    // This is probably the only thing that makes this not insane to do.
    if (cgraph->DEPRECATED_hasStrictlyMoreThanOneDependency(c.freeType))
    {
        block(c.freeType, constraint);
        return false;
    }
    TypeId bindTo = c.primitiveType;

    if (freeType->upperBound != c.primitiveType && maybeSingleton(freeType->upperBound))
        bindTo = freeType->lowerBound;
    else if (expectedType && maybeSingleton(*expectedType))
        bindTo = freeType->lowerBound;

    auto ty = follow(c.freeType);
    bind(constraint, ty, bindTo);

    return true;
}

bool ConstraintSolver::tryDispatch(const HasPropConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId subjectType = follow(c.subjectType);
    const TypeId resultType = follow(c.resultType);

    LUAU_ASSERT(get<BlockedType>(resultType));
    LUAU_ASSERT(canMutate(resultType, constraint));

    if (isBlocked(subjectType))
        return block(subjectType, constraint);

    if (const TableType* subjectTable = getTableType(subjectType))
    {
        if (subjectTable->state == TableState::Unsealed && subjectTable->remainingProps > 0 && subjectTable->props.count(c.prop) == 0)
        {
            return block(subjectType, constraint);
        }
    }

    // It doesn't matter whether this type came from an indexer or not.
    auto [blocked, result, _isIndex] = lookupTableProp(constraint, subjectType, c.prop, c.context, c.inConditional, c.suppressSimplification);
    if (!blocked.empty())
    {
        for (TypeId blocked : blocked)
            block(blocked, constraint);

        return false;
    }

    TypeId found = result.value_or(builtinTypes->anyType);
    if (std::optional<TypeId> signature = methodSignatureInItsBody(found, constraint))
        found = *signature;

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an instantiation builds its members on first read, so
    // a type function its template applies to the class's generics (`typevalue<T>`) is copied here, and reduced
    const ExternType* subjectExtern = get<ExternType>(follow(subjectType));
    if (FFlag::LuwuGenericNominals && subjectExtern && subjectExtern->genericTemplate)
    {
        InstantiationQueuer queuer{constraint->scope, constraint->location, this};
        queuer.run(found);
    }

    bind(constraint, resultType, found);
    return true;
}

// Luwu Classes (rfcs/classes): a class method is the result of generalizing it, which waits for its body. Read in its own
// body (`child:all()` in `all`), it would wait for itself, so it is the signature the body was checked with instead, as
// a recursive local function is.
std::optional<TypeId> ConstraintSolver::methodSignatureInItsBody(TypeId member, NotNull<const Constraint> constraint) const
{
    const BlockedType* pending = get<BlockedType>(follow(member));
    const Constraint* owner = pending ? pending->getOwner() : nullptr;
    const GeneralizationConstraint* generalization = owner ? get<GeneralizationConstraint>(*owner) : nullptr;
    if (!generalization)
        return std::nullopt;

    for (const Scope* scope = constraint->scope.get(); scope; scope = scope->parent.get())
    {
        if (scope == owner->scope.get())
            return generalization->sourceType;
    }
    return std::nullopt;
}

bool ConstraintSolver::tryDispatchHasIndexer(
    int& recursionDepth,
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    TypeId indexType,
    TypeId resultType,
    Set<TypeId>& seen
)
{
    RecursionLimiter _rl{"ConstraintSolver::tryDispatchHasIndexer", &recursionDepth, FInt::LuauSolverRecursionLimit};

    subjectType = follow(subjectType);
    indexType = follow(indexType);

    if (seen.contains(subjectType))
        return false;
    seen.insert(subjectType);

    LUAU_ASSERT(get<BlockedType>(resultType));
    LUAU_ASSERT(canMutate(resultType, constraint));

    if (get<AnyType>(subjectType))
    {
        bind(constraint, resultType, builtinTypes->anyType);
        return true;
    }

    if (auto ft = getMutable<FreeType>(subjectType))
    {
        if (auto tbl = get<TableType>(follow(ft->upperBound)); tbl && tbl->indexer)
        {
            unify(constraint, indexType, tbl->indexer->indexType);
            bind(constraint, resultType, tbl->indexer->indexResultType);
            return true;
        }
        else if (auto mt = get<MetatableType>(follow(ft->upperBound)))
            return tryDispatchHasIndexer(recursionDepth, constraint, mt->table, indexType, resultType, seen);

        auto freeResult = freshType(arena, builtinTypes, ft->scope, Polarity::Mixed);
        trackInteriorFreeType(ft->scope, freeResult);
        bind(constraint, resultType, freeResult);
        // We expect `resultType` to be followed later, so just reassign it here.
        resultType = freeResult;


        TypeId upperBound =
            arena->addType(TableType{/* props */ {}, TableIndexer{indexType, resultType}, TypeLevel{}, ft->scope, TableState::Unsealed});

        TypeId sr = follow(simplifyIntersection(constraint->scope, constraint->location, ft->upperBound, upperBound));

        if (get<NeverType>(sr))
            bind(constraint, resultType, builtinTypes->errorType);
        else
            ft->upperBound = sr;

        return true;
    }
    else if (auto tt = getMutable<TableType>(subjectType))
    {
        if (auto indexer = tt->indexer)
        {
            unify(constraint, indexType, indexer->indexType);
            bind(constraint, resultType, indexer->indexResultType);
            return true;
        }

        if (tt->state == TableState::Unsealed)
        {
            // FIXME this is greedy.

            auto freeResult = freshType(arena, builtinTypes, tt->scope, Polarity::Mixed);
            trackInteriorFreeType(tt->scope, freeResult);
            bind(constraint, resultType, freeResult);

            tt->indexer = TableIndexer{indexType, resultType};
            return true;
        }
    }
    else if (auto mt = get<MetatableType>(subjectType))
        return tryDispatchHasIndexer(recursionDepth, constraint, mt->table, indexType, resultType, seen);
    else if (auto ct = get<ExternType>(subjectType))
    {
        if (auto indexer = ct->indexer)
        {
            unify(constraint, indexType, indexer->indexType);
            bind(constraint, resultType, indexer->indexResultType);
            return true;
        }
        else if (isString(indexType))
        {
            bind(constraint, resultType, builtinTypes->unknownType);
            return true;
        }
    }
    else if (auto it = get<IntersectionType>(subjectType))
    {
        // Indexing into an intersection of types is roughly akin to overload
        // selection: for every type in the intersection where it is well typed
        // to index into _that_ type, we construct an intersection of said result
        // types.

        IntersectionBuilder ib{arena, builtinTypes};
        bool success = false;

        for (TypeId part : it)
        {
            TypeId r = arena->addType(BlockedType{});
            getMutable<BlockedType>(r)->setOwner(constraint.get());

            bool ok = tryDispatchHasIndexer(recursionDepth, constraint, part, indexType, r, seen);
            // If we've cut a recursive loop short, skip it.
            if (!ok)
                continue;

            r = follow(r);
            if (!get<ErrorType>(r))
            {
                success = true;
                ib.add(r);
            }
        }

        // We need to distinguish between the empty case (there
        // were no valid indexable types) and the bottom type (one of the
        // indexable result types was never). UnionBuilder will opt to
        // only record that its seen a top type as an optimization. we
        // add a flag to distinguish these cases.
        if (success)
            bind(constraint, resultType, ib.build());
        else
            bind(constraint, resultType, builtinTypes->errorType);

        return true;
    }
    else if (auto ut = get<UnionType>(subjectType))
    {
        // Indexing into a union of types means constructing a union of
        // results: we don't know _which_ type it could be.
        UnionBuilder ub{arena, builtinTypes};
        bool success = false;

        for (TypeId option : ut)
        {
            TypeId r = arena->addType(BlockedType{});
            getMutable<BlockedType>(r)->setOwner(constraint.get());

            bool ok = tryDispatchHasIndexer(recursionDepth, constraint, option, indexType, r, seen);
            // If we've cut a recursive loop short, skip it.
            if (!ok)
                continue;

            r = follow(r);
            success = true;
            ub.add(r);
        }

        // We need to distinguish between the empty case (there
        // were no valid indexable types) and the top type (one of the
        // indexable result types was unknown). UnionBuilder will opt to
        // only record that its seen a top type as an optimization. we
        // add a flag to distinguish these cases.
        if (success)
            bind(constraint, resultType, ub.build());
        else
            bind(constraint, resultType, builtinTypes->errorType);

        return true;
    }

    bind(constraint, resultType, builtinTypes->errorType);

    return true;
}

namespace
{

struct BlockedTypeFinder : TypeOnceVisitor
{
    std::optional<TypeId> blocked;

    BlockedTypeFinder()
        : TypeOnceVisitor("ContainsGenerics_DEPRECATED", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty) override
    {
        // If we've already found one, stop traversing.
        return !blocked.has_value();
    }

    bool visit(TypeId ty, const BlockedType&) override
    {
        blocked = ty;
        return false;
    }
};

} // namespace

bool ConstraintSolver::tryDispatch(const HasIndexerConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId subjectType = follow(c.subjectType);
    const TypeId indexType = follow(c.indexType);

    if (isBlocked(subjectType))
        return block(subjectType, constraint);

    if (isBlocked(indexType))
        return block(indexType, constraint);

    BlockedTypeFinder btf;

    btf.visit(subjectType);

    if (btf.blocked)
        return block(*btf.blocked, constraint);

    if (c.position)
        return tryDispatchPositional(constraint, subjectType, *c.position, c.resultType);

    int recursionDepth = 0;

    Set<TypeId> seen{nullptr};

    auto result = tryDispatchHasIndexer(recursionDepth, constraint, subjectType, indexType, c.resultType, seen);

    // CLI-205496: This implies that we also need an edge representing
    // having an indexer, which is terrifying.
    if (result)
        unblock(subjectType, Location{});

    return result;
}

// Luwu Destructuring (rfcs/destructuring.md): a position read from an object, or from a union of objects, is the field each
// class's primary constructor takes at that position. Anything else has no positions. A class without a primary
// constructor or without that position, and anything that isn't an object, gives an error type here and an error from
// TypeChecker2. `any` reads as `any`.
bool ConstraintSolver::tryDispatchPositional(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    size_t position,
    TypeId resultType
)
{
    std::vector<TypeId> options;
    if (const UnionType* union_ = get<UnionType>(subjectType))
    {
        for (TypeId option : union_)
            options.push_back(option);
    }
    else
    {
        options.push_back(subjectType);
    }

    std::vector<TypeId> results;
    for (TypeId option : options)
    {
        // Luwu bundles: a bundle's positions are its class's type arguments, and an intersection reads its bundles'. It
        // reads the whole intersection, before positionalObjectType keeps only its first class.
        if (std::optional<TypeId> read = readBundlePosition(builtinTypes, NotNull{arena}, option, position))
        {
            results.push_back(*read);
            continue;
        }

        option = positionalObjectType(option);
        if (get<AnyType>(option))
        {
            results.push_back(builtinTypes->anyType);
            continue;
        }

        const ClassFieldUserData* data = getClassFieldUserData(option);
        if (!data)
        {
            results.push_back(builtinTypes->errorType);
            continue;
        }

        if (!data->positionalFields || position >= data->positionalFields->size())
        {
            results.push_back(builtinTypes->errorType);
            continue;
        }

        auto [blocked, result, _isIndex] = lookupTableProp(constraint, option, (*data->positionalFields)[position], ValueContext::RValue);
        if (!blocked.empty())
        {
            for (TypeId blockedTy : blocked)
                block(blockedTy, constraint);

            return false;
        }

        results.push_back(result.value_or(builtinTypes->anyType));
    }

    TypeId result = results[0];
    for (size_t i = 1; i < results.size(); ++i)
        result = simplifyUnion(constraint->scope, constraint->location, result, results[i]);

    bind(constraint, resultType, result);

    unblock(subjectType, Location{});
    return true;
}

bool ConstraintSolver::tryDispatch(const AssignPropConstraint& c, NotNull<const Constraint> constraint)
{
    TypeId lhsType = follow(c.lhsType);
    const std::string& propName = c.propName;
    const TypeId rhsType = follow(c.rhsType);

    if (isBlocked(lhsType))
        return block(lhsType, constraint);

    // 1. lhsType is a class that already has the prop
    // 2. lhsType is a table that already has the prop (or a union or
    //    intersection that has the prop in aggregate)
    // 3. lhsType has a metatable that already has the prop
    // 4. lhsType is an unsealed table that does not have the prop, but has a
    //    string indexer
    // 5. lhsType is an unsealed table that does not have the prop or a string
    //    indexer

    // Important: In every codepath through this function, the type `c.propType`
    // must be bound to something, even if it's just the errorType.

    if (auto lhsExternType = get<ExternType>(lhsType))
    {
        const Property* prop = lookupExternTypeProp(lhsExternType, propName);
        if (!prop || !prop->writeTy.has_value())
        {
            bind(constraint, c.propType, builtinTypes->anyType);
            return true;
        }

        bind(constraint, c.propType, *prop->writeTy);
        unify(constraint, rhsType, *prop->writeTy);
        return true;
    }

    if (auto lhsFree = getMutable<FreeType>(lhsType))
    {
        auto lhsFreeUpperBound = follow(lhsFree->upperBound);

        const auto [blocked, maybeTy, isIndex] = lookupTableProp(constraint, lhsType, propName, ValueContext::LValue);
        if (!blocked.empty())
        {
            for (TypeId t : blocked)
                block(t, constraint);
            return false;
        }
        else if (maybeTy)
        {
            bind(constraint, c.propType, isIndex ? arena->addType(UnionType{{*maybeTy, builtinTypes->nilType}}) : *maybeTy);
            unify(constraint, rhsType, *maybeTy);
            return true;
        }
        else
        {
            TypeId newUpperBound = arena->addType(TableType{TableState::Free, TypeLevel{}, constraint->scope});

            trackInteriorFreeType(constraint->scope, newUpperBound);

            TableType* upperTable = getMutable<TableType>(newUpperBound);
            LUAU_ASSERT(upperTable);

            upperTable->props[c.propName] = rhsType;

            // Food for thought: Could we block if simplification encounters a blocked type?
            lhsFree->upperBound = simplifyIntersection(constraint->scope, constraint->location, lhsFreeUpperBound, newUpperBound);

            bind(constraint, c.propType, rhsType);
            return true;
        }
    }

    // Handle the case that lhsType is a table that already has the property or
    // a matching indexer. This also handles unions and intersections.
    const auto [blocked, maybeTy, isIndex] = lookupTableProp(constraint, lhsType, propName, ValueContext::LValue);
    if (!blocked.empty())
    {
        for (TypeId t : blocked)
            block(t, constraint);
        return false;
    }

    if (maybeTy)
    {
        TypeId propTy = *maybeTy;
        bind(constraint, c.propType, isIndex ? arena->addType(UnionType{{propTy, builtinTypes->nilType}}) : propTy);
        unify(constraint, rhsType, propTy);
        return true;
    }

    if (auto lhsMeta = get<MetatableType>(lhsType))
        lhsType = follow(lhsMeta->table);

    // Handle the case where the lhs type is a table that does not have the
    // named property. It could be a table with a string indexer, or an unsealed
    // or free table that can grow.
    if (auto lhsTable = getMutable<TableType>(lhsType))
    {
        if (auto it = lhsTable->props.find(propName); it != lhsTable->props.end())
        {
            Property& prop = it->second;

            if (prop.writeTy.has_value())
            {
                bind(constraint, c.propType, *prop.writeTy);
                unify(constraint, rhsType, *prop.writeTy);
                return true;
            }
            else
            {
                LUAU_ASSERT(prop.isReadOnly());
                if (lhsTable->state == TableState::Unsealed || lhsTable->state == TableState::Free)
                {
                    prop.writeTy = prop.readTy;
                    bind(constraint, c.propType, *prop.writeTy);
                    unify(constraint, rhsType, *prop.writeTy);
                    return true;
                }
                else
                {
                    bind(constraint, c.propType, builtinTypes->errorType);
                    return true;
                }
            }
        }

        if (lhsTable->indexer && maybeString(lhsTable->indexer->indexType))
        {
            bind(constraint, c.propType, rhsType);
            unify(constraint, rhsType, lhsTable->indexer->indexResultType);
            return true;
        }

        if (lhsTable->state == TableState::Unsealed || lhsTable->state == TableState::Free)
        {
            // eg if inserting a free type 'a into a table {| |}, anything that
            // might affect {| |} is now known to potentially affect 'a
            cgraph->copyDependenciesOf(lhsType, rhsType);
            bind(constraint, c.propType, rhsType);
            Property& newProp = lhsTable->props[propName];
            newProp.readTy = rhsType;
            newProp.writeTy = rhsType;
            newProp.location = c.propLocation;

            if (lhsTable->state == TableState::Unsealed && c.decrementPropCount)
            {
                LUAU_ASSERT(lhsTable->remainingProps > 0);
                lhsTable->remainingProps -= 1;

                // For some code like:
                //
                //  local T = {}
                //  function T:foo()
                //         return T:bar(5)
                //  end
                //  function T:bar(i)
                //        return i
                //  end
                //
                // We need to wake up an unsealed table if it previously
                // was blocked on missing a member. In the above, we may
                // try to solve for `hasProp T "bar"`, block, then never
                // wake up without forcing a constraint.
                unblock(lhsType, constraint->location);
            }

            return true;
        }
    }

    bind(constraint, c.propType, builtinTypes->errorType);

    return true;
}

bool ConstraintSolver::tryDispatch(const PushConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId containerType = follow(c.containerType);

    if (isBlocked(containerType))
        return block(containerType, constraint);

    if (isBlocked(c.valuesPack))
        return block(c.valuesPack, constraint);

    // Only a plain table grows from a push. A value with metatables is checked against its `__push` by TypeChecker2.
    bool plainTable = get<FreeType>(containerType) || get<TableType>(containerType);
    if (!plainTable)
        return true;

    auto [values, tail] = flatten(c.valuesPack);
    if (tail)
    {
        if (const VariadicTypePack* variadic = get<VariadicTypePack>(follow(*tail)))
            values.push_back(variadic->ty);
    }

    // each value is stored at a new number index; a nil value pushes nothing, so it doesn't widen the element type
    for (TypeId value : values)
    {
        TypeId propType = arena->addType(BlockedType{});
        NotNull<Constraint> assign = pushConstraint(
            constraint->scope,
            constraint->location,
            AssignIndexConstraint{containerType, builtinTypes->numberType, stripNil(builtinTypes, *arena, value), propType}
        );
        getMutable<BlockedType>(propType)->setOwner(assign);
        inheritBlocks(constraint, assign);
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const AssignIndexConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId lhsType = follow(c.lhsType);
    const TypeId indexType = follow(c.indexType);
    const TypeId rhsType = follow(c.rhsType);

    if (isBlocked(lhsType))
        return block(lhsType, constraint);

    // 0. lhsType could be an intersection or union.
    // 1. lhsType is a class with an indexer
    // 2. lhsType is a table with an indexer, or it has a metatable that has an indexer
    // 3. lhsType is a free or unsealed table and can grow an indexer

    // Important: In every codepath through this function, the type `c.propType`
    // must be bound to something, even if it's just the errorType.

    auto tableStuff = [&](TableType* lhsTable) -> std::optional<bool>
    {
        if (lhsTable->indexer)
        {
            unify(constraint, indexType, lhsTable->indexer->indexType);
            unify(constraint, rhsType, lhsTable->indexer->indexResultType);
            bind(constraint, c.propType, addUnion(arena, builtinTypes, {lhsTable->indexer->indexResultType, builtinTypes->nilType}));
            return true;
        }

        if (lhsTable->state == TableState::Unsealed || lhsTable->state == TableState::Free)
        {
            lhsTable->indexer = TableIndexer{indexType, rhsType};
            bind(constraint, c.propType, rhsType);
            return true;
        }

        return {};
    };

    if (auto lhsFree = getMutable<FreeType>(lhsType))
    {
        if (auto lhsTable = getMutable<TableType>(follow(lhsFree->upperBound)))
        {
            if (auto res = tableStuff(lhsTable))
                return *res;
        }

        TypeId newUpperBound =
            arena->addType(TableType{/*props*/ {}, TableIndexer{indexType, rhsType}, TypeLevel{}, constraint->scope, TableState::Free});
        const TableType* newTable = get<TableType>(newUpperBound);
        LUAU_ASSERT(newTable);

        unify(constraint, lhsType, newUpperBound);

        LUAU_ASSERT(newTable->indexer);
        bind(constraint, c.propType, newTable->indexer->indexResultType);
        return true;
    }

    if (auto lhsTable = getMutable<TableType>(lhsType))
    {
        std::optional<bool> res = tableStuff(lhsTable);
        if (res.has_value())
            return *res;
    }

    if (auto lhsExternType = get<ExternType>(lhsType))
    {
        while (true)
        {
            if (lhsExternType->indexer)
            {
                unify(constraint, indexType, lhsExternType->indexer->indexType);
                unify(constraint, rhsType, lhsExternType->indexer->indexResultType);
                bind(constraint, c.propType, arena->addType(UnionType{{lhsExternType->indexer->indexResultType, builtinTypes->nilType}}));
                return true;
            }

            if (lhsExternType->parent)
                lhsExternType = get<ExternType>(lhsExternType->parent);
            else
                break;
        }
        return true;
    }

    if (auto lhsIntersection = getMutable<IntersectionType>(lhsType))
    {

        TypeIds parts;

        for (TypeId t : lhsIntersection)
        {
            if (auto tbl = getMutable<TableType>(follow(t)))
            {
                if (tbl->indexer)
                {
                    unify(constraint, indexType, tbl->indexer->indexType);
                    parts.insert(tbl->indexer->indexResultType);
                }

                if (tbl->state == TableState::Unsealed || tbl->state == TableState::Free)
                {
                    tbl->indexer = TableIndexer{indexType, rhsType};
                    parts.insert(rhsType);
                }
            }
            else if (auto cls = get<ExternType>(follow(t)))
            {
                while (true)
                {
                    if (cls->indexer)
                    {
                        unify(constraint, indexType, cls->indexer->indexType);
                        parts.insert(cls->indexer->indexResultType);
                        break;
                    }

                    if (cls->parent)
                        cls = get<ExternType>(cls->parent);
                    else
                        break;
                }
            }
        }

        TypeId res = simplifyIntersection(constraint->scope, constraint->location, std::move(parts));

        unify(constraint, rhsType, res);
    }

    // Other types do not support index assignment.
    bind(constraint, c.propType, builtinTypes->errorType);

    return true;
}

bool ConstraintSolver::tryDispatch(const UnpackConstraint& c, NotNull<const Constraint> constraint)
{
    TypePackId sourcePack = follow(c.sourcePack);

    if (isBlocked(sourcePack))
        return block(sourcePack, constraint);

    TypePack srcPack = extendTypePack(*arena, builtinTypes, sourcePack, c.resultPack.size());

    auto resultIter = begin(c.resultPack);
    auto resultEnd = end(c.resultPack);

    size_t i = 0;
    while (resultIter != resultEnd)
    {
        if (i >= srcPack.head.size())
            break;

        TypeId srcTy = follow(srcPack.head[i]);
        TypeId resultTy = follow(*resultIter);

        if (get<BlockedType>(resultTy))
        {
            LUAU_ASSERT(canMutate(resultTy, constraint));
            if (follow(srcTy) == resultTy)
            {
                // It is sometimes the case that we find that a blocked type
                // is only blocked on itself. This doesn't actually
                // constitute any meaningful constraint, so we replace it
                // with a free type.
                TypeId f = freshType(arena, builtinTypes, constraint->scope, Polarity::Positive); // FIXME?  Is this the right polarity?
                trackInteriorFreeType(constraint->scope, f);
                bind(constraint, resultTy, f);
            }
            else
                bind(constraint, resultTy, srcTy);
        }
        else
            unify(constraint, srcTy, resultTy);

        ++resultIter;
        ++i;
    }

    // We know that resultPack does not have a tail, but we don't know if
    // sourcePack is long enough to fill every value.  Replace every remaining
    // result TypeId with `nil`.

    while (resultIter != resultEnd)
    {
        TypeId resultTy = follow(*resultIter);
        LUAU_ASSERT(canMutate(resultTy, constraint));
        if (get<BlockedType>(resultTy) || get<PendingExpansionType>(resultTy))
        {
            bind(constraint, resultTy, builtinTypes->nilType);
        }

        ++resultIter;
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const ReduceConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId ty = follow(c.ty);

    TypeFunctionContext context{NotNull{this}, constraint->scope, constraint, subtyping};
    FunctionGraphReductionResult result = reduceTypeFunctions(ty, constraint->location, NotNull{&context}, force);

    for (TypeId r : result.reducedTypes)
        unblock(r, constraint->location);

    for (TypePackId r : result.reducedPacks)
        unblock(r, constraint->location);

    for (TypeId ity : result.irreducibleTypes)
    {
        uninhabitedTypeFunctions.insert(ity);
        unblock(ity, constraint->location);
    }

    bool reductionFinished = result.blockedTypes.empty() && result.blockedPacks.empty();

    ty = follow(ty);

    // If we couldn't reduce this type function, stick it in the set!
    if (get<TypeFunctionInstanceType>(ty) && !result.irreducibleTypes.find(ty))
        typeFunctionsToFinalize[ty] = constraint;

    if (force || reductionFinished)
    {
        for (auto& message : result.messages)
        {
            reportError(std::move(message));
        }

        // if we're completely dispatching this constraint, we want to record any uninhabited type functions to unblock.
        for (auto error : result.errors)
        {
            if (auto utf = get<UninhabitedTypeFunction>(error))
                uninhabitedTypeFunctions.insert(utf->ty);
            else if (auto utpf = get<UninhabitedTypePackFunction>(error))
                uninhabitedTypeFunctions.insert(utpf->tp);
        }
    }

    if (force)
        return true;

    for (TypeId b : result.blockedTypes)
        block(b, constraint);

    for (TypePackId b : result.blockedPacks)
        block(b, constraint);

    return reductionFinished;
}

bool ConstraintSolver::tryDispatch(const ReducePackConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypePackId tp = follow(c.tp);

    TypeFunctionContext context{NotNull{this}, constraint->scope, constraint, subtyping};
    FunctionGraphReductionResult result = reduceTypeFunctions(tp, constraint->location, NotNull{&context}, force);

    for (TypeId r : result.reducedTypes)
        unblock(r, constraint->location);

    for (TypePackId r : result.reducedPacks)
        unblock(r, constraint->location);

    bool reductionFinished = result.blockedTypes.empty() && result.blockedPacks.empty();

    if (force || reductionFinished)
    {
        // if we're completely dispatching this constraint, we want to record any uninhabited type functions to unblock.
        for (auto error : result.errors)
        {
            if (auto utf = get<UninhabitedTypeFunction>(error))
                uninhabitedTypeFunctions.insert(utf->ty);
            else if (auto utpf = get<UninhabitedTypePackFunction>(error))
                uninhabitedTypeFunctions.insert(utpf->tp);
        }
    }

    if (force)
        return true;

    for (TypeId b : result.blockedTypes)
        block(b, constraint);

    for (TypePackId b : result.blockedPacks)
        block(b, constraint);

    return reductionFinished;
}

bool ConstraintSolver::tryDispatch(const EqualityConstraint& c, NotNull<const Constraint> constraint)
{
    unify(constraint, c.resultType, c.assignmentType);
    unify(constraint, c.assignmentType, c.resultType);
    return true;
}

struct FindAllUnionMembers : TypeOnceVisitor
{
    TypeIds recordedTys;
    TypeIds blockedTys;

    FindAllUnionMembers()
        : TypeOnceVisitor("FindAllUnionMembers", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty) override
    {
        recordedTys.insert(ty);
        return false;
    }

    bool visit(TypeId ty, const BlockedType&) override
    {
        blockedTys.insert(ty);
        return false;
    }
    bool visit(TypeId ty, const PendingExpansionType&) override
    {
        blockedTys.insert(ty);
        return false;
    }
    bool visit(TypeId ty, const FreeType&) override
    {
        blockedTys.insert(ty);
        return false;
    }
    bool visit(TypeId ty, const TypeFunctionInstanceType&) override
    {
        blockedTys.insert(ty);
        return false;
    }

    bool visit(TypeId, const UnionType&) override
    {
        return true;
    }

    bool visit(TypeId ty, const TableType& tbl) override
    {
        if (tbl.state != TableState::Sealed)
            blockedTys.insert(ty);
        else
            recordedTys.insert(ty);
        return false;
    }
};

bool ConstraintSolver::tryDispatch(const SimplifyConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId target = follow(c.ty);

    if (target->persistent || target->owningArena != arena || !is<UnionType>(target))
    {
        // If our target ends up being:
        // - A persistent union like `false?`
        // - A union from another arena
        // - Something other than a union type
        // Then it's either harmful or useless to fire this constraint, so we exit early.
        return true;
    }

    FindAllUnionMembers finder;
    finder.traverse(target);
    if (!finder.blockedTys.empty() && !force)
    {
        for (TypeId ty : finder.blockedTys)
            block(ty, constraint);
        return false;
    }
    TypeId result = builtinTypes->neverType;
    for (TypeId ty : finder.recordedTys)
    {
        ty = follow(ty);
        if (ty == target)
            continue;
        result = simplifyUnion(constraint->scope, constraint->location, result, ty);
    }
    // If we forced, then there _may_ be blocked types, and we should
    // include those in the union as well.
    for (TypeId ty : finder.blockedTys)
    {
        ty = follow(ty);
        if (ty == target)
            continue;
        result = simplifyUnion(constraint->scope, constraint->location, result, ty);
    }
    emplaceType<BoundType>(asMutable(target), result);
    // HACK: This is one of the few spots in the constraint solver where
    // we emplace a type that we do not claim we can mutate. Probably means
    // this code is smelly and should be reworked.
    cgraph->shiftReferences(target, result);
    return true;
}

bool ConstraintSolver::tryDispatch(const DefaultValueConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId defaultType = follow(c.defaultType);
    if (isBlocked(defaultType) && !force)
        return block(defaultType, constraint);

    // `if ready then Status.Finished else Status.NotStarted` is a union of variants, which has to be known in full
    if (const UnionType* options = get<UnionType>(defaultType); options && !force)
    {
        for (TypeId option : options->options)
        {
            if (isBlocked(option))
                return block(option, constraint);
        }
    }

    bind(constraint, c.resultType, typeOfDefaultValue(NotNull{arena}, builtinTypes, defaultType));
    return true;
}

bool ConstraintSolver::tryDispatch(const PushFunctionTypeConstraint& c, NotNull<const Constraint> constraint)
{
    // NOTE: This logic could probably be combined with that of
    // `FunctionCheckConstraint`, but that constraint currently does a few
    // different things.

    auto expectedFn = get<FunctionType>(follow(c.expectedFunctionType));
    auto fn = get<FunctionType>(follow(c.functionType));

    // If either the expected type or given type aren't functions, then bail.
    if (!expectedFn || !fn)
        return true;

    if (auto instantiated = instantiate(builtinTypes, arena, NotNull{&limits}, constraint->scope, c.expectedFunctionType))
    {
        expectedFn = get<FunctionType>(*instantiated);
        // If we had a function type before, we better have a function type after.
        LUAU_ASSERT(expectedFn);
    }
    else
    {
        // If instantiate fails, just bail.
        return true;
    }

    auto expectedParams = begin(expectedFn->argTypes);
    auto params = begin(fn->argTypes);

    if (expectedParams == end(expectedFn->argTypes) || params == end(fn->argTypes))
        return true;

    if (c.isSelf)
    {
        if (is<FreeType>(follow(*params)))
        {
            bind(constraint, *params, *expectedParams);
        }
        expectedParams++;
        params++;
    }

    // `idx` is an index into the arguments of the attached `AstExprFunction`,
    // we don't need to increment it with respect to arguments in case of a
    // `self` type.
    size_t idx = 0;
    while (idx < c.expr->args.size && expectedParams != end(expectedFn->argTypes) && params != end(fn->argTypes))
    {
        // Annotations should be respected above all else, if we see one bail.
        // A non-free-type is unexpected, so also bail.
        if (!c.expr->args.data[idx]->annotation && get<FreeType>(*params))
            bind(constraint, *params, *expectedParams);
        expectedParams++;
        params++;
        idx++;
    }

    if (!c.expr->returnAnnotation && get<FreeTypePack>(fn->retTypes))
        bind(constraint, fn->retTypes, expectedFn->retTypes);

    return true;
}

bool ConstraintSolver::tryDispatch(const InstantiateNominalPropConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    LUAU_ASSERT(FFlag::LuwuGenericNominals);

    TypeId templateProp = follow(c.templateProp);

    if (isBlocked(templateProp))
    {
        // A member that never resolves would keep this constraint alive forever, so on a forced
        // dispatch stop waiting. There is nothing useful to substitute at that point.
        if (!force)
            return block(templateProp, constraint);

        bind(constraint, c.target, builtinTypes->errorType);
        return true;
    }

    // Luwu Traits (rfcs/classes/traits.md): a class implementing a generic trait (`implements Listable<string>`) gets
    // the trait's members through this constraint before the solver has expanded the instantiation
    TypeId instantiatedType = follow(c.instantiatedType);
    if (isBlocked(instantiatedType))
    {
        if (!force)
            return block(instantiatedType, constraint);

        bind(constraint, c.target, builtinTypes->errorType);
        return true;
    }

    std::vector<TypeId> typeParams = c.typeParams;
    std::vector<TypeId> typeArguments = c.typeArguments;

    // Luwu Traits (rfcs/classes/traits.md): a qualified read whose receiver wasn't solved during constraint generation
    if (c.selfReceiver)
    {
        TypeId receiver = follow(c.selfReceiver->receiver);
        if (isBlocked(receiver) && !force)
            return block(receiver, constraint);

        const ExternType* traitType = get<ExternType>(follow(c.templateType));
        std::optional<TypeId> object = selfClassOfReceiver(builtinTypes, receiver);

        // Without a class for `Self`, the function stays generic over it
        if (!object || !traitType || !traitType->traitInfo)
        {
            bind(constraint, c.target, templateProp);
            return true;
        }

        SelfSubstitution self = selfFunctionSubstitution(*traitType->traitInfo, c.selfReceiver->function, c.selfReceiver->scoped, *object);
        typeParams.insert(typeParams.end(), self.params.begin(), self.params.end());
        typeArguments.insert(typeArguments.end(), self.args.begin(), self.args.end());
    }

    ApplyTypeFunction applyTypeFunction{arena};

    for (size_t i = 0; i < typeParams.size() && i < typeArguments.size(); ++i)
        applyTypeFunction.typeArguments[typeParams[i]] = typeArguments[i];

    for (size_t i = 0; i < c.typePackParams.size() && i < c.typePackArguments.size(); ++i)
        applyTypeFunction.typePackArguments[c.typePackParams[i]] = c.typePackArguments[i];

    // A member that mentions the class itself -- `self`, or a method returning `Box<T>` -- has to
    // land on the instantiation we are filling in, not on a fresh copy of the template. Mapping the
    // template onto the instantiation does that; `dontTraverseInto` keeps the substitution from
    // then rewriting the instantiation's own children out from under us.
    applyTypeFunction.typeArguments[follow(c.templateType)] = instantiatedType;
    applyTypeFunction.dontTraverseInto(instantiatedType);

    std::optional<TypeId> substituted = applyTypeFunction.substitute(templateProp);

    if (!substituted)
    {
        reportError(CodeTooComplex{}, constraint->location);
        bind(constraint, c.target, builtinTypes->errorType);
        return true;
    }

    queueCopiedPendingExpansions(applyTypeFunction, constraint);

    // Luwu Traits (rfcs/classes/traits.md): a trait function generic over `Self` has the implementing class substituted for
    // it, which leaves the class in the function's generics. The copy is fresh, so it can drop it.
    if (*substituted != templateProp)
        dropSubstitutedGenerics(*substituted);

    bind(constraint, c.target, *substituted);
    return true;
}

bool ConstraintSolver::tryDispatch(const TypeInstantiationConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.functionType))
        return block(c.functionType, constraint);

    // Luwu Classes (rfcs/classes): `Box<<string>>` is the constructor (a trait's `__create`) with its type arguments
    // given, so `Box<<string>>(x)` is a `Box<string>`. Its `__call` takes the class value first, which the call won't pass.
    std::optional<TypeId> classCall = FFlag::LuwuClasses ? classValueCallType(builtinTypes, c.functionType) : std::nullopt;
    if (c.fromFirstPush && !(classCall && fixedElementContainerName(arena, constraint->scope.get(), c.functionType)))
    {
        bind(constraint, c.placeholderType, c.functionType);
        return true;
    }

    // Luwu try expressions: a container whose first value is an `Ok` takes `Err`s too, and one of a `Some` takes `none`,
    // which a type taken from the first push can't say. Those keep the element type an empty container gets otherwise.
    if (c.fromFirstPush && !c.typeArguments.empty())
    {
        if (isBlocked(c.typeArguments[0]))
            return block(c.typeArguments[0], constraint);
        if (builtinEnumPlural(constraint->scope.get(), c.typeArguments[0]))
        {
            bind(constraint, c.placeholderType, c.functionType);
            return true;
        }
    }
    if (classCall)
    {
        if (isBlocked(*classCall))
            return block(*classCall, constraint);

        TypeId instantiated = instantiateFunctionType(*classCall, c.typeArguments, c.typePackArguments, constraint->scope, constraint->location);
        bind(constraint, c.placeholderType, withoutFirstParameter(*arena, instantiated));
        return true;
    }

    bind(
        constraint,
        c.placeholderType,
        instantiateFunctionType(c.functionType, c.typeArguments, c.typePackArguments, constraint->scope, constraint->location)
    );

    return true;
}

template<typename T, typename Predicate>
void dropWhile(std::vector<T>& vec, Predicate pred)
{
    auto it = std::find_if(
        vec.begin(),
        vec.end(),
        [&pred](const T& elem)
        {
            return !pred(elem);
        }
    );
    vec.erase(vec.begin(), it);
}

// Luwu: whether a type mentions one generic
struct GenericFinder : TypeOnceVisitor
{
    TypeId generic;
    bool found = false;

    explicit GenericFinder(TypeId generic)
        : TypeOnceVisitor("GenericFinder", /* skipBoundTypes */ true)
        , generic(generic)
    {
    }

    bool visit(TypeId ty) override
    {
        if (ty == generic)
            found = true;
        return !found;
    }
};

TypeId ConstraintSolver::instantiateFunctionType(
    TypeId functionTypeId,
    const std::vector<TypeId>& typeArguments,
    const std::vector<TypePackId>& typePackArguments,
    NotNull<Scope> scope,
    const Location& location
)
{
    functionTypeId = follow(functionTypeId);

    // no work to be done if we're not instantiating with anything
    if (typeArguments.empty() && typePackArguments.empty())
        return functionTypeId;

    const FunctionType* ft = get<FunctionType>(functionTypeId);
    if (!ft)
    {
        return functionTypeId;
    }

    // Luwu: a function that isn't generalized yet lists every unannotated parameter and its return as generics, and some of
    // them are already bound to a type or to each other. Those take no type argument.
    std::vector<TypeId> generics;
    for (TypeId generic : ft->generics)
    {
        generic = follow(generic);
        bool unbound = get<GenericType>(generic) || get<FreeType>(generic);
        if (unbound && std::find(generics.begin(), generics.end(), generic) == generics.end())
            generics.push_back(generic);
    }

    std::vector<TypePackId> genericPacks;
    for (TypePackId genericPack : ft->genericPacks)
    {
        genericPack = follow(genericPack);
        bool unbound = get<GenericTypePack>(genericPack) || get<FreeTypePack>(genericPack);
        if (unbound && std::find(genericPacks.begin(), genericPacks.end(), genericPack) == genericPacks.end())
            genericPacks.push_back(genericPack);
    }

    DenseHashMap<TypeId, TypeId> replacements{nullptr};
    auto typeParametersIter = generics.begin();

    for (const TypeId typeArgument : typeArguments)
    {
        if (typeParametersIter == generics.end())
        {
            break;
        }

        replacements[*typeParametersIter++] = typeArgument;
    }

    // Luwu: a generic not given that a parameter uses stays generic, and the call instantiates it as it would with no
    // type arguments, binding `methods: M` in `attach<<string>>({}, { ... })` to its argument. Upstream made it a free
    // type here, which nothing settled, so `M` stayed `'a` and nothing could be read off it. One only the return type uses
    // has no argument to come from, so it's still a free type, inferred from where the result goes.
    std::pair<std::vector<TypeId>, std::optional<TypePackId>> flattened = flatten(ft->argTypes);
    const std::vector<TypeId>& parameters = flattened.first;
    std::optional<TypePackId> variadic = flattened.second;
    auto usedByParameter = [&](TypeId generic)
    {
        GenericFinder finder{generic};
        for (TypeId parameter : parameters)
            finder.traverse(parameter);
        if (variadic)
            finder.traverse(*variadic);
        return finder.found;
    };

    std::vector<TypeId> remainingGenerics;
    while (typeParametersIter != generics.end())
    {
        TypeId generic = *typeParametersIter++;
        if (usedByParameter(generic))
            remainingGenerics.push_back(generic);
        else
            replacements[generic] = freshType(arena, builtinTypes, scope, Polarity::Mixed);
    }

    DenseHashMap<TypePackId, TypePackId> replacementPacks{nullptr};
    auto typePackParametersIter = genericPacks.begin();

    for (const TypePackId typePackArgument : typePackArguments)
    {
        if (typePackParametersIter == genericPacks.end())
        {
            break;
        }

        replacementPacks[*typePackParametersIter++] = typePackArgument;
    }

    Replacer r{arena, NotNull{&replacements}, NotNull{&replacementPacks}};

    CloneState cs{builtinTypes};
    // We clone persistent types here to enable instantiation for generic
    // builtins like `table.find`; otherwise, the lines after would
    // immediately corrupt the definitions of the original function.
    auto clonedFunctionTypeId = shallowClone(functionTypeId, *arena, cs, /* clonePersistentTypes */ true);
    FunctionType* ft2 = getMutable<FunctionType>(clonedFunctionTypeId);
    LUAU_ASSERT(ft != ft2);

    // The generics given, and the ones only the return type uses, are instantiated; the rest are left for the call.
    ft2->generics = std::move(remainingGenerics);
    ft2->genericPacks = std::move(genericPacks);

    // However, we only instantiate as many type pack arguments as are given.
    if (!ft2->genericPacks.empty() && typePackArguments.size() < ft2->genericPacks.size())
        ft2->genericPacks.erase(ft2->genericPacks.begin(), ft2->genericPacks.begin() + typePackArguments.size());
    else
        ft2->genericPacks.clear();

    auto result = r.substitute(clonedFunctionTypeId);
    if (!result)
    {
        if (FFlag::LuwuGenericNominals)
            reportError(CodeTooComplex{}, location);
        return builtinTypes->errorType;
    }
    return *result;
}

bool ConstraintSolver::tryDispatch(const PushTypeConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    Unifier2 u2{arena, builtinTypes, constraint->scope, NotNull{&iceReporter}, &uninhabitedTypeFunctions};

    // NOTE: If we don't do this check up front, we almost immediately start
    // spawning tons of push type constraints. It's pretty important.
    if (isBlocked(c.expectedType))
    {
        block(c.expectedType, constraint);
        // If we're forcing this constraint and the expected type is blocked, we
        // should just bail.
        return force;
    }

    DenseHashSet<const void*> empty{nullptr};
    PushTypeResult result = pushTypeInto(
        c.astTypes,
        c.astExpectedTypes,
        NotNull{this},
        NotNull{constraint},
        NotNull{&empty},
        NotNull{&u2},
        subtyping,
        c.expectedType,
        c.expr
    );

    // If we're forcing this constraint, just early exit: we can continue
    // inferring the rest of the file, we might just error when we shouldn't.
    if (force || result.incompleteTypes.empty())
        return true;

    for (auto [newExpectedTy, newTargetTy, newExpr] : result.incompleteTypes)
    {
        auto addition = pushConstraint(
            constraint->scope,
            constraint->location,
            PushTypeConstraint{
                /* expectedType */ newExpectedTy,
                /* targetType */ newTargetTy,
                /* astTypes */ c.astTypes,
                /* astExpectedTypes */ c.astExpectedTypes,
                /* expr */ NotNull{newExpr},
            }
        );
        inheritBlocks(constraint, addition);
    }

    return true;
}

// Whether following the tables of `ty`'s metatables, a metatable whose table is another metatable, leads back to one of
// them. `x = setmetatable(setmetatable(x, {}), {})` with `x` unknown makes such a cycle.
static bool metatableTablesCycle(TypeId ty)
{
    DenseHashSet<TypeId> seen{nullptr};
    while (const MetatableType* metatable = get<MetatableType>(ty))
    {
        if (seen.contains(ty))
            return true;

        seen.insert(ty);
        ty = follow(metatable->table);
    }
    return false;
}

bool ConstraintSolver::tryDispatchIterableTable(TypeId iteratorTy, const IterableConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    iteratorTy = follow(iteratorTy);

    if (get<FreeType>(iteratorTy))
    {
        TypeId keyTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        TypeId valueTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        trackInteriorFreeType(constraint->scope, keyTy);
        trackInteriorFreeType(constraint->scope, valueTy);
        TypeId tableTy = arena->addType(TableType{TableState::Sealed, {}, constraint->scope});
        getMutable<TableType>(tableTy)->indexer = TableIndexer{keyTy, valueTy};

        pushConstraint(constraint->scope, constraint->location, SubtypeConstraint{iteratorTy, tableTy});

        auto it = begin(c.variables);
        auto endIt = end(c.variables);
        if (it != endIt)
        {
            bind(constraint, *it, keyTy);
            ++it;
        }
        if (it != endIt)
            bind(constraint, *it, valueTy);

        return true;
    }

    auto unpack = [&](TypeId ty)
    {
        for (TypeId varTy : c.variables)
        {
            LUAU_ASSERT(get<BlockedType>(varTy));
            LUAU_ASSERT(varTy != ty);
            bind(constraint, varTy, ty);
        }
    };

    if (get<AnyType>(iteratorTy))
    {
        unpack(builtinTypes->anyType);
        return true;
    }

    if (get<ErrorType>(iteratorTy))
    {
        unpack(builtinTypes->errorType);
        return true;
    }

    if (get<NeverType>(iteratorTy))
    {
        unpack(builtinTypes->neverType);
        return true;
    }

    // Luwu: a local given a table in more than one place is a union of table types where those assignments join
    // (`data = {}` in one branch of an `if` and `data = { ... }` in the other makes `{ R } | { R }`). When every member
    // has an indexer, iterating the union gives the union of their keys and of their values. Upstream binds the loop's
    // variables to the error type, which hides every mistake made with them.
    if (const UnionType* options = get<UnionType>(iteratorTy))
    {
        TypeId keyTy = builtinTypes->neverType;
        TypeId valueTy = builtinTypes->neverType;
        bool indexed = true;
        bool anyIndexer = false;

        for (TypeId option : options)
        {
            option = follow(option);
            if (isBlocked(option) && !force)
                return block(option, constraint);

            const TableType* table = get<TableType>(option);
            if (table && table->state == TableState::Free && !force)
                return block(option, constraint);

            // An empty literal (`{}` in `if fresh then {} else items`) adds nothing to the keys and values, unless another
            // constraint still gives it an indexer
            if (table && table->state == TableState::Unsealed && table->props.empty() && !table->indexer)
            {
                if (!force && hasUnresolvedConstraints(option))
                    return block(option, constraint);
                continue;
            }

            if (!table || !table->indexer)
            {
                indexed = false;
                break;
            }

            anyIndexer = true;
            keyTy = simplifyUnion(constraint->scope, constraint->location, keyTy, table->indexer->indexType);
            valueTy = simplifyUnion(constraint->scope, constraint->location, valueTy, table->indexer->indexResultType);
        }

        if (indexed && anyIndexer)
        {
            TypeId joined =
                arena->addType(TableType{TableType::Props{}, TableIndexer{keyTy, valueTy}, TypeLevel{}, constraint->scope, TableState::Sealed});
            return tryDispatchIterableTable(joined, c, constraint, force);
        }
    }

    // Irksome: I don't think we have any way to guarantee that this table
    // type never has a metatable.

    if (auto iteratorTable = get<TableType>(iteratorTy))
    {
        /*
         * We try not to dispatch IterableConstraints over free tables because
         * it's possible that there are other constraints on the table that will
         * clarify what we should do.
         *
         * We should eventually introduce a type function to talk about iteration.
         */
        if (iteratorTable->state == TableState::Free && !force)
            return block(iteratorTy, constraint);

        // Luwu: the same goes for an unsealed table that another unsolved constraint can still change. `t = {}` then
        // `table.insert(t, { ... })` gives `t` its indexer only when that call is solved, and the call waits for its
        // argument's expected type first. Upstream iterates `t` before that and binds the loop's variables to the error
        // type. Every mistake made with those variables is then hidden.
        if (iteratorTable->state == TableState::Unsealed && !force && hasUnresolvedConstraints(iteratorTy))
            return block(iteratorTy, constraint);

        // Luwu: once nothing else can change it, an unsealed table whose element type is still free holds exactly what
        // was put in it: the free type's lower bound. Settle the element type there, as `t[#t + 1] = v` does. Left free,
        // the uses of the loop's variables become its upper bounds instead. `for _, e in t do e.x end` then decided what
        // `t` held. The mismatch was reported at the `table.insert` that put the real value in.
        if (iteratorTable->state == TableState::Unsealed && !force && iteratorTable->indexer)
        {
            TypeId element = follow(iteratorTable->indexer->indexResultType);
            const FreeType* freeElement = get<FreeType>(element);

            if (freeElement && !get<NeverType>(follow(freeElement->lowerBound)))
                bind(constraint, element, freeElement->lowerBound);
        }

        if (iteratorTable->indexer)
        {
            std::vector<TypeId> expectedVariables;
            // Add an intersection ReduceConstraint for the indexer result type to denote it can't be nil
            // Luwu: `refine`, not `intersect`, from upstream 0.734 (`LuauIterableConstraintMutatesIterator`). `intersect` can't
            // reduce over a generic. Iterating a `{ T }` therefore left the value as an unreduced `intersect<T, ~nil>`.
            // The error was a generic bounds mismatch with an empty lower bound at `table.insert(t, value)`.
            const TypeId intersectionWithNotNil = arena->addTypeFunction(
                builtinTypes->typeFunctions->refineFunc, {iteratorTable->indexer->indexResultType, builtinTypes->notNilType}
            );

            pushConstraint(constraint->scope, constraint->location, ReduceConstraint{intersectionWithNotNil});

            expectedVariables = {iteratorTable->indexer->indexType, intersectionWithNotNil};

            while (c.variables.size() >= expectedVariables.size())
                expectedVariables.push_back(builtinTypes->errorType);

            for (size_t i = 0; i < c.variables.size(); ++i)
            {
                LUAU_ASSERT(c.variables[i] != expectedVariables[i]);

                unify(constraint, c.variables[i], expectedVariables[i]);

                bind(constraint, c.variables[i], expectedVariables[i]);
            }
        }
        else
            unpack(builtinTypes->errorType);
    }
    else if (const ExternType* bundle = get<ExternType>(iteratorTy); bundle && isBundle(bundle) && bundle->indexer)
    {
        // Luwu bundles: iterating a bundle gives each position's index and the type any position holds, which is the
        // bundle's indexer. `BigBundle`'s `__iter` can't spell that type. A position can hold nil, so unlike a table's
        // values these aren't refined to exclude it.
        const TypeId expectedVariables[] = {builtinTypes->numberType, bundle->indexer->indexResultType};
        for (size_t i = 0; i < c.variables.size(); ++i)
        {
            TypeId expected = i < std::size(expectedVariables) ? expectedVariables[i] : builtinTypes->nilType;
            unify(constraint, c.variables[i], expected);
            bind(constraint, c.variables[i], expected);
        }
    }
    else if (std::optional<TypeId> iterFn = findMetatableEntry(builtinTypes, errors, iteratorTy, "__iter", Location{}))
    {
        if (isBlocked(*iterFn))
        {
            return block(*iterFn, constraint);
        }

        if (std::optional<TypeId> instantiatedIterFn = instantiate(builtinTypes, arena, NotNull{&limits}, constraint->scope, *iterFn))
        {
            if (auto iterFtv = get<FunctionType>(*instantiatedIterFn))
            {
                TypePackId expectedIterArgs = arena->addTypePack({iteratorTy});
                unify(constraint, iterFtv->argTypes, expectedIterArgs);

                TypePack iterRets = extendTypePack(*arena, builtinTypes, iterFtv->retTypes, 2);

                if (iterRets.head.size() < 1)
                {
                    // We've done what we can; this will get reported as an
                    // error by the type checker.
                    return true;
                }

                TypeId nextFn = iterRets.head[0];

                if (std::optional<TypeId> instantiatedNextFn = instantiate(builtinTypes, arena, NotNull{&limits}, constraint->scope, nextFn))
                {
                    const FunctionType* nextFn = get<FunctionType>(*instantiatedNextFn);

                    // If nextFn is nullptr, then the iterator function has an improper signature.
                    if (nextFn)
                        unpackAndAssign(c.variables, nextFn->retTypes, constraint);

                    return true;
                }
                else
                {
                    reportError(UnificationTooComplex{}, constraint->location);
                }
            }
            else
            {
                // TODO: Support __call and function overloads (what does an overload even mean for this?)
            }
        }
        else
        {
            reportError(UnificationTooComplex{}, constraint->location);
        }
    }
    else if (auto iteratorMetatable = get<MetatableType>(iteratorTy))
    {
        // If the metatable does not contain a `__iter` metamethod, then we iterate over the table part of the metatable.
        // Upstream 0.749 (LuauIterableMetatableSelfReference): a degenerate metatable whose table is the type itself
        // (`x = setmetatable(x, {})` with `x` unknown) would recurse until the stack overflows, and so would a longer
        // cycle through metatables whose tables are metatables.
        if (metatableTablesCycle(iteratorTy))
        {
            unpack(builtinTypes->errorType);
            return true;
        }

        return tryDispatchIterableTable(iteratorMetatable->table, c, constraint, force);
    }
    else if (auto primitiveTy = get<PrimitiveType>(iteratorTy); primitiveTy && primitiveTy->type == PrimitiveType::Type::Table)
        unpack(builtinTypes->unknownType);
    else
    {
        unpack(builtinTypes->errorType);
    }

    return true;
}

bool ConstraintSolver::tryDispatchIterableFunction(TypeId nextTy, TypeId tableTy, const IterableConstraint& c, NotNull<const Constraint> constraint)
{
    const FunctionType* nextFn = get<FunctionType>(nextTy);
    // If this does not hold, we should've never called `tryDispatchIterableFunction` in the first place.
    LUAU_ASSERT(nextFn);

    // the type of the `nextAstFragment` is the `nextTy`.
    (*c.astForInNextTypes)[c.nextAstFragment] = nextTy;

    // Construct a FunctionCallConstraint, to help us learn about the type of the loop variables being assigned to in this iterable
    TypePackId tableTyPack = arena->addTypePack({tableTy});

    TypePackId variablesPack = arena->addTypePack(BlockedTypePack{});

    auto callConstraint = pushConstraint(constraint->scope, constraint->location, FunctionCallConstraint{nextTy, tableTyPack, variablesPack});

    getMutable<BlockedTypePack>(variablesPack)->owner = callConstraint.get();

    auto unpackConstraint = unpackAndAssign(c.variables, variablesPack, constraint);

    inheritBlocks(constraint, callConstraint);

    inheritBlocks(unpackConstraint, callConstraint);
    return true;
}

NotNull<const Constraint> ConstraintSolver::unpackAndAssign(
    const std::vector<TypeId> destTypes,
    TypePackId srcTypes,
    NotNull<const Constraint> constraint
)
{
    auto c = pushConstraint(constraint->scope, constraint->location, UnpackConstraint{destTypes, srcTypes});

    for (TypeId t : destTypes)
    {
        BlockedType* bt = getMutable<BlockedType>(t);
        LUAU_ASSERT(bt);
        bt->replaceOwner(c);
    }

    return c;
}

TablePropLookupResult ConstraintSolver::lookupTableProp(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    const std::string& propName,
    ValueContext context,
    bool inConditional,
    bool suppressSimplification
)
{
    Set<TypeId> seen{nullptr};
    return lookupTableProp(constraint, subjectType, propName, context, inConditional, suppressSimplification, seen);
}

TablePropLookupResult ConstraintSolver::lookupTableProp(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    const std::string& propName,
    ValueContext context,
    bool inConditional,
    bool suppressSimplification,
    Set<TypeId>& seen
)
{
    if (seen.contains(subjectType))
        return {};

    ScopedSeenSet<Set<TypeId>, TypeId> ss{seen, subjectType};

    subjectType = follow(subjectType);

    if (isBlocked(subjectType))
        return {{subjectType}, std::nullopt};
    else if (get<AnyType>(subjectType) || get<NeverType>(subjectType) || (FFlag::LuauIndexingIntoErrorGivesError && get<ErrorType>(subjectType)))
    {
        return {{}, subjectType};
    }
    else if (auto ttv = getMutable<TableType>(subjectType))
    {
        if (auto prop = ttv->props.find(propName); prop != ttv->props.end())
        {
            switch (context)
            {
            case ValueContext::RValue:
                if (auto rt = prop->second.readTy)
                    return {{}, rt};
                break;
            case ValueContext::LValue:
                if (auto wt = prop->second.writeTy)
                    return {{}, wt};
                break;
            }
        }

        if (ttv->indexer)
        {
            if (isBlocked(ttv->indexer->indexType))
                return {{ttv->indexer->indexType}, std::nullopt, true};

            // CLI-169235: This is silly but this needs to use the same
            // logic as `index<_, _>`
            TypeId fauxLiteral = arena->addType(SingletonType{StringSingleton{propName}});
            if (fastIsSubtype(fauxLiteral, ttv->indexer->indexType))
                return {/* blockedTypes */ {}, ttv->indexer->indexResultType, /* isIndex */ true};
        }

        if (ttv->state == TableState::Free)
        {
            TypeId result = freshType(arena, builtinTypes, ttv->scope, Polarity::Mixed);
            trackInteriorFreeType(ttv->scope, result);
            switch (context)
            {
            case ValueContext::RValue:
                ttv->props[propName].readTy = result;
                break;
            case ValueContext::LValue:
                if (auto it = ttv->props.find(propName); it != ttv->props.end() && it->second.isReadOnly())
                {
                    // We do infer read-only properties, but we do not infer
                    // separate read and write types.
                    //
                    // If we encounter a case where a free table has a read-only
                    // property that we subsequently sense a write to, we make
                    // the judgement that the property is read-write and that
                    // both the read and write types are the same.

                    Property& prop = it->second;

                    prop.writeTy = prop.readTy;
                    return {{}, *prop.readTy};
                }
                else
                    ttv->props[propName] = Property::rw(result);

                break;
            }
            return {{}, result};
        }

        // if we are in a conditional context, we treat the property as present and `unknown` because
        // we may be _refining_ a table to include that property. we will want to revisit this a bit
        // in the future once luau has support for exact tables since this only applies when inexact.
        if (inConditional)
            return {{}, builtinTypes->unknownType};
    }
    else if (auto mt = get<MetatableType>(subjectType); mt && context == ValueContext::LValue)
    {
        // TODO __newindex: CLI-199848
        return lookupTableProp(constraint, mt->table, propName, context, inConditional, suppressSimplification, seen);
    }
    else if (auto mt = get<MetatableType>(subjectType); mt && context == ValueContext::RValue)
    {
        auto result = lookupTableProp(constraint, mt->table, propName, context, inConditional, suppressSimplification, seen);
        if (!result.blockedTypes.empty() || result.propType)
            return result;

        TypeId mtt = follow(mt->metatable);

        if (get<BlockedType>(mtt))
            return {{mtt}, std::nullopt};
        else if (auto metatable = get<TableType>(mtt))
        {
            auto indexProp = metatable->props.find("__index");
            if (indexProp == metatable->props.end())
                return {{}, result.propType};

            // TODO: __index can be an overloaded function.

            // if the property is write-only, then surely we cannot read from it.
            if (indexProp->second.isWriteOnly())
                return {{}, builtinTypes->errorType};

            TypeId indexType = follow(*indexProp->second.readTy);

            if (auto ft = get<FunctionType>(indexType))
            {
                TypePack rets = extendTypePack(*arena, builtinTypes, ft->retTypes, 1);
                if (1 == rets.head.size())
                    return {{}, rets.head[0]};
                else
                {
                    // This should probably be an error: We need the first result of the MT.__index method,
                    // but it returns 0 values.  See CLI-68672
                    return {{}, builtinTypes->nilType};
                }
            }
            else
                return lookupTableProp(constraint, indexType, propName, context, inConditional, suppressSimplification, seen);
        }
        else if (get<MetatableType>(mtt))
            return lookupTableProp(constraint, mtt, propName, context, inConditional, suppressSimplification, seen);
    }
    else if (auto ct = get<ExternType>(subjectType))
    {
        if (std::optional<TypeId> pending = pendingNominalMember(*ct, propName))
            return {{*pending}, std::nullopt};

        if (auto p = lookupExternTypeProp(ct, propName))
            return {{}, context == ValueContext::RValue ? p->readTy : p->writeTy};

        if (FFlag::LuwuClasses)
        {
            if (ct->metatable)
            {
                if (const TableType* tt = get<TableType>(*ct->metatable))
                {
                    // For user-defined classes, the instance metatable holds metamethods (e.g. __add)
                    // directly in its props rather than under an __index table.
                    if (auto prop = tt->props.find(propName); prop != tt->props.end())
                        return {{}, context == ValueContext::RValue ? prop->second.readTy : prop->second.writeTy};
                }
            }
        }

        if (ct->indexer)
        {
            return {{}, ct->indexer->indexResultType, /* isIndex = */ true};
        }
    }
    else if (auto pt = get<PrimitiveType>(subjectType); pt && pt->metatable)
    {
        const TableType* metatable = get<TableType>(follow(*pt->metatable));
        LUAU_ASSERT(metatable);

        auto indexProp = metatable->props.find("__index");
        if (indexProp == metatable->props.end())
            return {{}, std::nullopt};

        // if the property is write-only, then surely we cannot read from it.
        if (indexProp->second.isWriteOnly())
            return {{}, builtinTypes->errorType};

        return lookupTableProp(constraint, *indexProp->second.readTy, propName, context, inConditional, suppressSimplification, seen);
    }
    else if (auto ft = get<FreeType>(subjectType))
    {
        const TypeId upperBound = follow(ft->upperBound);

        if (get<TableType>(upperBound) || get<PrimitiveType>(upperBound))
        {
            TablePropLookupResult res = lookupTableProp(constraint, upperBound, propName, context, inConditional, suppressSimplification, seen);
            // Here, res.propType is empty if res is a sealed table or a primitive that lacks the property.
            // When this happens, we still want to add to the upper bound of the type.
            if (res.propType)
                return res;
        }

        NotNull<Scope> scope{ft->scope};

        const TypeId newUpperBound = arena->addType(TableType{TableState::Free, TypeLevel{}, scope});

        trackInteriorFreeType(constraint->scope, newUpperBound);

        TableType* tt = getMutable<TableType>(newUpperBound);
        LUAU_ASSERT(tt);
        TypeId propType = freshType(arena, builtinTypes, scope, Polarity::Mixed);
        trackInteriorFreeType(scope, propType);

        switch (context)
        {
        case ValueContext::RValue:
            tt->props[propName] = Property::readonly(propType);
            break;
        case ValueContext::LValue:
            tt->props[propName] = Property::rw(propType);
            break;
        }

        unify(constraint, subjectType, newUpperBound);

        return {{}, propType};
    }
    else if (auto utv = get<UnionType>(subjectType))
    {
        std::vector<TypeId> blocked;
        // Luwu: a TypeIds keeps insertion order. Upstream's std::set orders the options by address.
        TypeIds options;

        for (TypeId ty : utv)
        {
            auto result = lookupTableProp(constraint, ty, propName, context, inConditional, suppressSimplification, seen);
            blocked.insert(blocked.end(), result.blockedTypes.begin(), result.blockedTypes.end());
            if (result.propType)
                options.insert(*result.propType);
        }

        if (!blocked.empty())
            return {std::move(blocked), std::nullopt};

        if (options.empty())
            return {{}, std::nullopt};
        else if (options.size() == 1)
            return {{}, options.front()};
        else if (options.size() == 2 && !suppressSimplification)
        {
            TypeId one = options.front();
            TypeId two = *(options.begin() + 1);

            // if we're in an lvalue context, we need the _common_ type here.
            if (context == ValueContext::LValue)
                return {{}, simplifyIntersection(constraint->scope, constraint->location, one, two)};

            return {{}, simplifyUnion(constraint->scope, constraint->location, one, two)};
        }
        // if we're in an lvalue context, we need the _common_ type here.
        else if (context == ValueContext::LValue)
            return {{}, arena->addType(IntersectionType{options.take()})};
        else
            return {{}, arena->addType(UnionType{options.take()})};
    }
    else if (auto itv = get<IntersectionType>(subjectType))
    {
        std::vector<TypeId> blocked;
        // Luwu: a TypeIds keeps insertion order. Upstream's std::set orders the options by address.
        TypeIds options;

        for (TypeId ty : itv)
        {
            auto result = lookupTableProp(constraint, ty, propName, context, inConditional, suppressSimplification, seen);
            blocked.insert(blocked.end(), result.blockedTypes.begin(), result.blockedTypes.end());
            if (result.propType)
                options.insert(*result.propType);
        }

        if (!blocked.empty())
            return {std::move(blocked), std::nullopt};

        if (options.empty())
            return {{}, std::nullopt};
        else if (options.size() == 1)
            return {{}, options.front()};
        else if (options.size() == 2 && !suppressSimplification)
        {
            TypeId one = options.front();
            TypeId two = *(options.begin() + 1);
            return {{}, simplifyIntersection(constraint->scope, constraint->location, one, two)};
        }
        else
            return {{}, arena->addType(IntersectionType{options.take()})};
    }
    else if (auto pt = get<PrimitiveType>(subjectType))
    {
        // if we are in a conditional context, we treat the property as present and `unknown` because
        // we may be _refining_ a table to include that property. we will want to revisit this a bit
        // in the future once luau has support for exact tables since this only applies when inexact.
        if (inConditional && pt->type == PrimitiveType::Table)
            return {{}, builtinTypes->unknownType};
    }

    return {{}, std::nullopt};
}

template<typename TID>
bool ConstraintSolver::unify(NotNull<const Constraint> constraint, TID subTy, TID superTy)
{
    static_assert(std::is_same_v<TID, TypeId> || std::is_same_v<TID, TypePackId>);

    if (FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
    {
        Unifier2 u2{arena, builtinTypes, constraint->scope, NotNull{&iceReporter}, &uninhabitedTypeFunctions};
        auto result = u2.unify(subTy, superTy);

        for (auto&& cv : u2.incompleteSubtypes)
            inheritBlocks(constraint, pushConstraint(constraint->scope, constraint->location, std::move(cv)));

        for (const auto& [ty, newUpperBounds] : u2.expandedFreeTypes)
        {
            auto& upperBounds = upperBoundContributors[ty];
            for (auto newUpperBound : newUpperBounds)
                upperBounds.emplace_back(constraint->location, newUpperBound);
        }

        switch (result)
        {
        case UnifyResult::OccursCheckFailed:
            reportError(OccursCheckFailed{}, constraint->location);
            return false;
        case UnifyResult::TooComplex:
            reportError(UnificationTooComplex{}, constraint->location);
            return false;
        case UnifyResult::Ok:
        default:
            return true;
        }
    }
    else
    {
        Subtyping subtyping{builtinTypes, arena, normalizer, typeFunctionRuntime, NotNull{&iceReporter}};
        SubtypingUnifier stu{arena, builtinTypes, NotNull{&iceReporter}};
        SubtypingResult result;
        if constexpr (std::is_same_v<TID, TypeId>)
            result = subtyping.isSubtype(subTy, superTy, constraint->scope);
        else if constexpr (std::is_same_v<TID, TypePackId>)
            result = subtyping.isSubtype(subTy, superTy, constraint->scope, {});

        auto unifierResult = stu.dispatchConstraints(constraint, std::move(result.assumedConstraints));

        for (auto& cv : unifierResult.outstandingConstraints)
        {
            auto newConstraint = pushConstraint(constraint->scope, constraint->location, std::move(cv));
            inheritBlocks(constraint, newConstraint);
        }

        for (const auto& [ty, newUpperBounds] : unifierResult.upperBoundContributors)
        {
            auto& upperBounds = upperBoundContributors[ty];
            upperBounds.insert(upperBounds.end(), newUpperBounds.begin(), newUpperBounds.end());
        }

        switch (unifierResult.unified)
        {
        case UnifyResult::OccursCheckFailed:
            reportError(OccursCheckFailed{}, constraint->location);
            return false;
        case UnifyResult::TooComplex:
            reportError(UnificationTooComplex{}, constraint->location);
            return false;
        case UnifyResult::Ok:
        default:
            return true;
        }
    }
}

void ConstraintSolver::block(NotNull<const Constraint> target, NotNull<const Constraint> constraint)
{
    const bool newBlock = cgraph->addDependencyOf(target.get(), constraint.get());

    if (newBlock)
    {
        if (logger)
            logger->pushBlock(constraint, target);

        if (FFlag::DebugLuauLogSolver)
            printf("%s depends on constraint %s\n", toString(*constraint, opts).c_str(), toString(*target, opts).c_str());
    }
}

bool ConstraintSolver::block(TypeId target, NotNull<const Constraint> constraint)
{
    const bool newBlock = cgraph->addDependencyOf(follow(target), constraint.get());

    if (newBlock)
    {
        if (logger)
            logger->pushBlock(constraint, target);

        if (FFlag::DebugLuauLogSolver)
            printf("%s depends on TypeId %s\n", toString(*constraint, opts).c_str(), toString(target, opts).c_str());
    }

    return false;
}

bool ConstraintSolver::block(TypePackId target, NotNull<const Constraint> constraint)
{
    const bool newBlock = cgraph->addDependencyOf(follow(target), constraint.get());

    if (newBlock)
    {
        if (logger)
            logger->pushBlock(constraint, target);

        if (FFlag::DebugLuauLogSolver)
            printf("%s depends on TypePackId %s\n", toString(*constraint, opts).c_str(), toString(target, opts).c_str());
    }

    return false;
}

void ConstraintSolver::inheritBlocks(NotNull<const Constraint> source, NotNull<const Constraint> addition)
{
    cgraph->inheritBlocks(source.get(), addition.get());
}

void ConstraintSolver::unblock(TypeId ty, Location location)
{
    DenseHashSet<TypeId> seen{nullptr};

    TypeId progressed = ty;
    while (true)
    {
        if (seen.find(progressed))
            iceReporter.ice("ConstraintSolver::unblock encountered a self-bound type!", location);
        seen.insert(progressed);

        if (logger)
            logger->popBlock(progressed);

        if (auto bt = get<BoundType>(progressed))
            progressed = bt->boundTo;
        else
            break;
    }

    /**
     * WARNING: It is critical that we pass the unfollowed type here: `unblockTypeOrPack`
     * repairs all of the references from `ty` to its followed type.
     */
    cgraph->unblockTypeOrPack(ty);
}

void ConstraintSolver::unblock(TypePackId progressed, Location)
{
    if (logger)
        logger->popBlock(progressed);

    return cgraph->unblockTypeOrPack(progressed);
}

void ConstraintSolver::reproduceConstraints(NotNull<Scope> scope, const Location& location, const Substitution& subst)
{
    for (auto [_, newTy] : subst.newTypes)
    {
        if (get<TypeFunctionInstanceType>(newTy))
            pushConstraint(scope, location, ReduceConstraint{newTy});
    }

    for (auto [_, newPack] : subst.newPacks)
    {
        if (get<TypeFunctionInstanceTypePack>(newPack))
            pushConstraint(scope, location, ReducePackConstraint{newPack});
    }
}

bool ConstraintSolver::isBlocked(TypeId ty) const
{
    // FIXME CLI-180636: Eventually this should use the same logic as
    // `SubtypingUnifier`, which is that blocked types are only based
    // on their type and any additional state, rather than looking at
    // `uninhabitedTypeFunctions`.
    ty = follow(ty);

    if (auto tfit = get<TypeFunctionInstanceType>(ty))
    {
        // Luwu: an instance another module's solver made never blocks anything. Nothing in this module can reduce it or
        // change its state.
        if (ty->owningArena != arena && !ty->persistent)
            return false;
        if (tfit->state != TypeFunctionInstanceState::Unsolved)
            return false;
        return uninhabitedTypeFunctions.contains(ty) == false;
    }

    return nullptr != get<BlockedType>(ty) || nullptr != get<PendingExpansionType>(ty);
}

bool ConstraintSolver::isBlocked(TypePackId tp) const
{
    tp = follow(tp);

    if (get<TypeFunctionInstanceTypePack>(tp))
        return (tp->owningArena == arena || tp->persistent) && uninhabitedTypeFunctions.contains(tp) == false;

    return nullptr != get<BlockedTypePack>(tp);
}

NotNull<Constraint> ConstraintSolver::pushConstraint(NotNull<Scope> scope, const Location& location, ConstraintV cv)
{
    std::optional<SubtypeConstraintRecord> scr;
    if (auto sc = cv.get_if<SubtypeConstraint>())
        scr.emplace(SubtypeConstraintRecord{sc->subType, sc->superType, SubtypingVariance::Covariant});
    else if (auto ec = cv.get_if<EqualityConstraint>())
        scr.emplace(SubtypeConstraintRecord{ec->assignmentType, ec->resultType, SubtypingVariance::Invariant});

    if (scr)
    {
        if (auto f = seenConstraints.find(*scr))
            return NotNull{*f};
    }

    std::unique_ptr<Constraint> c = std::make_unique<Constraint>(scope, location, std::move(cv));
    NotNull<Constraint> borrow = NotNull(c.get());

    if (scr)
        seenConstraints[*scr] = borrow;

    solverConstraints.push_back(std::move(c));
    unsolvedConstraints.emplace_back(borrow);

    if (solverConstraintLimit > 0)
    {
        --solverConstraintLimit;

        if (solverConstraintLimit == 0)
            reportError(CodeTooComplex{}, location);
    }

    return borrow;
}

TypeId ConstraintSolver::resolveModule(const ModuleInfo& info, const Location& location)
{
    if (info.name.empty())
    {
        reportError(UnknownRequire{}, location);
        return builtinTypes->errorType;
    }

    for (const auto& [location, path] : requireCycles)
    {
        if (!path.empty() && path.front() == info.name)
            return builtinTypes->anyType;
    }

    ModulePtr module = moduleResolver->getModule(info.name);
    if (!module)
    {
        if (!moduleResolver->moduleExists(info.name) && !info.optional)
            reportError(UnknownRequire{moduleResolver->getHumanReadableModuleName(info.name)}, location);

        return builtinTypes->errorType;
    }

    if (module->type != SourceCode::Type::Module)
    {
        reportError(IllegalRequire{module->humanReadableName, "it isn't a ModuleScript"}, location);
        return builtinTypes->errorType;
    }

    TypePackId modulePack = module->returnType;
    if (get<ErrorTypePack>(modulePack))
        return builtinTypes->errorType;

    std::optional<TypeId> moduleType = first(modulePack);
    if (!moduleType)
    {
        reportError(IllegalRequire{module->humanReadableName, {}, IllegalRequire::Returns::Nothing}, location);
        return builtinTypes->errorType;
    }

    // Luwu: upstream lets `require` take the first of several returned values. Luwu reports the rest, which not every
    // runtime supports, and still types the require as the first value.
    auto [returned, returnedTail] = flatten(modulePack);
    if (returned.size() > 1)
    {
        IllegalRequire tooMany{module->humanReadableName, {}, IllegalRequire::Returns::TooMany};
        tooMany.returnCount = returned.size();
        tooMany.returnCountIsMinimum = returnedTail.has_value();
        reportError(std::move(tooMany), location);
    }

    return *moduleType;
}

void ConstraintSolver::reportError(TypeErrorData&& data, const Location& location)
{
    errors.emplace_back(location, std::move(data));
    errors.back().moduleName = module->name;
}

void ConstraintSolver::reportError(TypeError e)
{
    errors.emplace_back(std::move(e));
    errors.back().moduleName = module->name;
}

void ConstraintSolver::queueExpansion(TypeId pendingExpansion, NotNull<Scope> scope, const Location& location)
{
    TypeId target = follow(pendingExpansion);
    if (!get<PendingExpansionType>(target) || queuedExpansions.contains(target))
        return;

    queuedExpansions.insert(target);
    if (!bindCachedExpansion(target, scope, location))
        pushConstraint(scope, location, TypeAliasExpansionConstraint{target});
}

void ConstraintSolver::queueCopiedPendingExpansions(const ApplyTypeFunction& substitution, NotNull<const Constraint> constraint)
{
    // Substitution copies a reference the template hasn't expanded yet (a trait method returning `List<T>`, with `List`
    // declared below the trait) into a new PendingExpansionType that nothing expands. The copies can sit anywhere, also
    // inside another instantiation the substitution cloned, so take them from the substitution's own record.
    for (TypeId copy : copiedPendingExpansions(substitution))
        queueExpansion(copy, constraint->scope, constraint->location);
}

bool ConstraintSolver::bindCachedExpansion(TypeId pendingExpansion, NotNull<Scope> scope, const Location& location)
{
    TypeId target = follow(pendingExpansion);
    const PendingExpansionType* petv = get<PendingExpansionType>(target);
    if (!petv)
        return false;
    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an alias's body gets an instantiation of its own
    // (tryDispatch(TypeAliasExpansionConstraint))
    if (petv->aliasName)
        return false;

    std::optional<TypeFun> tf;
    if (petv->prefix)
        tf = scope->lookupImportedType(petv->prefix->value, petv->name.value);
    else
        tf = scope->lookupType(petv->name.value);

    if (!tf)
        return false;

    const bool isGeneric = !tf->typeParams.empty() || !tf->typePackParams.empty();
    if (!isGeneric)
        return false;

    // A type alias's expansion does more than look up the cache (a table instantiation is cloned and relabeled)
    if (!get<ExternType>(follow(tf->type)))
        return false;

    auto [typeArguments, packArguments] = saturateArguments(arena, builtinTypes, *tf, petv->typeArguments, petv->packArguments);

    // The class's own generics as arguments name the template itself, which tryDispatch(TypeAliasExpansionConstraint)
    // binds to without caching
    TypeId instantiation = nullptr;
    if (isIdentityInstantiation(*tf, typeArguments, packArguments))
        instantiation = tf->type;
    else if (TypeId* cached = instantiatedAliases.find(InstantiationSignature{*tf, typeArguments, packArguments}))
        instantiation = *cached;

    if (!instantiation || follow(instantiation) == target)
        return false;

    emplaceType<BoundType>(asMutable(target), instantiation);
    unblock(target, location);
    return true;
}

void ConstraintSolver::reportInfiniteSelfReference(TypeId reference, TypeId classTemplate, const Location& expansionLocation)
{
    // Report the error at the reference written inside the class, not at `expansionLocation`: the
    // expansion that found the problem can come from any use of the class. The reference's own
    // TypeAliasExpansionConstraint is still unsolved (the reference hasn't been expanded) and carries
    // the reference's location, so look for it. A use of the class can also queue another expansion
    // of the same reference at the use's location. That is why the constraint must also lie inside
    // the class declaration. If none is found, fall back to `expansionLocation`.
    Location location = expansionLocation;
    if (const ExternType* templateEtv = get<ExternType>(classTemplate))
    {
        for (NotNull<const Constraint> c : unsolvedConstraints)
        {
            const TypeAliasExpansionConstraint* expansion = get<TypeAliasExpansionConstraint>(*c);
            bool isThisReference = expansion && follow(expansion->target) == reference;
            if (isThisReference && isInsideClassDeclaration(templateEtv, module->name, c->location))
            {
                location = c->location;
                break;
            }
        }
    }

    for (const TypeError& e : errors)
    {
        if (e.location == location && get<RecursiveRestraintViolation>(e))
            return;
    }

    reportError(RecursiveRestraintViolation{}, location);
}

bool ConstraintSolver::hasUnresolvedConstraints(TypeId ty)
{
    ty = follow(ty);
    return cgraph->hasUnsolvedDependencies(ty);
}

TypeId ConstraintSolver::simplifyIntersection(NotNull<Scope> scope, Location location, TypeId left, TypeId right)
{
    return ::Luau::simplifyIntersection(builtinTypes, arena, left, right).result;
}

TypeId ConstraintSolver::simplifyIntersection(NotNull<Scope> scope, Location location, TypeIds parts)
{
    return ::Luau::simplifyIntersection(builtinTypes, arena, std::move(parts)).result;
}

TypeId ConstraintSolver::simplifyUnion(NotNull<Scope> scope, Location location, TypeId left, TypeId right)
{
    return ::Luau::simplifyUnion(builtinTypes, arena, left, right).result;
}

TypePackId ConstraintSolver::anyifyModuleReturnTypePackGenerics(TypePackId tp)
{
    tp = follow(tp);

    if (const VariadicTypePack* vtp = get<VariadicTypePack>(tp))
    {
        TypeId ty = follow(vtp->ty);
        return get<GenericType>(ty) ? builtinTypes->anyTypePack : tp;
    }

    if (!get<TypePack>(follow(tp)))
        return tp;

    std::vector<TypeId> resultTypes;
    std::optional<TypePackId> resultTail;

    TypePackIterator it = begin(tp);

    for (TypePackIterator e = end(tp); it != e; ++it)
    {
        TypeId ty = follow(*it);
        resultTypes.push_back(get<GenericType>(ty) ? builtinTypes->anyType : ty);
    }

    if (std::optional<TypePackId> tail = it.tail())
        resultTail = anyifyModuleReturnTypePackGenerics(*tail);

    return arena->addTypePack(std::move(resultTypes), resultTail);
}

LUAU_NOINLINE void ConstraintSolver::throwTimeLimitError() const
{
    throw TimeLimitError(module->name);
}

LUAU_NOINLINE void ConstraintSolver::throwUserCancelError() const
{
    throw UserCancelError(module->name);
}

// Instantiate private template implementations for external callers
template bool ConstraintSolver::unify(NotNull<const Constraint> constraint, TypeId subTy, TypeId superTy);
template bool ConstraintSolver::unify(NotNull<const Constraint> constraint, TypePackId subTy, TypePackId superTy);

std::vector<NotNull<Constraint>> borrowConstraints(const std::vector<ConstraintPtr>& constraints)
{
    std::vector<NotNull<Constraint>> result;
    result.reserve(constraints.size());

    for (const auto& c : constraints)
        result.emplace_back(c.get());

    return result;
}

void dump(ConstraintSolver* cs, ToStringOptions& opts)
{
    cs->cgraph->dumpWith(cs->unsolvedConstraints, opts);
}

} // namespace Luau
