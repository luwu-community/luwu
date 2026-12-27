// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "IrTranslation.h"

#include "Luau/Bytecode.h"
#include "Luau/CodeGenOptions.h"
#include "Luau/CollectionMethods.h"
#include "Luau/IrBuilder.h"
#include "Luau/IrUtils.h"

#include "IrTranslateBuiltins.h"

#include "lobject.h"
#include "lstate.h"
#include "ltm.h"

#include <iterator>
#include <math.h>

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuTags)

namespace Luau
{
namespace CodeGen
{

// Helper to consistently define a switch to instruction fallback code
struct FallbackStreamScope
{
    FallbackStreamScope(IrBuilder& build, IrOp fallback, IrOp next)
        : build(build)
        , next(next)
    {
        CODEGEN_ASSERT(fallback.kind == IrOpKind::Block);
        CODEGEN_ASSERT(next.kind == IrOpKind::Block);

        build.inst(IrCmd::JUMP, next);
        build.beginBlock(fallback);
    }

    ~FallbackStreamScope()
    {
        build.beginBlock(next);
    }

    IrBuilder& build;
    IrOp next;
};

static IrOp getInitializedFallback(IrBuilder& build, IrOp& fallback, int pcpos)
{
    if (fallback.kind == IrOpKind::None)
        fallback = build.fallbackBlock(pcpos);

    return fallback;
}

static IrOp loadDoubleOrConstant(IrBuilder& build, IrOp arg)
{
    if (arg.kind == IrOpKind::VmConst)
    {
        CODEGEN_ASSERT(build.function.proto);
        TValue protok = build.function.proto->k[vmConstOp(arg)];

        CODEGEN_ASSERT(protok.tt == LUA_TNUMBER);

        return build.constDouble(protok.value.n);
    }

    return build.inst(IrCmd::LOAD_DOUBLE, arg);
}

void translateInstLoadNil(IrBuilder& build, const Instruction* pc)
{
    int ra = LUAU_INSN_A(*pc);

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNIL));
}

void translateInstLoadB(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    build.inst(IrCmd::STORE_INT, build.vmReg(ra), build.constInt(LUAU_INSN_B(*pc)));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));

    if (int target = LUAU_INSN_C(*pc))
        build.inst(IrCmd::JUMP, build.blockAtInst(pcpos + 1 + target));
}

void translateInstLoadN(IrBuilder& build, const Instruction* pc)
{
    int ra = LUAU_INSN_A(*pc);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), build.constDouble(double(LUAU_INSN_D(*pc))));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
}

static void translateInstLoadConstant(IrBuilder& build, int ra, int k)
{
    TValue protok = build.function.proto->k[k];

    // Compiler only generates LOADK for source-level constants, so dynamic imports are not affected
    if (protok.tt == LUA_TNIL)
    {
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNIL));
    }
    else if (protok.tt == LUA_TBOOLEAN)
    {
        build.inst(IrCmd::STORE_INT, build.vmReg(ra), build.constInt(protok.value.b));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
    }
    else if (protok.tt == LUA_TINTEGER)
    {
        build.inst(IrCmd::STORE_INT64, build.vmReg(ra), build.constInt64(protok.value.l));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TINTEGER));
        build.inst(IrCmd::STORE_EXTRA, build.vmReg(ra), build.constInt(protok.extra[0]));
    }
    else if (protok.tt == LUA_TNUMBER)
    {
        build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), build.constDouble(protok.value.n));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
    }
    else
    {
        // Tag could be LUA_TSTRING or LUA_TVECTOR; for TSTRING we could generate LOAD_POINTER/STORE_POINTER/STORE_TAG, but it's not profitable;
        // however, it's still valuable to preserve the tag throughout the optimization pipeline to eliminate tag checks.
        IrOp load = build.inst(IrCmd::LOAD_TVALUE, build.vmConst(k), build.constInt(0), build.constTag(protok.tt));
        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), load);
    }
}

void translateInstLoadK(IrBuilder& build, const Instruction* pc)
{
    translateInstLoadConstant(build, LUAU_INSN_A(*pc), LUAU_INSN_D(*pc));
}

void translateInstLoadKX(IrBuilder& build, const Instruction* pc)
{
    translateInstLoadConstant(build, LUAU_INSN_A(*pc), pc[1]);
}

void translateInstMove(IrBuilder& build, const Instruction* pc)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    IrOp load = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), load);
}

void translateInstJump(IrBuilder& build, const Instruction* pc, int pcpos)
{
    build.inst(IrCmd::JUMP, build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc)));
}

void translateInstJumpBack(IrBuilder& build, const Instruction* pc, int pcpos)
{
    build.inst(IrCmd::INTERRUPT, build.constUint(pcpos));

    build.inst(IrCmd::CHECK_GC);

    build.inst(IrCmd::JUMP, build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc)));
}

void translateInstJumpIf(IrBuilder& build, const Instruction* pc, int pcpos, bool not_)
{
    int ra = LUAU_INSN_A(*pc);

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 1);

    // TODO: falsy/truthy conditions should be deconstructed into more primitive operations
    if (not_)
        build.inst(IrCmd::JUMP_IF_FALSY, build.vmReg(ra), target, next);
    else
        build.inst(IrCmd::JUMP_IF_TRUTHY, build.vmReg(ra), target, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpIfEq(IrBuilder& build, const Instruction* pc, int pcpos, bool not_)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = pc[1];

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    // fast-path: number (when both operands are expected to be a number or are unknown)
    if (isExpectedOrUnknownBytecodeType(bcTypes.a, LBC_TYPE_NUMBER) && isExpectedOrUnknownBytecodeType(bcTypes.b, LBC_TYPE_NUMBER))
    {
        IrOp fallback = build.fallbackBlock(pcpos);

        IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
        build.inst(IrCmd::CHECK_TAG, ta, build.constTag(LUA_TNUMBER), fallback);

        IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TNUMBER), fallback);

        IrOp va = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra));
        IrOp vb = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rb));

        build.inst(IrCmd::JUMP_CMP_NUM, va, vb, build.cond(IrCondition::NotEqual), not_ ? target : next, not_ ? next : target);

        build.beginBlock(fallback);
    }

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));

    IrOp result = build.inst(IrCmd::CMP_ANY, build.vmReg(ra), build.vmReg(rb), build.cond(IrCondition::Equal));
    build.inst(IrCmd::JUMP_CMP_INT, result, build.constInt(0), build.cond(IrCondition::Equal), not_ ? target : next, not_ ? next : target);

    build.beginBlock(next);
}

void translateInstJumpIfEqShortcut(IrBuilder& build, const Instruction* pc, int pcpos, bool not_)
{
    int rr = LUAU_INSN_A(pc[2]);

    int ra = LUAU_INSN_A(*pc);
    int rb = pc[1];

    IrOp next = build.blockAtInst(pcpos + 4);
    IrOp fallback;

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    // fast-path: number (when both operands are expected to be a number or are unknown)
    if (isExpectedOrUnknownBytecodeType(bcTypes.a, LBC_TYPE_NUMBER) && isExpectedOrUnknownBytecodeType(bcTypes.b, LBC_TYPE_NUMBER))
    {
        IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
        build.inst(
            IrCmd::CHECK_TAG,
            ta,
            build.constTag(LUA_TNUMBER),
            bcTypes.a == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
        );

        IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
        build.inst(
            IrCmd::CHECK_TAG,
            tb,
            build.constTag(LUA_TNUMBER),
            bcTypes.b == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
        );

        IrOp va = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra));
        IrOp vb = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rb));

        IrOp result = build.inst(
            IrCmd::CMP_SPLIT_TVALUE,
            build.constTag(LUA_TNUMBER),
            build.constTag(LUA_TNUMBER),
            va,
            vb,
            build.cond(not_ ? IrCondition::NotEqual : IrCondition::Equal)
        );

        build.inst(IrCmd::STORE_INT, build.vmReg(rr), result);
        build.inst(IrCmd::STORE_TAG, build.vmReg(rr), build.constTag(LUA_TBOOLEAN));
        build.inst(IrCmd::JUMP, next);

        // If we don't need a fallback, we are done
        if (fallback.kind == IrOpKind::None)
            return;

        // Otherwise, start the fallback block
        // Note that if the number fast-path is not taken at all code that would have been in the fallback is actually the main path
        build.beginBlock(fallback);
    }

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));

    IrOp result = build.inst(IrCmd::CMP_ANY, build.vmReg(ra), build.vmReg(rb), build.cond(IrCondition::Equal));

    // CMP_ANY doesn't support NotEqual, but we can compute !result as 1-result
    if (not_)
        result = build.inst(IrCmd::SUB_INT, build.constInt(1), result);

    build.inst(IrCmd::STORE_INT, build.vmReg(rr), result);
    build.inst(IrCmd::STORE_TAG, build.vmReg(rr), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::JUMP, next);
}

void translateInstJumpIfCond(IrBuilder& build, const Instruction* pc, int pcpos, IrCondition cond)
{
    CODEGEN_ASSERT(cond != IrCondition::Equal && cond != IrCondition::NotEqual);

    int ra = LUAU_INSN_A(*pc);
    int rb = pc[1];

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    // fast-path: number (when both operands are expected to be a number or are unknown)
    if (isExpectedOrUnknownBytecodeType(bcTypes.a, LBC_TYPE_NUMBER) && isExpectedOrUnknownBytecodeType(bcTypes.b, LBC_TYPE_NUMBER))
    {
        IrOp fallback = build.fallbackBlock(pcpos);

        IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
        build.inst(IrCmd::CHECK_TAG, ta, build.constTag(LUA_TNUMBER), fallback);

        IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TNUMBER), fallback);

        IrOp va = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra));
        IrOp vb = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rb));

        build.inst(IrCmd::JUMP_CMP_NUM, va, vb, build.cond(cond), target, next);

        build.beginBlock(fallback);
    }

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));

    bool reverse = false;

    if (cond == IrCondition::NotLessEqual)
    {
        reverse = true;
        cond = IrCondition::LessEqual;
    }
    else if (cond == IrCondition::NotLess)
    {
        reverse = true;
        cond = IrCondition::Less;
    }
    else if (cond == IrCondition::NotEqual)
    {
        reverse = true;
        cond = IrCondition::Equal;
    }

    IrOp result = build.inst(IrCmd::CMP_ANY, build.vmReg(ra), build.vmReg(rb), build.cond(cond));
    build.inst(IrCmd::JUMP_CMP_INT, result, build.constInt(0), build.cond(IrCondition::Equal), reverse ? target : next, reverse ? next : target);

    build.beginBlock(next);
}

void translateInstJumpX(IrBuilder& build, const Instruction* pc, int pcpos)
{
    build.inst(IrCmd::INTERRUPT, build.constUint(pcpos));

    build.inst(IrCmd::CHECK_GC);

    build.inst(IrCmd::JUMP, build.blockAtInst(pcpos + 1 + LUAU_INSN_E(*pc)));
}

void translateInstJumpxEqNil(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    bool not_ = (pc[1] & 0x80000000) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, ta, build.constTag(LUA_TNIL), not_ ? next : target, not_ ? target : next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

// Luwu Traits (rfcs/classes/traits.md): INITTRAITS. The fallback puts the trait initializer runner in A, or nil when the
// object's class has no trait initializers, and the jump skips the CALL in that case.
// Luwu try expressions: `r:ok()` or `r:err()` of a result kept in registers
void translateInstResultGet(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    IrOp holds = build.block(IrBlockKind::Internal);
    IrOp holdsNot = build.block(IrBlockKind::Internal);
    IrOp next = build.blockAtInst(pcpos + 1);

    // A can be one of the result's registers, so it's written only after the flag is read
    IrOp okFlag = build.vmReg(uint8_t(rb + LBC_TRYRESULT_OKFLAG));
    if (LUAU_INSN_C(*pc) == LBC_RESULTGET_OK)
        build.inst(IrCmd::JUMP_IF_TRUTHY, okFlag, holds, holdsNot);
    else
        build.inst(IrCmd::JUMP_IF_FALSY, okFlag, holds, holdsNot);

    build.beginBlock(holds);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb)));
    build.inst(IrCmd::JUMP, next);

    build.beginBlock(holdsNot);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TSYMNONE));
    build.inst(IrCmd::JUMP, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

// Luwu ok operators: OKTEST. nil and none aren't ok. Only an object, a class value, a userdata or a table with a
// metatable can have an `__ok`, so every other value is ok without a call.
void translateInstOkTest(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    IrOp ok = build.block(IrBlockKind::Internal);
    IrOp notOk = build.block(IrBlockKind::Internal);
    IrOp hook = build.block(IrBlockKind::Internal);
    IrOp next = build.blockAtInst(pcpos + 1);

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));

    const uint8_t notOkTags[] = {LUA_TNIL, LUA_TSYMNONE};
    const uint8_t hookTags[] = {LUA_TOBJECT, LUA_TCLASS, LUA_TUSERDATA};

    for (uint8_t notOkTag : notOkTags)
    {
        IrOp other = build.block(IrBlockKind::Internal);
        build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(notOkTag), notOk, other);
        build.beginBlock(other);
    }

    // a table without a metatable is ok
    IrOp table = build.block(IrBlockKind::Internal);
    IrOp notTable = build.block(IrBlockKind::Internal);
    build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(LUA_TTABLE), table, notTable);

    build.beginBlock(table);
    IrOp tablePointer = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::CHECK_NO_METATABLE, tablePointer, hook);
    build.inst(IrCmd::JUMP, ok);

    build.beginBlock(notTable);

    for (size_t i = 0; i < std::size(hookTags); ++i)
    {
        bool last = i + 1 == std::size(hookTags);
        IrOp other = last ? ok : build.block(IrBlockKind::Internal);
        build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(hookTags[i]), hook, other);
        if (!last)
            build.beginBlock(other);
    }

    build.beginBlock(ok);
    build.inst(IrCmd::STORE_INT, build.vmReg(ra), build.constInt(1));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::JUMP, next);

    build.beginBlock(notOk);
    build.inst(IrCmd::STORE_INT, build.vmReg(ra), build.constInt(0));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::JUMP, next);

    build.beginBlock(hook);
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    IrOp result = build.inst(IrCmd::OK_TEST, build.vmReg(rb));
    build.inst(IrCmd::STORE_INT, build.vmReg(ra), result);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::JUMP, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstInitTraits(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    // the CALL after it runs each initializer from the frame it names (see LOP_INITTRAITS)
    Instruction call = pc[1];
    CODEGEN_ASSERT(LUAU_INSN_OP(call) == LOP_CALL);
    int frame = LUAU_INSN_A(call);
    int nargs = LUAU_INSN_B(call) - 2;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 1);

    build.inst(IrCmd::FALLBACK_INITTRAITS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(frame), build.constInt(nargs));

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(frame));
    build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(LUA_TNIL), target, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqNilShortcut(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int rr = LUAU_INSN_A(pc[2]);

    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp next = build.blockAtInst(pcpos + 4);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));

    IrOp result = build.inst(IrCmd::CMP_TAG, ta, build.constTag(LUA_TNIL), build.cond(not_ ? IrCondition::NotEqual : IrCondition::Equal));

    build.inst(IrCmd::STORE_TAG, build.vmReg(rr), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::STORE_INT, build.vmReg(rr), result);
    build.inst(IrCmd::JUMP, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqB(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);
    IrOp checkValue = build.block(IrBlockKind::Internal);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));

    build.inst(IrCmd::JUMP_EQ_TAG, ta, build.constTag(LUA_TBOOLEAN), checkValue, not_ ? target : next);

    build.beginBlock(checkValue);
    IrOp va = build.inst(IrCmd::LOAD_INT, build.vmReg(ra));

    build.inst(
        IrCmd::JUMP_CMP_INT, va, build.constInt(LUAU_INSN_AUX_KB(aux)), build.cond(IrCondition::Equal), not_ ? next : target, not_ ? target : next
    );

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqBShortcut(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int rr = LUAU_INSN_A(pc[2]);

    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp next = build.blockAtInst(pcpos + 4);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    IrOp va = build.inst(IrCmd::LOAD_INT, build.vmReg(ra));
    IrOp vb = build.constInt(LUAU_INSN_AUX_KB(aux));

    IrOp result =
        build.inst(IrCmd::CMP_SPLIT_TVALUE, ta, build.constTag(LUA_TBOOLEAN), va, vb, build.cond(not_ ? IrCondition::NotEqual : IrCondition::Equal));

    build.inst(IrCmd::STORE_TAG, build.vmReg(rr), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::STORE_INT, build.vmReg(rr), result);
    build.inst(IrCmd::JUMP, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqN(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);
    IrOp checkValue = build.block(IrBlockKind::Internal);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));

    build.inst(IrCmd::JUMP_EQ_TAG, ta, build.constTag(LUA_TNUMBER), checkValue, not_ ? target : next);

    build.beginBlock(checkValue);
    IrOp va = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra));

    CODEGEN_ASSERT(build.function.proto);
    TValue protok = build.function.proto->k[LUAU_INSN_AUX_KV(aux)];

    CODEGEN_ASSERT(protok.tt == LUA_TNUMBER);
    IrOp vb = build.constDouble(protok.value.n);

    build.inst(IrCmd::JUMP_CMP_NUM, va, vb, build.cond(IrCondition::NotEqual), not_ ? target : next, not_ ? next : target);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqNShortcut(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int rr = LUAU_INSN_A(pc[2]);

    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp next = build.blockAtInst(pcpos + 4);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    IrOp va = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra));

    CODEGEN_ASSERT(build.function.proto);
    TValue protok = build.function.proto->k[LUAU_INSN_AUX_KV(aux)];

    CODEGEN_ASSERT(protok.tt == LUA_TNUMBER);
    IrOp vb = build.constDouble(protok.value.n);

    IrOp result =
        build.inst(IrCmd::CMP_SPLIT_TVALUE, ta, build.constTag(LUA_TNUMBER), va, vb, build.cond(not_ ? IrCondition::NotEqual : IrCondition::Equal));

    build.inst(IrCmd::STORE_TAG, build.vmReg(rr), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::STORE_INT, build.vmReg(rr), result);
    build.inst(IrCmd::JUMP, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqS(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);
    IrOp checkValue = build.block(IrBlockKind::Internal);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, ta, build.constTag(LUA_TSTRING), checkValue, not_ ? target : next);

    build.beginBlock(checkValue);
    IrOp va = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmConst(LUAU_INSN_AUX_KV(aux)));

    build.inst(IrCmd::JUMP_EQ_POINTER, va, vb, not_ ? next : target, not_ ? target : next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpxEqSShortcut(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int rr = LUAU_INSN_A(pc[2]);

    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp next = build.blockAtInst(pcpos + 4);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    IrOp va = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmConst(LUAU_INSN_AUX_KV(aux)));

    IrOp result =
        build.inst(IrCmd::CMP_SPLIT_TVALUE, ta, build.constTag(LUA_TSTRING), va, vb, build.cond(not_ ? IrCondition::NotEqual : IrCondition::Equal));

    build.inst(IrCmd::STORE_TAG, build.vmReg(rr), build.constTag(LUA_TBOOLEAN));
    build.inst(IrCmd::STORE_INT, build.vmReg(rr), result);
    build.inst(IrCmd::JUMP, next);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

// Luwu Integers (rfcs/integers.md): whether native code computes `tm` on two inline integers itself
static bool lowersIntegerArith(IrOp opb, IrOp opc, TMS tm)
{
    bool loweredOp = tm == TM_ADD || tm == TM_SUB || tm == TM_MUL || tm == TM_UNM;
    return FFlag::DebugLuwuIntegers && loweredOp && opb.kind == IrOpKind::VmReg && opc.kind == IrOpKind::VmReg;
}

// Luwu Integers (rfcs/integers.md): writes the int64 `value` to `ra` as an integer of `mode`
static void storeInteger(IrBuilder& build, int ra, IrOp value, IrOp mode)
{
    build.inst(IrCmd::STORE_INTEGER, build.vmReg(ra), value, mode);
}

// Luwu Integers (rfcs/integers.md): `ra = rb op rc`, or `ra = -rb` for TM_UNM, on inline integers of one mode, then on to
// `next`. A sized mode wraps to its width, so a result is always a value of its mode. An `int` that overflows, a bigint,
// two modes, a negated unsigned mode or anything that isn't an integer takes `slow`: the VM's arithmetic, which grows an
// `int` into a bigint (and a bigint result back into an inline integer) and raises for the rest.
static void translateIntegerArith(IrBuilder& build, int ra, int rb, int rc, TMS tm, IrOp slow, IrOp next)
{
    IrOp checkRight = build.block(IrBlockKind::Internal);
    IrOp checkModes = build.block(IrBlockKind::Internal);
    IrOp compute = build.block(IrBlockKind::Internal);
    IrOp dynamic = build.block(IrBlockKind::Internal);
    IrOp sized = build.block(IrBlockKind::Internal);

    IrOp leftTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, leftTag, build.constTag(LUA_TINTEGER), checkRight, slow);

    build.beginBlock(checkRight);
    IrOp rightTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rc));
    build.inst(IrCmd::JUMP_EQ_TAG, rightTag, build.constTag(LUA_TINTEGER), checkModes, slow);

    build.beginBlock(checkModes);
    // JUMP_CMP_INT compares with a constant, so the modes match when their bits do
    IrOp mode = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rb));
    IrOp rightMode = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rc));
    IrOp modeBits = build.inst(IrCmd::BITXOR_UINT, mode, rightMode);
    build.inst(IrCmd::JUMP_CMP_INT, modeBits, build.constInt(0), build.cond(IrCondition::Equal), compute, slow);

    // unary minus is `0 - x`
    build.beginBlock(compute);
    IrOp left = tm == TM_UNM ? build.constInt64(0) : build.inst(IrCmd::LOAD_INT64, build.vmReg(rb));
    IrOp right = build.inst(IrCmd::LOAD_INT64, build.vmReg(rc));
    build.inst(IrCmd::JUMP_CMP_INT, mode, build.constInt(IntegerMode_Dynamic), build.cond(IrCondition::Equal), dynamic, sized);

    IrCmd checkedCmd = IrCmd::MUL_INT64_CHECKED;
    IrCmd wrappingCmd = IrCmd::MUL_INT64;
    if (tm == TM_ADD)
    {
        checkedCmd = IrCmd::ADD_INT64_CHECKED;
        wrappingCmd = IrCmd::ADD_INT64;
    }
    else if (tm == TM_SUB || tm == TM_UNM)
    {
        checkedCmd = IrCmd::SUB_INT64_CHECKED;
        wrappingCmd = IrCmd::SUB_INT64;
    }

    build.beginBlock(dynamic);
    IrOp exact = build.inst(checkedCmd, left, right, slow);
    storeInteger(build, ra, exact, build.constInt(IntegerMode_Dynamic));
    build.inst(IrCmd::JUMP, next);

    // the sized modes are odd for signed and even for unsigned, and negating an unsigned value raises
    build.beginBlock(sized);
    if (tm == TM_UNM)
    {
        IrOp negatable = build.block(IrBlockKind::Internal);
        IrOp isSigned = build.inst(IrCmd::BITAND_UINT, mode, build.constInt(1));
        build.inst(IrCmd::JUMP_CMP_INT, isSigned, build.constInt(1), build.cond(IrCondition::Equal), negatable, slow);
        build.beginBlock(negatable);
    }
    IrOp wrapped = build.inst(wrappingCmd, left, right, mode);
    storeInteger(build, ra, wrapped, mode);
    build.inst(IrCmd::JUMP, next);
}

