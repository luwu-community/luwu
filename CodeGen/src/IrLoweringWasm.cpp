// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "IrLoweringWasm.h"

#include "Luau/Bytecode.h"
#include "Luau/CodeGenOptions.h"
#include "Luau/IrDump.h"
#include "Luau/IrUtils.h"
#include "Luau/LogBuilder.h"
#include "Luau/StringUtils.h"

#include "EmitCommon.h"
#include "NativeState.h"
#include "generated/LoweringRulesWasm.h"

#include "lobject.h"
#include "lstate.h"

LUAU_FASTFLAG(LuauCIProto)

// A wasm function with more segments than this is split into chunks of at least this many, which tail call each other
LUAU_FASTINTVARIABLE(CodegenWasmChunkSegments, 512)

namespace Luau
{
namespace CodeGen
{
namespace Wasm
{

uint32_t protoFunctionType(AssemblyBuilderWasm& build)
{
    return build.typeIndex({WasmType::I32, WasmType::I32, WasmType::I32}, {WasmType::I32});
}

// The largest product of a chunk's segments and locals that's compiled: V8 ran out of memory tiering up one with 2130
// segments and 1619 locals (before locals were reused), while the largest in the conformance tests now is about 40000
constexpr uint64_t kMaxSegmentLocalProduct = 1000000;

// V8's limits (wasm-limits.h), which other engines share or exceed: locals of a function (with its 3 parameters), and the
// targets of a br_table
constexpr uint32_t kMaxFunctionLocals = 50000 - 3;
constexpr uint32_t kMaxBrTableTargets = 65520;

WasmType wasmTypeOf(IrValueKind kind)
{
    switch (kind)
    {
    case IrValueKind::Int64:
        return WasmType::I64;
    case IrValueKind::Float:
        return WasmType::F32;
    case IrValueKind::Double:
        return WasmType::F64;
    case IrValueKind::Tvalue:
        return WasmType::V128;
    default:
        return WasmType::I32; // tags, ints and pointers
    }
}

IrLoweringWasm::IrLoweringWasm(LogBuilder* logger, AssemblyBuilderWasm& build, ModuleHelpers& helpers, IrFunction& function, LoweringStats* stats)
    : logger(logger)
    , build(build)
    , helpers(helpers)
    , function(function)
    , stats(stats)
{
}

bool IrLoweringWasm::lowerFunction(const std::vector<uint32_t>& sortedBlocks, const AssemblyOptions& options, int bytecodeid, const char* name)
{
    // For each IR instruction that begins a bytecode instruction, which bytecode instruction is it?
    std::vector<uint32_t> bcLocations(function.instructions.size() + 1, ~0u);

    for (size_t i = 0; i < function.bcMapping.size(); ++i)
    {
        uint32_t irLocation = function.bcMapping[i].irLocation;

        if (irLocation != ~0u)
            bcLocations[irLocation] = uint32_t(i);
    }

    // The bytecode instructions the VM can enter the function at, besides its start: the one after a call (where a callee run
    // by the VM returns into this frame, or a coroutine resumes after a yield), and one with an interrupt check (where a
    // coroutine resumes after its interrupt callback yielded). Entering anywhere else, the VM finishes the call.
    std::vector<bool> reentry(function.bcMapping.size(), false);

    if (function.proto)
    {
        for (int pc = 0; pc < function.proto->sizecode;)
        {
            LuauOpcode op = LuauOpcode(LUAU_INSN_OP(function.proto->code[pc]));
            pc += getOpLength(op);

            if ((op == LOP_CALL || op == LOP_CALLFB) && pc < int(reentry.size()))
                reentry[pc] = true;
        }
    }

    for (IrInst& inst : function.instructions)
    {
        if (inst.cmd == IrCmd::INTERRUPT && OP_A(inst).kind == IrOpKind::Constant && function.uintOp(OP_A(inst)) < reentry.size())
            reentry[function.uintOp(OP_A(inst))] = true;
    }

    // Segments: each block, split where the VM can enter the function
    CODEGEN_ASSERT(!sortedBlocks.empty() && sortedBlocks[0] == 0 && function.entryBlock == 0);

    std::vector<uint32_t> segmentStart; // the instruction each segment starts at
    blockSegment.assign(function.blocks.size(), ~0u);
    entrySegments.assign(function.bcMapping.size(), ~0u);

    for (uint32_t blockIndex : sortedBlocks)
    {
        IrBlock& block = function.blocks[blockIndex];

        if (block.kind == IrBlockKind::Dead)
            continue;

        blockSegment[blockIndex] = uint32_t(segmentStart.size());
        segmentStart.push_back(block.start);

        for (uint32_t index = block.start; index <= block.finish; index++)
        {
            if (bcLocations[index] == ~0u)
                continue;

            if (index != block.start)
            {
                if (!reentry[bcLocations[index]])
                    continue;

                segmentStart.push_back(index);
            }

            entrySegments[bcLocations[index]] = uint32_t(segmentStart.size() - 1);
        }
    }

    // Entering the function runs its entry block, whichever bytecode instruction that starts at
    if (!entrySegments.empty())
        entrySegments[0] = 0;

    locals.assign(function.instructions.size(), WasmLocal{});
    computeLiveness(sortedBlocks);
    computeChunks(segmentStart);

    uint32_t firstFunction = build.functionCount();
    entryFunction = firstFunction;
    numberConstants.clear();
    bool split = chunkFirst.size() > 1;
    chunkFunctionBase = split ? firstFunction + 1 : firstFunction;
    segmentLabels.assign(segmentStart.size(), WasmLabel{});

    if (split)
    {
        // The proto's function runs the chunk its entry segment is in
        build.beginFunction(protoFunctionType(build), name, /* exported */ true);

        for (size_t k = chunkFirst.size() - 1; k > 0; --k)
        {
            build.local_get(build.param(1));
            build.i32_const(int32_t(chunkFirst[k]));
            build.i32_ge_u();
            build.if_();
            build.local_get(build.param(0));
            build.local_get(build.param(1));
            build.local_get(build.param(2));
            build.return_call(chunkFunctionBase + uint32_t(k));
            build.end();
        }

        build.local_get(build.param(0));
        build.local_get(build.param(1));
        build.local_get(build.param(2));
        build.return_call(chunkFunctionBase);
        build.endFunction();
    }

    std::string emptyLog;
    IrToStringContext ctx{logger ? logger->text : emptyLog, function.blocks, function.constants, function.cfg, function.vmExitInfo, function.proto};

    IrBlock dummy;
    dummy.start = ~0u;
    uint32_t nextSegment = 0;
    uint32_t nextChunk = 0;

    for (size_t i = 0; i < sortedBlocks.size(); ++i)
    {
        uint32_t blockIndex = sortedBlocks[i];
        IrBlock& block = function.blocks[blockIndex];

        if (block.kind == IrBlockKind::Dead)
            continue;

        if (options.includeIr && logger)
        {
            if (options.includeIrPrefix == IncludeIrPrefix::Yes)
                logger->formatAppend("# ");

            toStringDetailed(ctx, block, blockIndex, options.includeUseInfo, options.includeCfgInfo, options.includeRegFlowInfo);
        }

        IrBlock& next = getNextBlock(function, sortedBlocks, dummy, i);

        for (uint32_t index = block.start; index <= block.finish; index++)
        {
            if (nextSegment < segmentStart.size() && segmentStart[nextSegment] == index)
            {
                if (nextChunk < chunkFirst.size() && chunkFirst[nextChunk] == nextSegment)
                {
                    if (nextChunk > 0 && !finishChunk(uint32_t(segmentStart.size())))
                    {
                        build.abandonFunctionsFrom(firstFunction);
                        return false;
                    }

                    beginChunk(nextChunk++, name, split, uint32_t(segmentStart.size()));
                }

                build.end(); // the block before this segment
                currSegment = nextSegment++;

                // A block might establish a safe environment right at the start
                if (index == block.start && (block.flags & kBlockFlagSafeEnvCheck) != 0)
                {
                    CODEGEN_ASSERT(block.startpc != kBlockNoStartPc);
                    checkSafeEnv(IrOp{IrOpKind::VmExit, block.startpc});
                }
            }

            uint32_t bcLocation = bcLocations[index];

            if ((options.includeIr || options.includeAssembly) && options.annotator && bcLocation != ~0u && logger)
                options.annotator(options.annotatorContext, ctx.result, bytecodeid, bcLocation);

            IrInst& inst = function.instructions[index];

            // Pseudo instructions aren't lowered
            if (isPseudo(inst.cmd))
                continue;

            if (options.includeIr && logger)
            {
                if (options.includeIrPrefix == IncludeIrPrefix::Yes)
                    logger->formatAppend("# ");

                toStringDetailed(ctx, block, blockIndex, inst, index, options.includeUseInfo);
            }

            lowerInst(inst, index, next);
            freeDeadLocals(inst, index);

            if (error)
            {
                build.abandonFunctionsFrom(firstFunction);
                return false;
            }
        }
    }

    CODEGEN_ASSERT(nextSegment == segmentStart.size());
    CODEGEN_ASSERT(nextChunk == chunkFirst.size());

    if (!finishChunk(uint32_t(segmentStart.size())))
    {
        build.abandonFunctionsFrom(firstFunction);
        return false;
    }

    return true;
}

void IrLoweringWasm::computeChunks(const std::vector<uint32_t>& segmentStart)
{
    chunkFirst.assign(1, 0);
    segmentChunk.assign(segmentStart.size(), 0);

    uint32_t chunkSegments = uint32_t(std::max(FInt::CodegenWasmChunkSegments.value, 1));

    // Chunks go to each other's segments with tail calls
    if (segmentStart.size() <= chunkSegments || !build.tailCalls)
        return;

    // How many values are live into each position: defined before it, and used at it or after
    std::vector<int> liveDelta(function.instructions.size() + 2, 0);

    for (uint32_t index = 0; index < function.instructions.size(); index++)
    {
        if (position[index] != ~0u && lastUse[index] != ~0u && lastUse[index] > position[index])
        {
            liveDelta[position[index] + 1]++;
            liveDelta[lastUse[index] + 1]--;
        }
    }

    std::vector<int> liveAt(liveDelta.size(), 0);
    int live = 0;

    for (size_t pos = 0; pos < liveDelta.size(); pos++)
        liveAt[pos] = live += liveDelta[pos];

    for (uint32_t segment = 1; segment < segmentStart.size(); segment++)
    {
        if (segment - chunkFirst.back() >= chunkSegments && liveAt[position[segmentStart[segment]]] == 0)
            chunkFirst.push_back(segment);

        segmentChunk[segment] = uint32_t(chunkFirst.size() - 1);
    }
}

void IrLoweringWasm::beginChunk(uint32_t chunk, const char* name, bool split, uint32_t segmentCount)
{
    std::string chunkName = split ? Luau::format("%s_%u", name, unsigned(chunk)) : std::string(name);
    uint32_t index = build.beginFunction(protoFunctionType(build), chunkName, /* exported */ !split);
    CODEGEN_ASSERT(index == chunkFunctionBase + chunk);
    (void)index;

    currChunk = chunk;
    chunkBegin = chunkFirst[chunk];
    chunkEnd = chunk + 1 < chunkFirst.size() ? chunkFirst[chunk + 1] : segmentCount;

    // A chunk's locals are its own
    for (std::vector<WasmLocal>& pool : freeLocals)
        pool.clear();

    instTemps.clear();

    rState = build.param(0);
    rEntry = build.param(1);
    rNativeContext = build.param(2);
    rBase = build.addLocal(WasmType::I32, "base");
    rConstants = build.addLocal(WasmType::I32, "k");
    rCode = build.addLocal(WasmType::I32, "code");
    rClosure = build.addLocal(WasmType::I32, "closure");
    rNext = build.addLocal(WasmType::I32, "next segment");
    rProto = build.addLocal(WasmType::I32, "proto");

    // Prologue: the values A64 and X64 keep in registers
    build.local_get(rState);
    build.i32_load(offsetof(lua_State, base));
    build.local_set(rBase);

    build.local_get(rState);
    build.i32_load(offsetof(lua_State, ci));
    build.i32_load(offsetof(CallInfo, func));
    build.i32_load(offsetof(TValue, value.gc));
    build.local_set(rClosure);

    if (FFlag::LuauCIProto)
    {
        build.local_get(rState);
        build.i32_load(offsetof(lua_State, ci));
        build.i32_load(offsetof(CallInfo, p));
    }
    else
    {
        build.local_get(rClosure);
        build.i32_load(offsetof(Closure, l.p));
    }

    build.local_tee(rProto);
    build.i32_load(offsetof(Proto, k));
    build.local_set(rConstants);
    build.local_get(rProto);
    build.i32_load(offsetof(Proto, code));
    build.local_set(rCode);

    // The chunk's dispatch loop numbers its segments from 0
    build.local_get(rEntry);

    if (chunkBegin != 0)
    {
        build.i32_const(int32_t(chunkBegin));
        build.i32_sub();
    }

    build.local_set(rNext);

    // The dispatch loop, with a block ending where each segment starts
    dispatch = build.loop();

    for (uint32_t segment = chunkEnd; segment > chunkBegin; --segment)
        segmentLabels[segment - 1] = build.block();

    std::vector<WasmLabel> targets(segmentLabels.begin() + chunkBegin, segmentLabels.begin() + chunkEnd);
    build.local_get(rNext);
    build.br_table(targets, targets[0]);
}

bool IrLoweringWasm::finishChunk(uint32_t segmentCount)
{
    // The last segment can run into the next chunk's first one, as segments of a block run into each other
    if (chunkEnd < segmentCount)
    {
        build.local_get(rState);
        build.i32_const(int32_t(chunkEnd));
        build.local_get(rNativeContext);
        build.return_call(chunkFunctionBase + currChunk + 1);
    }

    build.end(); // the dispatch loop: control never leaves it by falling through
    build.unreachable();

    // An engine's optimizing compiler can merge every local at every segment, and runs out of memory (ending the process)
    // on a function that has too many of both: such a function stays interpreted
    // Engines also limit a function's locals and a br_table's targets
    uint32_t segments = chunkEnd - chunkBegin;

    if (uint64_t(segments) * build.localCount() > kMaxSegmentLocalProduct || build.localCount() > kMaxFunctionLocals ||
        segments > kMaxBrTableTargets)
    {
        if (logger)
            logger->formatAppend("; wasm: %u segments with %u locals is too large to compile\n", segments, build.localCount());

        return false;
    }

    build.endFunction();
    return true;
}

void IrLoweringWasm::lowerInst(IrInst& inst, uint32_t index, const IrBlock& next)
{
    currInst = &inst;
    currIndex = index;

    lowerInstGenerated(*this, inst, index, next);

    currInst = nullptr;
    currIndex = kInvalidInstIdx;
}

void IrLoweringWasm::unsupported()
{
    if (!error && logger && currInst)
        logger->formatAppend("; wasm: %s has no lowering\n", getCmdName(currInst->cmd));

    error = true;
}

WasmLocal IrLoweringWasm::result()
{
    CODEGEN_ASSERT(currInst && currIndex != kInvalidInstIdx);

    WasmLocal& local = locals[currIndex];

    if (!local.valid())
        local = allocLocal(wasmTypeOf(getCmdValueKind(currInst->cmd)));

    return local;
}

WasmLocal IrLoweringWasm::localOf(IrOp op)
{
    CODEGEN_ASSERT(op.kind == IrOpKind::Inst);
    WasmLocal& local = locals[op.index];

    // An instruction is lowered before its uses, as every block is lowered after the ones it's dominated by
    if (!local.valid())
    {
        CODEGEN_ASSERT(!"Instruction used before it's lowered");
        local = build.addLocal(wasmTypeOf(getCmdValueKind(function.instOp(op).cmd)));
    }

    return local;
}

void IrLoweringWasm::push(IrOp op)
{
    switch (op.kind)
    {
    case IrOpKind::Inst:
        build.local_get(localOf(op));
        break;
    case IrOpKind::Constant:
    {
        IrConst c = constOp(op);

        switch (c.kind)
        {
        case IrConstKind::Int:
            build.i32_const(c.valueInt);
            break;
        case IrConstKind::Int64:
            build.i64_const(c.valueInt64);
            break;
        case IrConstKind::Uint:
        case IrConstKind::Import:
            build.i32_const(int32_t(c.valueUint));
            break;
        case IrConstKind::Double:
            build.f64_const(c.valueDouble);
            break;
        case IrConstKind::Tag:
            build.i32_const(c.valueTag);
            break;
        }
        break;
    }
    default:
        CODEGEN_ASSERT(!"Operand has no value to push");
        unsupported();
        break;
    }
}

void IrLoweringWasm::pushInt(IrOp op)
{
    if (op.kind == IrOpKind::Constant)
        build.i32_const(intOp(op));
    else
        push(op);
}

void IrLoweringWasm::pushDouble(IrOp op)
{
    if (op.kind == IrOpKind::Constant)
        build.f64_const(doubleOp(op));
    else
        push(op);
}

void IrLoweringWasm::pushInt64(IrOp op)
{
    if (op.kind == IrOpKind::Constant)
    {
        IrConst c = constOp(op);
        build.i64_const(c.kind == IrConstKind::Int ? int64_t(c.valueInt) : int64Op(op));
    }
    else
    {
        push(op);
    }
}

void IrLoweringWasm::pushFloat(IrOp op)
{
    if (op.kind == IrOpKind::Constant)
        build.f32_const(float(doubleOp(op)));
    else
        push(op);
}

void IrLoweringWasm::pushTag(IrOp op)
{
    if (op.kind == IrOpKind::Constant)
        build.i32_const(tagOp(op));
    else
        push(op);
}

void IrLoweringWasm::pushTValueBase(IrOp op)
{
    switch (op.kind)
    {
    case IrOpKind::VmReg:
        build.local_get(rBase);
        break;
    case IrOpKind::VmConst:
        build.local_get(rConstants);
        break;
    case IrOpKind::Inst:
        build.local_get(localOf(op));
        break;
    default:
        CODEGEN_ASSERT(!"Operand isn't a TValue location");
        unsupported();
        break;
    }
}

uint32_t IrLoweringWasm::tvalueOffset(IrOp op, int field)
{
    switch (op.kind)
    {
    case IrOpKind::VmReg:
        return uint32_t(vmRegOp(op) * sizeof(TValue) + field);
    case IrOpKind::VmConst:
        return uint32_t(vmConstOp(op) * sizeof(TValue) + field);
    default:
        return uint32_t(field);
    }
}

void IrLoweringWasm::pushTValueAddress(IrOp op)
{
    pushTValueBase(op);

    if (uint32_t offset = tvalueOffset(op, 0))
    {
        build.i32_const(int32_t(offset));
        build.i32_add();
    }
}

void IrLoweringWasm::goToSegment(uint32_t segment)
{
    if (segment < chunkBegin || segment >= chunkEnd)
    {
        // Another chunk's segment: that chunk replaces this one
        build.local_get(rState);
        build.i32_const(int32_t(segment));
        build.local_get(rNativeContext);
        build.return_call(chunkFunctionBase + segmentChunk[segment]);
    }
    else if (segment > currSegment)
    {
        build.br(segmentLabels[segment]);
    }
    else
    {
        build.i32_const(int32_t(segment - chunkBegin));
        build.local_set(rNext);
        build.br(dispatch);
    }
}

void IrLoweringWasm::jump(IrOp target)
{
    switch (target.kind)
    {
    case IrOpKind::Block:
        goToSegment(blockSegment[target.index]);
        break;
    case IrOpKind::VmExit:
        exitToVm(vmExitOp(target));
        break;
    case IrOpKind::Undef:
        build.unreachable(); // the check aborts execution
        break;
    default:
        CODEGEN_ASSERT(!"Unsupported jump target");
        unsupported();
        break;
    }
}

void IrLoweringWasm::jumpOrFallthrough(IrBlock& target, const IrBlock& next)
{
    if (target.start != next.start)
        goToSegment(blockSegment[function.getBlockIndex(target)]);
}

void IrLoweringWasm::branchIf(IrOp target)
{
    if (target.kind == IrOpKind::Block && blockSegment[target.index] > currSegment && blockSegment[target.index] < chunkEnd)
    {
        build.br_if(segmentLabels[blockSegment[target.index]]);
    }
    else
    {
        build.if_();
        jump(target);
        build.end();
    }
}

void IrLoweringWasm::branchIfNot(IrOp target)
{
    build.i32_eqz();
    branchIf(target);
}

void IrLoweringWasm::exitToVm(uint32_t pc)
{
    if (pc == kVmExitEntryGuardPc)
    {
        build.local_get(rState);
        build.call(helpers.wasmExitClearNativeFlag);
    }
    else
    {
        build.local_get(rState);
        build.local_get(rCode);
        build.i32_const(int32_t(pc));
        build.call(helpers.wasmExitContinueVm);
    }

    build.return_();
}

void IrLoweringWasm::exitWith(WasmExit exit)
{
    build.i32_const(exit);
    build.return_();
}

void IrLoweringWasm::compareDouble(IrCondition cond)
{
    // The negated conditions hold for NaN
    switch (cond)
    {
    case IrCondition::Equal:
        build.f64_eq();
        break;
    case IrCondition::NotEqual:
        build.f64_ne();
        break;
    case IrCondition::Less:
        build.f64_lt();
        break;
    case IrCondition::NotLess:
        build.f64_lt();
        build.i32_eqz();
        break;
    case IrCondition::LessEqual:
        build.f64_le();
        break;
    case IrCondition::NotLessEqual:
        build.f64_le();
        build.i32_eqz();
        break;
    case IrCondition::Greater:
        build.f64_gt();
        break;
    case IrCondition::NotGreater:
        build.f64_gt();
        build.i32_eqz();
        break;
    case IrCondition::GreaterEqual:
        build.f64_ge();
        break;
    case IrCondition::NotGreaterEqual:
        build.f64_ge();
        build.i32_eqz();
        break;
    default:
        CODEGEN_ASSERT(!"Unsupported condition for doubles");
        unsupported();
        break;
    }
}

void IrLoweringWasm::compareFloat(IrCondition cond)
{
    // The negated conditions hold for NaN
    switch (cond)
    {
    case IrCondition::Equal:
        build.f32_eq();
        break;
    case IrCondition::NotEqual:
        build.f32_ne();
        break;
    case IrCondition::Less:
        build.f32_lt();
        break;
    case IrCondition::NotLess:
        build.f32_lt();
        build.i32_eqz();
        break;
    case IrCondition::LessEqual:
        build.f32_le();
        break;
    case IrCondition::NotLessEqual:
        build.f32_le();
        build.i32_eqz();
        break;
    case IrCondition::Greater:
        build.f32_gt();
        break;
    case IrCondition::NotGreater:
        build.f32_gt();
        build.i32_eqz();
        break;
    case IrCondition::GreaterEqual:
        build.f32_ge();
        break;
    case IrCondition::NotGreaterEqual:
        build.f32_ge();
        build.i32_eqz();
        break;
    default:
        CODEGEN_ASSERT(!"Unsupported condition for floats");
        unsupported();
        break;
    }
}

void IrLoweringWasm::compareInt(IrCondition cond)
{
    switch (cond)
    {
    case IrCondition::Equal:
        build.i32_eq();
        break;
    case IrCondition::NotEqual:
        build.i32_ne();
        break;
    case IrCondition::Less:
        build.i32_lt_s();
        break;
    case IrCondition::NotLess:
    case IrCondition::GreaterEqual:
        build.i32_ge_s();
        break;
    case IrCondition::LessEqual:
        build.i32_le_s();
        break;
    case IrCondition::NotLessEqual:
    case IrCondition::Greater:
        build.i32_gt_s();
        break;
    case IrCondition::NotGreater:
        build.i32_le_s();
        break;
    case IrCondition::NotGreaterEqual:
        build.i32_lt_s();
        break;
    case IrCondition::UnsignedLess:
        build.i32_lt_u();
        break;
    case IrCondition::UnsignedLessEqual:
        build.i32_le_u();
        break;
    case IrCondition::UnsignedGreater:
        build.i32_gt_u();
        break;
    case IrCondition::UnsignedGreaterEqual:
        build.i32_ge_u();
        break;
    default:
        CODEGEN_ASSERT(!"Unsupported condition for ints");
        unsupported();
        break;
    }
}

void IrLoweringWasm::compareInt64(IrCondition cond)
{
    switch (cond)
    {
    case IrCondition::Equal:
        build.i64_eq();
        break;
    case IrCondition::NotEqual:
        build.i64_ne();
        break;
    case IrCondition::Less:
        build.i64_lt_s();
        break;
    case IrCondition::NotLess:
    case IrCondition::GreaterEqual:
        build.i64_ge_s();
        break;
    case IrCondition::LessEqual:
        build.i64_le_s();
        break;
    case IrCondition::NotLessEqual:
    case IrCondition::Greater:
        build.i64_gt_s();
        break;
    case IrCondition::NotGreater:
        build.i64_le_s();
        break;
    case IrCondition::NotGreaterEqual:
        build.i64_lt_s();
        break;
    case IrCondition::UnsignedLess:
        build.i64_lt_u();
        break;
    case IrCondition::UnsignedLessEqual:
        build.i64_le_u();
        break;
    case IrCondition::UnsignedGreater:
        build.i64_gt_u();
        break;
    case IrCondition::UnsignedGreaterEqual:
        build.i64_ge_u();
        break;
    default:
        CODEGEN_ASSERT(!"Unsupported condition for int64s");
        unsupported();
        break;
    }
}

uint32_t IrLoweringWasm::bufferDataOffset(uint8_t tag) const
{
    CODEGEN_ASSERT(tag == LUA_TUSERDATA || tag == LUA_TBUFFER || tag == LUA_TVECTOR);
    return tag == LUA_TBUFFER ? 0 : tag == LUA_TVECTOR ? uint32_t(offsetof(LuauVector, v)) : uint32_t(offsetof(Udata, data));
}

void IrLoweringWasm::classMemberAuth(WasmLocal cls, WasmLocal slot, bool isWrite, IrOp object, IrOp mismatch)
{
    // See emitClassMemberAuthX64 for why a read also stops on LBC_CLASSMEMBER_INITBLOCKED
    uint32_t restrictBits = isWrite ? (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_CONST) : (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_INITBLOCKED);
    WasmLocal flag = temp(WasmType::I32);

    // flag = cls->memberflags[slot]
    build.local_get(cls);
    build.i32_load(offsetof(LuauClass, memberflags));
    build.local_get(slot);
    build.i32_add();
    build.i32_load8_u(0);
    build.local_tee(flag);
    build.i32_const(int32_t(restrictBits));
    build.i32_and();
    build.if_(); // a restricted member

    // currentClosure->l.p->ownerclass must be the class (NULL outside any class never matches)
    build.local_get(rClosure);
    build.i32_load(offsetof(Closure, l.p));
    build.i32_load(offsetof(Proto, ownerclass));
    build.local_get(cls);
    build.i32_ne();
    branchIf(mismatch);

    if (!isWrite)
    {
        // a blocked `__init`, even from inside the class
        build.local_get(flag);
        build.i32_const(LBC_CLASSMEMBER_INITBLOCKED);
        build.i32_and();
        branchIf(mismatch);
    }
    else
    {
        build.local_get(flag);
        build.i32_const(LBC_CLASSMEMBER_CONST);
        build.i32_and();
        build.if_(); // const: private but not const is authorized

        // no custom __init: const is never writable
        build.local_get(cls);
        build.i32_load8_u(offsetof(LuauClass, hascustominit));
        build.i32_eqz();
        branchIf(mismatch);

        // currentClosure must be cls->staticmembers[initoffset - numberofinstancemembers]
        build.local_get(cls);
        build.i32_load(offsetof(LuauClass, staticmembers));
        build.local_get(cls);
        build.i32_load(offsetof(LuauClass, initoffset));
        build.local_get(cls);
        build.i32_load(offsetof(LuauClass, numberofinstancemembers));
        build.i32_sub();
        build.i32_const(kTValueSizeLog2);
        build.i32_shl();
        build.i32_add();
        build.i32_load(offsetof(TValue, value.gc));
        build.local_get(rClosure);
        build.i32_ne();
        branchIf(mismatch);

        // and R0, the `self` __init is constructing, must be the object written
        build.local_get(rBase);
        build.i32_load(offsetof(TValue, tt));
        build.i32_const(LUA_TOBJECT);
        build.i32_ne();
        branchIf(mismatch);
        build.local_get(rBase);
        build.i32_load(offsetof(TValue, value.gc));
        push(object);
        build.i32_ne();
        branchIf(mismatch);

        build.end();
    }

    build.end();
}

void IrLoweringWasm::pushNumberConstantAddress(double value)
{
    if (!function.proto)
    {
        unsupported();
        build.i32_const(0);
        return;
    }

    // The exec data is 8-byte aligned, and the constants start at the first 8-byte boundary after the segments
    uint32_t base = (uint32_t(function.proto->sizecode) * sizeof(uint32_t) + 7) & ~7u;
    uint32_t offset = base + uint32_t(numberConstants.size() * sizeof(TValue));
    numberConstants.push_back(value);

    build.local_get(rProto);
    build.i32_load(offsetof(Proto, execdata));
    build.i32_const(int32_t(offset));
    build.i32_add();
}

WasmLocal IrLoweringWasm::temp(WasmType type)
{
    WasmLocal local = allocLocal(type);
    instTemps.push_back(local);
    return local;
}

static size_t wasmTypeSlot(WasmType type)
{
    switch (type)
    {
    case WasmType::I32:
        return 0;
    case WasmType::I64:
        return 1;
    case WasmType::F32:
        return 2;
    case WasmType::F64:
        return 3;
    case WasmType::V128:
        return 4;
    }

    CODEGEN_ASSERT(!"Unknown wasm type");
    return 0;
}

WasmLocal IrLoweringWasm::allocLocal(WasmType type)
{
    std::vector<WasmLocal>& pool = freeLocals[wasmTypeSlot(type)];

    if (pool.empty())
        return build.addLocal(type);

    WasmLocal local = pool.back();
    pool.pop_back();
    return local;
}

void IrLoweringWasm::freeLocal(WasmLocal local)
{
    freeLocals[wasmTypeSlot(local.type)].push_back(local);
}

void IrLoweringWasm::computeLiveness(const std::vector<uint32_t>& sortedBlocks)
{
    position.assign(function.instructions.size(), ~0u);
    lastUse.assign(function.instructions.size(), ~0u);
    freed.assign(function.instructions.size(), false);

    std::vector<uint32_t> blockPosition(function.blocks.size(), ~0u);
    uint32_t pos = 0;

    for (uint32_t blockIndex : sortedBlocks)
    {
        IrBlock& block = function.blocks[blockIndex];

        if (block.kind == IrBlockKind::Dead)
            continue;

        blockPosition[blockIndex] = pos;

        for (uint32_t index = block.start; index <= block.finish; index++)
            position[index] = pos++;
    }

    // Every use counts, including the ones in exit sync blocks, which A64 and X64 read from where the value was at the jump
    struct BackEdge
    {
        uint32_t target;
        uint32_t source;
    };
    std::vector<BackEdge> backEdges;

    for (uint32_t index = 0; index < function.instructions.size(); index++)
    {
        if (position[index] == ~0u)
            continue;

        IrInst& inst = function.instructions[index];

        // Pseudo instructions aren't lowered, so they don't read locals
        if (isPseudo(inst.cmd))
            continue;

        for (IrOp op : inst.ops)
        {
            if (op.kind == IrOpKind::Inst)
            {
                uint32_t& last = lastUse[op.index];

                if (last == ~0u || position[index] > last)
                    last = position[index];
            }
            else if (op.kind == IrOpKind::Block && blockPosition[op.index] != ~0u && blockPosition[op.index] <= position[index])
            {
                backEdges.push_back({blockPosition[op.index], position[index]});
            }
        }
    }

    // A value defined before a loop and used in it is live around the whole loop: its local can't be reused before the back
    // edge, which goes back to where the value is read again
    for (bool changed = true; changed;)
    {
        changed = false;

        for (uint32_t index = 0; index < function.instructions.size(); index++)
        {
            uint32_t& last = lastUse[index];

            if (position[index] == ~0u || last == ~0u)
                continue;

            for (const BackEdge& edge : backEdges)
            {
                if (position[index] < edge.target && edge.target <= last && last < edge.source)
                {
                    last = edge.source;
                    changed = true;
                }
            }
        }
    }
}

void IrLoweringWasm::freeDeadLocals(IrInst& inst, uint32_t index)
{
    for (WasmLocal local : instTemps)
        freeLocal(local);

    instTemps.clear();

    auto release = [this](uint32_t valueIndex)
    {
        if (!freed[valueIndex] && locals[valueIndex].valid())
        {
            freeLocal(locals[valueIndex]);
            freed[valueIndex] = true;
        }
    };

    for (IrOp op : inst.ops)
    {
        if (op.kind == IrOpKind::Inst && lastUse[op.index] == position[index])
            release(op.index);
    }

    // A result nothing reads
    if (lastUse[index] == ~0u)
        release(index);
}

void IrLoweringWasm::callNative(uint32_t offset, uint32_t type)
{
    build.local_get(rNativeContext);
    build.i32_load(offset);
    build.call_indirect(type);
}

void IrLoweringWasm::updateBase()
{
    build.local_get(rState);
    build.i32_load(offsetof(lua_State, base));
    build.local_set(rBase);
}

void IrLoweringWasm::checkSafeEnv(IrOp target)
{
    build.local_get(rClosure);
    build.i32_load(offsetof(Closure, env));
    build.i32_load8_u(offsetof(LuaTable, safeenv));
    branchIfNot(target);
}

IrConst IrLoweringWasm::constOp(IrOp op) const
{
    return function.constOp(op);
}

uint8_t IrLoweringWasm::tagOp(IrOp op) const
{
    return function.tagOp(op);
}

int IrLoweringWasm::intOp(IrOp op) const
{
    return function.intOp(op);
}

int64_t IrLoweringWasm::int64Op(IrOp op) const
{
    return function.int64Op(op);
}

unsigned IrLoweringWasm::uintOp(IrOp op) const
{
    return function.uintOp(op);
}

unsigned IrLoweringWasm::importOp(IrOp op) const
{
    return function.importOp(op);
}

double IrLoweringWasm::doubleOp(IrOp op) const
{
    return function.doubleOp(op);
}

IrCondition IrLoweringWasm::conditionOp(IrOp op) const
{
    CODEGEN_ASSERT(op.kind == IrOpKind::Condition);
    return IrCondition(op.index);
}

IrBlock& IrLoweringWasm::blockOp(IrOp op) const
{
    return function.blockOp(op);
}

} // namespace Wasm
} // namespace CodeGen
} // namespace Luau
