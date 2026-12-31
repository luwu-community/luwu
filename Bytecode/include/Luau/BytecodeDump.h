// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/BytecodeGraph.h"
#include "Luau/StringUtils.h"

#include <algorithm>
#include <string>
#include <vector>

typedef struct lua_TValue TValue;

namespace Luau
{
namespace Bytecode
{

// The column that a dump's details, like an instruction's uses, start at
const int kDumpDetailColumn = 60;

int decomposeImportId(uint32_t ids, int32_t& id0, int32_t& id1, int32_t& id2);

const char* getBlockEdgeKindName(BcBlockEdgeKind kind);
const char* getLuauOpcodeName(LuauOpcode cmd);

struct ToStringContext
{
    std::string& result;
    bool includeDetailColumn = true;
};

void toString(ToStringContext& ctx, const BcImm& imm);
void toString(ToStringContext& ctx, BcFunction<BcVmConst>& function, const BcVmConst& data, bool detailed);
void toString(ToStringContext& ctx, BcFunction<TValue*>& function, TValue* data, bool detailed);

template<typename VmConst>
void toString(ToStringContext& ctx, BcFunction<VmConst>& function, BcOp op);

template<typename VmConst>
void toStringUses(ToStringContext& ctx, BcFunction<VmConst>& function, const std::vector<BcOp>& uses)
{
    bool comma = false;

    for (const BcOp& use : uses)
    {
        if (comma)
            formatAppend(ctx.result, ", ");
        comma = true;

        toString(ctx, function, use);
    }
}

template<typename VmConst>
void toStringBlockEdges(ToStringContext& ctx, BcFunction<VmConst>& function, const BcEdges& edges)
{
    bool comma = false;

    for (const BcBlockEdge& edge : edges)
    {
        if (comma)
            formatAppend(ctx.result, ", ");
        comma = true;

        toString(ctx, function, edge.target);
        formatAppend(ctx.result, " [%s]", getBlockEdgeKindName(edge.kind));
    }
}

template<typename VmConst>
void toStringFunctionHeader(ToStringContext& ctx, BcFunction<VmConst>& function)
{
    if (!function.debugname.empty())
        formatAppend(ctx.result, "; function %s(", function.debugname.c_str());
    else
        formatAppend(ctx.result, "; function(");

    for (int i = 0; i < function.numparams; i++)
    {
        if (i < int(function.locals.size()))
        {
            const DebugLocal& local = function.locals[i];
            formatAppend(ctx.result, "%s%.*s", i == 0 ? "" : ", ", int(local.varname.length()), local.varname.data());
        }
        else
        {
            formatAppend(ctx.result, "%s$arg%d", i == 0 ? "" : ", ", i);
        }
    }

    if (function.numparams != 0 && function.is_vararg)
        formatAppend(ctx.result, ", ...)");
    else if (function.is_vararg)
        formatAppend(ctx.result, "...)");
    else
        formatAppend(ctx.result, ")");

    if (function.linedefined != ~0u)
        formatAppend(ctx.result, " line %u", function.linedefined);

    formatAppend(ctx.result, " maxstacksize: %d upvalues: %d flags: %d", function.maxstacksize, function.nups, function.flags);
}
template<typename VmConst>
void toString(ToStringContext& ctx, BcFunction<VmConst>& function, const BcInst& inst, uint32_t index)
{
    size_t start = ctx.result.size();

    formatAppend(ctx.result, "  %%%u = %s", index, getLuauOpcodeName(inst.op));

    bool comma = false;

    for (const BcOp& op : inst.ops)
    {
        formatAppend(ctx.result, comma ? ", " : " ");
        comma = true;

        toString(ctx, function, op);
    }

    if (ctx.includeDetailColumn && !inst.uses.empty())
    {
        padToColumn(ctx.result, start, kDumpDetailColumn);

        formatAppend(ctx.result, " ; uses: ");
        toStringUses(ctx, function, inst.uses);
    }
}

template<typename VmConst>
void toString(ToStringContext& ctx, BcFunction<VmConst>& function, const BcProj& proj)
{
    toString(ctx, function, proj.op);
    formatAppend(ctx.result, "[%d]", proj.index);
}

template<typename VmConst>
void toString(ToStringContext& ctx, BcFunction<VmConst>& function, const BcPhi& phi, uint32_t index)
{
    size_t start = ctx.result.size();

    formatAppend(ctx.result, "  phi.%u = ", index);

    bool comma = false;

    for (const BcOp& op : phi.ops)
    {
        if (comma)
            formatAppend(ctx.result, ", ");
        comma = true;

        toString(ctx, function, op);

        if (op.kind == BcOpKind::Inst)
        {
            formatAppend(ctx.result, " from ");

            toString(ctx, function, function.instOp(op).block);
        }
    }

    if (ctx.includeDetailColumn && !phi.uses.empty())
    {
        padToColumn(ctx.result, start, kDumpDetailColumn);

        formatAppend(ctx.result, " ; uses: ");
        toStringUses(ctx, function, phi.uses);
    }
}

template<typename VmConst>
void toString(ToStringContext& ctx, BcFunction<VmConst>& function, BcOp op)
{
    switch (op.kind)
    {
    case BcOpKind::None:
        break;
    case BcOpKind::Imm:
        toString(ctx, *function.imm(op));
        break;
    case BcOpKind::Inst:
        formatAppend(ctx.result, "%%%u", op.index);
        break;
    case BcOpKind::Block:
        formatAppend(ctx.result, "bb_%u", op.index);
        break;
    case BcOpKind::Phi:
        formatAppend(ctx.result, "phi.%u", op.index);
        break;
    case BcOpKind::Proj:
        toString(ctx, function, function.projOp(op));
        break;
    case BcOpKind::VmReg:
        formatAppend(ctx.result, "R%d", op.index);
        break;
    case BcOpKind::VmConst:
        formatAppend(ctx.result, "K%d", op.index);

        formatAppend(ctx.result, " (");
        toString(ctx, function, function.constOp(op), false);
        formatAppend(ctx.result, ")");
        break;
    case BcOpKind::VmUpvalue:
        formatAppend(ctx.result, "U%d", op.index);
        break;
    case BcOpKind::VmProto:
        formatAppend(ctx.result, "P%d", op.index);
        break;
    }
}

template<typename VmConst>
void toString(ToStringContext& ctx, BcFunction<VmConst>& function, const BcBlock& block, uint32_t blockIdx)
{
    size_t start = ctx.result.size();

    formatAppend(ctx.result, "bb_%d", blockIdx);

    if (function.entryBlock.index == blockIdx)
        formatAppend(ctx.result, " (entry)");
    else if (function.exitBlock.index == blockIdx)
        formatAppend(ctx.result, " (exit)");

    formatAppend(ctx.result, ":");

    if (ctx.includeDetailColumn && block.startpc != kBlockNoStartPc)
    {
        padToColumn(ctx.result, start, kDumpDetailColumn);
        formatAppend(ctx.result, " ; startpc: %u", block.startpc);
    }

    formatAppend(ctx.result, "\n");

    if (!block.predecessors.empty())
    {
        formatAppend(ctx.result, "; predecessors: ");
        toStringBlockEdges(ctx, function, block.predecessors);
        formatAppend(ctx.result, "\n");
    }

    if (!block.successors.empty())
    {
        formatAppend(ctx.result, "; successors: ");
        toStringBlockEdges(ctx, function, block.successors);
        formatAppend(ctx.result, "\n");
    }

    for (const BcOp& phi : block.phis)
    {
        toString(ctx, function, function.phiOp(phi), phi.index);
        formatAppend(ctx.result, "\n");
    }

    for (const BcOp& op : block.ops)
    {
        toString(ctx, function, *function.inst(op), op.index);
        formatAppend(ctx.result, "\n");
    }
}

template<typename VmConst>
std::string toString(BcFunction<VmConst>& function, bool includeDetailColumn)
{
    std::string result;
    ToStringContext ctx{result, includeDetailColumn};

    toStringFunctionHeader(ctx, function);
    formatAppend(ctx.result, "\n");

    for (uint32_t i = 0; i < function.feedbackSlots.size(); ++i)
    {
        const BcFeedbackSlot& slot = function.feedbackSlots[i];

        if (slot.kind == LFT_CALLTARGET)
        {
            formatAppend(ctx.result, "; feedback slot %u: CALLTARGET %%%u\n", i, slot.callTarget.inst);
        }
        else
        {
            LUAU_ASSERT(!"unknown feedback slot kind");
        }
    }

    std::vector<BcOp> sortedBlocks;
    sortedBlocks.reserve(function.blocks.size());
    for (uint32_t i = 0; i < function.blocks.size(); i++)
    {
        if ((function.blocks[i].flags & BcBlockFlag::Dead) == 0)
            sortedBlocks.push_back(BcOp{BcOpKind::Block, i});
    }

    std::sort(
        sortedBlocks.begin(),
        sortedBlocks.end(),
        [&](BcOp opA, BcOp opB)
        {
            const BcBlock& a = function.blockOp(opA);
            const BcBlock& b = function.blockOp(opB);

            if (a.sortkey == b.sortkey)
                return a.chainkey < b.chainkey;

            return a.sortkey < b.sortkey;
        }
    );

    for (BcOp op : sortedBlocks)
    {
        const BcBlock& block = function.blocks[op.index];

        toString(ctx, function, block, uint32_t(op.index));

        if (op == function.exitBlock)
            continue;

        if (block.ops.empty())
            formatAppend(ctx.result, "  *empty*\n");

        formatAppend(ctx.result, "\n");
    }

    return result;
}

std::string dump(BcFunction<BcVmConst>& function);
std::string dump(BcFunction<TValue*>& function);

} // namespace Bytecode
} // namespace Luau