static void translateBinaryNumericFallbackIfRequired(IrBuilder& build, IrOp fallback, int ra, IrOp opb, IrOp opc, TMS tm, int pcpos)
{
    if (fallback.kind != IrOpKind::None)
    {
        IrOp next = build.blockAtInst(pcpos + 1);
        FallbackStreamScope scope(build, fallback, next);

        // Luwu Integers (rfcs/integers.md): an integer fails the number path's tag check, so its arithmetic starts here
        if (lowersIntegerArith(opb, opc, tm))
        {
            IrOp slow = build.block(IrBlockKind::Internal);
            translateIntegerArith(build, ra, vmRegOp(opb), vmRegOp(opc), tm, slow, next);
            build.beginBlock(slow);
        }

        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::DO_ARITH, build.vmReg(ra), opb, opc, build.constInt(tm));
        build.inst(IrCmd::JUMP, next);
    }
}

static void translateInstBinaryNumeric(IrBuilder& build, int ra, int rb, int rc, IrOp opb, IrOp opc, int pcpos, TMS tm)
{
    IrOp fallback;

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    // Special fast-paths for vectors, matching the cases we have in VM
    if (bcTypes.a == LBC_TYPE_VECTOR && bcTypes.b == LBC_TYPE_VECTOR &&
        (tm == TM_ADD || tm == TM_SUB || tm == TM_MUL || tm == TM_DIV || tm == TM_IDIV))
    {
        build.inst(IrCmd::CHECK_TAG, build.inst(IrCmd::LOAD_TAG, build.vmReg(rb)), build.constTag(LUA_TVECTOR), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_TAG, build.inst(IrCmd::LOAD_TAG, build.vmReg(rc)), build.constTag(LUA_TVECTOR), build.vmExit(pcpos));

        if constexpr (LUA_VECTOR_DOUBLE == 1)
        {
            IrOp ptrb = build.inst(IrCmd::LOAD_POINTER, opb);
            IrOp ptrc = build.inst(IrCmd::LOAD_POINTER, opc);

            IrOp bx = build.inst(IrCmd::BUFFER_READF64, ptrb, build.constInt(0), build.constTag(LUA_TVECTOR));
            IrOp by = build.inst(IrCmd::BUFFER_READF64, ptrb, build.constInt(8), build.constTag(LUA_TVECTOR));
            IrOp bz = build.inst(IrCmd::BUFFER_READF64, ptrb, build.constInt(16), build.constTag(LUA_TVECTOR));

            IrOp cx = build.inst(IrCmd::BUFFER_READF64, ptrc, build.constInt(0), build.constTag(LUA_TVECTOR));
            IrOp cy = build.inst(IrCmd::BUFFER_READF64, ptrc, build.constInt(8), build.constTag(LUA_TVECTOR));
            IrOp cz = build.inst(IrCmd::BUFFER_READF64, ptrc, build.constInt(16), build.constTag(LUA_TVECTOR));

            IrCmd cmd = IrCmd::ADD_NUM;

            switch (tm)
            {
            case TM_ADD:
                cmd = IrCmd::ADD_NUM;
                break;
            case TM_SUB:
                cmd = IrCmd::SUB_NUM;
                break;
            case TM_MUL:
                cmd = IrCmd::MUL_NUM;
                break;
            case TM_DIV:
                cmd = IrCmd::DIV_NUM;
                break;
            case TM_IDIV:
                cmd = IrCmd::DIV_NUM;
                break;
            default:
                CODEGEN_ASSERT(!"Unknown TM op");
            }

            IrOp rx = build.inst(cmd, bx, cx);
            IrOp ry = build.inst(cmd, by, cy);
            IrOp rz = build.inst(cmd, bz, cz);

            if (tm == TM_IDIV)
            {
                rx = build.inst(IrCmd::FLOOR_NUM, rx);
                ry = build.inst(IrCmd::FLOOR_NUM, ry);
                rz = build.inst(IrCmd::FLOOR_NUM, rz);
            }

            build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
        }
        else
        {
            IrOp vb = build.inst(IrCmd::LOAD_TVALUE, opb);
            IrOp vc = build.inst(IrCmd::LOAD_TVALUE, opc);
            IrOp result;

            switch (tm)
            {
            case TM_ADD:
                result = build.inst(IrCmd::ADD_VEC, vb, vc);
                break;
            case TM_SUB:
                result = build.inst(IrCmd::SUB_VEC, vb, vc);
                break;
            case TM_MUL:
                result = build.inst(IrCmd::MUL_VEC, vb, vc);
                break;
            case TM_DIV:
                result = build.inst(IrCmd::DIV_VEC, vb, vc);
                break;
            case TM_IDIV:
                result = build.inst(IrCmd::IDIV_VEC, vb, vc);
                break;
            default:
                CODEGEN_ASSERT(!"Unknown TM op");
            }

            result = build.inst(IrCmd::TAG_VECTOR, result);

            build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), result);
        }
        return;
    }
    else if (!isUserdataBytecodeType(bcTypes.a) && bcTypes.b == LBC_TYPE_VECTOR && (tm == TM_MUL || tm == TM_DIV || tm == TM_IDIV))
    {
        if (rb != -1)
        {
            build.inst(
                IrCmd::CHECK_TAG,
                build.inst(IrCmd::LOAD_TAG, build.vmReg(rb)),
                build.constTag(LUA_TNUMBER),
                bcTypes.a == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
            );
        }

        build.inst(IrCmd::CHECK_TAG, build.inst(IrCmd::LOAD_TAG, build.vmReg(rc)), build.constTag(LUA_TVECTOR), build.vmExit(pcpos));

        if constexpr (LUA_VECTOR_DOUBLE == 1)
        {
            IrOp vb = loadDoubleOrConstant(build, opb);
            IrOp vc = build.inst(IrCmd::LOAD_POINTER, opc);

            IrOp cx = build.inst(IrCmd::BUFFER_READF64, vc, build.constInt(0), build.constTag(LUA_TVECTOR));
            IrOp cy = build.inst(IrCmd::BUFFER_READF64, vc, build.constInt(8), build.constTag(LUA_TVECTOR));
            IrOp cz = build.inst(IrCmd::BUFFER_READF64, vc, build.constInt(16), build.constTag(LUA_TVECTOR));

            IrCmd cmd = tm == TM_MUL ? IrCmd::MUL_NUM : IrCmd::DIV_NUM;

            IrOp rx = build.inst(cmd, vb, cx);
            IrOp ry = build.inst(cmd, vb, cy);
            IrOp rz = build.inst(cmd, vb, cz);

            if (tm == TM_IDIV)
            {
                rx = build.inst(IrCmd::FLOOR_NUM, rx);
                ry = build.inst(IrCmd::FLOOR_NUM, ry);
                rz = build.inst(IrCmd::FLOOR_NUM, rz);
            }

            build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
        }
        else
        {
            IrOp vb = build.inst(IrCmd::FLOAT_TO_VEC, build.inst(IrCmd::NUM_TO_FLOAT, loadDoubleOrConstant(build, opb)));
            IrOp vc = build.inst(IrCmd::LOAD_TVALUE, opc);
            IrOp result;

            switch (tm)
            {
            case TM_MUL:
                result = build.inst(IrCmd::MUL_VEC, vb, vc);
                break;
            case TM_DIV:
                result = build.inst(IrCmd::DIV_VEC, vb, vc);
                break;
            case TM_IDIV:
                result = build.inst(IrCmd::IDIV_VEC, vb, vc);
                break;
            default:
                CODEGEN_ASSERT(!"Unknown TM op");
            }

            result = build.inst(IrCmd::TAG_VECTOR, result);

            build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), result);
        }

        translateBinaryNumericFallbackIfRequired(build, fallback, ra, opb, opc, tm, pcpos);
        return;
    }
    else if (bcTypes.a == LBC_TYPE_VECTOR && !isUserdataBytecodeType(bcTypes.b) && (tm == TM_MUL || tm == TM_DIV || tm == TM_IDIV))
    {
        build.inst(IrCmd::CHECK_TAG, build.inst(IrCmd::LOAD_TAG, build.vmReg(rb)), build.constTag(LUA_TVECTOR), build.vmExit(pcpos));

        if (rc != -1)
        {
            build.inst(
                IrCmd::CHECK_TAG,
                build.inst(IrCmd::LOAD_TAG, build.vmReg(rc)),
                build.constTag(LUA_TNUMBER),
                bcTypes.b == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
            );
        }

        if constexpr (LUA_VECTOR_DOUBLE == 1)
        {
            IrOp vb = build.inst(IrCmd::LOAD_POINTER, opb);
            IrOp vc = loadDoubleOrConstant(build, opc);

            IrOp bx = build.inst(IrCmd::BUFFER_READF64, vb, build.constInt(0), build.constTag(LUA_TVECTOR));
            IrOp by = build.inst(IrCmd::BUFFER_READF64, vb, build.constInt(8), build.constTag(LUA_TVECTOR));
            IrOp bz = build.inst(IrCmd::BUFFER_READF64, vb, build.constInt(16), build.constTag(LUA_TVECTOR));

            IrCmd cmd = tm == TM_MUL ? IrCmd::MUL_NUM : IrCmd::DIV_NUM;

            IrOp rx = build.inst(cmd, bx, vc);
            IrOp ry = build.inst(cmd, by, vc);
            IrOp rz = build.inst(cmd, bz, vc);

            if (tm == TM_IDIV)
            {
                rx = build.inst(IrCmd::FLOOR_NUM, rx);
                ry = build.inst(IrCmd::FLOOR_NUM, ry);
                rz = build.inst(IrCmd::FLOOR_NUM, rz);
            }

            build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
        }
        else
        {
            IrOp vb = build.inst(IrCmd::LOAD_TVALUE, opb);
            IrOp vc = build.inst(IrCmd::FLOAT_TO_VEC, build.inst(IrCmd::NUM_TO_FLOAT, loadDoubleOrConstant(build, opc)));
            IrOp result;

            switch (tm)
            {
            case TM_MUL:
                result = build.inst(IrCmd::MUL_VEC, vb, vc);
                break;
            case TM_DIV:
                result = build.inst(IrCmd::DIV_VEC, vb, vc);
                break;
            case TM_IDIV:
                result = build.inst(IrCmd::IDIV_VEC, vb, vc);
                break;
            default:
                CODEGEN_ASSERT(!"Unknown TM op");
            }

            result = build.inst(IrCmd::TAG_VECTOR, result);

            build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), result);
        }

        translateBinaryNumericFallbackIfRequired(build, fallback, ra, opb, opc, tm, pcpos);
        return;
    }

    if (isUserdataBytecodeType(bcTypes.a) || isUserdataBytecodeType(bcTypes.b))
    {
        if (build.hostHooks.userdataMetamethod &&
            build.hostHooks.userdataMetamethod(build, bcTypes.a, bcTypes.b, ra, opb, opc, tmToHostMetamethod(tm), pcpos))
            return;

        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::DO_ARITH, build.vmReg(ra), opb, opc, build.constInt(tm));
        return;
    }

    // fast-path: number
    if (rb != -1)
    {
        IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
        build.inst(
            IrCmd::CHECK_TAG,
            tb,
            build.constTag(LUA_TNUMBER),
            bcTypes.a == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
        );
    }

    if (rc != -1 && rc != rb)
    {
        IrOp tc = build.inst(IrCmd::LOAD_TAG, build.vmReg(rc));
        build.inst(
            IrCmd::CHECK_TAG,
            tc,
            build.constTag(LUA_TNUMBER),
            bcTypes.b == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
        );
    }

    IrOp vb = loadDoubleOrConstant(build, opb);
    IrOp vc;
    IrOp result;

    if (opc.kind == IrOpKind::VmConst)
    {
        CODEGEN_ASSERT(build.function.proto);
        TValue protok = build.function.proto->k[vmConstOp(opc)];

        CODEGEN_ASSERT(protok.tt == LUA_TNUMBER);

        // VM has special cases for exponentiation with constants
        if (tm == TM_POW && protok.value.n == 0.5)
        {
            // Luwu: this matches luai_numpowhalf. Upstream uses SQRT_NUM alone and differs from pow for -0 and -inf.
            IrOp root = build.inst(IrCmd::SQRT_NUM, build.inst(IrCmd::ADD_NUM, vb, build.constDouble(0.0)));
            result = build.inst(IrCmd::SELECT_NUM, root, build.constDouble(HUGE_VAL), vb, build.constDouble(-HUGE_VAL));
        }
        else if (tm == TM_POW && protok.value.n == 2.0)
            result = build.inst(IrCmd::MUL_NUM, vb, vb);
        else if (tm == TM_POW && protok.value.n == 3.0)
            result = build.inst(IrCmd::MUL_NUM, vb, build.inst(IrCmd::MUL_NUM, vb, vb));
        else
            vc = build.constDouble(protok.value.n);
    }
    else
    {
        vc = build.inst(IrCmd::LOAD_DOUBLE, opc);
    }

    if (result.kind == IrOpKind::None)
    {
        CODEGEN_ASSERT(vc.kind != IrOpKind::None);

        switch (tm)
        {
        case TM_ADD:
            result = build.inst(IrCmd::ADD_NUM, vb, vc);
            break;
        case TM_SUB:
            result = build.inst(IrCmd::SUB_NUM, vb, vc);
            break;
        case TM_MUL:
            result = build.inst(IrCmd::MUL_NUM, vb, vc);
            break;
        case TM_DIV:
            result = build.inst(IrCmd::DIV_NUM, vb, vc);
            break;
        case TM_IDIV:
            result = build.inst(IrCmd::IDIV_NUM, vb, vc);
            break;
        case TM_MOD:
            result = build.inst(IrCmd::MOD_NUM, vb, vc);
            break;
        case TM_POW:
            result = build.inst(IrCmd::INVOKE_LIBM, build.constUint(LBF_MATH_POW), vb, vc);
            break;
        default:
            CODEGEN_ASSERT(!"Unsupported binary op");
        }
    }

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), result);

    if (ra != rb && ra != rc) // TODO: optimization should handle second check, but we'll test this later
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    translateBinaryNumericFallbackIfRequired(build, fallback, ra, opb, opc, tm, pcpos);
}

void translateInstBinary(IrBuilder& build, const Instruction* pc, int pcpos, TMS tm)
{
    translateInstBinaryNumeric(
        build, LUAU_INSN_A(*pc), LUAU_INSN_B(*pc), LUAU_INSN_C(*pc), build.vmReg(LUAU_INSN_B(*pc)), build.vmReg(LUAU_INSN_C(*pc)), pcpos, tm
    );
}

