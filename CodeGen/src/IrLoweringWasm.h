// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/AssemblyBuilderWasm.h"
#include "Luau/IrData.h"

#include <vector>

namespace Luau
{
namespace CodeGen
{

struct ModuleHelpers;
struct AssemblyOptions;
struct LoweringStats;
struct LogBuilder;

namespace Wasm
{

// How a WebAssembly function generated for a proto finishes; the entry wrapper (CodeGenWasm.cpp) acts on it
enum WasmExit : int32_t
{
    kWasmExitNoContinueVm = 0, // the VM stops: an error, a yield, or a return to C
    kWasmExitContinueVm = 1,   // the VM continues at L->ci->savedpc
    kWasmExitReturned = 2,     // the function returned into its caller's frame, which is native
};

// The signature of the generated function for a proto: (lua_State* L, uint32_t entry segment, NativeContext*) -> WasmExit
uint32_t protoFunctionType(AssemblyBuilderWasm& build);

// The WebAssembly type of a value of IR kind `kind`
WasmType wasmTypeOf(IrValueKind kind);

// Lowers one IR function to a WebAssembly function. Blocks become segments of a dispatch loop: a br_table picks the segment
// to run, a forward jump is a br to the block that ends where its segment starts, and a backward jump sets the segment and
// goes around the loop. A segment also starts at each bytecode instruction, so the VM can re-enter the function there. A
// function with many segments is split into chunks that tail call each other, and the proto's function then picks the chunk.
struct IrLoweringWasm
{
    IrLoweringWasm(LogBuilder* logger, AssemblyBuilderWasm& build, ModuleHelpers& helpers, IrFunction& function, LoweringStats* stats);

    // Lowers the function, which `name` names in the module; false if a command has no wasm lowering
    bool lowerFunction(const std::vector<uint32_t>& sortedBlocks, const AssemblyOptions& options, int bytecodeid, const char* name);

    // For each bytecode instruction, the segment that re-enters the function there, or ~0u
    std::vector<uint32_t> entrySegments;
    // The module function the proto's function is: the first chunk, or the function that picks a chunk
    uint32_t entryFunction = ~0u;
    // The numbers pushNumberConstantAddress put in the proto's exec data, after its segments
    std::vector<double> numberConstants;

    // ---- For the lowerings in LoweringRulesWasm.h ----

    // The command has no wasm lowering, so the function stays interpreted
    void unsupported();

    // The local holding the result of the instruction being lowered
    WasmLocal result();
    // The local holding the result of instruction op
    WasmLocal localOf(IrOp op);

    // Pushes the value of operand op: an instruction's result or a constant
    void push(IrOp op);
    // Pushes the value of op as an int, a double, or a tag: constants are converted to the kind asked for
    void pushInt(IrOp op);
    void pushDouble(IrOp op);
    void pushTag(IrOp op);
    void pushInt64(IrOp op);
    void pushFloat(IrOp op);

    // Pushes the address that TValue field `field` of op (a VM register, a constant, or a pointer) is at, minus
    // tvalueOffset(op, field): loads and stores take that as their offset
    void pushTValueBase(IrOp op);
    uint32_t tvalueOffset(IrOp op, int field);

    // Pushes the address of VM register (or constant) op
    void pushTValueAddress(IrOp op);

    // Control flow: target is a block, a VM exit, or undef (abort)
    void jump(IrOp target);
    void jumpOrFallthrough(IrBlock& target, const IrBlock& next);
    // Pops an i32: jumps to target when it's nonzero
    void branchIf(IrOp target);
    // Pops an i32: jumps to target when it's zero
    void branchIfNot(IrOp target);
    // Leaves the function, continuing in the VM at bytecode instruction pc
    void exitToVm(uint32_t pc);
    // Leaves the function with code `exit`
    void exitWith(WasmExit exit);

    // Pops two values and pushes whether `cond` holds between them, as an i32: doubles, or signed/unsigned ints by the condition
    void compareDouble(IrCondition cond);
    void compareFloat(IrCondition cond);
    void compareInt(IrCondition cond);
    void compareInt64(IrCondition cond);

