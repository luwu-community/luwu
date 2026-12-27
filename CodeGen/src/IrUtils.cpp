// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/IrUtils.h"

#include "Luau/CodeGenCommon.h"
#include "Luau/CodeGenOptions.h"
#include "Luau/IrBuilder.h"
#include "Luau/SmallVector.h"

#include "BitUtils.h"
#include "Luau/IrData.h"
#include "NativeState.h"
#include "generated/ConstFoldRules.h"

#include "lua.h"
#include "lnumutils.h"

#include <algorithm>
#include <vector>

#include <limits.h>
#include <math.h>

namespace Luau
{
namespace CodeGen
{

int getOpLength(LuauOpcode op)
{
    switch (int(op))
    {
    case LOP_GETGLOBAL:
    case LOP_SETGLOBAL:
    case LOP_GETIMPORT:
    case LOP_GETTABLEKS:
    case LOP_SETTABLEKS:
    case LOP_NAMECALL:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_NEWTABLE:
    case LOP_SETLIST:
    case LOP_FORGLOOP:
    case LOP_LOADKX:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_GETUDATAKS:
    case LOP_SETUDATAKS:
    case LOP_NAMECALLUDATA:
    case LOP_NEWCLASSMEMBER:
    case LOP_CALLFB:
    case LOP_CMPPROTO:
    case LOP_JUMPXISA:
    case LOP_CHECKSELFCLASS:
    case LOP_NEWOBJECT:
    case LOP_GETOBJECTMEMBER:
    case LOP_SETOBJECTMEMBER:
        return 2;

    default:
        return 1;
    }
}

bool isJumpD(LuauOpcode op)
{
    switch (int(op))
    {
    case LOP_JUMP:
    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_FORNPREP:
    case LOP_FORNLOOP:
    case LOP_FORGPREP:
    case LOP_FORGLOOP:
    case LOP_FORGPREP_INEXT:
    case LOP_FORGPREP_NEXT:
    case LOP_JUMPBACK:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_CMPPROTO:
    case LOP_JUMPXISA:
        return true;

    default:
        return false;
    }
}

bool isSkipC(LuauOpcode op)
{
    switch (int(op))
    {
    case LOP_LOADB:
        return true;

    default:
        return false;
    }
}

bool isFastCall(LuauOpcode op)
{
    switch (int(op))
    {
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
        return true;

    default:
        return false;
    }
}

int getJumpTarget(uint32_t insn, uint32_t pc)
{
    LuauOpcode op = LuauOpcode(LUAU_INSN_OP(insn));

    if (isJumpD(op))
        return int(pc + LUAU_INSN_D(insn) + 1);
    else if (isFastCall(op))
        return int(pc + LUAU_INSN_C(insn) + 2);
    else if (isSkipC(op) && LUAU_INSN_C(insn))
        return int(pc + LUAU_INSN_C(insn) + 1);
    else if (int(op) == LOP_JUMPX)
        return int(pc + LUAU_INSN_E(insn) + 1);
    else
        return -1;
}

IrValueKind getConstValueKind(const IrConst& constant)
{
    switch (constant.kind)
    {
    case IrConstKind::Int:
        return IrValueKind::Int;
    case IrConstKind::Int64:
        return IrValueKind::Int64;
    case IrConstKind::Uint:
        return IrValueKind::Int;
    case IrConstKind::Double:
        return IrValueKind::Double;
    case IrConstKind::Tag:
        return IrValueKind::Tag;
    case IrConstKind::Import:
        CODEGEN_ASSERT(!"Import constants cannot be used as IR values");
        return IrValueKind::Unknown;
    }

    LUAU_UNREACHABLE();
}

// Luwu: from upstream's LuauCodegenIterativeKill (0.750). Killing an instruction or block releases the uses it holds,
// which can kill a long chain of instructions and blocks. The chain is walked with a work list instead of recursion, so a
// large function can't overflow the native stack while it compiles.
struct KillAction
{
    enum class Kind
    {
        RemoveUse,
        KillInst,
        KillBlock,
        KillRange,
        FinishBlock,
    };

