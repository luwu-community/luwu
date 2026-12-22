// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/ApplyTypeFunction.h"
#include "Luau/ConstraintSolver.h"
#include "Luau/IterativeTypeFunctionTypeVisitor.h"
#include "Luau/NativeStackGuard.h"
#include "Luau/Normalize.h"
#include "Luau/StringUtils.h"
#include "Luau/TimeTrace.h"
#include "Luau/TypeFunctionError.h"
#include "Luau/UserDefinedTypeFunction.h"
#include "Luau/VisitType.h"

#include "lua.h"
#include "lualib.h"

LUAU_FASTFLAG(LuauTypeFunctionSupportsFrozen)
// Luwu: how long one evaluation of a user type function may run, in milliseconds; 0 for no limit
LUAU_FASTINTVARIABLE(LuwuTypeFunctionTimeLimitMs, 2000)
LUAU_FASTFLAG(LuauTypeFunctionStructuredErrors)
LUAU_FASTFLAG(LuauUdtfReuseTypeUserdatas)

namespace Luau
{

namespace
{

template<typename T>
class ScopedAssign
{
public:
    ScopedAssign(T& target, const T& value)
        : target(&target)
        , oldValue(target)
    {
        target = value;
    }

    ~ScopedAssign()
    {
        *target = oldValue;
    }

private:
    T* target = nullptr;
    T oldValue;
};

} // namespace

struct FindUserTypeFunctionBlockers : TypeOnceVisitor
{
    NotNull<TypeFunctionContext> ctx;
    DenseHashSet<TypeId> blockingTypeMap{nullptr};
    std::vector<TypeId> blockingTypes;

    explicit FindUserTypeFunctionBlockers(NotNull<TypeFunctionContext> ctx)
        : TypeOnceVisitor("FindUserTypeFunctionBlockers", /* skipBoundTypes */ true)
        , ctx(ctx)
    {
    }

    bool visit(TypeId ty) override
    {
        if (isPending(ty, ctx->solver))
        {
            if (!blockingTypeMap.contains(ty))
            {
                blockingTypeMap.insert(ty);
                blockingTypes.push_back(ty);
            }
        }
        return true;
    }

    bool visit(TypePackId tp) override
    {
        return true;
    }

    bool visit(TypeId ty, const ExternType&) override
    {
        return false;
    }
};

struct FreezeTypeFunctionTypes : IterativeTypeFunctionTypeVisitor
{
    FreezeTypeFunctionTypes()
        : IterativeTypeFunctionTypeVisitor("FreezeTypeFunctionTypes")
    {
    }

    bool visit(TypeFunctionTypeId ty) override
    {
        const_cast<TypeFunctionType*>(ty)->frozen = true;
        return true;
    }
};

// The most calls of type aliases from type functions that are reduced inside each other. An alias whose type calls a type
// function that calls the alias again (`type b<T> = c<T>` where `c` calls `b`) would otherwise recurse until the stack
// overflows.
static constexpr int kMaxAliasCallDepth = 100;

// The C stack each nested alias call must leave free. A level takes about 5KB in optimized builds and several times that
// in MSVC debug builds, whose 1MB stack runs out before `kMaxAliasCallDepth` levels.
static constexpr uintptr_t kAliasCallStackMargin = 256 * 1024;

struct AliasCallDepth
{
    TypeFunctionRuntime* runtime;

    explicit AliasCallDepth(TypeFunctionRuntime* runtime)
        : runtime(runtime)
    {
        runtime->aliasCallDepth++;
    }

