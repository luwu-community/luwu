// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "CodeGenWasm.h"

#include <memory>

#include "Luau/AssemblyBuilderWasm.h"
#include "Luau/LogBuilder.h"

#include "EmitCommon.h"
#include "IrLoweringWasm.h"

#include "lobject.h"
#include "lstate.h"

#if defined(CODEGEN_TARGET_WASM)
#include "Luau/CodeGen.h"
#include "Luau/IrBuilder.h"
#include "Luau/NativeProtoExecData.h"

#include "CodeGenLower.h"
#include "NativeState.h"

#include "lfunc.h"

#include <emscripten.h>
#endif

LUAU_FASTFLAG(LuauCIProto)

namespace Luau
{
namespace CodeGen
{
namespace Wasm
{

// The helpers every generated module calls live in one common module, built and instantiated once; the generated modules
// import them from it (as "luwu" functions) instead of each carrying copies
static const char* const kCommonModule = "luwu";

static uint32_t exitContinueVmType(AssemblyBuilderWasm& build)
{
    return build.typeIndex({WasmType::I32, WasmType::I32, WasmType::I32}, {WasmType::I32});
}

static uint32_t exitClearNativeFlagType(AssemblyBuilderWasm& build)
{
    return build.typeIndex({WasmType::I32}, {WasmType::I32});
}

static uint32_t returnType(AssemblyBuilderWasm& build)
{
    return build.typeIndex({WasmType::I32, WasmType::I32, WasmType::I32, WasmType::I32}, {WasmType::I32});
}

static uint32_t interruptType(AssemblyBuilderWasm& build)
{
    return build.typeIndex({WasmType::I32, WasmType::I32, WasmType::I32}, {WasmType::I32});
}

// exit_continue_vm(L, code, pc) -> 1: the VM continues at bytecode instruction pc, and finishes the call. As A64's
// updatePcAndContinueInVm, which falls through to exitContinueVmClearNativeFlag: the code after a failed guard assumes what
// it checked, so a call returning into this function mustn't re-enter it.
static uint32_t buildExitContinueVm(AssemblyBuilderWasm& build, bool exported)
{
    uint32_t type = exitContinueVmType(build);
    uint32_t index = build.beginFunction(type, "exit_continue_vm", exported);
    WasmLocal L = build.param(0), code = build.param(1), pc = build.param(2);
    WasmLocal ci = build.addLocal(WasmType::I32, "ci");

    build.local_get(L);
    build.i32_load(offsetof(lua_State, ci));
    build.local_tee(ci);
    build.local_get(code);
    build.local_get(pc);
    build.i32_const(2); // sizeof(Instruction) == 4
    build.i32_shl();
    build.i32_add();
    build.i32_store(offsetof(CallInfo, savedpc));

    build.local_get(ci);
    build.local_get(ci);
    build.i32_load(offsetof(CallInfo, flags));
    build.i32_const(~LUA_CALLINFO_NATIVE);
    build.i32_and();
    build.i32_store(offsetof(CallInfo, flags));
    build.i32_const(kWasmExitContinueVm);

    build.endFunction();
    return index;
}

// exit_clear_native(L) -> 1: the VM continues the function, which can't be resumed natively anymore
static uint32_t buildExitClearNativeFlag(AssemblyBuilderWasm& build, bool exported)
{
    uint32_t type = exitClearNativeFlagType(build);
    uint32_t index = build.beginFunction(type, "exit_clear_native", exported);
    WasmLocal L = build.param(0);
    WasmLocal ci = build.addLocal(WasmType::I32, "ci");

    build.local_get(L);
    build.i32_load(offsetof(lua_State, ci));
    build.local_tee(ci);
    build.local_get(ci);
    build.i32_load(offsetof(CallInfo, flags));
    build.i32_const(~LUA_CALLINFO_NATIVE);
    build.i32_and();
    build.i32_store(offsetof(CallInfo, flags));
    build.i32_const(kWasmExitContinueVm);

    build.endFunction();
    return index;
}

// return(L, res, src, n) -> WasmExit: returns n values from src (the function's registers) into res (its own slot onwards),
// the way A64's emitReturn does: missing results are nil, then the frame is popped. A caller that's native continues in its
// own WebAssembly frame (kWasmExitReturned); the entry wrapper handles a caller that isn't on the WebAssembly stack.
static uint32_t buildReturn(AssemblyBuilderWasm& build, bool exported)
{
    uint32_t type = returnType(build);
    uint32_t index = build.beginFunction(type, "return", exported);
    WasmLocal L = build.param(0), res = build.param(1), src = build.param(2), n = build.param(3);
    WasmLocal ci = build.addLocal(WasmType::I32, "ci");
    WasmLocal cip = build.addLocal(WasmType::I32, "cip");
    WasmLocal nresults = build.addLocal(WasmType::I32, "nresults");

    // Copy the results down: res is below src
    WasmLabel copyDone = build.block();
    WasmLabel copy = build.loop();
    build.local_get(n);
    build.i32_eqz();
    build.br_if(copyDone);
    build.local_get(res);
    build.local_get(src);
    build.v128_load(0);
    build.v128_store(0);
    build.local_get(res);
    build.i32_const(sizeof(TValue));
    build.i32_add();
    build.local_set(res);
    build.local_get(src);
    build.i32_const(sizeof(TValue));
    build.i32_add();
    build.local_set(src);
    build.local_get(n);
    build.i32_const(1);
    build.i32_sub();
    build.local_tee(n);
    build.br_if(copy);
    build.end(); // loop
    build.end(); // block

    // n counts down to 0 as results are copied; the wanted count, less what was written, is filled with nil
    build.local_get(L);
    build.i32_load(offsetof(lua_State, ci));
    build.local_tee(ci);
    build.i32_load(offsetof(CallInfo, nresults));
    build.local_set(nresults);

    build.comment("results the caller wants beyond those written are nil");
    WasmLabel fillDone = build.block();
    WasmLabel fill = build.loop();
    // written results end at res; the caller wants results up to ci->func + nresults
    build.local_get(res);
    build.local_get(ci);
    build.i32_load(offsetof(CallInfo, func));
    build.local_get(nresults);
    build.i32_const(4); // log2(sizeof(TValue))
    build.i32_shl();
    build.i32_add();
    build.i32_ge_s(); // pointers are below 2^31, and nresults is -1 for all of them
    build.br_if(fillDone);
    build.local_get(res);
    build.i32_const(LUA_TNIL);
    build.i32_store(offsetof(TValue, tt));
    build.local_get(res);
    build.i32_const(sizeof(TValue));
    build.i32_add();
    build.local_set(res);
    build.br(fill);
    build.end(); // loop
    build.end(); // block

    // cip = ci - 1; with a fixed result count, the top is the caller's
    build.local_get(ci);
    build.i32_const(sizeof(CallInfo));
    build.i32_sub();
    build.local_set(cip);

    build.local_get(nresults);
    build.i32_const(0);
    build.i32_ge_s();
    build.if_();
    build.local_get(cip);
    build.i32_load(offsetof(CallInfo, top));
    build.local_set(res);
    build.end();

    build.local_get(L);
    build.local_get(cip);
    build.i32_store(offsetof(lua_State, ci));
    build.local_get(L);
    build.local_get(cip);
    build.i32_load(offsetof(CallInfo, base));
    build.i32_store(offsetof(lua_State, base));
    build.local_get(L);
    build.local_get(res);
    build.i32_store(offsetof(lua_State, top));

    // Returning to C
    build.local_get(ci);
    build.i32_load(offsetof(CallInfo, flags));
    build.i32_const(LUA_CALLINFO_RETURN);
    build.i32_and();
    build.if_();
    build.i32_const(kWasmExitNoContinueVm);
    build.return_();
    build.end();

    // Returning to a function the VM runs
    build.local_get(cip);
    build.i32_load(offsetof(CallInfo, flags));
    build.i32_const(LUA_CALLINFO_NATIVE);
    build.i32_and();
    build.i32_eqz();
    build.if_();
    build.i32_const(kWasmExitContinueVm);
    build.return_();
    build.end();

    build.i32_const(kWasmExitReturned);

    build.endFunction();
    return index;
}

// interrupt(L, code, pc) -> nonzero when the function has to leave (the interrupt yielded): calls the interrupt callback
static uint32_t buildInterrupt(AssemblyBuilderWasm& build, bool exported)
{
    uint32_t type = interruptType(build);
    uint32_t callback = build.typeIndex({WasmType::I32, WasmType::I32}, {});
    uint32_t index = build.beginFunction(type, "interrupt", exported);
    WasmLocal L = build.param(0), code = build.param(1), pc = build.param(2);
    WasmLocal ci = build.addLocal(WasmType::I32, "ci");

    // The interrupt sees the instruction after the one that's interrupted
    build.local_get(L);
    build.i32_load(offsetof(lua_State, ci));
    build.local_tee(ci);
    build.local_get(code);
    build.local_get(pc);
    build.i32_const(1);
    build.i32_add();
    build.i32_const(2);
    build.i32_shl();
    build.i32_add();
    build.i32_store(offsetof(CallInfo, savedpc));

    build.local_get(L);
    build.i32_const(-1);
    build.local_get(L);
    build.i32_load(offsetof(lua_State, global));
    build.i32_load(offsetof(global_State, cb.interrupt));
    build.call_indirect(callback);

    // A yield resumes at the interrupted instruction
    build.local_get(L);
    build.i32_load8_u(offsetof(lua_State, status));
    build.if_();
    build.local_get(L);
    build.i32_load(offsetof(lua_State, ci));
    build.local_tee(ci);
    build.local_get(ci);
    build.i32_load(offsetof(CallInfo, savedpc));
    build.i32_const(sizeof(Instruction));
    build.i32_sub();
    build.i32_store(offsetof(CallInfo, savedpc));
    build.i32_const(1);
    build.return_();
    build.end();

    build.i32_const(0);

    build.endFunction();
    return index;
}

void assembleHelpers(LogBuilder* logger, AssemblyBuilderWasm& build, ModuleHelpers& helpers)
{
    helpers.wasmExitContinueVm = build.importFunction(kCommonModule, "exit_continue_vm", exitContinueVmType(build));
    helpers.wasmExitClearNativeFlag = build.importFunction(kCommonModule, "exit_clear_native", exitClearNativeFlagType(build));
    helpers.wasmReturn = build.importFunction(kCommonModule, "return", returnType(build));
    helpers.wasmInterrupt = build.importFunction(kCommonModule, "interrupt", interruptType(build));
}

void assembleCommonModule(LogBuilder* logger, AssemblyBuilderWasm& build)
{
    buildExitContinueVm(build, /* exported */ true);
    buildExitClearNativeFlag(build, /* exported */ true);
    buildReturn(build, /* exported */ true);
    buildInterrupt(build, /* exported */ true);
}

#if defined(CODEGEN_TARGET_WASM)

// The table slots go through emscripten's addFunction and removeFunction: they reuse freed slots, and keep the JS-side
// cache of table entries (used by the invoke_* wrappers of calls made inside try blocks) in step with the table
EM_JS_DEPS(luwuWasm, "$addFunction,$removeFunction");

// Instantiates a module and puts each of its exports, in order, in a slot of the host's function table, writing the slots
// to slots; returns false if the module doesn't instantiate.
EM_JS(int, luwuWasmInstantiate, (const uint8_t* bytes, int size, int32_t* slots, int count), {
    try
    {
        const module = new WebAssembly.Module(HEAPU8.slice(bytes, bytes + size));
        const table = wasmExports["__indirect_function_table"];
        const instance = new WebAssembly.Instance(module, {env : {memory : wasmMemory, table : table}, luwu : Module.luwuWasmCommon});
        const names = WebAssembly.Module.exports(module).map(e => e.name);

        if (names.length != count)
            return 0;

        for (let i = 0; i < count; i++)
            HEAP32[(slots >> 2) + i] = addFunction(instance.exports[names[i]]);

        return 1;
    }
    catch (e)
    {
        console.error("luwu: native WebAssembly module failed to instantiate: " + e);
        return 0;
    }
});

// Instantiates the common module the generated modules import their helpers from; false if it doesn't instantiate
EM_JS(int, luwuWasmInstantiateCommon, (const uint8_t* bytes, int size), {
    try
    {
        const module = new WebAssembly.Module(HEAPU8.slice(bytes, bytes + size));
        const table = wasmExports["__indirect_function_table"];
        Module.luwuWasmCommon = new WebAssembly.Instance(module, {env : {memory : wasmMemory, table : table}}).exports;
        return 1;
    }
    catch (e)
    {
        console.error("luwu: the common native WebAssembly module failed to instantiate: " + e);
        return 0;
    }
});

// Instantiates the common module the first time a module is compiled; false if it doesn't instantiate
static bool ensureCommonModule()
{
    static const bool instantiated = []()
    {
        AssemblyBuilderWasm build(/* logger= */ nullptr);
        assembleCommonModule(/* logger= */ nullptr, build);
        return build.finalize() && luwuWasmInstantiateCommon(build.code.data(), int(build.code.size())) != 0;
    }();

    return instantiated;
}

// Frees a slot luwuWasmInstantiate filled; the module is collected once none of its exports is in the table
EM_JS(void, luwuWasmRelease, (int slot), {
    removeFunction(slot);
});

// Engines may compile a module synchronously on a browser's main thread only up to a size: 8 MB in Chrome (raised from 4 KB
// in 2023). A module is finished once its functions reach kModuleTargetBytes, and a proto whose functions are larger than
// kProtoMaxBytes stays interpreted, so a module stays under 6 MB.
constexpr uint32_t kModuleTargetBytes = 2u << 20;
constexpr uint32_t kProtoMaxBytes = 4u << 20;

// Which proposals the engine supports, from validating a tiny module that uses each: bit 0 SIMD (v128.const), bit 1 tail
// calls (return_call)
EM_JS(int, luwuWasmFeatures, (), {
    const simd = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 123, 3, 2, 1, 0, 10, 22, 1, 20, 0, 253, 12,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 11
    ]);
    const tailCall = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 3, 3, 2, 0, 0, 10, 9, 2, 2, 0, 11, 4, 0, 18, 0, 11]);
    return (WebAssembly.validate(simd) ? 1 : 0) | (WebAssembly.validate(tailCall) ? 2 : 0);
});