    Kind kind;
    IrOp op;
    uint32_t start;
    uint32_t end;
};

static void killIter(IrFunction& function, KillAction initialAction)
{
    SmallVector<KillAction, 8> actions{initialAction};

    while (!actions.empty())
    {
        KillAction action = actions.back();
        actions.pop_back();

        switch (action.kind)
        {
        case KillAction::Kind::RemoveUse:
            if (action.op.kind == IrOpKind::Inst)
            {
                IrInst& inst = function.instructions[action.op.index];

                CODEGEN_ASSERT(inst.useCount);
                inst.useCount--;

                // Luwu: from upstream's LuauCodegenCmpAnySideEffecting (0.745), an instruction with side effects stays without users
                if (inst.useCount == 0 && !hasSideEffects(inst.cmd))
                    actions.push_back({KillAction::Kind::KillInst, {}, action.op.index, 0});
            }
            else if (action.op.kind == IrOpKind::Block)
            {
                IrBlock& block = function.blocks[action.op.index];

                CODEGEN_ASSERT(block.useCount);
                block.useCount--;

                // Entry block is never removed because it has an implicit use
                if (block.useCount == 0 && action.op.index != 0)
                    actions.push_back({KillAction::Kind::KillBlock, {}, action.op.index, 0});
            }
            break;
        case KillAction::Kind::KillInst:
        {
            IrInst& inst = function.instructions[action.start];
            CODEGEN_ASSERT(inst.useCount == 0);

            inst.cmd = IrCmd::NOP;

            for (size_t i = inst.ops.size(); i > 0; i--)
                actions.push_back({KillAction::Kind::RemoveUse, inst.ops[i - 1], 0, 0});

            inst.ops.clear();
            break;
        }
        case KillAction::Kind::KillBlock:
        {
            IrBlock& block = function.blocks[action.start];
            CODEGEN_ASSERT(block.useCount == 0);

            block.kind = IrBlockKind::Dead;

            actions.push_back({KillAction::Kind::FinishBlock, {}, action.start, 0});
            actions.push_back({KillAction::Kind::KillRange, {}, block.start, block.finish});
            break;
        }
        case KillAction::Kind::KillRange:
        {
            // Kill instructions in reverse order to avoid killing instructions that are still marked as used
            if (action.start > action.end)
                break;

            CODEGEN_ASSERT(action.end < function.instructions.size());
            IrInst& inst = function.instructions[action.end];

            if (action.end > action.start)
                actions.push_back({KillAction::Kind::KillRange, {}, action.start, action.end - 1});

            // Do not force destruction of instructions that are still in use
            // When the operands are released, the instruction will be released automatically
            if (inst.cmd != IrCmd::NOP && inst.useCount == 0)
                actions.push_back({KillAction::Kind::KillInst, {}, action.end, 0});
            break;
        }
        case KillAction::Kind::FinishBlock:
        {
            IrBlock& block = function.blocks[action.start];
            block.start = ~0u;
            block.finish = ~0u;
            break;
        }
        }
    }
}

void addUse(IrFunction& function, IrOp op)
{
    if (op.kind == IrOpKind::Inst)
        function.instructions[op.index].useCount++;
    else if (op.kind == IrOpKind::Block)
        function.blocks[op.index].useCount++;
}

void removeUse(IrFunction& function, IrOp op)
{
    killIter(function, {KillAction::Kind::RemoveUse, op, 0, 0});
}

bool isGCO(uint8_t tag)
{
    CODEGEN_ASSERT(tag < LUA_T_COUNT);

    // mirrors iscollectable(o) from VM/lobject.h
    return tag >= LUA_TSTRING;
}

bool isUserdataBytecodeType(uint8_t ty)
{
    return ty == LBC_TYPE_USERDATA || isCustomUserdataBytecodeType(ty);
}

bool isCustomUserdataBytecodeType(uint8_t ty)
{
    return ty >= LBC_TYPE_TAGGED_USERDATA_BASE && ty < LBC_TYPE_TAGGED_USERDATA_END;
}

bool isExpectedOrUnknownBytecodeType(uint8_t ty, LuauBytecodeType expected)
{
    return ty == LBC_TYPE_ANY || ty == expected;
}

HostMetamethod tmToHostMetamethod(int tm)
{
    switch (TMS(tm))
    {
    case TM_ADD:
        return HostMetamethod::Add;
    case TM_SUB:
        return HostMetamethod::Sub;
    case TM_MUL:
        return HostMetamethod::Mul;
    case TM_DIV:
        return HostMetamethod::Div;
    case TM_IDIV:
        return HostMetamethod::Idiv;
    case TM_MOD:
        return HostMetamethod::Mod;
    case TM_POW:
        return HostMetamethod::Pow;
    case TM_UNM:
        return HostMetamethod::Minus;
    case TM_EQ:
        return HostMetamethod::Equal;
    case TM_LT:
        return HostMetamethod::LessThan;
    case TM_LE:
        return HostMetamethod::LessEqual;
    case TM_LEN:
        return HostMetamethod::Length;
    case TM_CONCAT:
        return HostMetamethod::Concat;
    default:
        CODEGEN_ASSERT(!"invalid tag method for host");
        break;
    }

    return HostMetamethod::Add;
}

void kill(IrFunction& function, IrInst& inst)
{
    uint32_t instIdx = uint32_t(&inst - function.instructions.data());
    killIter(function, {KillAction::Kind::KillInst, {}, instIdx, 0});
}

void kill(IrFunction& function, uint32_t start, uint32_t end)
{
    killIter(function, {KillAction::Kind::KillRange, {}, start, end});
}

void kill(IrFunction& function, IrBlock& block)
{
    uint32_t blockIdx = uint32_t(&block - function.blocks.data());
    killIter(function, {KillAction::Kind::KillBlock, {}, blockIdx, 0});
}

void replace(IrFunction& function, IrOp& original, IrOp replacement)
{
    // Add use before removing new one if that's the last one keeping target operand alive
    addUse(function, replacement);
    removeUse(function, original);

    original = replacement;
}

void replace(IrFunction& function, IrBlock& block, uint32_t instIdx, IrInst replacement)
{
    IrInst& inst = function.instructions[instIdx];

    // Add uses before removing new ones if those are the last ones keeping target operand alive
    for (auto& op : replacement.ops)
        addUse(function, op);

    // If we introduced an earlier terminating instruction, all following instructions become dead
    if (!isBlockTerminator(inst.cmd) && isBlockTerminator(replacement.cmd))
    {
        // Block has has to be fully constructed before replacement is performed
        CODEGEN_ASSERT(block.finish != ~0u);
        CODEGEN_ASSERT(instIdx + 1 <= block.finish);

        kill(function, instIdx + 1, block.finish);

        // If killing that range killed the current block we have to undo replacement instruction uses and exit
        if (block.kind == IrBlockKind::Dead)
        {
            for (auto& op : replacement.ops)
                removeUse(function, op);
            return;
        }

        block.finish = instIdx;
    }

    // Before we remove old argument uses, we have to place our new instruction
    IrInst copy = inst;

    // Inherit existing use count (last use is skipped as it will be defined later)
    replacement.useCount = inst.useCount;

    inst = replacement;

    for (auto& op : copy.ops)
        removeUse(function, op);
}

void substitute(IrFunction& function, IrInst& inst, IrOp replacement)
{
    CODEGEN_ASSERT(!isBlockTerminator(inst.cmd));

    inst.cmd = IrCmd::SUBSTITUTE;

    addUse(function, replacement);

    for (auto& op : inst.ops)
        removeUse(function, op);

    inst.ops.resize(1);
    OP_A(inst) = replacement;
}

void applySubstitutions(IrFunction& function, IrOp& op)
{
    if (op.kind == IrOpKind::Inst)
    {
        IrInst& src = function.instructions[op.index];

        if (src.cmd == IrCmd::SUBSTITUTE)
        {
            op.kind = OP_A(src).kind;
            op.index = OP_A(src).index;

            // If we substitute with the result of a different instruction, update the use count
            if (op.kind == IrOpKind::Inst)
            {
                IrInst& dst = function.instructions[op.index];
                CODEGEN_ASSERT(dst.cmd != IrCmd::SUBSTITUTE && "chained substitutions are not allowed");

                dst.useCount++;
            }

            CODEGEN_ASSERT(src.useCount > 0);
            src.useCount--;

            if (src.useCount == 0)
            {
                src.cmd = IrCmd::NOP;
                removeUse(function, OP_A(src));
                src.ops.clear();
            }
        }
    }
}

void applySubstitutions(IrFunction& function, IrInst& inst)
{
    for (auto& op : inst.ops)
        applySubstitutions(function, op);
}

bool compare(double a, double b, IrCondition cond)
{
    // Note: redundant bool() casts work around invalid MSVC optimization that merges cases in this switch, violating IEEE754 comparison semantics
    switch (cond)
    {
    case IrCondition::Equal:
        return a == b;
    case IrCondition::NotEqual:
        return a != b;
    case IrCondition::Less:
        return a < b;
    case IrCondition::NotLess:
        return !bool(a < b);
    case IrCondition::LessEqual:
        return a <= b;
    case IrCondition::NotLessEqual:
        return !bool(a <= b);
    case IrCondition::Greater:
        return a > b;
    case IrCondition::NotGreater:
        return !bool(a > b);
    case IrCondition::GreaterEqual:
        return a >= b;
    case IrCondition::NotGreaterEqual:
        return !bool(a >= b);
    default:
        CODEGEN_ASSERT(!"Unsupported condition");
    }

    return false;
}

bool compare(int a, int b, IrCondition cond)
{
    switch (cond)
    {
    case IrCondition::Equal:
        return a == b;
    case IrCondition::NotEqual:
        return a != b;
    case IrCondition::Less:
        return a < b;
    case IrCondition::NotLess:
        return !(a < b);
    case IrCondition::LessEqual:
        return a <= b;
    case IrCondition::NotLessEqual:
        return !(a <= b);
    case IrCondition::Greater:
        return a > b;
    case IrCondition::NotGreater:
        return !(a > b);
    case IrCondition::GreaterEqual:
        return a >= b;
    case IrCondition::NotGreaterEqual:
        return !(a >= b);
    case IrCondition::UnsignedLess:
        return unsigned(a) < unsigned(b);
    case IrCondition::UnsignedLessEqual:
        return unsigned(a) <= unsigned(b);
    case IrCondition::UnsignedGreater:
        return unsigned(a) > unsigned(b);
    case IrCondition::UnsignedGreaterEqual:
        return unsigned(a) >= unsigned(b);
    default:
        CODEGEN_ASSERT(!"Unsupported condition");
    }

    return false;
}

bool compare(int64_t a, int64_t b, IrCondition cond)
{
    switch (cond)
    {
    case IrCondition::Equal:
        return a == b;
    case IrCondition::NotEqual:
        return a != b;
    case IrCondition::Less:
        return a < b;
    case IrCondition::NotLess:
        return !(a < b);
    case IrCondition::LessEqual:
        return a <= b;
    case IrCondition::NotLessEqual:
        return !(a <= b);
    case IrCondition::Greater:
        return a > b;
    case IrCondition::NotGreater:
        return !(a > b);
    case IrCondition::GreaterEqual:
        return a >= b;
    case IrCondition::NotGreaterEqual:
        return !(a >= b);
    case IrCondition::UnsignedLess:
        return uint64_t(a) < uint64_t(b);
    case IrCondition::UnsignedLessEqual:
        return uint64_t(a) <= uint64_t(b);
    case IrCondition::UnsignedGreater:
        return uint64_t(a) > uint64_t(b);
    case IrCondition::UnsignedGreaterEqual:
        return uint64_t(a) >= uint64_t(b);
    default:
        CODEGEN_ASSERT(!"Unsupported condition");
    }

    return false;
}

void foldConstants(IrBuilder& build, IrFunction& function, IrBlock& block, uint32_t index)
{
    // What the defs say a command computes, checks or (simplifies ...) to folds first (ConstFoldRules.h, from each define-ircmd's facts);
    // folding changes the command, so the cases below see only what didn't fold
    constFoldGenerated(build, function, block, index);

    IrInst& inst = function.instructions[index];

    switch (inst.cmd)
    {
    case IrCmd::CMP_SPLIT_TVALUE:
    {
        CODEGEN_ASSERT(OP_B(inst).kind == IrOpKind::Constant);

        IrCondition cond = conditionOp(OP_E(inst));
        CODEGEN_ASSERT(cond == IrCondition::Equal || cond == IrCondition::NotEqual);

        if (cond == IrCondition::Equal)
        {
            if (OP_A(inst).kind == IrOpKind::Constant && function.tagOp(OP_A(inst)) != function.tagOp(OP_B(inst)))
            {
                substitute(function, inst, build.constInt(0));
            }
            else if (OP_C(inst).kind == IrOpKind::Constant && OP_D(inst).kind == IrOpKind::Constant)
            {
                // If the tag is a constant, this means previous condition has failed because tags are the same
                bool knownSameTag = OP_A(inst).kind == IrOpKind::Constant;
                bool sameValue = false;

                if (function.tagOp(OP_B(inst)) == LUA_TBOOLEAN)
                    sameValue = compare(function.intOp(OP_C(inst)), function.intOp(OP_D(inst)), IrCondition::Equal);
                else if (function.tagOp(OP_B(inst)) == LUA_TNUMBER)
                    sameValue = compare(function.doubleOp(OP_C(inst)), function.doubleOp(OP_D(inst)), IrCondition::Equal);
                else if (function.tagOp(OP_B(inst)) == LUA_TINTEGER)
                    sameValue = compare(function.int64Op(OP_C(inst)), function.int64Op(OP_D(inst)), IrCondition::Equal);
                else
                    CODEGEN_ASSERT(!"unsupported type");

                if (knownSameTag && sameValue)
                    substitute(function, inst, build.constInt(1));
                else if (sameValue)
                    replace(function, block, index, {IrCmd::CMP_TAG, {OP_A(inst), OP_B(inst), OP_E(inst)}});
                else
                    substitute(function, inst, build.constInt(0));
            }
        }
        else
        {
            if (OP_A(inst).kind == IrOpKind::Constant && function.tagOp(OP_A(inst)) != function.tagOp(OP_B(inst)))
            {
                substitute(function, inst, build.constInt(1));
            }
            else if (OP_C(inst).kind == IrOpKind::Constant && OP_D(inst).kind == IrOpKind::Constant)
            {
                // If the tag is a constant, this means previous condition has failed because tags are the same
                bool knownSameTag = OP_A(inst).kind == IrOpKind::Constant;
                bool differentValue = false;

                if (function.tagOp(OP_B(inst)) == LUA_TBOOLEAN)
                    differentValue = compare(function.intOp(OP_C(inst)), function.intOp(OP_D(inst)), IrCondition::NotEqual);
                else if (function.tagOp(OP_B(inst)) == LUA_TNUMBER)
                    differentValue = compare(function.doubleOp(OP_C(inst)), function.doubleOp(OP_D(inst)), IrCondition::NotEqual);
                else if (function.tagOp(OP_B(inst)) == LUA_TINTEGER)
                    differentValue = compare(function.int64Op(OP_C(inst)), function.int64Op(OP_D(inst)), IrCondition::NotEqual);
                else
                    CODEGEN_ASSERT(!"unsupported type");

                if (differentValue)
                    substitute(function, inst, build.constInt(1));
                else if (knownSameTag)
                    substitute(function, inst, build.constInt(0));
                else
                    replace(function, block, index, {IrCmd::CMP_TAG, {OP_A(inst), OP_B(inst), OP_E(inst)}});
            }
        }
    }
    break;
    case IrCmd::TRY_NUM_TO_INDEX:
        if (OP_A(inst).kind == IrOpKind::Constant)
        {
            double value = function.doubleOp(OP_A(inst));

            // To avoid undefined behavior of casting a value not representable in the target type, we check the range
            if (value >= INT_MIN && value <= INT_MAX)
            {
                int arrIndex = int(value);

                if (double(arrIndex) == value)
                    substitute(function, inst, build.constInt(arrIndex));
                else
                    replace(function, block, index, {IrCmd::JUMP, {OP_B(inst)}});
            }
            else
            {
                replace(function, block, index, {IrCmd::JUMP, {OP_B(inst)}});
            }
        }
        break;
    case IrCmd::CHECK_BUFFER_LEN:
        if (std::optional<double> source = function.asDoubleOp(OP_E(inst)))
        {
            if (*source >= double(INT_MIN) && *source <= double(INT_MAX) && double(int(*source)) == *source)
                replace(function, OP_E(inst), build.undef());
            else
                replace(function, block, index, {IrCmd::JUMP, {OP_F(inst)}});
        }
        break;
    default:
        break;
    }
}

uint32_t getNativeContextOffset(int bfid)
{
    switch (bfid)
    {
    case LBF_MATH_ACOS:
        return offsetof(NativeContext, libm_acos);
    case LBF_MATH_ASIN:
        return offsetof(NativeContext, libm_asin);
    case LBF_MATH_ATAN2:
        return offsetof(NativeContext, libm_atan2);
    case LBF_MATH_ATAN:
        return offsetof(NativeContext, libm_atan);
    case LBF_MATH_COSH:
        return offsetof(NativeContext, libm_cosh);
    case LBF_MATH_COS:
        return offsetof(NativeContext, libm_cos);
    case LBF_MATH_EXP:
        return offsetof(NativeContext, libm_exp);
    case LBF_MATH_LOG10:
        return offsetof(NativeContext, libm_log10);
    case LBF_MATH_LOG:
        return offsetof(NativeContext, libm_log);
    case LBF_MATH_SINH:
        return offsetof(NativeContext, libm_sinh);
    case LBF_MATH_SIN:
        return offsetof(NativeContext, libm_sin);
    case LBF_MATH_TANH:
        return offsetof(NativeContext, libm_tanh);
    case LBF_MATH_TAN:
        return offsetof(NativeContext, libm_tan);
    case LBF_MATH_FMOD:
        return offsetof(NativeContext, libm_fmod);
    case LBF_MATH_POW:
        return offsetof(NativeContext, libm_pow);
    case LBF_IR_MATH_LOG2:
        return offsetof(NativeContext, libm_log2);
    case LBF_MATH_LDEXP:
        return offsetof(NativeContext, libm_ldexp);
    default:
        CODEGEN_ASSERT(!"Unsupported bfid");
    }

    return 0;
}

void killUnusedBlocks(IrFunction& function)
{
    // Start from 1 as the first block is the entry block
    for (unsigned i = 1; i < function.blocks.size(); i++)
    {
        IrBlock& block = function.blocks[i];

        if (block.kind != IrBlockKind::Dead && block.useCount == 0)
            kill(function, block);
    }
}

static int getBlockKindPriority(IrBlockKind kind)
{
    if (kind == IrBlockKind::Fallback)
        return 1;

    if (kind == IrBlockKind::ExitSync)
        return 2;

    return 0;
}

std::vector<uint32_t> getSortedBlockOrder(IrFunction& function)
{
    std::vector<uint32_t> sortedBlocks;
    sortedBlocks.reserve(function.blocks.size());
    for (uint32_t i = 0; i < function.blocks.size(); i++)
        sortedBlocks.push_back(i);

    std::sort(
        sortedBlocks.begin(),
        sortedBlocks.end(),
        [&](uint32_t idxA, uint32_t idxB)
        {
            const IrBlock& a = function.blocks[idxA];
            const IrBlock& b = function.blocks[idxB];

            // Place fallback blocks at the end followed by exit sync blocks
            if (getBlockKindPriority(a.kind) != getBlockKindPriority(b.kind))
                return getBlockKindPriority(a.kind) < getBlockKindPriority(b.kind);

            // Try to order by instruction order
            if (a.sortkey != b.sortkey)
                return a.sortkey < b.sortkey;

            // Chains of blocks are merged together by having the same sort key and consecutive chain key
            return a.chainkey < b.chainkey;
        }
    );

    return sortedBlocks;
}

IrBlock& getNextBlock(IrFunction& function, const std::vector<uint32_t>& sortedBlocks, IrBlock& dummy, size_t i)
{
    for (size_t j = i + 1; j < sortedBlocks.size(); ++j)
    {
        IrBlock& block = function.blocks[sortedBlocks[j]];
        if (block.kind != IrBlockKind::Dead)
            return block;
    }

    return dummy;
}

IrBlock* tryGetNextBlockInChain(IrFunction& function, IrBlock& block)
{
    IrInst& termInst = function.instructions[block.finish];

    // Follow the strict block chain
    if (termInst.cmd == IrCmd::JUMP && OP_A(termInst).kind == IrOpKind::Block)
    {
        IrBlock& target = function.blockOp(OP_A(termInst));

        // Has to have the same sorting key and a consecutive chain key
        if (target.sortkey == block.sortkey && target.chainkey == block.chainkey + 1)
            return &target;
    }

    return nullptr;
}

bool isEntryBlock(const IrBlock& block)
{
    return block.useCount == 0 && block.kind != IrBlockKind::Dead;
}

std::optional<uint8_t> tryGetOperandTag(IrFunction& function, IrOp op)
{
    if (IrInst* arg = function.asInstOp(op))
    {
        if (arg->cmd == IrCmd::TAG_VECTOR)
            return LUA_TVECTOR;

        if (arg->cmd == IrCmd::LOAD_TVALUE && HAS_OP_C(*arg))
            return function.tagOp(OP_C(*arg));
    }

    return std::nullopt;
}

void propagateTagsFromPredecessors(
    const IrFunction& function,
    const IrBlock& block,
    std::function<uint8_t(size_t)> getTag,
    std::function<void(size_t, uint8_t)> setTag
)
{
    uint32_t blockIdx = function.getBlockIndex(block);

    if (blockIdx >= function.cfg.predecessorsOffsets.size())
        return;

    // Luwu: this and the Dead predecessor skips below come with upstream 0.734's LuauCodegenPropagateFallbackTags. With
    // fallback blocks propagated, a jump back to the entry block brings tags the function start doesn't have.
    // Entry block has an implicit edge as the function start and it has no tag info at that moment
    if (function.entryBlock == blockIdx)
        return;

    BlockIteratorWrapper preds = predecessors(function.cfg, blockIdx);

    if (preds.empty())
        return;

    size_t minRegsKnown = std::numeric_limits<size_t>::max();

    const size_t numBlockExitTags = function.blockExitTags.size();

    for (uint32_t predIdx : preds)
    {
        if (function.blocks[predIdx].kind == IrBlockKind::Dead)
            continue;

        if (predIdx >= numBlockExitTags)
            return;

        minRegsKnown = std::min(minRegsKnown, function.blockExitTags[predIdx].size());
    }

    const RegisterSet& in = function.cfg.in[blockIdx];

    bool firstPredecessor = true;

    for (uint32_t predIdx : preds)
    {
        if (function.blocks[predIdx].kind == IrBlockKind::Dead)
            continue;

        const std::vector<uint8_t>& predTags = function.blockExitTags[predIdx];

        CODEGEN_ASSERT(minRegsKnown <= predTags.size());

        for (size_t i = 0; i < minRegsKnown; ++i)
        {
            // Only registers that are live in can receive information from the predecessors
            if (in.regs.test(i) || (in.varargSeq && i >= in.varargStart))
            {
                uint8_t currentTag = getTag(i);

                if (firstPredecessor)
                    setTag(i, predTags[i]);
                else if (currentTag != kUnknownTag && currentTag != predTags[i])
                    setTag(i, kUnknownTag);
            }
        }

        firstPredecessor = false;
    }
}

std::optional<uint8_t> tryGetLuauTagForBcType(uint8_t bcType, bool ignoreOptionalPart)
{
    if (ignoreOptionalPart)
        bcType = bcType & ~LBC_TYPE_OPTIONAL_BIT;

    switch (bcType)
    {
    case LBC_TYPE_NIL:
        return LUA_TNIL;
    case LBC_TYPE_BOOLEAN:
        return LUA_TBOOLEAN;
    case LBC_TYPE_NUMBER:
        return LUA_TNUMBER;
    case LBC_TYPE_INTEGER:
        return LUA_TINTEGER;
    case LBC_TYPE_STRING:
        return LUA_TSTRING;
    case LBC_TYPE_TABLE:
        return LUA_TTABLE;
    case LBC_TYPE_FUNCTION:
        return LUA_TFUNCTION;
    case LBC_TYPE_THREAD:
        return LUA_TTHREAD;
    case LBC_TYPE_USERDATA:
        return LUA_TUSERDATA;
    case LBC_TYPE_VECTOR:
        return LUA_TVECTOR;
    case LBC_TYPE_BUFFER:
        return LUA_TBUFFER;
    case LBC_TYPE_SYMNONE:
        return LUA_TSYMNONE;
    case LBC_TYPE_CLASS:
        return LUA_TCLASS;
    case LBC_TYPE_OBJECT:
        return LUA_TOBJECT;
    default:
        if (bcType >= LBC_TYPE_TAGGED_USERDATA_BASE && bcType < LBC_TYPE_TAGGED_USERDATA_END)
            return LUA_TUSERDATA;

        break;
    }

    return std::nullopt;
}

} // namespace CodeGen
} // namespace Luau