    ~AliasCallDepth()
    {
        runtime->aliasCallDepth--;
    }
};

static int evaluateTypeAliasCall(lua_State* L)
{
    TypeFun* tf = static_cast<TypeFun*>(lua_tolightuserdata(L, lua_upvalueindex(1)));

    TypeFunctionRuntime* runtime = getTypeFunctionRuntime(L);
    TypeFunctionRuntimeBuilderState* runtimeBuilder = runtime->runtimeBuilder;

    ApplyTypeFunction applyTypeFunction{runtimeBuilder->ctx->arena};

    int argumentCount = lua_gettop(L);
    std::vector<TypeId> rawTypeArguments;

    for (int i = 0; i < argumentCount; i++)
    {
        TypeFunctionTypeId tfty = getTypeUserData(L, i + 1);
        TypeId ty = deserialize(tfty, runtimeBuilder);

        if (FFlag::LuauTypeFunctionStructuredErrors ? !runtimeBuilder->errors.empty() : !runtimeBuilder->errors_DEPRECATED.empty())
            luaL_error(L, "failed to deserialize type at argument %d", i + 1);

        rawTypeArguments.push_back(ty);
    }

    // Check if we have enough arguments, by typical typechecking rules
    size_t typesRequired = tf->typeParams.size();
    size_t packsRequired = tf->typePackParams.size();

    size_t typesProvided = rawTypeArguments.size() > typesRequired ? typesRequired : rawTypeArguments.size();
    size_t extraTypes = rawTypeArguments.size() > typesRequired ? rawTypeArguments.size() - typesRequired : 0;
    size_t packsProvided = 0;

    if (extraTypes != 0 && packsProvided == 0)
    {
        // Extra types are only collected into a pack if a pack is expected
        if (packsRequired != 0)
            packsProvided += 1;
        else
            typesProvided += extraTypes;
    }

    for (size_t i = typesProvided; i < typesRequired; ++i)
    {
        if (tf->typeParams[i].defaultValue)
            typesProvided += 1;
    }

    for (size_t i = packsProvided; i < packsRequired; ++i)
    {
        if (tf->typePackParams[i].defaultValue)
            packsProvided += 1;
    }

    if (extraTypes == 0 && packsProvided + 1 == packsRequired)
        packsProvided += 1;

    if (typesProvided != typesRequired || packsProvided != packsRequired)
        luaL_error(L, "not enough arguments to call");

    // Prepare final types and packs
    auto [types, packs] = saturateArguments(runtimeBuilder->ctx->arena, runtimeBuilder->ctx->builtins, *tf, rawTypeArguments, {});

    for (size_t i = 0; i < types.size(); ++i)
        applyTypeFunction.typeArguments[tf->typeParams[i].ty] = types[i];

    for (size_t i = 0; i < packs.size(); ++i)
        applyTypeFunction.typePackArguments[tf->typePackParams[i].tp] = packs[i];

    std::optional<TypeId> maybeInstantiated = applyTypeFunction.substitute(tf->type);

    if (!maybeInstantiated.has_value())
    {
        luaL_error(L, "failed to instantiate type alias");
        return 1;
    }

    TypeId target = follow(*maybeInstantiated);

    if (runtime->aliasCallDepth >= kMaxAliasCallDepth)
        luaL_error(L, "type alias calls are nested more than %d deep", kMaxAliasCallDepth);

    if (!NativeStackGuard().hasRemaining(kAliasCallStackMargin))
        luaL_error(L, "type alias calls are nested too deep for the stack");

    AliasCallDepth depth{runtime};
    FunctionGraphReductionResult result = reduceTypeFunctions(target, Location{}, runtimeBuilder->ctx);

    if (!result.errors.empty())
        luaL_error(L, "failed to reduce type function with: %s", toString(result.errors.front()).c_str());

    TypeFunctionTypeId serializedTy = serialize(follow(target), runtimeBuilder);

    if (FFlag::LuauTypeFunctionStructuredErrors)
    {
        if (!runtimeBuilder->errors.empty())
            luaL_error(L, "%s", toString(runtimeBuilder->errors.front()).c_str());
    }
    else
    {
        if (!runtimeBuilder->errors_DEPRECATED.empty())
            luaL_error(L, "%s", runtimeBuilder->errors_DEPRECATED.front().c_str());
    }

    if (!serializedTy)
        luaL_error(L, "Complexity limit reached when passing a type to a type alias");

    if (FFlag::LuauTypeFunctionSupportsFrozen)
    {
        FreezeTypeFunctionTypes freezer{};
        freezer.run(serializedTy);
    }

    if (FFlag::LuauUdtfReuseTypeUserdatas)
        pushType(L, serializedTy);
    else
        allocTypeUserDataCopy(L, serializedTy, /* frozen */ true);

    return 1;
}

// Luwu doc references: metadata the run set on a class, object or trait (shared types) goes on the call's own type, which
// the solver binds to the result and keeps the metadata through that. An error when it was set on one that isn't returned.
static std::optional<std::string> applyNominalMetadata(TypeId instance, TypeFunctionTypeId result, TypeFunctionRuntimeBuilderState* state)
{
    for (TypeFunctionTypeId documented : state->ctx->typeFunctionRuntime->nominalMetadata)
    {
        if (documented != result)
        {
            const TypeFunctionExternType* nominal = get<TypeFunctionExternType>(documented);
            std::string name = nominal && nominal->externTy ? toString(nominal->externTy) : "type";
            return format(
                "type.setmetadata: '%s' is shared by every use of it, so its metadata only applies when the type function returns it",
                name.c_str()
            );
        }
    }

    if (!state->ctx->typeFunctionRuntime->nominalMetadata.empty())
        asMutable(instance)->metadata = deserializeMetadata(result, state);
    return std::nullopt;
}

// Luwu: whether a type is or contains an error type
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
};