void translateInstBinaryK(IrBuilder& build, const Instruction* pc, int pcpos, TMS tm)
{
    translateInstBinaryNumeric(
        build, LUAU_INSN_A(*pc), LUAU_INSN_B(*pc), -1, build.vmReg(LUAU_INSN_B(*pc)), build.vmConst(LUAU_INSN_C(*pc)), pcpos, tm
    );
}

void translateInstBinaryRK(IrBuilder& build, const Instruction* pc, int pcpos, TMS tm)
{
    translateInstBinaryNumeric(
        build, LUAU_INSN_A(*pc), -1, LUAU_INSN_C(*pc), build.vmConst(LUAU_INSN_B(*pc)), build.vmReg(LUAU_INSN_C(*pc)), pcpos, tm
    );
}

void translateInstNot(IrBuilder& build, const Instruction* pc)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    IrOp vb = build.inst(IrCmd::LOAD_INT, build.vmReg(rb));

    IrOp va = build.inst(IrCmd::NOT_ANY, tb, vb);

    build.inst(IrCmd::STORE_INT, build.vmReg(ra), va);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
}

void translateInstMinus(IrBuilder& build, const Instruction* pc, int pcpos)
{
    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    if (bcTypes.a == LBC_TYPE_VECTOR)
    {
        build.inst(IrCmd::CHECK_TAG, build.inst(IrCmd::LOAD_TAG, build.vmReg(rb)), build.constTag(LUA_TVECTOR), build.vmExit(pcpos));

        if constexpr (LUA_VECTOR_DOUBLE == 1)
        {
            IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));

            IrOp bx = build.inst(IrCmd::BUFFER_READF64, vb, build.constInt(0), build.constTag(LUA_TVECTOR));
            IrOp by = build.inst(IrCmd::BUFFER_READF64, vb, build.constInt(8), build.constTag(LUA_TVECTOR));
            IrOp bz = build.inst(IrCmd::BUFFER_READF64, vb, build.constInt(16), build.constTag(LUA_TVECTOR));

            IrOp rx = build.inst(IrCmd::UNM_NUM, bx);
            IrOp ry = build.inst(IrCmd::UNM_NUM, by);
            IrOp rz = build.inst(IrCmd::UNM_NUM, bz);

            build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
        }
        else
        {
            IrOp vb = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb));
            IrOp va = build.inst(IrCmd::UNM_VEC, vb);
            va = build.inst(IrCmd::TAG_VECTOR, va);
            build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), va);
        }
        return;
    }

    if (isUserdataBytecodeType(bcTypes.a))
    {
        if (build.hostHooks.userdataMetamethod &&
            build.hostHooks.userdataMetamethod(build, bcTypes.a, bcTypes.b, ra, build.vmReg(rb), {}, tmToHostMetamethod(TM_UNM), pcpos))
            return;

        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::DO_ARITH, build.vmReg(ra), build.vmReg(rb), build.vmReg(rb), build.constInt(TM_UNM));
        return;
    }

    IrOp fallback;

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(
        IrCmd::CHECK_TAG,
        tb,
        build.constTag(LUA_TNUMBER),
        bcTypes.a == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : getInitializedFallback(build, fallback, pcpos)
    );

    // fast-path: number
    IrOp vb = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rb));
    IrOp va = build.inst(IrCmd::UNM_NUM, vb);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), va);

    if (ra != rb)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    if (fallback.kind != IrOpKind::None)
    {
        IrOp next = build.blockAtInst(pcpos + 1);
        FallbackStreamScope scope(build, fallback, next);

        // Luwu Integers (rfcs/integers.md): an integer fails the number path's tag check, so its negation starts here
        if (lowersIntegerArith(build.vmReg(rb), build.vmReg(rb), TM_UNM))
        {
            IrOp slow = build.block(IrBlockKind::Internal);
            translateIntegerArith(build, ra, rb, rb, TM_UNM, slow, next);
            build.beginBlock(slow);
        }

        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::DO_ARITH, build.vmReg(ra), build.vmReg(rb), build.vmReg(rb), build.constInt(TM_UNM));
        build.inst(IrCmd::JUMP, next);
    }
}

void translateInstLength(IrBuilder& build, const Instruction* pc, int pcpos)
{
    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    if (isUserdataBytecodeType(bcTypes.a))
    {
        if (build.hostHooks.userdataMetamethod &&
            build.hostHooks.userdataMetamethod(build, bcTypes.a, bcTypes.b, ra, build.vmReg(rb), {}, tmToHostMetamethod(TM_LEN), pcpos))
            return;

        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::DO_LEN, build.vmReg(ra), build.vmReg(rb));
        return;
    }

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : fallback);

    // fast-path: table without __len
    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::CHECK_NO_METATABLE, vb, fallback);

    IrOp va = build.inst(IrCmd::TABLE_LEN, vb);
    IrOp vai = build.inst(IrCmd::INT_TO_NUM, va);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), vai);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    IrOp next = build.blockAtInst(pcpos + 1);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::DO_LEN, build.vmReg(ra), build.vmReg(rb));
    build.inst(IrCmd::JUMP, next);
}

void translateInstNewTable(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int b = LUAU_INSN_B(*pc);
    uint32_t aux = pc[1];

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));

    IrOp va = build.inst(IrCmd::NEW_TABLE, build.constUint(aux), build.constUint(b == 0 ? 0 : 1 << (b - 1)));
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), va);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TTABLE));

    build.inst(IrCmd::CHECK_GC);
}

void translateInstDupTable(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int k = LUAU_INSN_D(*pc);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));

    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmConst(k));
    IrOp va = build.inst(IrCmd::DUP_TABLE, table);
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), va);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TTABLE));

    build.inst(IrCmd::CHECK_GC);
}

void translateInstGetUpval(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int up = LUAU_INSN_B(*pc);

    IrOp value = build.inst(IrCmd::GET_UPVALUE, build.vmUpvalue(up));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), value);
}

void translateInstGetClosureUpval(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int up = LUAU_INSN_C(*pc);

    IrOp closure = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    IrOp value = build.inst(IrCmd::GET_CLOSURE_UPVALUE, closure, build.constUint(up));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), value);
}

void translateInstSetUpval(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int up = LUAU_INSN_B(*pc);

    IrOp value = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
    build.inst(IrCmd::SET_UPVALUE, build.vmUpvalue(up), value, build.undef());
}

void translateInstCloseUpvals(IrBuilder& build, const Instruction* pc)
{
    int ra = LUAU_INSN_A(*pc);

    build.inst(IrCmd::CLOSE_UPVALS, build.vmReg(ra));
}

IrOp translateFastCallN(IrBuilder& build, const Instruction* pc, int pcpos, bool customParams, int customParamCount, IrOp customArgs, IrOp customArg3)
{
    LuauOpcode opcode = LuauOpcode(LUAU_INSN_OP(*pc));
    int bfid = LUAU_INSN_A(*pc);
    int skip = LUAU_INSN_C(*pc);

    Instruction call = pc[skip + 1];
    CODEGEN_ASSERT(LUAU_INSN_OP(call) == LOP_CALL || LUAU_INSN_OP(call) == LOP_TAILCALL);
    int ra = LUAU_INSN_A(call);

    int nparams = customParams ? customParamCount : LUAU_INSN_B(call) - 1;
    int nresults = (LUAU_INSN_OP(call) == LOP_TAILCALL) ? LUA_MULTRET : (LUAU_INSN_C(call) - 1);
    int arg = customParams ? LUAU_INSN_B(*pc) : ra + 1;
    IrOp args = customParams ? customArgs : build.vmReg(ra + 2);

    IrOp builtinArgs = args;

    if (customArgs.kind == IrOpKind::VmConst)
    {
        CODEGEN_ASSERT(build.function.proto);
        TValue protok = build.function.proto->k[vmConstOp(customArgs)];

        if (protok.tt == LUA_TNUMBER)
            builtinArgs = build.constDouble(protok.value.n);
        // Luwu Integers (rfcs/integers.md): the bit builtins need the constant's mode too, so they read it from the constant
        else if (protok.tt == LUA_TINTEGER && (bfid < LBF_INTEGER_BAND || bfid > LBF_INTEGER_BSWAP))
            builtinArgs = build.constInt64(protok.value.l);
    }

    IrOp builtinArg3 = customParams ? customArg3 : build.vmReg(ra + 3);

    IrOp fallback = build.fallbackBlock(pcpos);

    // Luwu: from upstream's LuauCodegenFastcallArgumentLiveness (0.751). The VM exit reads
    // every argument, including those the inline builtin doesn't.
    if (nparams > 0)
    {
        build.inst(IrCmd::MARK_USED, build.vmReg(arg), build.constInt(customParams ? 1 : nparams));

        if (customParams && nparams >= 2 && args.kind == IrOpKind::VmReg)
            build.inst(IrCmd::MARK_USED, args, build.constInt(1));

        if (customParams && nparams >= 3 && customArg3.kind == IrOpKind::VmReg)
            build.inst(IrCmd::MARK_USED, customArg3, build.constInt(1));
    }

    // In unsafe environment, instead of retrying fastcall at 'pcpos' we side-exit directly to fallback sequence
    build.checkSafeEnv(pcpos + getOpLength(opcode));

    // Luwu String Extensions (rfcs/string-extensions.md): a method call like `obj:startswith(x)` tries the builtin
    // first, and its receiver is often a table or an object with a method of that name. A receiver of another type goes
    // straight to the method call instead of calling into the builtin or exiting to the VM.
    // A method call has a NAMECALL right before its CALL. A false match only adds the check.
    bool methodCall = skip >= 2 && LUAU_INSN_OP(pc[skip - 1]) == LOP_NAMECALL;
    int receiverTag = methodCall ? builtinFirstArgumentTag(bfid) : -1;
    if (receiverTag >= 0)
        build.loadAndCheckTag(build.vmReg(arg), uint8_t(receiverTag), fallback);

    BuiltinImplResult br = translateBuiltin(
        build, LuauBuiltinFunction(bfid), ra, arg, builtinArgs, builtinArg3, nparams, nresults, fallback, pcpos + getOpLength(opcode)
    );

    if (br.type != BuiltinImplType::None)
    {
        CODEGEN_ASSERT(nparams != LUA_MULTRET && "builtins are not allowed to handle variadic arguments");

        if (nresults == LUA_MULTRET)
            build.inst(IrCmd::ADJUST_STACK_TO_REG, build.vmReg(ra), build.constInt(br.actualResultCount));
        else
            build.inst(IrCmd::MARK_DEAD, build.vmReg(ra + br.actualResultCount), build.constInt(-1));

        bool fallbackUsed = br.type == BuiltinImplType::UsesFallback || receiverTag >= 0;
        if (!fallbackUsed)
        {
            // We ended up not using the fallback block, kill it
            build.function.blockOp(fallback).kind = IrBlockKind::Dead;

            return build.undef();
        }
    }
    else
    {
        IrOp arg3 = customParams ? customArg3 : build.undef();

        // TODO: we can skip saving pc for some well-behaved builtins which we didn't inline
        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + getOpLength(opcode)));

        IrOp res = build.inst(
            IrCmd::INVOKE_FASTCALL,
            build.constUint(bfid),
            build.vmReg(ra),
            build.vmReg(arg),
            args,
            arg3,
            build.constInt(nparams),
            build.constInt(nresults)
        );
        build.inst(IrCmd::CHECK_FASTCALL_RES, res, fallback);

        if (nresults == LUA_MULTRET)
            build.inst(IrCmd::ADJUST_STACK_TO_REG, build.vmReg(ra), res);
        else if (nparams == LUA_MULTRET)
            build.inst(IrCmd::ADJUST_STACK_TO_TOP);
    }

    return fallback;
}

// numeric for loop always ends with the computation of step that targets ra+1
// any conditionals would result in a split basic block, so we can recover the step constants by pattern matching the IR we generated for LOADN/K
static IrOp getLoopStepK(IrBuilder& build, int ra)
{
    IrBlock& active = build.function.blocks[build.activeBlockIdx];

    if (active.start + 2 <= build.function.instructions.size())
    {
        IrInst& sv = build.function.instructions[build.function.instructions.size() - 2];
        IrInst& st = build.function.instructions[build.function.instructions.size() - 1];

        // We currently expect to match IR generated from LOADN/LOADK so we match a particular sequence of opcodes
        // In the future this can be extended to cover opposite STORE order as well as STORE_SPLIT_TVALUE
        if (sv.cmd == IrCmd::STORE_DOUBLE && OP_A(sv).kind == IrOpKind::VmReg && OP_A(sv).index == ra + 1 && OP_B(sv).kind == IrOpKind::Constant &&
            st.cmd == IrCmd::STORE_TAG && OP_A(st).kind == IrOpKind::VmReg && OP_A(st).index == ra + 1 &&
            build.function.tagOp(OP_B(st)) == LUA_TNUMBER)
            return OP_B(sv);
    }

    return build.undef();
}

void beforeInstForNPrep(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    IrOp stepK = getLoopStepK(build, ra);
    build.numericLoopStack.push_back({stepK, pcpos + 1, ra});
}

// Finds the numericLoopStack entry that the FORNPREP of this loop pushed. It is the last entry with the same register because nested loops
// use different registers. Entries above it belong to loops that never repeat: runtime inlining removed the FORNLOOP that pops such an entry.
static size_t findLoopInfo(IrBuilder& build, int ra)
{
    size_t i = build.numericLoopStack.size();

    while (i > 0 && build.numericLoopStack[i - 1].ra != ra)
        i--;

    CODEGEN_ASSERT(i > 0);
    return i - 1;
}

void afterInstForNLoop(IrBuilder& build, const Instruction* pc)
{
    build.numericLoopStack.resize(findLoopInfo(build, LUAU_INSN_A(*pc)));
}

void translateInstForNPrep(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    IrOp loopStart = build.blockAtInst(pcpos + getOpLength(LuauOpcode(LUAU_INSN_OP(*pc))));
    IrOp loopExit = build.blockAtInst(getJumpTarget(*pc, pcpos));

    CODEGEN_ASSERT(!build.numericLoopStack.empty());
    IrOp stepK = build.numericLoopStack.back().step;

    // When loop parameters are not numbers, VM tries to perform type coercion from string and raises an exception if that fails
    // Performing that fallback in native code increases code size and complicates CFG, obscuring the values when they are constant
    // To avoid that overhead for an extremely rare case (that doesn't even typecheck), we exit to VM to handle it
    IrOp tagLimit = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 0));
    build.inst(IrCmd::CHECK_TAG, tagLimit, build.constTag(LUA_TNUMBER), build.vmExit(pcpos));
    IrOp tagIdx = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 2));
    build.inst(IrCmd::CHECK_TAG, tagIdx, build.constTag(LUA_TNUMBER), build.vmExit(pcpos));

    IrOp limit = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 0));
    IrOp idx = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 2));

    if (stepK.kind == IrOpKind::Undef)
    {
        IrOp tagStep = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 1));
        build.inst(IrCmd::CHECK_TAG, tagStep, build.constTag(LUA_TNUMBER), build.vmExit(pcpos));

        IrOp step = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 1));

        build.inst(IrCmd::JUMP_FORN_LOOP_COND, idx, limit, step, loopStart, loopExit);
    }
    else
    {
        double stepN = build.function.doubleOp(stepK);

        // Condition to start the loop: step > 0 ? idx <= limit : limit <= idx
        // We invert the condition so that loopStart is the fallthrough (false) label
        if (stepN > 0)
            build.inst(IrCmd::JUMP_CMP_NUM, idx, limit, build.cond(IrCondition::NotLessEqual), loopExit, loopStart);
        else
            build.inst(IrCmd::JUMP_CMP_NUM, limit, idx, build.cond(IrCondition::NotLessEqual), loopExit, loopStart);
    }

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(loopStart))
        build.beginBlock(loopStart);

    // VM places interrupt in FORNLOOP, but that creates a likely spill point for short loops that use loop index as INTERRUPT always spills
    // We place the interrupt at the beginning of the loop body instead; VM uses FORNLOOP because it doesn't want to waste an extra instruction.
    // Because loop block may not have been started yet (as it's started when lowering the first instruction!), we need to defer INTERRUPT placement.
    build.interruptRequested = true;
}

void translateInstForNLoop(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    int repeatJumpTarget = getJumpTarget(*pc, pcpos);
    IrOp loopRepeat = build.blockAtInst(repeatJumpTarget);
    IrOp loopExit = build.blockAtInst(pcpos + getOpLength(LuauOpcode(LUAU_INSN_OP(*pc))));

    IrBuilder::LoopInfo loopInfo = build.numericLoopStack[findLoopInfo(build, ra)];

    // normally, the interrupt is placed at the beginning of the loop body by FORNPREP translation
    // however, there are rare cases where FORNLOOP might not jump directly to the first loop instruction
    // we detect this by checking the starting instruction of the loop body from loop information stack
    if (repeatJumpTarget != loopInfo.startpc)
        build.inst(IrCmd::INTERRUPT, build.constUint(pcpos));

    build.inst(IrCmd::CHECK_GC);

    IrOp stepK = loopInfo.step;

    IrOp limit = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 0));
    IrOp step = stepK.kind == IrOpKind::Undef ? build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 1)) : stepK;

    IrOp idx = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 2));
    idx = build.inst(IrCmd::ADD_NUM, idx, step);
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra + 2), idx);

    if (stepK.kind == IrOpKind::Undef)
    {
        build.inst(IrCmd::JUMP_FORN_LOOP_COND, idx, limit, step, loopRepeat, loopExit);
    }
    else
    {
        double stepN = build.function.doubleOp(stepK);

        // Constant step optimization removes all the uses of the step register, but it has potential uses if a VM exit is taken
        build.inst(IrCmd::MARK_USED, build.vmReg(ra + 1), build.constInt(1));

        // Condition to continue the loop: step > 0 ? idx <= limit : limit <= idx
        if (stepN > 0)
            build.inst(IrCmd::JUMP_CMP_NUM, idx, limit, build.cond(IrCondition::LessEqual), loopRepeat, loopExit);
        else
            build.inst(IrCmd::JUMP_CMP_NUM, limit, idx, build.cond(IrCondition::LessEqual), loopRepeat, loopExit);
    }

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(loopExit))
        build.beginBlock(loopExit);
}

void translateInstForGPrepNext(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp fallback = build.fallbackBlock(pcpos);

    // fast-path: pairs/next
    build.checkSafeEnv(pcpos);

    IrOp tagB = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 1));
    build.inst(IrCmd::CHECK_TAG, tagB, build.constTag(LUA_TTABLE), fallback);
    IrOp tagC = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 2));
    build.inst(IrCmd::CHECK_TAG, tagC, build.constTag(LUA_TNIL), fallback);

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNIL));

    // setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(0)), LU_TAG_ITERATOR);
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 2), build.constInt(0));
    build.inst(IrCmd::STORE_EXTRA, build.vmReg(ra + 2), build.constInt(LU_TAG_ITERATOR));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 2), build.constTag(LUA_TLIGHTUSERDATA));

    build.inst(IrCmd::JUMP, target);

    build.beginBlock(fallback);
    build.inst(IrCmd::FORGPREP_XNEXT_FALLBACK, build.constUint(pcpos), build.vmReg(ra), target);
}