static int engineFeatures()
{
    static int features = luwuWasmFeatures();
    return features;
}

bool hasSimd()
{
    return (engineFeatures() & 1) != 0;
}

bool hasTailCalls()
{
    return (engineFeatures() & 2) != 0;
}

CompilationResult compileModule(const std::vector<Proto*>& protos, const CompilationOptions& options, CompilationStats* stats, const uint32_t* codeEntry)
{
    CompilationResult compilationResult;

    if (!ensureCommonModule())
    {
        compilationResult.result = CodeGenCompilationResult::AllocationFailed;
        return compilationResult;
    }

    struct Compiled
    {
        Proto* proto;
        NativeProtoExecDataPtr execData;
    };

    std::unique_ptr<AssemblyBuilderWasm> build;
    ModuleHelpers helpers;
    std::vector<Compiled> compiled;

    auto startModule = [&]()
    {
        build = std::make_unique<AssemblyBuilderWasm>(/* logger= */ nullptr);
        build->tailCalls = hasTailCalls();
        helpers = ModuleHelpers{};
        assembleHelpers(/* logger= */ nullptr, *build, helpers);
    };

    // Instantiates the module built so far and binds its protos to its functions; false if that fails
    auto finishModule = [&]() -> bool
    {
        if (compiled.empty())
            return true;

        if (!build->finalize())
        {
            compilationResult.result = CodeGenCompilationResult::CodeGenAssemblerFinalizationFailure;
            compiled.clear();
            return false;
        }

        std::vector<int32_t> slots(compiled.size());

        if (!luwuWasmInstantiate(build->code.data(), int(build->code.size()), slots.data(), int(slots.size())))
        {
            compilationResult.result = CodeGenCompilationResult::AllocationFailed;
            compiled.clear();
            return false;
        }

        // The module's functions are exported in order, one for each compiled proto
        for (size_t i = 0; i < compiled.size(); ++i)
        {
            Proto* proto = compiled[i].proto;
            NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(compiled[i].execData.get());
            header.nativeCodeSize = build->code.size() / compiled.size();

            proto->execdata = compiled[i].execData.release();
            proto->exectarget = uintptr_t(slots[i]);
            proto->codeentry = codeEntry;
        }

        if (stats != nullptr)
        {
            stats->functionsCompiled += uint32_t(compiled.size());
            stats->functionsBound += uint32_t(compiled.size());
            stats->nativeCodeSizeBytes += build->code.size();
        }

        compiled.clear();
        return true;
    };

    startModule();
    uint32_t totalIrInstCount = 0;

    for (Proto* proto : protos)
    {
        IrBuilder ir(options.hooks);
        ir.buildFunctionIr(proto);

        unsigned instCount = unsigned(ir.function.instructions.size());

        if (totalIrInstCount + instCount >= unsigned(FInt::CodegenHeuristicsInstructionLimit.value))
        {
            compilationResult.protoFailures.push_back(
                {CodeGenCompilationResult::CodeGenOverflowInstructionLimit, proto->debugname ? getstr(proto->debugname) : "", proto->linedefined}
            );
            continue;
        }

        totalIrInstCount += instCount;

        AssemblyOptions assemblyOptions;
        assemblyOptions.compilationOptions = options;
        CodeGenCompilationResult result = CodeGenCompilationResult::Success;

        uint32_t firstFunction = build->functionCount();
        uint32_t sizeBefore = build->bodySize();

        if (!lowerFunction(ir, /* logger= */ nullptr, *build, helpers, proto, assemblyOptions, /* stats= */ nullptr, result))
        {
            compilationResult.protoFailures.push_back({result, proto->debugname ? getstr(proto->debugname) : "", proto->linedefined});
            continue;
        }

        if (build->bodySize() - sizeBefore > kProtoMaxBytes)
        {
            build->abandonFunctionsFrom(firstFunction);
            compilationResult.protoFailures.push_back(
                {CodeGenCompilationResult::CodeGenOverflowInstructionLimit, proto->debugname ? getstr(proto->debugname) : "", proto->linedefined}
            );
            continue;
        }

        // For each bytecode instruction, the segment that enters the function there (lowerIr put it in asmLocation); then, from
        // the first 8-byte boundary, the number constants the function reads
        uint32_t constantsBase = (uint32_t(proto->sizecode) * sizeof(uint32_t) + 7) & ~7u;
        uint32_t constantsSize = uint32_t(helpers.wasmNumberConstants.size() * sizeof(TValue));
        uint32_t extraBytes = helpers.wasmNumberConstants.empty() ? 0 : constantsBase - uint32_t(proto->sizecode) * sizeof(uint32_t) + constantsSize;
        NativeProtoExecDataPtr execData = createNativeProtoExecData(proto->sizecode, extraBytes / sizeof(uint32_t));

        for (int i = 0; i < proto->sizecode; ++i)
            execData[i] = ir.function.bcMapping[i].asmLocation;

        CODEGEN_ASSERT(uintptr_t(execData.get()) % 8 == 0);
        TValue* constants = reinterpret_cast<TValue*>(reinterpret_cast<uint8_t*>(execData.get()) + constantsBase);

        for (size_t i = 0; i < helpers.wasmNumberConstants.size(); ++i)
            setnvalue(&constants[i], helpers.wasmNumberConstants[i]);

        NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(execData.get());
        header.bytecodeId = uint32_t(proto->bytecodeid);
        header.bytecodeInstructionCount = proto->sizecode;

        compiled.push_back({proto, std::move(execData)});

        if (build->bodySize() >= kModuleTargetBytes)
        {
            if (!finishModule())
                return compilationResult;

            startModule();
        }
    }

    finishModule();
    return compilationResult;
}