// Luwu: calls the type function on the stack. One that raised (out of memory, past its time limit) may leave garbage
// that holds most of the heap's limit, which every later evaluation would then run out of, so it's collected now.
static int callTypeFunction(lua_State* L, int argumentCount)
{
    int status = lua_pcall(L, argumentCount, 1, 0);
    if (status != LUA_OK)
        lua_gc(L, LUA_GCCOLLECT, 0);
    return status;
}

TypeFunctionReductionResult<TypeId> userDefinedTypeFunction(
    TypeId instance,
    const std::vector<TypeId>& typeParams,
    const std::vector<TypePackId>& packParams,
    NotNull<TypeFunctionContext> ctx
)
{
    auto typeFunction = getMutable<TypeFunctionInstanceType>(instance);
    LUAU_ASSERT(typeFunction);

    if (typeFunction->userFuncData.owner.expired())
    {
        ctx->ice->ice("user-defined type function module has expired");
        return {std::nullopt, Reduction::Erroneous, {}, {}};
    }

    if (!typeFunction->userFuncName || !typeFunction->userFuncData.definition)
    {
        ctx->ice->ice("all user-defined type functions must have an associated function definition");
        return {std::nullopt, Reduction::Erroneous, {}, {}};
    }

    // If type functions cannot be evaluated because of errors in the code, we do not generate any additional ones
    if (!ctx->typeFunctionRuntime->allowEvaluation || typeFunction->userFuncData.definition->hasErrors)
        return {ctx->builtins->errorType, Reduction::MaybeOk, {}, {}};

    FindUserTypeFunctionBlockers check{ctx};

    for (auto typeParam : typeParams)
        check.traverse(follow(typeParam));

    // Check that our environment doesn't depend on any type aliases that are blocked
    for (auto& [name, definition] : typeFunction->userFuncData.environmentAlias)
    {
        if (definition.first->typeParams.empty() && definition.first->typePackParams.empty())
            check.traverse(follow(definition.first->type));
    }

    if (!check.blockingTypes.empty())
        return {std::nullopt, Reduction::MaybeOk, check.blockingTypes, {}};

    // Luwu: an argument that is or contains an error (an unknown type, a misused `literal<T>`, ...) was reported where it
    // is written. The call is an error too, quietly, as any other use of an error type is: a second message about it
    // would only repeat the first. Upstream tries to pass it in and reports "Type functions do not currently support
    // types of the form '*error-type*'".
    for (TypeId typeParam : typeParams)
    {
        ErrorTypeFinder finder;
        finder.traverse(typeParam);
        if (finder.found)
            return {ctx->builtins->errorType, Reduction::MaybeOk, {}, {}};
    }

    // Ensure that whole type function environment is registered
    for (auto& [name, definition] : typeFunction->userFuncData.environmentFunction)
    {
        // Cannot evaluate if a potential dependency couldn't be parsed
        if (definition.first->hasErrors)
            return {ctx->builtins->errorType, Reduction::MaybeOk, {}, {}};

        bool registrationFailed = FFlag::LuauTypeFunctionStructuredErrors
                                      ? ctx->typeFunctionRuntime->registerFunction(definition.first).has_value()
                                      : ctx->typeFunctionRuntime->registerFunction_DEPRECATED(definition.first).has_value();
        if (registrationFailed)
        {
            // Failure to register at this point means that original definition had to error out and should not have been present in the
            // environment
            ctx->ice->ice("user-defined type function reference cannot be registered");
            return {std::nullopt, Reduction::Erroneous, {}, {}};
        }
    }

    AstName name = typeFunction->userFuncData.definition->name;

    lua_State* global = ctx->typeFunctionRuntime->state.get();

    if (global == nullptr)
        return {std::nullopt, Reduction::Erroneous, {}, {}, format("'%s' type function: cannot be evaluated in this context", name.value)};

    // Separate sandboxed thread for individual execution and private globals
    lua_State* L = lua_newthread(global);
    LuauTempThreadPopper popper(global);

    std::unique_ptr<TypeFunctionRuntimeBuilderState> runtimeBuilder = std::make_unique<TypeFunctionRuntimeBuilderState>(ctx);

    ScopedAssign setRuntimeBuilder(ctx->typeFunctionRuntime->runtimeBuilder, runtimeBuilder.get());
    ScopedAssign enableReduction(ctx->normalizer->sharedState->reentrantTypeReduction, false);

    // Build up the environment table of each function we have visible
    for (auto& [_, curr] : typeFunction->userFuncData.environmentFunction)
    {
        // Environment table has to be filled only once in the current execution context
        if (ctx->typeFunctionRuntime->initialized.find(curr.first))
            continue;
        ctx->typeFunctionRuntime->initialized.insert(curr.first);

        lua_pushlightuserdata(L, curr.first);
        lua_gettable(L, LUA_REGISTRYINDEX);

        if (!lua_isfunction(L, -1))
        {
            ctx->ice->ice("user-defined type function reference cannot be found in the registry");
            return {std::nullopt, Reduction::Erroneous, {}, {}};
        }

        // Build up the environment of the current function, where some might not be visible
        lua_pushlightuserdata(L, getTypeFunctionEnvironmentKey(curr.first));
        lua_gettable(L, LUA_REGISTRYINDEX);

        if (!lua_istable(L, -1))
        {
            ctx->ice->ice("user-defined type function environment cannot be found in the registry");
            return {std::nullopt, Reduction::Erroneous, {}, {}};
        }

        lua_setreadonly(L, -1, false);

        for (auto& [name, definition] : typeFunction->userFuncData.environmentFunction)
        {
            // Filter visibility based on original scope depth
            if (definition.second >= curr.second)
            {
                lua_pushlightuserdata(L, definition.first);
                lua_gettable(L, LUA_REGISTRYINDEX);

                if (!lua_isfunction(L, -1))
                    break; // Don't have to report an error here, we will visit each function in outer loop

                lua_setfield(L, -2, name.c_str());
            }
        }

        for (auto& [name, definition] : typeFunction->userFuncData.environmentAlias)
        {
            // Filter visibility based on original scope depth
            if (definition.second >= curr.second)
            {
                if (definition.first->typeParams.empty() && definition.first->typePackParams.empty())
                {
                    TypeId ty = follow(definition.first->type);

                    // This is checked at the top of the function, and should still be true.
                    LUAU_ASSERT(!isPending(ty, ctx->solver));

                    TypeFunctionTypeId serializedTy = serialize(ty, runtimeBuilder.get());

                    // Only register aliases that are representable in type environment
                    if (serializedTy &&
                        (FFlag::LuauTypeFunctionStructuredErrors ? runtimeBuilder->errors.empty() : runtimeBuilder->errors_DEPRECATED.empty()))
                    {
                        if (FFlag::LuauTypeFunctionSupportsFrozen)
                        {
                            FreezeTypeFunctionTypes freezer{};
                            freezer.run(serializedTy);
                        }

                        if (FFlag::LuauUdtfReuseTypeUserdatas)
                            pushType(L, serializedTy);
                        else
                            allocTypeUserDataCopy(L, serializedTy, /* frozen */ true);

                        lua_setfield(L, -2, name.c_str());
                    }
                }
                else
                {
                    lua_pushlightuserdata(L, definition.first);
                    lua_pushcclosure(L, evaluateTypeAliasCall, name.c_str(), 1);
                    lua_setfield(L, -2, name.c_str());
                }
            }
        }

        lua_setreadonly(L, -1, true);
        lua_pop(L, 2);
    }

    // Fetch the function we want to evaluate
    lua_pushlightuserdata(L, typeFunction->userFuncData.definition);
    lua_gettable(L, LUA_REGISTRYINDEX);

    if (!lua_isfunction(L, -1))
    {
        ctx->ice->ice("user-defined type function reference cannot be found in the registry");
        return {std::nullopt, Reduction::Erroneous, {}, {}};
    }

    resetTypeFunctionState(L);

    // Push serialized arguments onto the stack
    for (auto typeParam : typeParams)
    {
        TypeId ty = follow(typeParam);
        // This is checked at the top of the function, and should still be true.
        LUAU_ASSERT(!isPending(ty, ctx->solver));

        TypeFunctionTypeId serializedTy = serialize(ty, runtimeBuilder.get());

        // Check if there were any errors while serializing
        if (FFlag::LuauTypeFunctionStructuredErrors)
        {
            if (!runtimeBuilder->errors.empty())
                return {std::nullopt, Reduction::Erroneous, {}, {}, toString(runtimeBuilder->errors.front())};
        }
        else
        {
            if (runtimeBuilder->errors_DEPRECATED.size() != 0)
                return {std::nullopt, Reduction::Erroneous, {}, {}, runtimeBuilder->errors_DEPRECATED.front()};
        }

        if (!serializedTy)
            return {std::nullopt, Reduction::Erroneous, {}, {}, "Complexity limit reached when passing a type to a type function"};

        if (FFlag::LuauUdtfReuseTypeUserdatas)
            pushType(L, serializedTy);
        else
            allocTypeUserDataCopy(L, serializedTy);
    }

    // Set up an interrupt handler for type functions to respect type checking limits and LSP cancellation requests.
    lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
    {
        auto ctx = static_cast<const TypeFunctionRuntime*>(lua_getthreaddata(lua_mainthread(L)));
        if (ctx->limits->finishTime && TimeTrace::getClock() > *ctx->limits->finishTime)
            throw TimeLimitError(ctx->ice->moduleName);

        if (ctx->limits->cancellationToken && ctx->limits->cancellationToken->requested())
            throw UserCancelError(ctx->ice->moduleName);

        // Luwu: each evaluation has a time limit of its own, reported as the type function's error. Upstream stops only
        // at the module's time limit, which an embedder may not set, so a loop in a type function being typed ran
        // forever. Not during a GC step (`gc >= 0`), which can't raise an error.
        bool overTime = gc < 0 && ctx->evaluationDeadline > 0.0 && TimeTrace::getClock() > ctx->evaluationDeadline;
        if (overTime)
            luaL_error(L, "type function ran for more than %d ms; does it loop forever?", FInt::LuwuTypeFunctionTimeLimitMs.value);
    };

    double deadline = FInt::LuwuTypeFunctionTimeLimitMs > 0 ? TimeTrace::getClock() + FInt::LuwuTypeFunctionTimeLimitMs * 0.001 : 0.0;
    ScopedAssign setDeadline(ctx->typeFunctionRuntime->evaluationDeadline, deadline);

    ctx->typeFunctionRuntime->messages.clear();
    ctx->typeFunctionRuntime->nominalMetadata.clear();

    if (FFlag::LuauTypeFunctionStructuredErrors)
    {
        if (auto error = checkResultForError(L, name.value, callTypeFunction(L, int(typeParams.size()))))
            return {std::nullopt, Reduction::Erroneous, {}, {}, toString(*error), ctx->typeFunctionRuntime->messages};
    }
    else
    {
        if (auto error = checkResultForError_DEPRECATED(L, name.value, callTypeFunction(L, int(typeParams.size()))))
            return {std::nullopt, Reduction::Erroneous, {}, {}, std::move(error), ctx->typeFunctionRuntime->messages};
    }

    // If the return value is not a type userdata, return with error message
    if (!isTypeUserData(L, 1))
    {
        return {
            std::nullopt,
            Reduction::Erroneous,
            {},
            {},
            format("'%s' type function: returned a non-type value", name.value),
            ctx->typeFunctionRuntime->messages
        };
    }

    TypeFunctionTypeId retTypeFunctionTypeId = getTypeUserData(L, 1);

    // Luwu: `return types.error(message)` reports exactly `message`
    if (const TypeFunctionErrorType* error = get<TypeFunctionErrorType>(retTypeFunctionTypeId))
        return {std::nullopt, Reduction::Erroneous, {}, {}, error->message, ctx->typeFunctionRuntime->messages};

    if (FFlag::LuauTypeFunctionStructuredErrors)
    {
        // No errors should be present here since we should've returned already if any were raised during serialization.
        LUAU_ASSERT(runtimeBuilder->errors.empty());

        TypeId retTypeId = deserialize(retTypeFunctionTypeId, runtimeBuilder.get());

        // At least 1 error occurred while deserializing
        if (!runtimeBuilder->errors.empty())
            return {std::nullopt, Reduction::Erroneous, {}, {}, toString(runtimeBuilder->errors.front()), ctx->typeFunctionRuntime->messages};

        if (std::optional<std::string> error = applyNominalMetadata(instance, retTypeFunctionTypeId, runtimeBuilder.get()))
            return {std::nullopt, Reduction::Erroneous, {}, {}, std::move(error), ctx->typeFunctionRuntime->messages};

        return {retTypeId, Reduction::MaybeOk, {}, {}, std::nullopt, ctx->typeFunctionRuntime->messages};
    }
    else
    {
        // No errors should be present here since we should've returned already if any were raised during serialization.
        LUAU_ASSERT(runtimeBuilder->errors_DEPRECATED.size() == 0);

        TypeId retTypeId = deserialize(retTypeFunctionTypeId, runtimeBuilder.get());

        // At least 1 error occurred while deserializing
        if (runtimeBuilder->errors_DEPRECATED.size() > 0)
            return {std::nullopt, Reduction::Erroneous, {}, {}, runtimeBuilder->errors_DEPRECATED.front(), ctx->typeFunctionRuntime->messages};

        if (std::optional<std::string> error = applyNominalMetadata(instance, retTypeFunctionTypeId, runtimeBuilder.get()))
            return {std::nullopt, Reduction::Erroneous, {}, {}, std::move(error), ctx->typeFunctionRuntime->messages};

        return {retTypeId, Reduction::MaybeOk, {}, {}, std::nullopt, ctx->typeFunctionRuntime->messages};
    }
}

} // namespace Luau