void translateInstForGPrepInext(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp fallback = build.fallbackBlock(pcpos);
    IrOp finish = build.block(IrBlockKind::Internal);

    // fast-path: ipairs/inext
    build.checkSafeEnv(pcpos);

    IrOp tagB = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 1));
    build.inst(IrCmd::CHECK_TAG, tagB, build.constTag(LUA_TTABLE), fallback);
    IrOp tagC = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra + 2));
    build.inst(IrCmd::CHECK_TAG, tagC, build.constTag(LUA_TNUMBER), fallback);

    IrOp numC = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra + 2));
    build.inst(IrCmd::JUMP_CMP_NUM, numC, build.constDouble(0.0), build.cond(IrCondition::NotEqual), fallback, finish);

    build.beginBlock(finish);

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNIL));

    // setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(0)), LU_TAG_ITERATOR);
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 2), build.constInt(0));
    build.inst(IrCmd::STORE_EXTRA, build.vmReg(ra + 2), build.constInt(LU_TAG_ITERATOR));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 2), build.constTag(LUA_TLIGHTUSERDATA));

    build.inst(IrCmd::JUMP, target);

    build.beginBlock(fallback);
    build.inst(IrCmd::FORGPREP_XNEXT_FALLBACK, build.constUint(pcpos), build.vmReg(ra), target);
}

// Luwu: upstream calls executeFORGPREP for every generic `for k, v in t`. For a table without a metatable that only sets
// up builtin iteration, which takes a few stores inline. Everything else (a metatable with __iter or __call, a function,
// a class object) still goes through the fallback.
void translateInstForGPrep(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::CHECK_TAG, tag, build.constTag(LUA_TTABLE), fallback);
    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    build.inst(IrCmd::CHECK_NO_METATABLE, table, fallback);

    // setobj2s(L, ra + 1, ra)
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 1), table);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 1), build.constTag(LUA_TTABLE));

    // setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(0)), LU_TAG_ITERATOR);
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 2), build.constInt(0));
    build.inst(IrCmd::STORE_EXTRA, build.vmReg(ra + 2), build.constInt(LU_TAG_ITERATOR));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 2), build.constTag(LUA_TLIGHTUSERDATA));

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNIL));

    build.inst(IrCmd::JUMP, target);

    build.beginBlock(fallback);
    build.inst(IrCmd::FALLBACK_FORGPREP, build.constUint(pcpos), build.vmReg(ra), target);
}

void translateInstForGLoopIpairs(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    CODEGEN_ASSERT(int(pc[1]) < 0);

    IrOp loopRepeat = build.blockAtInst(getJumpTarget(*pc, pcpos));
    IrOp loopExit = build.blockAtInst(pcpos + getOpLength(LuauOpcode(LUAU_INSN_OP(*pc))));
    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp hasElem = build.block(IrBlockKind::Internal);

    build.inst(IrCmd::INTERRUPT, build.constUint(pcpos));

    build.inst(IrCmd::CHECK_GC);

    // fast-path: builtin table iteration
    IrOp tagA = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::CHECK_TAG, tagA, build.constTag(LUA_TNIL), fallback);

    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra + 1));
    IrOp index = build.inst(IrCmd::LOAD_INT, build.vmReg(ra + 2));

    IrOp elemPtr = build.inst(IrCmd::GET_ARR_ADDR, table, index);

    // Terminate if array has ended
    build.inst(IrCmd::CHECK_ARRAY_SIZE, table, index, loopExit);

    // Terminate if element is nil
    IrOp elemTag = build.inst(IrCmd::LOAD_TAG, elemPtr);
    build.inst(IrCmd::JUMP_EQ_TAG, elemTag, build.constTag(LUA_TNIL), loopExit, hasElem);
    build.beginBlock(hasElem);

    IrOp nextIndex = build.inst(IrCmd::ADD_INT, index, build.constInt(1));

    // We update only a dword part of the userdata pointer that's reused in loop iteration as an index
    // Upper bits start and remain to be 0
    build.inst(IrCmd::STORE_INT, build.vmReg(ra + 2), nextIndex);
    // Tag should already be set to lightuserdata

    // setnvalue(ra + 3, double(index + 1));
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra + 3), build.inst(IrCmd::INT_TO_NUM, nextIndex));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 3), build.constTag(LUA_TNUMBER));

    // setobj2s(L, ra + 4, e);
    IrOp elemTV = build.inst(IrCmd::LOAD_TVALUE, elemPtr);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra + 4), elemTV);

    build.inst(IrCmd::JUMP, loopRepeat);

    build.beginBlock(fallback);
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::FORGLOOP_FALLBACK, build.vmReg(ra), build.constInt(int(pc[1])), loopRepeat, loopExit);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(loopExit))
        build.beginBlock(loopExit);
}

// Luwu collections: one step of a loop over a `Vec` or `VecDeque` (luaR_storagenext), with `group` entries per step.
// `ra` + 2 counts the entries visited. A container with fewer entries left than a group needs goes to `fallback`, which
// raises.
static void translateForGLoopStorage(IrBuilder& build, int ra, int aux, int group, IrOp loopRepeat, IrOp loopExit, IrOp fallback)
{
    // The storage member has no block before the first entry is added. The fallback ends the loop.
    IrOp object = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra + 1));
    build.inst(IrCmd::CHECK_STORAGE, object, build.constInt(LUAR_STORAGE_CONTAINER), fallback);
    IrOp storage = build.inst(IrCmd::LOAD_STORAGE, object);

    IrOp visited = build.inst(IrCmd::LOAD_INT, build.vmReg(ra + 2));
    IrOp count = build.inst(IrCmd::LOAD_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, count)));
    IrOp left = build.inst(IrCmd::SUB_INT, count, visited);

    IrOp hasEntry = build.block(IrBlockKind::Internal);
    build.inst(IrCmd::JUMP_CMP_INT, left, build.constInt(0), build.cond(IrCondition::LessEqual), loopExit, hasEntry);
    build.beginBlock(hasEntry);

    if (group > 1)
    {
        IrOp fullGroup = build.block(IrBlockKind::Internal);
        build.inst(IrCmd::JUMP_CMP_INT, left, build.constInt(group), build.cond(IrCondition::Less), fallback, fullGroup);
        build.beginBlock(fullGroup);
    }

    // the position of the group's first entry
    IrOp position = build.inst(IrCmd::ADD_INT, visited, build.constInt(1));
    build.inst(IrCmd::STORE_INT, build.vmReg(ra + 2), build.inst(IrCmd::ADD_INT, visited, build.constInt(group)));
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra + 3), build.inst(IrCmd::INT_TO_NUM, position));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 3), build.constTag(LUA_TNUMBER));

    for (int k = 0; k < group; k++)
    {
        IrOp offset = k == 0 ? visited : build.inst(IrCmd::ADD_INT, visited, build.constInt(k));
        build.inst(IrCmd::COPY_STORAGE_ENTRY, build.vmReg(ra + 4 + k), storage, offset);
    }

    // the loop's variables past the group are nil
    for (int i = group + 1; i < aux; ++i)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 3 + i), build.constTag(LUA_TNIL));

    build.inst(IrCmd::JUMP, loopRepeat);
}

// Luwu: upstream builds the generic loop step in IrBuilder: a check that `ra` is nil, then FORGLOOP for a table and
// the fallback for the rest. Luwu also steps loops over a `Vec` or `VecDeque` here.
void translateInstForGLoop(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int aux = int(pc[1]);
    CODEGEN_ASSERT(aux >= 0);

    IrOp loopRepeat = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp loopExit = build.blockAtInst(pcpos + getOpLength(LuauOpcode(LOP_FORGLOOP)));
    IrOp fallback = build.fallbackBlock(pcpos);

    build.inst(IrCmd::INTERRUPT, build.constUint(pcpos));

    build.inst(IrCmd::CHECK_GC);

    if (!FFlag::LuwuClasses)
    {
        build.loadAndCheckTag(build.vmReg(ra), LUA_TNIL, fallback);
        build.inst(IrCmd::FORGLOOP, build.vmReg(ra), build.constInt(aux), loopRepeat, loopExit);
    }
    else
    {
        // Luwu collections: luaR_collectionprep sets `ra` to true for a loop over a `Vec` or `VecDeque`, with the
        // group size in its extra field: 1 for a plain loop, `n` for `v:groups(n)` and `-n` for `v:groups(n, true)`.
        // A plain loop, and a group of `n` with a loop variable for each entry, step here. The others step in C.
        // FORGLOOP needs every register free, so its block comes after the last use of `tag`.
        IrOp tableLoop = build.block(IrBlockKind::Internal);
        IrOp notTable = build.block(IrBlockKind::Internal);
        IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
        build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(LUA_TNIL), tableLoop, notTable);

        build.beginBlock(notTable);
        build.inst(IrCmd::CHECK_TAG, tag, build.constTag(LUA_TBOOLEAN), fallback);

        // false is an `OrderedMap` loop
        IrOp isTrue = build.block(IrBlockKind::Internal);
        IrOp truth = build.inst(IrCmd::LOAD_INT, build.vmReg(ra));
        build.inst(IrCmd::JUMP_CMP_INT, truth, build.constInt(0), build.cond(IrCondition::Equal), fallback, isTrue);
        build.beginBlock(isTrue);

        IrOp group = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(ra));
        IrOp plain = build.block(IrBlockKind::Internal);
        int values = aux > 2 ? aux - 1 : 1;

        if (values > 1)
        {
            IrOp notPlain = build.block(IrBlockKind::Internal);
            IrOp grouped = build.block(IrBlockKind::Internal);
            build.inst(IrCmd::JUMP_CMP_INT, group, build.constInt(1), build.cond(IrCondition::Equal), plain, notPlain);

            build.beginBlock(notPlain);
            build.inst(IrCmd::JUMP_CMP_INT, group, build.constInt(values), build.cond(IrCondition::Equal), grouped, fallback);

            build.beginBlock(grouped);
            translateForGLoopStorage(build, ra, aux, values, loopRepeat, loopExit, fallback);
        }
        else
        {
            build.inst(IrCmd::JUMP_CMP_INT, group, build.constInt(1), build.cond(IrCondition::Equal), plain, fallback);
        }

        build.beginBlock(plain);
        translateForGLoopStorage(build, ra, aux, 1, loopRepeat, loopExit, fallback);

        build.beginBlock(tableLoop);
        build.inst(IrCmd::FORGLOOP, build.vmReg(ra), build.constInt(aux), loopRepeat, loopExit);
    }

    build.beginBlock(fallback);
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::FORGLOOP_FALLBACK, build.vmReg(ra), build.constInt(aux), loopRepeat, loopExit);

    build.beginBlock(loopExit);
}

void translateInstGetTableN(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int c = LUAU_INSN_C(*pc);

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    if (isUserdataBytecodeType(bcTypes.a))
    {
        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::GET_TABLE, build.vmReg(ra), build.vmReg(rb), build.constUint(c + 1));
        return;
    }

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : fallback);

    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));

    build.inst(IrCmd::CHECK_ARRAY_SIZE, vb, build.constInt(c), fallback);
    build.inst(IrCmd::CHECK_NO_METATABLE, vb, fallback);

    IrOp arrEl = build.inst(IrCmd::GET_ARR_ADDR, vb, build.constInt(0));

    IrOp arrElTval = build.inst(IrCmd::LOAD_TVALUE, arrEl, build.constInt(c * sizeof(TValue)));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), arrElTval);

    IrOp next = build.blockAtInst(pcpos + 1);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::GET_TABLE, build.vmReg(ra), build.vmReg(rb), build.constUint(c + 1));
    build.inst(IrCmd::JUMP, next);
}

// Luwu Destructuring (rfcs/destructuring.md): only objects have positions, and an object's class decides where each one
// is, so the interpreter's implementation reads it. A read the compiler can prove the class of is a field read instead.
void translateInstGetPositional(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    build.inst(IrCmd::FALLBACK_GETPOSITIONAL, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb));
}

// Luwu Destructuring (rfcs/destructuring.md): `.{ * }` raises in the fallback before `ra` is written
void translateInstGlobDestructure(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);

    build.inst(IrCmd::FALLBACK_GETPOSITIONAL, build.constUint(pcpos), build.vmReg(ra), build.vmReg(ra));
}

void translateInstSetTableN(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int c = LUAU_INSN_C(*pc);

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    if (isUserdataBytecodeType(bcTypes.a))
    {
        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::SET_TABLE, build.vmReg(ra), build.vmReg(rb), build.constUint(c + 1));
        return;
    }

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : fallback);

    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));

    build.inst(IrCmd::CHECK_ARRAY_SIZE, vb, build.constInt(c), fallback);
    build.inst(IrCmd::CHECK_NO_METATABLE, vb, fallback);
    build.inst(IrCmd::CHECK_READONLY, vb, fallback);

    IrOp arrEl = build.inst(IrCmd::GET_ARR_ADDR, vb, build.constInt(0));

    IrOp tva = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
    build.inst(IrCmd::STORE_TVALUE, arrEl, tva, build.constInt(c * sizeof(TValue)));

    build.inst(IrCmd::BARRIER_TABLE_FORWARD, vb, build.vmReg(ra), build.undef());

    IrOp next = build.blockAtInst(pcpos + 1);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::SET_TABLE, build.vmReg(ra), build.vmReg(rb), build.constUint(c + 1));
    build.inst(IrCmd::JUMP, next);
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): APPENDTABLE. The table and the count register are the
// comprehension's own (see LOP_APPENDTABLE), so their tags, the metatable and readonly aren't checked: only the array
// size, whose miss stores through the generic SET_TABLE, which grows the table.
void translateInstAppendTable(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int rc = LUAU_INSN_C(*pc);

    IrOp next = build.blockAtInst(pcpos + 1);
    IrOp store = build.block(IrBlockKind::Internal);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, tb, build.constTag(LUA_TNIL), next, store);

    build.beginBlock(store);

    IrOp count = build.inst(IrCmd::ADD_NUM, build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rc)), build.constDouble(1.0));
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(rc), count);

    IrOp index = build.inst(IrCmd::SUB_INT, build.inst(IrCmd::NUM_TO_INT, count), build.constInt(1));
    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));

    IrOp fallback = build.fallbackBlock(pcpos);
    build.inst(IrCmd::CHECK_ARRAY_SIZE, table, index, fallback);

    IrOp slot = build.inst(IrCmd::GET_ARR_ADDR, table, index);
    build.inst(IrCmd::STORE_TVALUE, slot, build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb)));
    build.inst(IrCmd::BARRIER_TABLE_FORWARD, table, build.vmReg(rb), build.undef());

    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::SET_TABLE, build.vmReg(rb), build.vmReg(ra), build.vmReg(rc));
    build.inst(IrCmd::JUMP, next);
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): one value pushed onto a table without a metatable whose array
// part has room is stored at its length + 1 inline. Several values, a metatable (which may have __push), a readonly table,
// a full array part (the table grows) or a non-table go through the interpreter's implementation.
void translateInstPush(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int count = LUAU_INSN_C(*pc) - 1;

    if (count != 1)
    {
        build.inst(IrCmd::FALLBACK_PUSH, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.constInt(count));
        return;
    }

    IrOp next = build.blockAtInst(pcpos + 1);
    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::CHECK_TAG, tag, build.constTag(LUA_TTABLE), fallback);

    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    build.inst(IrCmd::CHECK_NO_METATABLE, table, fallback);

    // nil pushes nothing; the checks above still ran, so pushing nil onto a non-table raises
    IrOp store = build.block(IrBlockKind::Internal);
    IrOp valueTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, valueTag, build.constTag(LUA_TNIL), next, store);

    build.beginBlock(store);
    build.inst(IrCmd::CHECK_READONLY, table, fallback);

    // the length is the 0-based index of the slot after the last element
    IrOp index = build.inst(IrCmd::TABLE_LEN, table);
    build.inst(IrCmd::CHECK_ARRAY_SIZE, table, index, fallback);

    IrOp slot = build.inst(IrCmd::GET_ARR_ADDR, table, index);
    build.inst(IrCmd::STORE_TVALUE, slot, build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb)));
    build.inst(IrCmd::BARRIER_TABLE_FORWARD, table, build.vmReg(rb), build.undef());

    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::FALLBACK_PUSH, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.constInt(count));
    build.inst(IrCmd::JUMP, next);
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): popping a table without a metatable whose last element is in
// its array part is inline. An empty table, a metatable (which may have __pop), a readonly table, a last element in the
// hash part or a non-table go through the interpreter's implementation.
void translateInstPop(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    IrOp next = build.blockAtInst(pcpos + 1);
    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::CHECK_TAG, tag, build.constTag(LUA_TTABLE), fallback);

    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::CHECK_NO_METATABLE, table, fallback);

    build.inst(IrCmd::CHECK_READONLY, table, fallback);

    // an empty table's index is -1, which fails the array size check too
    IrOp index = build.inst(IrCmd::SUB_INT, build.inst(IrCmd::TABLE_LEN, table), build.constInt(1));
    build.inst(IrCmd::CHECK_ARRAY_SIZE, table, index, fallback);

    // `table` was loaded before A is written, so A can be B's own register
    IrOp slot = build.inst(IrCmd::GET_ARR_ADDR, table, index);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::LOAD_TVALUE, slot));
    build.inst(IrCmd::STORE_TAG, slot, build.constTag(LUA_TNIL));

    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::FALLBACK_POP, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb));
    build.inst(IrCmd::JUMP, next);
}

void translateInstGetTable(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int rc = LUAU_INSN_C(*pc);

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    if (isUserdataBytecodeType(bcTypes.a) || bcTypes.b == LBC_TYPE_STRING)
    {
        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::GET_TABLE, build.vmReg(ra), build.vmReg(rb), build.vmReg(rc));
        return;
    }

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : fallback);
    IrOp tc = build.inst(IrCmd::LOAD_TAG, build.vmReg(rc));
    build.inst(IrCmd::CHECK_TAG, tc, build.constTag(LUA_TNUMBER), bcTypes.b == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : fallback);

    // fast-path: table with a number index
    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    IrOp vc = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rc));

    IrOp index = build.inst(IrCmd::TRY_NUM_TO_INDEX, vc, fallback);

    index = build.inst(IrCmd::SUB_INT, index, build.constInt(1));

    build.inst(IrCmd::CHECK_ARRAY_SIZE, vb, index, fallback);
    build.inst(IrCmd::CHECK_NO_METATABLE, vb, fallback);

    IrOp arrEl = build.inst(IrCmd::GET_ARR_ADDR, vb, index);

    IrOp arrElTval = build.inst(IrCmd::LOAD_TVALUE, arrEl);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), arrElTval);

    IrOp next = build.blockAtInst(pcpos + 1);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::GET_TABLE, build.vmReg(ra), build.vmReg(rb), build.vmReg(rc));
    build.inst(IrCmd::JUMP, next);
}