    // Where the data of a buffer, userdata or vector (by tag) starts, from the pointer BUFFER_READ* and BUFFER_WRITE* take
    uint32_t bufferDataOffset(uint8_t tag) const;
    // Jumps to mismatch unless the function may access member `slot` (a local) of class `cls` (a local): a private member
    // only from a method of the class, a blocked `__init` never, and a const member, written, only by the class's own
    // `__init` and only on the object it constructs (R0), which must be `object`. Mirrors emitClassMemberAuthA64.
    void classMemberAuth(WasmLocal cls, WasmLocal slot, bool isWrite, IrOp object, IrOp mismatch);
    // Pushes the address of a TValue holding number `value`, which lives in the proto's exec data after its segments
    void pushNumberConstantAddress(double value);
    // A scratch local of `type`, for a lowering that needs a value twice
    WasmLocal temp(WasmType type);

    // Calls a NativeContext helper: its arguments are pushed, type is its signature's type index
    void callNative(uint32_t offset, uint32_t type);
    // Reloads L->base after a call that may have reallocated the stack
    void updateBase();
    // Checks the safe environment of the closure, jumping to target when it isn't
    void checkSafeEnv(IrOp target);

    // Operand values known when lowering
    IrConst constOp(IrOp op) const;
    uint8_t tagOp(IrOp op) const;
    int intOp(IrOp op) const;
    int64_t int64Op(IrOp op) const;
    unsigned uintOp(IrOp op) const;
    unsigned importOp(IrOp op) const;
    double doubleOp(IrOp op) const;
    IrCondition conditionOp(IrOp op) const;
    IrBlock& blockOp(IrOp op) const;

    LogBuilder* logger = nullptr;
    AssemblyBuilderWasm& build;
    ModuleHelpers& helpers;
    IrFunction& function;
    LoweringStats* stats = nullptr;

    // The function's parameters and pinned values
    WasmLocal rState;
    WasmLocal rEntry;
    WasmLocal rNativeContext;
    WasmLocal rBase;
    WasmLocal rConstants;
    WasmLocal rCode;
    WasmLocal rClosure;
    WasmLocal rNext; // the segment the dispatch loop goes to
    WasmLocal rProto;

    IrInst* currInst = nullptr;
    uint32_t currIndex = kInvalidInstIdx;
    bool error = false;

private:
    void lowerInst(IrInst& inst, uint32_t index, const IrBlock& next);
    void goToSegment(uint32_t segment);

    // Locals are reused: a value's local is free again after the instruction at its last use, and a temp's after its
    // instruction
    void computeLiveness(const std::vector<uint32_t>& sortedBlocks);
    WasmLocal allocLocal(WasmType type);
    void freeLocal(WasmLocal local);
    void freeDeadLocals(IrInst& inst, uint32_t index);

    // Chunks: a function with many segments is split into functions of consecutive segments, which go to each other's
    // segments with tail calls. An engine merges every local at every segment, so a function with too many of both can't be
    // compiled; a chunk starts at a segment no IR value is live into, as the chunks don't share locals.
    void computeChunks(const std::vector<uint32_t>& segmentStart);
    void beginChunk(uint32_t chunk, const char* name, bool split, uint32_t segmentCount);
    bool finishChunk(uint32_t segmentCount);

    std::vector<uint32_t> chunkFirst; // by chunk: its first segment
    std::vector<uint32_t> segmentChunk; // by segment: its chunk
    uint32_t chunkFunctionBase = 0; // the module function index of chunk 0
    uint32_t currChunk = 0;
    uint32_t chunkBegin = 0; // the segments of the current chunk, [chunkBegin, chunkEnd)
    uint32_t chunkEnd = 0;

    std::vector<WasmLocal> locals; // by instruction index
    std::vector<uint32_t> position; // by instruction index: its position in lowering order, or ~0u
    std::vector<uint32_t> lastUse; // by instruction index: the position of its last use, or ~0u if it has none
    std::vector<bool> freed; // by instruction index: its local is free again
    std::vector<WasmLocal> freeLocals[5]; // by wasmTypeSlot
    std::vector<WasmLocal> instTemps; // the temps of the instruction being lowered
    std::vector<uint32_t> blockSegment; // by block index
    std::vector<WasmLabel> segmentLabels;
    WasmLabel dispatch;
    uint32_t currSegment = 0;
};

} // namespace Wasm
} // namespace CodeGen
} // namespace Luau
