// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Core/Value.h"

namespace Luwu::Dsl
{

// Registers are frame-local Value slots, not machine registers. Calls use a
// contiguous function/argument window; temporaries are reused while compiling.
enum class BytecodeOp : uint8_t
{
    Constant,
    Quote,
    LoadLocal,
    LoadUpvalue,
    LoadName,
    LoadGlobal,
    StoreLocal,
    StoreUpvalue,
    SetName,
    SetGlobal,
    Define,
    Closure,
    JumpFalse,
    Jump,
    Call,
    TailCall,
    Return,
    Syntax,
    SyntaxCase,
    Invalid,
};

struct BytecodeInstruction
{
    BytecodeOp op;
    uint32_t a = 0, b = 0, c = 0;
    const SExpr* source = nullptr;
};

struct BytecodeCase
{
    const SExpr* clause = nullptr;
    const BytecodeFunction* fender = nullptr;
    const BytecodeFunction* body = nullptr;
};

struct BytecodeCasePlan
{
    const SExpr* form = nullptr;
    std::vector<SExpr> literals;
    std::vector<BytecodeCase> clauses;
};

struct BytecodeFunction : GcCell
{
    struct Capture { bool local; uint32_t index; std::string name; };
    const SExpr* form = nullptr;
    std::vector<BytecodeInstruction> instructions;
    std::vector<Value> constants;
    std::vector<const BytecodeFunction*> children;
    std::vector<BytecodeCasePlan> cases;
    std::vector<std::string> params;
    std::string restParam;
    std::vector<std::string> localNames;
    std::unordered_map<std::string, uint32_t> localIndices;
    std::vector<Capture> captures;
    std::unordered_map<std::string, uint32_t> captureIndices;
    uint32_t registerCount = 1;

    void markChildren(std::vector<const GcCell*>& worklist) const override;
};

// A call frame. Registers are addressed from `base`; `returnOffset` is the register of the caller (the frame below,
// relative to its base) that receives this frame's result, so frames can move between stack segments.
struct StackFrame
{
    const BytecodeFunction* code;
    EnvPtr env;
    Value procedure;
    size_t base = 0;
    size_t pc = 0;
    size_t returnOffset = 0;
    const SExpr* callSite = nullptr; // the call that made this frame, for %call-site (null for a top-level form)
};

// The stack is a chain of segments, as in Chez Scheme (Hieb, Dybvig and Bruggeman, "Representing Control in the
// Presence of First-Class Continuations"). Capturing a continuation seals the current segment in O(1) and starts an
// empty one on top of it. Sealed segments are immutable and shared by the continuations that refer to them; when
// the current segment runs out, its caller frame is copied back from the continuation below, one frame at a time,
// so a continuation can be resumed any number of times.
struct StackSegment : GcCell
{
    std::vector<StackFrame> frames;
    std::vector<Value> registers;
    void markChildren(std::vector<const GcCell*>& worklist) const override;
};

// The rest of a computation: frames [0, frameCount) of `segment`, on top of `below`. Resuming it puts the value in
// register `resultOffset` of its top frame. Without frames it's the bottom of the machine run that captured it,
// which returns the value. A continuation can only be resumed while that run is active, except that one captured
// in a top-level form can resume in a later top-level form, as in a Scheme REPL.
struct Continuation : GcCell
{
    const StackSegment* segment = nullptr;
    size_t frameCount = 0;
    const Continuation* below = nullptr;
    size_t resultOffset = 0;
    uint64_t run = 0;
    bool topLevel = false;
    Value winders; // the dynamic-wind entries active where it was captured
    void markChildren(std::vector<const GcCell*>& worklist) const override;
};

// Input is expanded core syntax; the compiler never invokes the macro expander.
const BytecodeFunction* compileBytecode(const SExpr& expression, bool globalContext = false);
void dumpBytecode(std::ostream& out, const BytecodeFunction& function);

} // namespace Luwu::Dsl