void translateInstSetTable(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int rc = LUAU_INSN_C(*pc);

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    if (isUserdataBytecodeType(bcTypes.a) || bcTypes.b == LBC_TYPE_STRING)
    {
        build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
        build.inst(IrCmd::SET_TABLE, build.vmReg(ra), build.vmReg(rb), build.vmReg(rc));
        return;
    }

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : fallback);
    IrOp tc = build.inst(IrCmd::LOAD_TAG, build.vmReg(rc));
    build.inst(IrCmd::CHECK_TAG, tc, build.constTag(LUA_TNUMBER), bcTypes.b == LBC_TYPE_NUMBER ? build.vmExit(pcpos) : fallback);

    // fast-path: table with a number index
    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    IrOp vc = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rc));

    IrOp index = build.inst(IrCmd::TRY_NUM_TO_INDEX, vc, fallback);

    index = build.inst(IrCmd::SUB_INT, index, build.constInt(1));

    build.inst(IrCmd::CHECK_ARRAY_SIZE, vb, index, fallback);
    build.inst(IrCmd::CHECK_NO_METATABLE, vb, fallback);
    build.inst(IrCmd::CHECK_READONLY, vb, fallback);

    IrOp arrEl = build.inst(IrCmd::GET_ARR_ADDR, vb, index);

    IrOp tva = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
    build.inst(IrCmd::STORE_TVALUE, arrEl, tva);

    build.inst(IrCmd::BARRIER_TABLE_FORWARD, vb, build.vmReg(ra), build.undef());

    IrOp next = build.blockAtInst(pcpos + 1);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::SET_TABLE, build.vmReg(ra), build.vmReg(rb), build.vmReg(rc));
    build.inst(IrCmd::JUMP, next);
}

void translateInstGetImport(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int k = LUAU_INSN_D(*pc);
    uint32_t aux = pc[1];

    build.checkSafeEnv(pcpos);

    build.inst(IrCmd::GET_CACHED_IMPORT, build.vmReg(ra), build.vmConst(k), build.constImport(aux), build.constUint(pcpos + 1));
}

void translateInstGetTableKS(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    // TODO: we keep the table access lowering for speculative userdata access instructions until a later date
    uint32_t aux = LUAU_INSN_OP(*pc) == LOP_GETUDATAKS ? LUAU_INSN_AUX_KV16(pc[1]) : pc[1];

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));

    if (bcTypes.a == LBC_TYPE_VECTOR)
    {
        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TVECTOR), build.vmExit(pcpos));

        TString* str = gco2ts(build.function.proto->k[aux].value.gc);
        const char* field = getstr(str);

        IrOp value;

        if (str->len == 1 && (*field == 'X' || *field == 'x'))
        {
            if constexpr (LUA_VECTOR_DOUBLE == 1)
            {
                IrOp ptr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
                value = build.inst(IrCmd::BUFFER_READF64, ptr, build.constInt(0), build.constTag(LUA_TVECTOR));
            }
            else
            {
                value = build.inst(IrCmd::LOAD_FLOAT, build.vmReg(rb), build.constInt(0));
                value = build.inst(IrCmd::FLOAT_TO_NUM, value);
            }

            build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
        }
        else if (str->len == 1 && (*field == 'Y' || *field == 'y'))
        {
            if constexpr (LUA_VECTOR_DOUBLE == 1)
            {
                IrOp ptr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
                value = build.inst(IrCmd::BUFFER_READF64, ptr, build.constInt(8), build.constTag(LUA_TVECTOR));
            }
            else
            {
                value = build.inst(IrCmd::LOAD_FLOAT, build.vmReg(rb), build.constInt(4));
                value = build.inst(IrCmd::FLOAT_TO_NUM, value);
            }

            build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
        }
        else if (str->len == 1 && (*field == 'Z' || *field == 'z'))
        {
            if constexpr (LUA_VECTOR_DOUBLE == 1)
            {
                IrOp ptr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
                value = build.inst(IrCmd::BUFFER_READF64, ptr, build.constInt(16), build.constTag(LUA_TVECTOR));
            }
            else
            {
                value = build.inst(IrCmd::LOAD_FLOAT, build.vmReg(rb), build.constInt(8));
                value = build.inst(IrCmd::FLOAT_TO_NUM, value);
            }

            build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
        }
        else
        {
            if (build.hostHooks.vectorAccess && build.hostHooks.vectorAccess(build, field, str->len, ra, rb, pcpos))
                return;

            build.inst(IrCmd::FALLBACK_GETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        }

        return;
    }

    if (isUserdataBytecodeType(bcTypes.a))
    {
        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TUSERDATA), build.vmExit(pcpos));

        if (build.hostHooks.userdataAccess)
        {
            TString* str = gco2ts(build.function.proto->k[aux].value.gc);
            const char* field = getstr(str);

            if (build.hostHooks.userdataAccess(build, bcTypes.a, field, str->len, ra, rb, pcpos))
                return;
        }

        build.inst(IrCmd::FALLBACK_GETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        return;
    }

    // Luwu Classes (rfcs/classes): instance field access on an object, and static member access on
    // a class. These two paths run only when the compiler typed the register as an object or a class.
    // Anything else takes the table path below (for LBC_TYPE_ANY, see the comment there).
    //
    // On these paths the tag is guarded with a VM exit on a miss, and then the one relevant member
    // path runs directly. Object access is the hot case (`self.field` inside a method). Class access
    // serves static members (`ClassName.method`). Both share the ordinary interpreter fallback for a
    // stale slot cache.
    //
    // Only one of the three paths runs, because the object and class paths return early. So each path
    // creates `next`, the block for the following instruction, itself. Creating it once up front would
    // allocate a block the table path doesn't use, and shift every later block id.
    if (bcTypes.a == LBC_TYPE_OBJECT)
    {
        IrOp next = build.blockAtInst(pcpos + 2);
        IrOp objFallback = build.fallbackBlock(pcpos);

        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TOBJECT), build.vmExit(pcpos));

        IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
        IrOp objAddr = build.inst(IrCmd::TRY_OBJECT_MEMBER_ADDR, vb, build.constUint(pcpos), build.vmConst(aux), objFallback);
        IrOp objTv = build.inst(IrCmd::LOAD_TVALUE, objAddr);
        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), objTv);

        FallbackStreamScope scope(build, objFallback, next);
        build.inst(IrCmd::FALLBACK_GETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        build.inst(IrCmd::JUMP, next);
        return;
    }

    if (bcTypes.a == LBC_TYPE_CLASS)
    {
        IrOp next = build.blockAtInst(pcpos + 2);
        IrOp classFallback = build.fallbackBlock(pcpos);

        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TCLASS), build.vmExit(pcpos));

        IrOp vc = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
        IrOp classAddr = build.inst(IrCmd::TRY_CLASS_MEMBER_ADDR, vc, build.constUint(pcpos), build.vmConst(aux), classFallback);
        IrOp classTv = build.inst(IrCmd::LOAD_TVALUE, classAddr);
        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), classTv);

        FallbackStreamScope scope(build, classFallback, next);
        build.inst(IrCmd::FALLBACK_GETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        build.inst(IrCmd::JUMP, next);
        return;
    }

    // Unknown receiver (ANY): the value may be a table or an object at runtime.
    //
    // The table path is emitted exactly as it is without classes. The object path lives in a separate
    // fallback block, and the table path's tag check jumps there when the value isn't a table. This keeps
    // field access on plain tables as fast as it is without classes.
    //
    // Checking for an object first would slow tables down. That check is a branch, and a branch splits the
    // block. Where the two paths join again, const prop forgets what it knew about the receiver. A method
    // reading `self.a` and then `self.b` on a plain table would re-check the tag, look up the slot again,
    // and store boxed values behind a GC barrier on every access.
    //
    // The object path has to be a fallback block rather than a regular one, for two reasons:
    //  - Fallback blocks are placed after all regular code, so they don't get in the table path's way.
    //  - Const prop starts a regular block with the state its predecessor ended in. Here that state says
    //    the receiver is a table, so const prop would decide the object check can never pass and delete
    //    the object path.
    //
    // When a check in the object path fails, it jumps to the instruction's generic fallback. Liveness
    // analysis ignores that fallback-to-fallback edge because both blocks belong to the same instruction
    // (see computeCfgLiveInOutRegSets).
    bool objectSpeculation = FFlag::LuwuClasses && bcTypes.a == LBC_TYPE_ANY;

    IrOp fallback = build.fallbackBlock(pcpos);
    IrOp objBlock = objectSpeculation ? build.fallbackBlock(pcpos) : fallback;

    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : objBlock);

    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));

    IrOp addrSlotEl = build.inst(IrCmd::GET_SLOT_NODE_ADDR, vb, build.constUint(pcpos), build.vmConst(aux));

    build.inst(IrCmd::CHECK_SLOT_MATCH, addrSlotEl, build.vmConst(aux), fallback);

    IrOp tvn = build.inst(IrCmd::LOAD_TVALUE, addrSlotEl, build.constInt(offsetof(LuaNode, val)));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), tvn);

    IrOp next = build.blockAtInst(pcpos + 2);

    if (objectSpeculation)
    {
        build.inst(IrCmd::JUMP, next);

        // the tag is re-read rather than reusing `tb`, so this block uses no value from the main line
        build.beginBlock(objBlock);
        build.loadAndCheckTag(build.vmReg(rb), LUA_TOBJECT, fallback);
        IrOp vbo = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
        IrOp objAddr = build.inst(IrCmd::TRY_OBJECT_MEMBER_ADDR, vbo, build.constUint(pcpos), build.vmConst(aux), fallback);
        IrOp objTv = build.inst(IrCmd::LOAD_TVALUE, objAddr);
        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), objTv);
    }

    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::FALLBACK_GETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
    build.inst(IrCmd::JUMP, next);
}

// Luwu Classes (rfcs/classes): read a member at a constant offset on a receiver whose class the
// compiler proved. Nothing is checked: the receiver is an object of that class in valid bytecode (see
// VM_CASE(LOP_GETOBJECTMEMBER), which asserts it).
void translateInstGetObjectMember(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    uint32_t offset = pc[1];

    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    IrOp addr = build.inst(IrCmd::OBJECT_MEMBER_ADDR, vb, build.constUint(offset));
    IrOp tv = build.inst(IrCmd::LOAD_TVALUE, addr);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), tv);
}

// Luwu Classes (rfcs/classes): construction. The FIELDS form (a primary constructor, or a POD class
// constructed with every field) is lowered natively: allocate uninitialized, then copy each argument
// register into its member. The copies are ordinary IR stores, so const prop can forward a value that is
// still unboxed (the `self.x + o.x` computed just before) straight into the member.
// Luwu Traits (rfcs/classes/traits.md): the ALLOC form is lowered natively too, as an allocation that copies the
// constant defaults; the instructions after it initialize the rest.
// In valid bytecode, B holds a class with the shape the compiler picked (VM_CASE(LOP_NEWOBJECT) asserts
// this), so only the runtime conditions need a guard. Every other case -- the INIT form, the table form,
// a FIELDS class with constant defaults, a private constructor used from outside its class -- runs
// executeNEWOBJECT as a fallback.
// Nothing can collect between the allocation and the last store, and a freshly allocated object is white,
// so no barrier is needed.
void translateInstNewObject(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int form = LUAU_INSN_C(*pc);
    uint32_t aux = pc[1];

    auto emitFallback = [&]()
    {
        build.inst(IrCmd::FALLBACK_NEWOBJECT, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.constInt(form), build.constInt(int(aux)));
    };

    bool allocForm = form == LBC_NEWOBJECT_ALLOC;

    if (form != LBC_NEWOBJECT_FIELDS && !allocForm)
    {
        emitFallback();
        return;
    }

    IrOp fallback = build.fallbackBlock(pcpos);
    IrOp next = build.blockAtInst(pcpos + getOpLength(LuauOpcode(LOP_NEWOBJECT)));

    IrOp classPtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(allocForm ? IrCmd::CHECK_CLASS_ALLOCATABLE : IrCmd::CHECK_CLASS_FIELDS_CONSTRUCTIBLE, classPtr, fallback);

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + getOpLength(LuauOpcode(LOP_NEWOBJECT))));

    // Luwu Traits (rfcs/classes/traits.md): ALLOC only allocates, with the constant defaults, and leaves the rest to the
    // instructions after it (see LBC_NEWOBJECT_ALLOC)
    IrOp object = build.inst(allocForm ? IrCmd::NEW_OBJECT_DEFAULTS : IrCmd::NEW_OBJECT, classPtr);

    for (uint32_t idx = 0; idx < aux; idx++)
    {
        IrOp addr = build.inst(IrCmd::OBJECT_MEMBER_ADDR, object, build.constUint(idx));
        IrOp value = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(uint8_t(ra + 1 + idx)));
        build.inst(IrCmd::STORE_TVALUE, addr, value);
    }

    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), object);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TOBJECT));
    build.inst(IrCmd::CHECK_GC);

    FallbackStreamScope scope(build, fallback, next);

    emitFallback();
    build.inst(IrCmd::JUMP, next);
}

// Luwu Tags (rfcs/tags.md): LOP_NEWTAG. The tag is the payload's value with the class's id and the payload's tag in
// `extra` (luaY_settag), built in a vector register and stored whole. Nothing is allocated. A class whose construction
// is refused here, a nil payload (the field's default) and a payload that's boxed exit to the VM, which handles them.
void translateInstNewTag(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int rc = LUAU_INSN_C(*pc);
    IrOp exit = build.vmExit(pcpos);

    IrOp classPtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::CHECK_CLASS_TAG_CONSTRUCTIBLE, classPtr, exit);

    IrOp payloadTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rc));
    IrOp payloadExtra = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rc));
    IrOp extra = build.inst(IrCmd::NEW_TAG_EXTRA, classPtr, payloadTag, payloadExtra, exit);

    IrOp payload = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rc));
    IrOp tagValue = build.inst(IrCmd::TAG_TVALUE, payload, extra, payloadTag);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), tagValue);
}

// Luwu Tags (rfcs/tags.md): LOP_MAKETAG. It's translateInstNewTag with the id from the constructor. Only a payload
// that's boxed exits to the VM.
void translateInstMakeTag(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int rc = LUAU_INSN_C(*pc);

    IrOp constructorExtra = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rb));
    IrOp payloadTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rc));
    IrOp payloadExtra = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rc));
    IrOp extra = build.inst(IrCmd::MAKE_TAG_EXTRA, constructorExtra, payloadTag, payloadExtra, build.vmExit(pcpos));

    IrOp payload = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rc));
    IrOp tagValue = build.inst(IrCmd::TAG_TVALUE, payload, extra, payloadTag);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), tagValue);
}

// The write counterpart. It writes a `const` member only to initialize an object the code just allocated (see
// LOP_SETOBJECTMEMBER), so there is no authorization here either.
void translateInstSetObjectMember(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    uint32_t offset = pc[1];

    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    IrOp addr = build.inst(IrCmd::OBJECT_MEMBER_ADDR, vb, build.constUint(offset));
    IrOp tv = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
    build.inst(IrCmd::STORE_TVALUE, addr, tv);
    build.inst(IrCmd::BARRIER_OBJ, vb, build.vmReg(ra), build.undef());
}

void translateInstSetTableKS(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    // TODO: we keep the table access lowering for speculative userdata access instructions until a later date
    uint32_t aux = LUAU_INSN_OP(*pc) == LOP_SETUDATAKS ? LUAU_INSN_AUX_KV16(pc[1]) : pc[1];

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    IrOp tb = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));

    if (isUserdataBytecodeType(bcTypes.a))
    {
        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TUSERDATA), build.vmExit(pcpos));

        build.inst(IrCmd::FALLBACK_SETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        return;
    }

    // Luwu Classes (rfcs/classes): writing an instance field on an object, e.g. `self.x = ...`.
    //
    // This path runs only when the compiler typed the receiver as an object. The receiver's tag is
    // still checked, and a value that isn't an object exits to the VM. Every other receiver type takes
    // the table path below (for LBC_TYPE_ANY, see translateInstGetTableKS).
    //
    // Only one of the two paths runs, because the object path returns early. So `next`, the block for
    // the following instruction, is created inside the path that uses it. Creating it up front would
    // allocate a block the table path never uses, and shift the id of every block after it.
    if (bcTypes.a == LBC_TYPE_OBJECT)
    {
        IrOp next = build.blockAtInst(pcpos + 2);
        IrOp objFallback = build.fallbackBlock(pcpos);

        build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TOBJECT), build.vmExit(pcpos));

        IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
        // write mode (op E = 1): enforce const in addition to private (see emitClassMemberAuthX64)
        IrOp objAddr = build.inst(IrCmd::TRY_OBJECT_MEMBER_ADDR, vb, build.constUint(pcpos), build.vmConst(aux), objFallback, build.constUint(1));

        IrOp objTva = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
        build.inst(IrCmd::STORE_TVALUE, objAddr, objTva);
        build.inst(IrCmd::BARRIER_OBJ, vb, build.vmReg(ra), build.undef());

        FallbackStreamScope scope(build, objFallback, next);
        build.inst(IrCmd::FALLBACK_SETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        build.inst(IrCmd::JUMP, next);
        return;
    }

    // Unknown receiver (ANY): same layout as translateInstGetTableKS, see the comment there.
    bool objectSpeculation = FFlag::LuwuClasses && bcTypes.a == LBC_TYPE_ANY;

    IrOp fallback = build.fallbackBlock(pcpos);
    IrOp objBlock = objectSpeculation ? build.fallbackBlock(pcpos) : fallback;

    build.inst(IrCmd::CHECK_TAG, tb, build.constTag(LUA_TTABLE), bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : objBlock);

    IrOp vb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));

    IrOp addrSlotEl = build.inst(IrCmd::GET_SLOT_NODE_ADDR, vb, build.constUint(pcpos), build.vmConst(aux));

    build.inst(IrCmd::CHECK_SLOT_MATCH, addrSlotEl, build.vmConst(aux), fallback);
    build.inst(IrCmd::CHECK_READONLY, vb, fallback);

    IrOp tva = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
    build.inst(IrCmd::STORE_TVALUE, addrSlotEl, tva, build.constInt(offsetof(LuaNode, val)));

    build.inst(IrCmd::BARRIER_TABLE_FORWARD, vb, build.vmReg(ra), build.undef());

    IrOp next = build.blockAtInst(pcpos + 2);

    if (objectSpeculation)
    {
        build.inst(IrCmd::JUMP, next);

        // see translateInstGetTableKS
        build.beginBlock(objBlock);
        build.loadAndCheckTag(build.vmReg(rb), LUA_TOBJECT, fallback);
        IrOp vbo = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
        // write mode (op E = 1): enforce const in addition to private (see emitClassMemberAuthX64)
        IrOp objAddr = build.inst(IrCmd::TRY_OBJECT_MEMBER_ADDR, vbo, build.constUint(pcpos), build.vmConst(aux), fallback, build.constUint(1));
        IrOp objTva = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
        build.inst(IrCmd::STORE_TVALUE, objAddr, objTva);
        build.inst(IrCmd::BARRIER_OBJ, vbo, build.vmReg(ra), build.undef());
    }

    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::FALLBACK_SETTABLEKS, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
    build.inst(IrCmd::JUMP, next);
}