using WasmFunction = int (*)(lua_State* L, uint32_t entry, NativeContext* context);

int enter(lua_State* L, Proto* proto, NativeContext* context)
{
    // Calls between generated functions nest on the host stack; an error unwinding through them leaves the depth as it was
    struct DepthGuard
    {
        NativeContext* context;
        uint32_t depth;

        ~DepthGuard()
        {
            context->wasmCallDepth = depth;
        }
    } guard{context, context->wasmCallDepth};

    for (;;)
    {
        CallInfo* ci = L->ci;
        CODEGEN_ASSERT(ci->savedpc >= proto->code && ci->savedpc < proto->code + proto->sizecode);

        uint32_t segment = static_cast<uint32_t*>(proto->execdata)[ci->savedpc - proto->code];

        // The function can't be entered there: the VM finishes this call
        if (segment == ~0u)
        {
            ci->flags &= ~LUA_CALLINFO_NATIVE;
            return kWasmExitContinueVm;
        }

        int result = reinterpret_cast<WasmFunction>(proto->exectarget)(L, segment, context);

        if (result != kWasmExitReturned)
            return result;

        // The function returned into its caller, which is native but isn't on the host stack: enter it where it's waiting
        ci = L->ci;

        if ((ci->flags & LUA_CALLINFO_NATIVE) == 0)
            return kWasmExitContinueVm;

        proto = FFlag::LuauCIProto ? ci->p : clvalue(ci->func)->l.p;

        if (!proto->execdata || !proto->exectarget)
        {
            ci->flags &= ~LUA_CALLINFO_NATIVE;
            return kWasmExitContinueVm;
        }
    }
}

void destroyFunction(Proto* proto)
{
    destroyNativeProtoExecData(static_cast<const uint32_t*>(proto->execdata));
    releaseFunction(proto);
}

void releaseFunction(Proto* proto)
{
    if (proto->exectarget)
        luwuWasmRelease(int(proto->exectarget));

    proto->exectarget = 0;
}

#endif

} // namespace Wasm
} // namespace CodeGen
} // namespace Luau