void translateInstGetGlobal(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp env = build.inst(IrCmd::LOAD_ENV);
    IrOp addrSlotEl = build.inst(IrCmd::GET_SLOT_NODE_ADDR, env, build.constUint(pcpos), build.vmConst(aux));

    build.inst(IrCmd::CHECK_SLOT_MATCH, addrSlotEl, build.vmConst(aux), fallback);

    IrOp tvn = build.inst(IrCmd::LOAD_TVALUE, addrSlotEl, build.constInt(offsetof(LuaNode, val)));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), tvn);

    IrOp next = build.blockAtInst(pcpos + 2);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::FALLBACK_GETGLOBAL, build.constUint(pcpos), build.vmReg(ra), build.vmConst(aux));
    build.inst(IrCmd::JUMP, next);
}

void translateInstSetGlobal(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];

    IrOp fallback = build.fallbackBlock(pcpos);

    IrOp env = build.inst(IrCmd::LOAD_ENV);
    IrOp addrSlotEl = build.inst(IrCmd::GET_SLOT_NODE_ADDR, env, build.constUint(pcpos), build.vmConst(aux));

    build.inst(IrCmd::CHECK_SLOT_MATCH, addrSlotEl, build.vmConst(aux), fallback);
    build.inst(IrCmd::CHECK_READONLY, env, fallback);

    IrOp tva = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(ra));
    build.inst(IrCmd::STORE_TVALUE, addrSlotEl, tva, build.constInt(offsetof(LuaNode, val)));

    build.inst(IrCmd::BARRIER_TABLE_FORWARD, env, build.vmReg(ra), build.undef());

    IrOp next = build.blockAtInst(pcpos + 2);
    FallbackStreamScope scope(build, fallback, next);

    build.inst(IrCmd::FALLBACK_SETGLOBAL, build.constUint(pcpos), build.vmReg(ra), build.vmConst(aux));
    build.inst(IrCmd::JUMP, next);
}

void translateInstConcat(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);
    int rc = LUAU_INSN_C(*pc);

    // Luwu Text: `text .. a .. b` appends inline when the first operand is a Text and the rest are strings that fit
    // (TEXT_PUSH). It gives back the Text and allocates nothing. Anything else concatenates as usual.
    // Guards jump to the generic path. As a fallback block it starts with the tags known where the guard failed, while
    // an internal block would start with the tags known after the inline append.
    IrOp generic = build.fallbackBlock(pcpos);
    // the next instruction's block: when that instruction is a jump target, the builder begins the same block there
    IrOp done = build.blockAtInst(pcpos + 1);
    build.loadAndCheckTag(build.vmReg(rb), LUA_TOBJECT, generic);
    IrOp object = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::CHECK_STORAGE, object, build.constInt(LUAR_STORAGE_TEXT), generic);
    build.inst(IrCmd::TEXT_PUSH, object, build.vmReg(rb + 1), build.constInt(rc - rb), generic);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb)));
    build.inst(IrCmd::JUMP, done);

    build.beginBlock(generic);
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    build.inst(IrCmd::CONCAT, build.vmReg(rb), build.constUint(rc - rb + 1));

    IrOp tvb = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), tvb);

    build.inst(IrCmd::CHECK_GC);
    build.inst(IrCmd::JUMP, done);

    build.beginBlock(done);
}

void translateInstCapture(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int type = LUAU_INSN_A(*pc);
    int index = LUAU_INSN_B(*pc);

    switch (type)
    {
    case LCT_VAL:
        build.inst(IrCmd::CAPTURE, build.vmReg(index), build.constUint(0));
        break;
    case LCT_REF:
        build.inst(IrCmd::CAPTURE, build.vmReg(index), build.constUint(1));
        break;
    case LCT_UPVAL:
        build.inst(IrCmd::CAPTURE, build.vmUpvalue(index), build.constUint(0));
        break;
    default:
        CODEGEN_ASSERT(!"Unknown upvalue capture type");
    }
}

// Luwu collections: the `Vec` and `VecDeque` methods native code runs inline (translateStorageMethod)
enum class StorageMethod
{
    None,
    PushBack,
    PushFront,
    PopBack,
    PopFront,
    Front,
    Back,
    // `at` and `get`: out of range, the fallback's C call raises for `at` and gives nil for `get`
    Entry,
    Set,
};

struct StorageMethodInfo
{
    StorageMethod method = StorageMethod::None;
    // The containers that have it (LuwuStorageKind), or LUAR_STORAGE_CONTAINER for both
    int kind = LUAR_STORAGE_NONE;
    int params = 0;
};

// The method of a collection method builtin (Luau/CollectionMethods.h)
static StorageMethodInfo storageMethodOfBuiltin(int bfid)
{
    switch (bfid)
    {
    case LBF_VEC_PUSH:
        return {StorageMethod::PushBack, LUAR_STORAGE_VEC, 1};
    case LBF_VECDEQUE_PUSHBACK:
        return {StorageMethod::PushBack, LUAR_STORAGE_RING, 1};
    case LBF_VECDEQUE_PUSHFRONT:
        return {StorageMethod::PushFront, LUAR_STORAGE_RING, 1};
    case LBF_VEC_POP:
        return {StorageMethod::PopBack, LUAR_STORAGE_VEC, 0};
    case LBF_VECDEQUE_POPBACK:
        return {StorageMethod::PopBack, LUAR_STORAGE_RING, 0};
    case LBF_VECDEQUE_POPFRONT:
        return {StorageMethod::PopFront, LUAR_STORAGE_RING, 0};
    case LBF_COLLECTION_FRONT:
        return {StorageMethod::Front, LUAR_STORAGE_CONTAINER, 0};
    case LBF_COLLECTION_BACK:
        return {StorageMethod::Back, LUAR_STORAGE_CONTAINER, 0};
    case LBF_COLLECTION_AT:
    case LBF_COLLECTION_GET:
        return {StorageMethod::Entry, LUAR_STORAGE_CONTAINER, 1};
    case LBF_COLLECTION_SET:
        return {StorageMethod::Set, LUAR_STORAGE_CONTAINER, 2};
    default:
        return {};
    }
}

static StorageMethodInfo storageMethodOf(const TString* name)
{
    const CollectionMethod* method = findCollectionMethod(getstr(name));
    return method ? storageMethodOfBuiltin(method->bfid) : StorageMethodInfo{};
}

// Luwu collections: whether a builtin class has a fast method (luaR_FastMethod) named `name` that isn't translated to IR,
// which INVOKE_FAST_METHOD runs. `push` is translated only for one value, so `v:push(a, b)` takes the fast method.
static bool isFastMethodName(const TString* name)
{
    static const char* const kNames[] = {"get", "has", "set", "expect", "ok", "err", "push"};
    for (const char* fastName : kNames)
    {
        if (strcmp(getstr(name), fastName) == 0)
            return true;
    }
    return false;
}

// Luwu collections: where a storage method's arguments are. An argument's TValue is copied from `first` or `second`,
// and its tag and value are read from `firstParts` or `secondParts`, which hold the same value (storageArgumentSource).
// Each is a VM register, except that a position may be a constant number.
struct StorageOperands
{
    // The value `push` adds, or the position `at`, `get` and `set` take
    IrOp first;
    IrOp firstParts;
    // The value `set` stores
    IrOp second;
    IrOp secondParts;
};

// Luwu collections: what a storage block's slots hold (LuauStorage::slotshift and elementtag)
enum class StorageSlots
{
    // TValues
    Boxed,
    // the value part of TValues of the element tag (LUAR_SLOT_PAYLOAD)
    Payload,
    // Luwu Integers (rfcs/integers.md): integers of the element mode at its width
    Integer,
};

// Luwu collections: a storage block in the IR, and what its slots hold
struct StorageOps
{
    IrOp storage;
    StorageSlots slots = StorageSlots::Boxed;

    // Luwu Integers (rfcs/integers.md): the element mode of a block of integers, loaded where it's used: an instruction
    // nothing uses keeps its register to the end of the function. The uint32 at `slotshift` also holds `elementtag` and
    // `elementenum`, and the padding after them is 0.
    IrOp mode(IrBuilder& build) const
    {
        IrOp kinds = build.inst(IrCmd::LOAD_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, slotshift)));
        return build.inst(IrCmd::BITRSHIFT_UINT, kinds, build.constInt(16));
    }
};

// Copies the entry `offset` places from the front of `block` to `reg`, whatever its slots hold (COPY_STORAGE_ENTRY)
static void loadStorageEntry(IrBuilder& build, const StorageOps& block, IrOp offset, int reg)
{
    build.inst(IrCmd::COPY_STORAGE_ENTRY, build.vmReg(reg), block.storage, offset);
}

// Stores `value`, which checkStorageElement accepted, in the entry `offset` places from the front of `block`. `parts`
// holds the same value (StorageOperands). The caller runs the GC barrier.
static void storeStorageEntry(IrBuilder& build, const StorageOps& block, IrOp offset, IrOp value, IrOp parts)
{
    switch (block.slots)
    {
    case StorageSlots::Integer:
        build.inst(IrCmd::STORE_STORAGE_INTEGER, block.storage, offset, build.inst(IrCmd::LOAD_INT64, parts));
        break;
    case StorageSlots::Payload:
        build.inst(IrCmd::STORE_STORAGE_PAYLOAD, block.storage, offset, build.inst(IrCmd::LOAD_TVALUE, value));
        break;
    case StorageSlots::Boxed:
    {
        IrOp slot = build.inst(IrCmd::GET_STORAGE_ENTRY_ADDR, block.storage, offset);
        build.inst(IrCmd::STORE_TVALUE, slot, build.inst(IrCmd::LOAD_TVALUE, value));
        break;
    }
    }
}

// Writes a call's `nresults` results from `callra` on: when `offset` is given, the entry that many places from the front
// of `block` first, then nils. A call taking every result (LUA_MULTRET) gets the entry, or nothing, and the stack top
// after it. Nothing is loaded for a call that takes no results: the IR keeps instructions nothing uses.
static void storeStorageResults(IrBuilder& build, int callra, int nresults, const StorageOps& block, IrOp offset = {})
{
    bool hasValue = offset.kind != IrOpKind::None;
    int stored = nresults == LUA_MULTRET ? int(hasValue) : nresults;
    for (int i = 0; i < stored; i++)
    {
        if (i == 0 && hasValue)
            loadStorageEntry(build, block, offset, callra);
        else
            build.inst(IrCmd::STORE_TAG, build.vmReg(callra + i), build.constTag(LUA_TNIL));
    }

    if (nresults == LUA_MULTRET)
        build.inst(IrCmd::ADJUST_STACK_TO_REG, build.vmReg(callra), build.constInt(stored));
}

// Checks `value` can be stored in `block`: it has the element type. Luwu Integers (rfcs/integers.md): a block of integers
// takes inline integers of its mode. A block that isn't boxed may also be shared with buffers from `buffer`, which the C
// method copies it away from first.
static void checkStorageElement(IrBuilder& build, const StorageOps& block, IrOp value, IrOp fallback)
{
    if (block.slots == StorageSlots::Integer)
    {
        build.loadAndCheckTag(value, LUA_TINTEGER, fallback);
        IrOp mode = build.inst(IrCmd::LOAD_EXTRA, value);
        build.inst(IrCmd::CHECK_CMP_INT, mode, block.mode(build), build.cond(IrCondition::Equal), fallback);
    }
    else
    {
        IrOp tag = build.inst(IrCmd::LOAD_TAG, value);
        IrOp gco = build.inst(IrCmd::LOAD_POINTER, value);
        build.inst(IrCmd::CHECK_STORAGE_ELEMENT, block.storage, tag, gco, fallback);
    }

    if (block.slots == StorageSlots::Boxed)
        return;

    IrOp views = build.inst(IrCmd::LOAD_STORAGE_INT, block.storage, build.constInt(offsetof(LuauStorage, views)));
    build.inst(IrCmd::CHECK_CMP_INT, views, build.constInt(0), build.cond(IrCondition::Equal), fallback);
}

// The position from the front (from 0) that the number in `number` names, when it's one of the entries
static IrOp checkStoragePosition(IrBuilder& build, IrOp storage, IrOp number, IrOp fallback)
{
    IrOp value = number;
    if (number.kind == IrOpKind::VmReg)
    {
        build.loadAndCheckTag(number, LUA_TNUMBER, fallback);
        value = build.inst(IrCmd::LOAD_DOUBLE, number);
    }
    IrOp position = build.inst(IrCmd::TRY_NUM_TO_INDEX, value, fallback);
    IrOp offset = build.inst(IrCmd::SUB_INT, position, build.constInt(1));
    IrOp count = build.inst(IrCmd::LOAD_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, count)));
    build.inst(IrCmd::CHECK_CMP_INT, offset, count, build.cond(IrCondition::UnsignedLess), fallback);
    return offset;
}

// Moves a ring's head by `delta` slots, wrapping around its end
static void moveStorageHead(IrBuilder& build, IrOp storage, int delta)
{
    IrOp head = build.inst(IrCmd::LOAD_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, head)));
    IrOp capacity = build.inst(IrCmd::LOAD_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, capacity)));
    IrOp mask = build.inst(IrCmd::SUB_INT, capacity, build.constInt(1));
    IrOp moved = build.inst(IrCmd::ADD_INT, head, delta > 0 ? build.constInt(delta) : mask);
    build.inst(IrCmd::STORE_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, head)), build.inst(IrCmd::BITAND_UINT, moved, mask));
}

// Luwu collections: where to read the tag and value of the argument in `reg` from, for the NAMECALL at `pcpos` whose
// arguments start at `first`. The compiler fills arguments with MOVEs right before the NAMECALL, and a MOVE copies a
// whole TValue: reading part of it back right away waits for the store to complete. The MOVE's source holds the same
// value, so it's read instead when the MOVEs always run right before the NAMECALL and nothing writes the source after.
static int storageArgumentSource(IrBuilder& build, int pcpos, int reg, int first)
{
    // The argument registers the MOVEs after the current one write, as bits from `first`
    const int kTrackedArguments = 32;
    uint32_t laterWrites = 0;
    auto isArgument = [&](int r)
    {
        return r >= first && r - first < kTrackedArguments;
    };

    for (int pos = pcpos; pos > 0 && build.instIndexToBlock[pos] == ~0u; pos--)
    {
        // An instruction starts right before `pos` when the builder translated one there
        if (build.function.bcMapping[pos - 1].irLocation == ~0u)
            break;

        Instruction insn = build.function.proto->code[pos - 1];
        int target = LUAU_INSN_A(insn);
        if (LUAU_INSN_OP(insn) != LOP_MOVE || !isArgument(target))
            break;

        int source = LUAU_INSN_B(insn);
        if (target != reg)
        {
            laterWrites |= 1u << (target - first);
            continue;
        }

        bool sourceOverwritten = isArgument(source) && (laterWrites & (1u << (source - first))) != 0;
        return sourceOverwritten ? reg : source;
    }

    return reg;
}

// The method's IR for one kind of block: see translateStorageMethod
static void translateStorageMethodOn(
    IrBuilder& build,
    StorageMethod method,
    const StorageOps& block,
    const StorageOperands& operands,
    int callra,
    int nresults,
    IrOp fallback
)
{
    IrOp storage = block.storage;
    IrOp countOffset = build.constInt(offsetof(LuauStorage, count));

    switch (method)
    {
    case StorageMethod::PushBack:
    case StorageMethod::PushFront:
    {
        checkStorageElement(build, block, operands.firstParts, fallback);
        IrOp count = build.inst(IrCmd::LOAD_STORAGE_INT, storage, countOffset);
        IrOp capacity = build.inst(IrCmd::LOAD_STORAGE_INT, storage, build.constInt(offsetof(LuauStorage, capacity)));
        build.inst(IrCmd::CHECK_CMP_INT, count, capacity, build.cond(IrCondition::UnsignedLess), fallback);

        IrOp offset = count;
        if (method == StorageMethod::PushFront)
        {
            moveStorageHead(build, storage, -1);
            offset = build.constInt(0);
        }

        storeStorageEntry(build, block, offset, operands.first, operands.firstParts);
        build.inst(IrCmd::STORE_STORAGE_INT, storage, countOffset, build.inst(IrCmd::ADD_INT, count, build.constInt(1)));
        break;
    }
    case StorageMethod::PopBack:
    case StorageMethod::PopFront:
    {
        IrOp count = build.inst(IrCmd::LOAD_STORAGE_INT, storage, countOffset);
        build.inst(IrCmd::CHECK_CMP_INT, count, build.constInt(0), build.cond(IrCondition::NotEqual), fallback);
        IrOp remaining = build.inst(IrCmd::SUB_INT, count, build.constInt(1));

        storeStorageResults(build, callra, nresults, block, method == StorageMethod::PopBack ? remaining : build.constInt(0));

        if (method == StorageMethod::PopFront)
            moveStorageHead(build, storage, 1);
        build.inst(IrCmd::STORE_STORAGE_INT, storage, countOffset, remaining);
        break;
    }
    case StorageMethod::Front:
    case StorageMethod::Back:
    {
        IrOp count = build.inst(IrCmd::LOAD_STORAGE_INT, storage, countOffset);
        build.inst(IrCmd::CHECK_CMP_INT, count, build.constInt(0), build.cond(IrCondition::NotEqual), fallback);
        if (nresults != 0)
        {
            IrOp offset = method == StorageMethod::Back ? build.inst(IrCmd::SUB_INT, count, build.constInt(1)) : build.constInt(0);
            storeStorageResults(build, callra, nresults, block, offset);
        }
        break;
    }
    case StorageMethod::Entry:
    {
        IrOp offset = checkStoragePosition(build, storage, operands.firstParts, fallback);
        storeStorageResults(build, callra, nresults, block, offset);
        break;
    }
    case StorageMethod::Set:
    {
        IrOp offset = checkStoragePosition(build, storage, operands.firstParts, fallback);
        checkStorageElement(build, block, operands.secondParts, fallback);
        storeStorageEntry(build, block, offset, operands.second, operands.secondParts);
        break;
    }
    case StorageMethod::None:
        CODEGEN_ASSERT(!"no method to translate");
        break;
    }
}

/*
 * Luwu collections: a `Vec` or `VecDeque` method on the object in `receiver` as IR, in place of its NAMECALL and CALL.
 * The storage block holds the entries (LuauStorage). Anything the IR doesn't handle goes to `fallback`, which makes the
 * call: a value without the element type, growing, an empty container, a position out of range or not a whole number.
 * So every error and every first value stays the C method's. The results go to `callra` on, and `pcpos` is the
 * instruction the method's fallback blocks belong to.
 *
 * `push` and `set` get a separate copy of their IR for each kind of slot (StorageSlots), picked at runtime from the
 * block's slot size and element tag, since the value's check and store differ. The other methods only read, and
 * COPY_STORAGE_ENTRY reads any kind of block.
 */
static void translateStorageMethod(
    IrBuilder& build,
    StorageMethod method,
    int receiver,
    const StorageOperands& operands,
    int pcpos,
    int callra,
    int nresults,
    IrOp fallback
)
{
    // One uint32 load reads the slot size, the element tag and the element mode (StorageOps::mode)
    static_assert(offsetof(LuauStorage, elementtag) == offsetof(LuauStorage, slotshift) + 1, "LuauStorage layout");
    static_assert(offsetof(LuauStorage, elementenum) == offsetof(LuauStorage, slotshift) + 2, "LuauStorage layout");
    static_assert(offsetof(LuauStorage, padding) == offsetof(LuauStorage, slotshift) + 3, "LuauStorage layout");

    auto loadStorage = [&]()
    {
        return build.inst(IrCmd::LOAD_STORAGE, build.inst(IrCmd::LOAD_POINTER, build.vmReg(receiver)));
    };
    auto loadKinds = [&]()
    {
        return build.inst(IrCmd::LOAD_STORAGE_INT, loadStorage(), build.constInt(offsetof(LuauStorage, slotshift)));
    };
    bool stores = method == StorageMethod::PushBack || method == StorageMethod::PushFront || method == StorageMethod::Set;
    if (!stores)
    {
        translateStorageMethodOn(build, method, {loadStorage(), StorageSlots::Boxed}, operands, callra, nresults, fallback);
        return;
    }

    // Each block loads the container from `receiver` again. A value from before a branch that one copy used would be
    // live across the calls in the code after another copy, which optimization may lower in between.
    IrOp slotshift = build.inst(IrCmd::BITAND_UINT, loadKinds(), build.constInt(0xff));

    // The blocks are of the kind the method starts in. The dead store pass skips fallback blocks, so an internal block
    // can't use their values.
    bool inFallback = build.function.blocks[build.activeBlockIdx].kind == IrBlockKind::Fallback;
    auto newBlock = [&]()
    {
        return inFallback ? build.fallbackBlock(pcpos) : build.block(IrBlockKind::Internal);
    };
    IrOp unboxed = newBlock();
    IrOp integers = newBlock();
    IrOp payload = newBlock();
    IrOp boxed = newBlock();
    IrOp done = newBlock();
    build.inst(IrCmd::JUMP_CMP_INT, slotshift, build.constInt(LUAR_SLOT_TVALUE), build.cond(IrCondition::Equal), boxed, unboxed);

    build.beginBlock(unboxed);
    IrOp elementtag = build.inst(IrCmd::BITAND_UINT, build.inst(IrCmd::BITRSHIFT_UINT, loadKinds(), build.constInt(8)), build.constInt(0xff));
    build.inst(IrCmd::JUMP_CMP_INT, elementtag, build.constInt(LUAR_STORAGE_INTEGER), build.cond(IrCondition::Equal), integers, payload);

    build.beginBlock(integers);
    translateStorageMethodOn(build, method, {loadStorage(), StorageSlots::Integer}, operands, callra, nresults, fallback);
    build.inst(IrCmd::JUMP, done);

    build.beginBlock(payload);
    translateStorageMethodOn(build, method, {loadStorage(), StorageSlots::Payload}, operands, callra, nresults, fallback);
    build.inst(IrCmd::JUMP, done);

    build.beginBlock(boxed);
    translateStorageMethodOn(build, method, {loadStorage(), StorageSlots::Boxed}, operands, callra, nresults, fallback);
    build.inst(IrCmd::JUMP, done);

    // A stored value's GC barrier runs after the copies join, since it may call: a block ending with values spilled must
    // be followed by its only successor. An integer isn't collectable, so the barrier only checks its tag. The results
    // come after it because they may overwrite `receiver`.
    build.beginBlock(done);
    IrOp stored = method == StorageMethod::Set ? operands.secondParts : operands.firstParts;
    build.inst(IrCmd::BARRIER_OBJ, build.inst(IrCmd::LOAD_POINTER, build.vmReg(receiver)), stored, build.undef());
    storeStorageResults(build, callra, nresults, StorageOps{});
}

BuiltinImplResult translateCollectionBuiltin(
    IrBuilder& build,
    int bfid,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    IrOp fallback,
    int pcpos
)
{
    StorageMethodInfo info = storageMethodOfBuiltin(bfid);
    CODEGEN_ASSERT(info.method != StorageMethod::None);

    // A value to store is read from a register, and a position may also be a number constant (FASTCALL2K). Any other
    // constant goes through the C builtin.
    bool stores = info.method == StorageMethod::PushBack || info.method == StorageMethod::PushFront;
    bool takesPosition = info.method == StorageMethod::Entry || info.method == StorageMethod::Set;
    bool positionFits = args.kind == IrOpKind::VmReg || (args.kind == IrOpKind::Constant && build.function.constOp(args).kind == IrConstKind::Double);
    bool operandsFit = (!stores || args.kind == IrOpKind::VmReg) && (!takesPosition || positionFits) &&
                       (info.method != StorageMethod::Set || arg3.kind == IrOpKind::VmReg);
    int results = stores || info.method == StorageMethod::Set ? 0 : 1;
    if (!operandsFit || nresults > results)
        return {BuiltinImplType::None, -1};

    // Luwu Text: `text:push(s)` compiles to this builtin too. An object that isn't a Vec runs the C builtin, which pushes
    // to a Text without a call, before the fallback makes the call. The fallback's NAMECALL never tries a fast method.
    bool tryBuiltin = bfid == LBF_VEC_PUSH && nresults != LUA_MULTRET;
    IrOp notStorage = tryBuiltin ? build.fallbackBlock(pcpos) : fallback;

    build.loadAndCheckTag(build.vmReg(arg), LUA_TOBJECT, fallback);
    IrOp object = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));
    build.inst(IrCmd::CHECK_STORAGE, object, build.constInt(info.kind), notStorage);

    StorageOperands operands = {args, args, arg3, arg3};
    int stored = nresults == LUA_MULTRET ? results : nresults;
    translateStorageMethod(build, info.method, arg, operands, pcpos, ra, stored, fallback);
    if (!tryBuiltin)
        return {BuiltinImplType::UsesFallback, stored};

    IrOp joined = build.block(IrBlockKind::Internal);
    build.inst(IrCmd::JUMP, joined);

    // A Text appends the string inline (TEXT_PUSH) when it fits, and anything else runs the C builtin
    build.beginBlock(notStorage);
    IrOp viaBuiltin = build.fallbackBlock(pcpos);
    IrOp other = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));
    build.inst(IrCmd::CHECK_STORAGE, other, build.constInt(LUAR_STORAGE_TEXT), viaBuiltin);
    build.inst(IrCmd::TEXT_PUSH, other, args, build.constInt(1), viaBuiltin);
    build.inst(IrCmd::JUMP, joined);

    build.beginBlock(viaBuiltin);
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos));
    IrOp res = build.inst(
        IrCmd::INVOKE_FASTCALL,
        build.constUint(bfid),
        build.vmReg(ra),
        build.vmReg(arg),
        args,
        build.undef(),
        build.constInt(2),
        build.constInt(nresults)
    );
    build.inst(IrCmd::CHECK_FASTCALL_RES, res, fallback);
    build.inst(IrCmd::JUMP, joined);

    build.beginBlock(joined);
    return {BuiltinImplType::UsesFallback, stored};
}


bool translateInstNamecall(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    // TODO: we keep the table access lowering for speculative userdata access instructions until a later date
    uint32_t aux = LUAU_INSN_OP(*pc) == LOP_NAMECALLUDATA ? LUAU_INSN_AUX_KV16(pc[1]) : pc[1];

    BytecodeTypes bcTypes = build.function.getBytecodeTypesAt(pcpos);

    // Host hooks replace the method lookup and its call together. After runtime inlining a CMPPROTO guard sits between the two.
    LuauOpcode nextOp = LuauOpcode(LUAU_INSN_OP(pc[2]));
    bool isCallNext = nextOp == LOP_CALL || nextOp == LOP_CALLFB || nextOp == LOP_TAILCALL;
    CODEGEN_ASSERT(isCallNext || nextOp == LOP_CMPPROTO);

    if (bcTypes.a == LBC_TYPE_VECTOR)
    {
        build.loadAndCheckTag(build.vmReg(rb), LUA_TVECTOR, build.vmExit(pcpos));

        if (build.hostHooks.vectorNamecall && isCallNext)
        {
            Instruction call = pc[2];

            int callra = LUAU_INSN_A(call);
            int nparams = LUAU_INSN_B(call) - 1;
            int nresults = (LUAU_INSN_OP(call) == LOP_TAILCALL) ? LUA_MULTRET : (LUAU_INSN_C(call) - 1);

            TString* str = gco2ts(build.function.proto->k[aux].value.gc);
            const char* field = getstr(str);

            if (build.hostHooks.vectorNamecall(build, field, str->len, callra, rb, nparams, nresults, pcpos))
                return true;
        }

        build.inst(IrCmd::FALLBACK_NAMECALL, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        return false;
    }

    if (isUserdataBytecodeType(bcTypes.a))
    {
        build.loadAndCheckTag(build.vmReg(rb), LUA_TUSERDATA, build.vmExit(pcpos));

        if (build.hostHooks.userdataNamecall && isCallNext)
        {
            Instruction call = pc[2];

            int callra = LUAU_INSN_A(call);
            int nparams = LUAU_INSN_B(call) - 1;
            int nresults = (LUAU_INSN_OP(call) == LOP_TAILCALL) ? LUA_MULTRET : (LUAU_INSN_C(call) - 1);

            TString* str = gco2ts(build.function.proto->k[aux].value.gc);
            const char* field = getstr(str);

            if (build.hostHooks.userdataNamecall(build, bcTypes.a, field, str->len, callra, rb, nparams, nresults, pcpos))
                return true;
        }

        build.inst(IrCmd::FALLBACK_NAMECALL, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        return false;
    }

    IrOp next = build.blockAtInst(pcpos + getOpLength(LuauOpcode(LOP_NAMECALL)));
    IrOp fallback = build.fallbackBlock(pcpos);

    // Luwu Classes (rfcs/classes): method resolution on an object receiver (`self:method()`).
    // Resolve the method address inline from the class members using the cached slot, store method
    // into ra and self into ra+1, then fall through to CALL -- avoiding an interpreter trampoline.
    auto emitObjectNamecall = [&]()
    {
        IrOp obj = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
        IrOp addr = build.inst(IrCmd::TRY_OBJECT_NAMECALL_ADDR, obj, build.constUint(pcpos), build.vmConst(aux), fallback);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 1), obj);
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 1), build.constTag(LUA_TOBJECT));

        IrOp method = build.inst(IrCmd::LOAD_TVALUE, addr);
        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), method);
        build.inst(IrCmd::JUMP, next);
    };

    // Statically known object: hard-guard the tag (deopt on miss) and take the object path directly.
    if (bcTypes.a == LBC_TYPE_OBJECT)
    {
        build.loadAndCheckTag(build.vmReg(rb), LUA_TOBJECT, build.vmExit(pcpos));
        emitObjectNamecall();

        build.beginBlock(fallback);
        build.inst(IrCmd::FALLBACK_NAMECALL, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
        build.inst(IrCmd::JUMP, next);

        build.beginBlock(next);
        return false;
    }

    // Unknown receiver (ANY): same layout as translateInstGetTableKS, see the comment there. Many method
    // calls on objects have receivers the compiler can't type, such as a value read out of a table.
    bool objectSpeculation = FFlag::LuwuClasses && bcTypes.a == LBC_TYPE_ANY;
    IrOp objBlock = objectSpeculation ? build.fallbackBlock(pcpos) : fallback;

    // Luwu collections: a `Vec` or `VecDeque` method runs inline (translateStorageMethod). Then this translation makes
    // the call on every other path itself, and the builder skips the CALL.
    int callpc = pcpos + getOpLength(LuauOpcode(LOP_NAMECALL));
    Instruction call = pc[getOpLength(LuauOpcode(LOP_NAMECALL))];
    StorageMethodInfo storageMethod;
    bool invokesFastMethod = false;
    bool appendsText = false;
    // A FASTCALL's fallback needs the CALL it translates. After runtime inlining a CMPPROTO guard may come before the CALL.
    if (objectSpeculation && isCallNext && !build.activeFastcallFallback)
    {
        const TString* name = tsvalue(&build.function.proto->k[aux]);
        StorageMethodInfo candidate = storageMethodOf(name);
        // The call passes `self` and the arguments, and may take any number of results
        if (candidate.params == int(LUAU_INSN_B(call)) - 2)
            storageMethod = candidate;

        // A fast method needs a known argument count, and the NAMECALL's own member cache (not NAMECALLUDATA's)
        invokesFastMethod = isFastMethodName(name) && LUAU_INSN_B(call) >= 2 && LUAU_INSN_OP(*pc) == LOP_NAMECALL;

        // Luwu Text: `text:push(a, b)` with at least one piece, giving back nothing or the Text
        int results = LUAU_INSN_C(call) - 1;
        appendsText = invokesFastMethod && strcmp(getstr(name), "push") == 0 && LUAU_INSN_B(call) >= 3 && (results == 0 || results == 1);
    }
    bool lowersStorageMethod = storageMethod.method != StorageMethod::None;
    bool skipsCall = lowersStorageMethod || invokesFastMethod;
    IrOp afterCall = skipsCall ? build.blockAtInst(callpc + getOpLength(LuauOpcode(LUAU_INSN_OP(call)))) : IrOp{};

    IrOp firstFastPathSuccess = build.block(IrBlockKind::Internal);
    IrOp secondFastPath = build.block(IrBlockKind::Internal);

    build.loadAndCheckTag(build.vmReg(rb), LUA_TTABLE, bcTypes.a == LBC_TYPE_TABLE ? build.vmExit(pcpos) : objBlock);
    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));

    CODEGEN_ASSERT(build.function.proto);
    IrOp addrNodeEl = build.inst(IrCmd::GET_HASH_NODE_ADDR, table, build.constUint(tsvalue(&build.function.proto->k[aux])->hash));

    // We use 'jump' version instead of 'check' guard because we are jumping away into a non-fallback block
    // This is required by CFG live range analysis because both non-fallback blocks define the same registers
    build.inst(IrCmd::JUMP_SLOT_MATCH, addrNodeEl, build.vmConst(aux), firstFastPathSuccess, secondFastPath);

    build.beginBlock(firstFastPathSuccess);
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 1), table);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 1), build.constTag(LUA_TTABLE));

    IrOp nodeEl = build.inst(IrCmd::LOAD_TVALUE, addrNodeEl, build.constInt(offsetof(LuaNode, val)));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), nodeEl);
    build.inst(IrCmd::JUMP, next);

    build.beginBlock(secondFastPath);

    build.inst(IrCmd::CHECK_NODE_NO_NEXT, addrNodeEl, fallback);

    IrOp indexPtr = build.inst(IrCmd::TRY_CALL_FASTGETTM, table, build.constInt(TM_INDEX), fallback);

    build.loadAndCheckTag(indexPtr, LUA_TTABLE, fallback);
    IrOp index = build.inst(IrCmd::LOAD_POINTER, indexPtr);

    IrOp addrIndexNodeEl = build.inst(IrCmd::GET_SLOT_NODE_ADDR, index, build.constUint(pcpos), build.vmConst(aux));
    build.inst(IrCmd::CHECK_SLOT_MATCH, addrIndexNodeEl, build.vmConst(aux), fallback);

    // TODO: original 'table' was clobbered by a call inside 'FASTGETTM'
    // Ideally, such calls should have to effect on SSA IR values, but simple register allocator doesn't support it
    IrOp table2 = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra + 1), table2);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra + 1), build.constTag(LUA_TTABLE));

    IrOp indexNodeEl = build.inst(IrCmd::LOAD_TVALUE, addrIndexNodeEl, build.constInt(offsetof(LuaNode, val)));
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), indexNodeEl);
    build.inst(IrCmd::JUMP, next);

    if (objectSpeculation)
    {
        // see translateInstGetTableKS
        build.beginBlock(objBlock);
        build.loadAndCheckTag(build.vmReg(rb), LUA_TOBJECT, fallback);

        if (skipsCall)
        {
            // Objects of other classes take the generic path, a fallback block like this one
            IrOp otherObject = build.fallbackBlock(pcpos);
            int callra = LUAU_INSN_A(call);
            int nresults = LUAU_INSN_C(call) - 1;

            if (lowersStorageMethod)
            {
                IrOp notStorage = invokesFastMethod ? build.fallbackBlock(pcpos) : otherObject;
                IrOp object = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
                build.inst(IrCmd::CHECK_STORAGE, object, build.constInt(storageMethod.kind), notStorage);
                // An argument is copied whole from its own register, and its parts are read from where it came from
                int arg = callra + 2;
                StorageOperands operands = {
                    build.vmReg(arg),
                    build.vmReg(storageArgumentSource(build, pcpos, arg, arg)),
                    build.vmReg(arg + 1),
                    build.vmReg(storageArgumentSource(build, pcpos, arg + 1, arg)),
                };
                translateStorageMethod(build, storageMethod.method, rb, operands, pcpos, callra, nresults, fallback);
                build.inst(IrCmd::JUMP, afterCall);

                if (invokesFastMethod)
                    build.beginBlock(notStorage);
            }

            // Luwu Text: a Text appends the pieces inline when every one is a string that fits (TEXT_PUSH). Anything
            // else takes the fast method, then the call.
            if (appendsText)
            {
                IrOp notText = build.fallbackBlock(pcpos);
                IrOp object = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
                build.inst(IrCmd::CHECK_STORAGE, object, build.constInt(LUAR_STORAGE_TEXT), notText);
                build.inst(IrCmd::TEXT_PUSH, object, build.vmReg(callra + 2), build.constInt(LUAU_INSN_B(call) - 2), notText);
                if (nresults == 1)
                    build.inst(IrCmd::STORE_TVALUE, build.vmReg(callra), build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb)));
                build.inst(IrCmd::JUMP, afterCall);
                build.beginBlock(notText);
            }

            if (invokesFastMethod)
            {
                IrOp object = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
                IrOp count = build.inst(
                    IrCmd::INVOKE_FAST_METHOD,
                    object,
                    build.constUint(pcpos),
                    build.vmReg(callra),
                    build.constInt(LUAU_INSN_B(call) - 2),
                    build.constInt(nresults)
                );
                build.inst(IrCmd::CHECK_CMP_INT, count, build.constInt(0), build.cond(IrCondition::GreaterEqual), otherObject);
                if (nresults == LUA_MULTRET)
                    build.inst(IrCmd::ADJUST_STACK_TO_REG, build.vmReg(callra), count);
                build.inst(IrCmd::JUMP, afterCall);
            }

            build.beginBlock(otherObject);
        }

        emitObjectNamecall();
    }

    build.beginBlock(fallback);
    build.inst(IrCmd::FALLBACK_NAMECALL, build.constUint(pcpos), build.vmReg(ra), build.vmReg(rb), build.vmConst(aux));
    build.inst(IrCmd::JUMP, next);

    build.beginBlock(next);

    if (!skipsCall)
        return false;

    // The CALL as the builder translates it, which every path but the inline method reaches
    build.function.blockOp(next).startpc = uint32_t(callpc);
    build.inst(IrCmd::INTERRUPT, build.constUint(callpc));
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(callpc + getOpLength(LuauOpcode(LUAU_INSN_OP(call)))));
    if (LUAU_INSN_OP(call) == LOP_TAILCALL)
        build.inst(IrCmd::TAILCALL, build.vmReg(LUAU_INSN_A(call)), build.constInt(LUAU_INSN_B(call) - 1));
    else
        build.inst(IrCmd::CALL, build.vmReg(LUAU_INSN_A(call)), build.constInt(LUAU_INSN_B(call) - 1), build.constInt(LUAU_INSN_C(call) - 1));
    build.inst(IrCmd::JUMP, afterCall);

    // The next instruction goes in the block after the call
    build.beginBlock(afterCall);
    return true;
}

void translateInstAndX(IrBuilder& build, const Instruction* pc, int pcpos, IrOp c)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    // "b and c" -> "truthy(b) ? c : b"
    IrOp lhs = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb));
    IrOp rhs = build.inst(IrCmd::LOAD_TVALUE, c);

    IrOp result = build.inst(IrCmd::SELECT_IF_TRUTHY, lhs, rhs, lhs);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), result);
}

void translateInstOrX(IrBuilder& build, const Instruction* pc, int pcpos, IrOp c)
{
    int ra = LUAU_INSN_A(*pc);
    int rb = LUAU_INSN_B(*pc);

    // "b or c" -> truthy(b) ? b : c
    IrOp lhs = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(rb));
    IrOp rhs = build.inst(IrCmd::LOAD_TVALUE, c);

    IrOp result = build.inst(IrCmd::SELECT_IF_TRUTHY, lhs, lhs, rhs);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), result);
}

void translateInstNewClosure(IrBuilder& build, const Instruction* pc, int pcpos)
{
    CODEGEN_ASSERT(unsigned(LUAU_INSN_D(*pc)) < unsigned(build.function.proto->sizep));

    int ra = LUAU_INSN_A(*pc);
    Proto* pv = build.function.proto->p[LUAU_INSN_D(*pc)];

    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));

    IrOp env = build.inst(IrCmd::LOAD_ENV);
    IrOp ncl = build.inst(IrCmd::NEWCLOSURE, build.constUint(pv->nups), env, build.constUint(LUAU_INSN_D(*pc)));

    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), ncl);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TFUNCTION));

    for (int ui = 0; ui < pv->nups; ++ui)
    {
        Instruction uinsn = pc[ui + 1];
        CODEGEN_ASSERT(LUAU_INSN_OP(uinsn) == LOP_CAPTURE);

        switch (LUAU_INSN_A(uinsn))
        {
        case LCT_VAL:
        {
            IrOp src = build.inst(IrCmd::LOAD_TVALUE, build.vmReg(LUAU_INSN_B(uinsn)));
            IrOp dst = build.inst(IrCmd::GET_CLOSURE_UPVAL_ADDR, ncl, build.vmUpvalue(ui));
            build.inst(IrCmd::STORE_TVALUE, dst, src);
            break;
        }

        case LCT_REF:
        {
            IrOp src = build.inst(IrCmd::FINDUPVAL, build.vmReg(LUAU_INSN_B(uinsn)));
            IrOp dst = build.inst(IrCmd::GET_CLOSURE_UPVAL_ADDR, ncl, build.vmUpvalue(ui));
            build.inst(IrCmd::STORE_POINTER, dst, src);
            build.inst(IrCmd::STORE_TAG, dst, build.constTag(LUA_TUPVAL));
            break;
        }

        case LCT_UPVAL:
        {
            IrOp src = build.inst(IrCmd::GET_CLOSURE_UPVAL_ADDR, build.undef(), build.vmUpvalue(LUAU_INSN_B(uinsn)));
            IrOp dst = build.inst(IrCmd::GET_CLOSURE_UPVAL_ADDR, ncl, build.vmUpvalue(ui));
            IrOp load = build.inst(IrCmd::LOAD_TVALUE, src);
            build.inst(IrCmd::STORE_TVALUE, dst, load);
            break;
        }

        default:
            CODEGEN_ASSERT(!"Unknown upvalue capture type");
            LUAU_UNREACHABLE(); // improves switch() codegen by eliding opcode bounds checks
        }
    }

    build.inst(IrCmd::CHECK_GC);
}

void translateInstCmpProto(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);
    IrOp checkFunId = build.block(IrBlockKind::Internal);

    IrOp ta = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, ta, build.constTag(LUA_TFUNCTION), checkFunId, target);

    build.beginBlock(checkFunId);
    IrOp ccl = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    IrOp vb = build.constUint(aux);

    build.inst(IrCmd::JUMP_CMP_PROTOID, ccl, vb, next, target);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): JUMPXTYPE is a tag compare. `userdata` takes two, since
// `type()` says "userdata" for light userdata too.
void translateInstJumpXType(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);
    IrOp matched = not_ ? next : target;
    IrOp unmatched = not_ ? target : next;

    uint8_t type = uint8_t(aux & 0xff);
    std::optional<uint8_t> tag = tryGetLuauTagForBcType(type, /* ignoreOptionalPart= */ false);
    CODEGEN_ASSERT(tag);

    IrOp loaded = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    if (type == LBC_TYPE_USERDATA)
    {
        IrOp notFullUserdata = build.block(IrBlockKind::Internal);
        build.inst(IrCmd::JUMP_EQ_TAG, loaded, build.constTag(LUA_TUSERDATA), matched, notFullUserdata);
        build.beginBlock(notFullUserdata);
        build.inst(IrCmd::JUMP_EQ_TAG, loaded, build.constTag(LUA_TLIGHTUSERDATA), matched, unmatched);
    }
    else if (type == LBC_TYPE_INTEGER)
    {
        // Luwu Integers (rfcs/integers.md): a bigint has a tag of its own, and `is integer` matches it too (ttisinteger)
        IrOp notInline = build.block(IrBlockKind::Internal);
        build.inst(IrCmd::JUMP_EQ_TAG, loaded, build.constTag(LUA_TINTEGER), matched, notInline);
        build.beginBlock(notInline);
        build.inst(IrCmd::JUMP_EQ_TAG, loaded, build.constTag(LUA_THEAPINTEGER), matched, unmatched);
    }
    else
    {
        build.inst(IrCmd::JUMP_EQ_TAG, loaded, build.constTag(*tag), matched, unmatched);
    }

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

// Luwu Tags (rfcs/tags.md): `Some` of `tag Some(value: T)` in `x is Some` matches the tags with its id in `extra`.
// The active block after this one handles every other operand.
static void translateConstructorMatch(IrBuilder& build, int ra, int rb, IrOp matched, IrOp unmatched)
{
    IrOp tagOperand = build.block(IrBlockKind::Internal);
    IrOp constructor = build.block(IrBlockKind::Internal);
    IrOp notPlainTag = build.block(IrBlockKind::Internal);
    IrOp tagValue = build.block(IrBlockKind::Internal);
    IrOp sameId = build.block(IrBlockKind::Internal);
    IrOp otherOperand = build.block(IrBlockKind::Internal);

    IrOp operandTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, operandTag, build.constTag(LUA_TTAG), tagOperand, otherOperand);

    build.beginBlock(tagOperand);
    IrOp operandExtra = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rb));
    IrOp payloadCode = build.inst(IrCmd::BITAND_UINT, operandExtra, build.constInt((1 << LUAY_TAG_BITS) - 1));
    build.inst(
        IrCmd::JUMP_CMP_INT, payloadCode, build.constInt(LUAY_PAYLOAD_CONSTRUCTOR), build.cond(IrCondition::Equal), constructor, otherOperand
    );

    build.beginBlock(constructor);
    IrOp valueTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, valueTag, build.constTag(LUA_TTAG), tagValue, notPlainTag);

    build.beginBlock(notPlainTag);
    IrOp valueTagAgain = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, valueTagAgain, build.constTag(LUA_TGCTAG), tagValue, unmatched);

    build.beginBlock(tagValue);
    IrOp difference = build.inst(IrCmd::BITXOR_UINT, build.inst(IrCmd::LOAD_EXTRA, build.vmReg(ra)), build.inst(IrCmd::LOAD_EXTRA, build.vmReg(rb)));
    IrOp idDifference = build.inst(IrCmd::BITRSHIFT_UINT, difference, build.constInt(LUAY_ID_SHIFT));
    build.inst(IrCmd::JUMP_CMP_INT, idDifference, build.constInt(0), build.cond(IrCondition::Equal), sameId, unmatched);

    // the constructor isn't one of the tags it makes
    build.beginBlock(sameId);
    IrOp valueExtra = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(ra));
    IrOp valueCode = build.inst(IrCmd::BITAND_UINT, valueExtra, build.constInt((1 << LUAY_TAG_BITS) - 1));
    build.inst(IrCmd::JUMP_CMP_INT, valueCode, build.constInt(LUAY_PAYLOAD_CONSTRUCTOR), build.cond(IrCondition::Equal), unmatched, matched);

    build.beginBlock(otherOperand);
}

void translateInstJumpXMatch(IrBuilder& build, const Instruction* pc, int pcpos)
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is Foo` where the compiler can't tell whether
    // `Foo` holds a class. A class gets JUMPXISA's test. Two numbers or two strings are compared inline, and anything else
    // takes JUMPIFEQ's generic comparison.
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    int rb = aux & 0xff;
    bool not_ = LUAU_INSN_AUX_NOT(aux) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);
    IrOp matched = not_ ? next : target;
    IrOp unmatched = not_ ? target : next;

    IrOp isClass = build.block(IrBlockKind::Internal);
    IrOp compare = build.block(IrBlockKind::Internal);

    IrOp operandTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, operandTag, build.constTag(LUA_TCLASS), isClass, compare);

    build.beginBlock(isClass);
    IrOp valueTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));

    // Luwu Tags (rfcs/tags.md): CLASS_ISINSTANCE only reads an object's class
    build.jumpIfTagValue(valueTag, build.vmReg(ra), build.vmReg(rb), matched, unmatched, pcpos);

    IrOp valuePtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    IrOp classPtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    IrOp isInstance = build.inst(IrCmd::CLASS_ISINSTANCE, valueTag, valuePtr, classPtr);
    build.inst(IrCmd::JUMP_CMP_INT, isInstance, build.constInt(1), build.cond(IrCondition::Equal), matched, unmatched);

    build.beginBlock(compare);
    if (FFlag::DebugLuwuTags)
        translateConstructorMatch(build, ra, rb, matched, unmatched);

    // values of different types are never equal, except an integer and its mode (below)
    IrOp sameType = build.block(IrBlockKind::Internal);
    IrOp differentTypes = build.block(IrBlockKind::Internal);
    IrOp tagA = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    IrOp tagB = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, tagA, tagB, sameType, differentTypes);

    // Luwu Integers (rfcs/integers.md): an object can be a mode (`integer.u8`), which matches its integers. The compiler
    // tests the modes it can resolve with `typeof`, so the interpreter handles the rest.
    build.beginBlock(differentTypes);
    IrOp objectOperand = build.block(IrBlockKind::Internal);
    IrOp operandTagAgain = build.inst(IrCmd::LOAD_TAG, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_TAG, operandTagAgain, build.constTag(LUA_TOBJECT), objectOperand, unmatched);

    build.beginBlock(objectOperand);
    build.inst(IrCmd::JUMP, build.vmExit(pcpos));

    build.beginBlock(sameType);
    IrOp numbers = build.block(IrBlockKind::Internal);
    IrOp notNumbers = build.block(IrBlockKind::Internal);
    IrOp sameTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, sameTag, build.constTag(LUA_TNUMBER), numbers, notNumbers);

    build.beginBlock(numbers);
    IrOp va = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(ra));
    IrOp vb = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(rb));
    build.inst(IrCmd::JUMP_CMP_NUM, va, vb, build.cond(IrCondition::NotEqual), unmatched, matched);

    // strings are interned, so equal strings are the same object
    build.beginBlock(notNumbers);
    IrOp strings = build.block(IrBlockKind::Internal);
    IrOp generic = build.block(IrBlockKind::Internal);
    IrOp otherTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));
    build.inst(IrCmd::JUMP_EQ_TAG, otherTag, build.constTag(LUA_TSTRING), strings, generic);

    build.beginBlock(strings);
    IrOp pa = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    IrOp pb = build.inst(IrCmd::LOAD_POINTER, build.vmReg(rb));
    build.inst(IrCmd::JUMP_EQ_POINTER, pa, pb, matched, unmatched);

    build.beginBlock(generic);
    build.inst(IrCmd::SET_SAVEDPC, build.constUint(pcpos + 1));
    IrOp equal = build.inst(IrCmd::CMP_ANY, build.vmReg(ra), build.vmReg(rb), build.cond(IrCondition::Equal));
    build.inst(IrCmd::JUMP_CMP_INT, equal, build.constInt(0), build.cond(IrCondition::Equal), unmatched, matched);

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstJumpXIsa(IrBuilder& build, const Instruction* pc, int pcpos)
{
    // Luwu Classes (rfcs/classes): fused class.isinstance(value, class) test-and-branch. Without
    // LBC_JUMPXISA_CHECKCLASS the compiler guarantees the class register holds a class; with it, a
    // non-class exits to the interpreter at this instruction, which raises the builtin's error.
    int ra = LUAU_INSN_A(*pc);
    uint32_t aux = pc[1];
    int classReg = aux & 0xff;
    bool jumpIfInstance = (aux & LBC_JUMPXISA_JUMPIFINSTANCE) != 0;

    IrOp target = build.blockAtInst(pcpos + 1 + LUAU_INSN_D(*pc));
    IrOp next = build.blockAtInst(pcpos + 2);

    if (aux & LBC_JUMPXISA_CHECKCLASS)
        build.loadAndCheckTag(build.vmReg(classReg), LUA_TCLASS, build.vmExit(pcpos));

    IrOp valueTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(ra));

    // Luwu Tags (rfcs/tags.md): CLASS_ISINSTANCE only reads an object's class
    build.jumpIfTagValue(valueTag, build.vmReg(ra), build.vmReg(classReg), jumpIfInstance ? target : next, jumpIfInstance ? next : target, pcpos);

    IrOp valuePtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(ra));
    IrOp classPtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(classReg));

    IrOp isInstance = build.inst(IrCmd::CLASS_ISINSTANCE, valueTag, valuePtr, classPtr);

    build.inst(
        IrCmd::JUMP_CMP_INT, isInstance, build.constInt(jumpIfInstance ? 1 : 0), build.cond(IrCondition::Equal), target, next
    );

    // Fallthrough in original bytecode is implicit, so we start next internal block here
    if (build.isInternalBlock(next))
        build.beginBlock(next);
}

void translateInstCheckSelfClass(IrBuilder& build, const Instruction* pc, int pcpos)
{
    int selfReg = LUAU_INSN_A(*pc);
    int classReg = LUAU_INSN_B(*pc);

    // A mismatch raises rather than branching anywhere, so both tests are plain guards that exit to
    // the interpreter at this same instruction; it re-runs the check, fails again and produces the
    // error (it has the method name in AUX and can name the receiver's actual class). That leaves
    // the success path as straight-line code with no basic blocks at all.
    IrOp fail = build.vmExit(pcpos);

    // Luwu Traits (rfcs/classes/traits.md): a class method's `Self` is the class itself
    bool classMethod = LUAU_INSN_C(*pc) == LBC_SELFCLASS_CLASSMETHOD;

    // Luwu Tags (rfcs/tags.md): a tag class's method checks its `self` is a tag of the class. An object of the
    // class, which only its `__init` sees, leaves for the interpreter.
    if (LUAU_INSN_C(*pc) & LBC_SELFCLASS_TAG)
    {
        IrOp selfTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(selfReg));
        IrOp check = build.block(IrBlockKind::Internal);
        IrOp notPlain = build.block(IrBlockKind::Internal);
        IrOp mismatch = build.fallbackBlock(pcpos);

        build.inst(IrCmd::JUMP_EQ_TAG, selfTag, build.constTag(LUA_TTAG), check, notPlain);
        build.beginBlock(notPlain);
        build.inst(IrCmd::JUMP_EQ_TAG, selfTag, build.constTag(LUA_TGCTAG), check, mismatch);

        build.beginBlock(mismatch);
        build.inst(IrCmd::JUMP, fail);

        build.beginBlock(check);
        IrOp classPtr = classReg == LBC_SELFCLASS_OWNER ? build.inst(IrCmd::LOAD_OWNER_CLASS)
                                                        : build.inst(IrCmd::LOAD_POINTER, build.vmReg(classReg));
        IrOp extra = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(selfReg));
        build.inst(IrCmd::CHECK_TAG_CLASS, extra, classPtr, fail);
        return;
    }

    // note the LOAD_TAG: CHECK_TAG's operand has to be an SSA value, not a raw VmReg. Liveness
    // (visitVmRegDefsUses) has no case for CHECK_TAG, so a register operand reaches its default
    // branch and trips CODEGEN_ASSERT(op.kind != IrOpKind::VmReg); the register use is meant to be
    // recorded by the LOAD_TAG feeding it. This is exactly what IrBuilder::loadAndCheckTag does.
    IrOp selfTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(selfReg));
    build.inst(IrCmd::CHECK_TAG, selfTag, build.constTag(classMethod ? LUA_TCLASS : LUA_TOBJECT), fail);

    IrOp selfPtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(selfReg));

    // A method's own prologue check takes its class from Proto::ownerclass rather than a register
    // (see LBC_SELFCLASS_OWNER); an inlined copy of the body runs under the caller's proto and still
    // passes a register.
    IrOp classPtr = classReg == LBC_SELFCLASS_OWNER ? build.inst(IrCmd::LOAD_OWNER_CLASS)
                                                    : build.inst(IrCmd::LOAD_POINTER, build.vmReg(classReg));

    // the comparison branches, so a mismatch goes through a block that leaves for the interpreter
    if (classMethod)
    {
        IrOp next = build.block(IrBlockKind::Internal);
        IrOp mismatch = build.fallbackBlock(pcpos);
        build.inst(IrCmd::JUMP_EQ_POINTER, selfPtr, classPtr, next, mismatch);

        build.beginBlock(mismatch);
        build.inst(IrCmd::JUMP, fail);

        build.beginBlock(next);
        return;
    }

    build.inst(IrCmd::CHECK_OBJECT_CLASS, selfPtr, classPtr, fail);
}

} // namespace CodeGen
} // namespace Luau
