// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/BytecodeGraph.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Common.h"
#include "Luau/DenseHash2.h"
#include "Luau/InsertionOrderedMap.h"

#include <algorithm>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

LUAU_FASTFLAG(LuwuClasses)

namespace Luau
{
namespace Bytecode
{

// Luwu: the value each register holds, as a list. Upstream uses a hash table, which costs more to build for the few registers a block touches.
struct RegValues
{
    std::vector<std::pair<Reg, BcOp>> values;

    const BcOp* find(Reg reg) const
    {
        for (const auto& [key, value] : values)
        {
            if (key == reg)
                return &value;
        }

        return nullptr;
    }

    BcOp* find(Reg reg)
    {
        return const_cast<BcOp*>(std::as_const(*this).find(reg));
    }

    BcOp& operator[](Reg reg)
    {
        if (BcOp* value = find(reg))
            return *value;

        values.push_back({reg, BcOp{}});
        return values.back().second;
    }

    void eraseFrom(Reg first)
    {
        values.erase(
            std::remove_if(
                values.begin(),
                values.end(),
                [first](const std::pair<Reg, BcOp>& entry)
                {
                    return entry.first >= first;
                }
            ),
            values.end()
        );
    }
};

template<typename VmConst>
struct BytecodeGraphParser
{
    struct BlockProducers
    {
        RegValues own;
        RegValues cached;
        BcOp multiReturn;
        Reg multiReturnStart;
        int invalidAfter = 255;
        // incomplete phi construction state:
        // - a block is sealed once all its predecessors have been emitted
        // - reads that cross a not-yet-emitted predecessor (a back-edge)
        //   create an operand-less phi in incompletePhis until the block is sealed and the operands can be filled
        // - incomplete phis are filled in with operands that all occupy the same register, after all preds have been emitted
        //
        // this enables loop phis to be created without a separate pass (Braun "Simple and Efficient Construction of Static Single Assignment Form")
        bool sealed = false;
        uint32_t unsealedPreds = 0;
        InsertionOrderedMap<Reg, BcOp> incompletePhis;
    };

    using Producers = std::vector<BlockProducers>;

    BcFunction<VmConst>& func;
    DenseHashMap2<uint32_t, BcOp> blockByPC;
    Producers producers;
    BcOp currentBlock;
    // both are indexed by phi, and hold BcOp{} for a phi that has no entry
    std::vector<BcOp> phiBlock;
    std::vector<BcOp> removedPhiValue;

    BytecodeGraphParser(BcFunction<VmConst>& func)
        : func(func)
    {
    }

    void addSuccessor(BcOp fromOp, BcOp toOp, BcBlockEdgeKind kind)
    {
        BcBlock& from = func.blockOp(fromOp);
        BcBlock& to = func.blockOp(toOp);
        from.successors.push_back({kind, toOp});
        to.predecessors.push_back({kind, fromOp});
    }

    BcOp makeBlock(uint32_t pc)
    {
        BcOp newBlockOp = func.addBlock();
        blockByPC[pc] = newBlockOp;
        BcBlock& newBlock = func.blockOp(newBlockOp);
        // 0 is left for the entry block that addSeparateEntryBlock makes
        newBlock.sortkey = pc == kBlockNoStartPc ? kBlockNoStartPc : pc + 1;
        return newBlockOp;
    }

    bool isJumpTrampoline(uint32_t pc, const Instruction* code, uint32_t codesize)
    {
        uint32_t lastPc = pc + 2;
        return LuauOpcode(LUAU_INSN_OP(code[pc])) == LOP_JUMP && lastPc < codesize && LuauOpcode(LUAU_INSN_OP(code[pc + 1])) == LOP_JUMPX &&
               static_cast<uint32_t>(getJumpTarget(code[pc + 2], pc + 2)) == pc + 1;
    }

    int resolveJumpTarget(const Instruction* code, uint32_t pc)
    {
        int target = getJumpTarget(code[pc], pc);
        if (target >= 0 && LuauOpcode(LUAU_INSN_OP(code[target])) == LOP_JUMPX)
            target = getJumpTarget(code[target], target);
        return target;
    }

    // Luwu: a function that starts with a loop jumps back to its first instruction. This adds an empty entry block before that loop's header.
    // Upstream uses the header itself as the entry block. Such a header has no edge for entering the function and gets no phis for the parameters.
    // allow(similar-code): splitBlockOnOp splits a block at an instruction, and this block has none
    void addSeparateEntryBlock()
    {
        BcOp loopHeader = func.entryBlock;
        func.entryBlock = func.addBlock();
        func.blockOp(func.entryBlock).sortkey = 0;
        addSuccessor(func.entryBlock, loopHeader, BcBlockEdgeKind::Fallthrough);
    }

    size_t rebuildBlocks(const Instruction code[], uint32_t codesize)
    {
        BcOp entryBlock = func.entryBlock = makeBlock(0);
        BcOp exitBlock = func.exitBlock = makeBlock(kBlockNoStartPc);
        uint32_t i = 0;
        BcOp currentBlock = entryBlock;
        size_t instructionCount = 0;
        while (i < codesize)
        {
            if (isJumpTrampoline(i, code, codesize))
            {
                // Execution falls through JUMP +1 into the trampolined op, but JUMPX is not a fallthrough, so add that edge here
                i += getOpLength(LOP_JUMP) + getOpLength(LOP_JUMPX);
                if (blockByPC.contains(i))
                {
                    addSuccessor(currentBlock, blockByPC[i], BcBlockEdgeKind::Fallthrough);
                    currentBlock = blockByPC[i];
                }
                continue;
            }

            Instruction insn = code[i];
            LuauOpcode op = LuauOpcode(LUAU_INSN_OP(insn));
            int target = getJumpTarget(insn, i);
            if (target >= 0 && LuauOpcode(LUAU_INSN_OP(code[target])) == LOP_JUMPX)
                target = getJumpTarget(code[target], target);

            bool needsBlock = target >= 0 && !isFastCall(op) && op != LOP_JUMPX && !isJumpTrampoline(i, code, codesize);
            if (needsBlock)
            {
                if (!blockByPC.contains(target))
                {
                    BcOp newBlockOp = makeBlock(target);
                    if (target < static_cast<int>(i)) // We are jumping back.
                    {
                        // The new block was created in the middle of the existing one.
                        // We need to maintain predecessor/successor relations.
                        uint32_t blockStartPc = target - 1;
                        while (!blockByPC.contains(blockStartPc) && blockStartPc-- != 0)
                            ;
                        LUAU_ASSERT(blockByPC.contains(blockStartPc));
                        BcOp prevBlockOp = blockByPC[blockStartPc];
                        BcBlock& prevBlock = func.blockOp(prevBlockOp);
                        BcBlock& newBlock = func.blockOp(newBlockOp);
                        // Steal successors of the previous block.
                        newBlock.successors = prevBlock.successors;
                        // Now it should only fallsthrough to the new block.
                        prevBlock.successors.clear();
                        addSuccessor(prevBlockOp, newBlockOp, BcBlockEdgeKind::Fallthrough);
                        // Update all successors to have the new block as a predecessor instead of the old one.
                        for (auto& edge : newBlock.successors)
                            for (auto& backEdge : func.blockOp(edge.target).predecessors)
                                if (backEdge.target == prevBlockOp)
                                    backEdge.target = newBlockOp;
                        // A jump back into the block being scanned belongs to the second half of it.
                        if (currentBlock == prevBlockOp)
                            currentBlock = newBlockOp;
                    }
                }
                addSuccessor(currentBlock, blockByPC[target], isLoopJump(op) ? BcBlockEdgeKind::Loop : BcBlockEdgeKind::Branch);
            }
            if (op == LOP_RETURN)
                addSuccessor(currentBlock, exitBlock, BcBlockEdgeKind::Fallthrough);
            i += getOpLength(op);
            if ((needsBlock || (op == LOP_RETURN && i < codesize)) && !blockByPC.contains(i))
                makeBlock(i);

            if (blockByPC.contains(i))
            {
                if (isFallthrough(op, LUAU_INSN_C(insn)))
                    addSuccessor(currentBlock, blockByPC[i], BcBlockEdgeKind::Fallthrough);
                currentBlock = blockByPC[i];
            }
            instructionCount++;
        }

        if (!func.blockOp(entryBlock).predecessors.empty())
            addSeparateEntryBlock();

        return instructionCount;
    }

    BcOp makePhi(BcOp block, Reg reg)
    {
        BcOp phiOp = func.addPhi();
        func.regs[phiOp] = reg;
        func.blockOp(block).phis.push_back(phiOp);
        setPhiEntry(phiBlock, phiOp, block);
        return phiOp;
    }

    static BcOp phiEntry(const std::vector<BcOp>& entries, BcOp phiOp)
    {
        return phiOp.index < entries.size() ? entries[phiOp.index] : BcOp{};
    }

    static void setPhiEntry(std::vector<BcOp>& entries, BcOp phiOp, BcOp value)
    {
        if (phiOp.index >= entries.size())
            entries.resize(phiOp.index + 1);

        entries[phiOp.index] = value;
    }

    std::optional<BcOp> readVariable(BcOp block, Reg reg)
    {
        BlockProducers& bp = producers.at(block.index);
        if (static_cast<int>(reg) > bp.invalidAfter)
            return {};
        if (const BcOp* value = bp.own.find(reg))
            return *value;
        if (const BcOp* value = bp.cached.find(reg))
            return *value;
        if (bp.multiReturn.kind != BcOpKind::None && reg >= bp.multiReturnStart)
        {
            // cache the projection so repeated reads (and phi operands across edges) share identity,
            // which keeps tryRemoveTrivialPhi able to recognize equal operands
            BcOp proj = func.addProj(bp.multiReturn, reg - bp.multiReturnStart);
            bp.cached[reg] = proj;
            return proj;
        }
        return readVariableRecursive(block, reg);
    }

    BcOp readVariableRecursive(BcOp block, Reg reg)
    {
        BlockProducers& bp = producers.at(block.index);
        BcEdges& preds = func.blockOp(block).predecessors;

        if (!bp.sealed)
        {
            // predecessors not all emitted yet, so we create an incomplete phi to fill on seal
            BcOp phiOp = makePhi(block, reg);
            bp.incompletePhis[reg] = phiOp;
            bp.cached[reg] = phiOp;
            return phiOp;
        }

        if (preds.empty())
            return BcOp{BcOpKind::VmReg, reg}; // undefined (entry/unreachable)

        if (preds.size() == 1)
        {
            // No phi needed, as a single-predecessor block can never a loop header so this can only cycle inside a fully-unreachable single-pred loop
            // we cache anyway so if we have a re-entry, we just resolve to undef, rather than recursing forever
            bp.cached[reg] = BcOp{BcOpKind::VmReg, reg};
            BcOp val = readVariable(preds[0].target, reg).value_or(BcOp{BcOpKind::VmReg, reg});
            producers.at(block.index).cached[reg] = val;
            return val;
        }

        // multiple predecessors: create the phi and cache it *before* filling so a back-edge read
        // that recurses back into this block resolves to the phi instead of looping forever
        BcOp phiOp = makePhi(block, reg);
        bp.cached[reg] = phiOp;
        BcOp val = addPhiOperands(reg, phiOp, block);
        producers.at(block.index).cached[reg] = val;
        return val;
    }

    BcOp addPhiOperands(Reg reg, BcOp phiOp, BcOp block)
    {
        LUAU_ASSERT(phiOp.kind == BcOpKind::Phi);

        BcRef<BcPhi> phi = func.phi(phiOp);

        // include every predecessor edge, back-edges included
        for (auto& [_, pred] : func.blockOp(block).predecessors)
        {
            if (std::optional<BcOp> v = readVariable(pred, reg))
            {
                func.addUse(phi, resolveRemovedPhi(*v));
            }
        }
        return tryRemoveTrivialPhi(phiOp);
    }

    BcOp resolveRemovedPhi(BcOp op)
    {
        while (op.kind == BcOpKind::Phi)
        {
            BcOp value = phiEntry(removedPhiValue, op);
            if (value.kind == BcOpKind::None)
                break;
            op = value;
        }
        return op;
    }

    // collapse a phi whose operands (ignoring self-references) are a single distinct value
    // NOTE: a self-referential loop phi left in place would make the serializer's getRegister recurse forever
    BcOp tryRemoveTrivialPhi(BcOp phiOp)
    {
        std::optional<BcOp> trivialValue = std::nullopt;
        for (BcOp op : func.phiOp(phiOp).ops)
        {
            if (op == phiOp || (trivialValue.has_value() && op == *trivialValue))
                continue;

            if (trivialValue.has_value())
                return phiOp; // two distinct values, we cannot eliminate this

            trivialValue = op;
        }

        Reg reg = static_cast<Reg>(func.regs.at(phiOp));
        if (!trivialValue.has_value())
            trivialValue = BcOp{BcOpKind::VmReg, reg}; // unreachable or undefined, so we collapse to an VmReg read

        setPhiEntry(removedPhiValue, phiOp, *trivialValue);

        BcRef<BcPhi> phiRef = func.phi(phiOp);
        std::vector<BcOp> users = std::move(phiRef->uses);

        // we need to now update users to point to the new trivial value
        for (BcOp user : users)
        {
            if (user == phiOp)
                continue;

            BcOps& userOps = (user.kind == BcOpKind::Phi) ? func.phiOp(user).ops : func.instOp(user).ops;
            for (BcOp& op : userOps)
                if (op == phiOp)
                {
                    op = *trivialValue;

                    // re-record the reverse edge on whichever def now owns this operand
                    func.recordUse(*trivialValue, user);
                }
        }

        // remove the collapsed phi from its block
        if (BcOp block = phiEntry(phiBlock, phiOp); block.kind != BcOpKind::None)
        {
            func.blockOp(block).phis.remove(phiOp);
            BlockProducers& bp = producers.at(block.index);
            if (BcOp* cached = bp.cached.find(reg); cached && *cached == phiOp)
                *cached = *trivialValue;
            setPhiEntry(phiBlock, phiOp, BcOp{});
        }

        for (BcOp user : users)
            if (user.kind == BcOpKind::Phi && user != phiOp)
                tryRemoveTrivialPhi(user);

        return *trivialValue;
    }

    void sealBlock(BcOp block)
    {
        BlockProducers& bp = producers.at(block.index);
        if (bp.sealed)
            return;
        // mark sealed first so reads triggered while filling use the normal (non-incomplete) path
        bp.sealed = true;

        InsertionOrderedMap<Reg, BcOp> pending = std::move(bp.incompletePhis);
        bp.incompletePhis.clear();

        for (const auto& [reg, phiOp] : pending)
        {
            BcOp val = addPhiOperands(reg, phiOp, block);
            BlockProducers& cur = producers.at(block.index);
            if (BcOp* cached = cur.cached.find(reg); cached && *cached == phiOp)
                *cached = val;
        }
    }

    void finalizeBlock(BcOp block)
    {
        for (auto& [_, succ] : func.blockOp(block).successors)
        {
            BlockProducers& sp = producers.at(succ.index);
            if (sp.unsealedPreds > 0)
            {
                --sp.unsealedPreds;
                if (sp.unsealedPreds == 0)
                    sealBlock(succ);
            }
        }
    }

    void sealAllRemaining()
    {
        for (uint32_t b = 0; b < func.blocks.size(); b++)
            if (!producers.at(b).sealed)
                sealBlock(BcOp{BcOpKind::Block, b});
    }

    std::vector<BcOp> findProducersUpToTop(BcOp block, Reg reg)
    {
        // We assume it called only for search of var return calls.
        LUAU_ASSERT(block.index < producers.size());
        BlockProducers& blockProducers = producers.at(block.index);
        // So we need to find all producers from reg to blockProducers.multiReturnStart.
        LUAU_ASSERT(blockProducers.multiReturn.kind == BcOpKind::Inst);
        std::vector<BcOp> res;
        res.reserve(blockProducers.multiReturnStart - reg + 1);
        for (; reg < blockProducers.multiReturnStart; reg++)
        {
            auto staticRegOp = readVariable(block, reg);
            LUAU_ASSERT(staticRegOp);
            res.push_back(resolveRemovedPhi(*staticRegOp));
        }
        res.push_back(blockProducers.multiReturn);
        // multireturn is consumed, clean it up
        blockProducers.multiReturn = BcOp{};
        blockProducers.multiReturnStart = 0xFF;
        return res;
    }

    bool isUnreachable(BcOp blockOp)
    {
        if (blockOp == func.entryBlock)
            return false;
        BcBlock& block = func.blockOp(blockOp);
        for (auto [ctrl, pred] : block.predecessors)
        {
            if (ctrl == BcBlockEdgeKind::Loop)
                continue;
            if (!isUnreachable(pred))
                return false;
        }
        return true;
    }

    void addProducer(Reg reg, BcOp op)
    {
        BlockProducers& blockProducers = producers[currentBlock.index];
        blockProducers.own[reg] = op;
        func.regs[op] = reg;
        blockProducers.invalidAfter = std::max(static_cast<int>(reg), blockProducers.invalidAfter);
    }

    void applyCall(BlockProducers& producers, BcOp callOp, Reg targetReg, int nresults)
    {
        producers.own.eraseFrom(targetReg);
        producers.cached.eraseFrom(targetReg);
        if (nresults < 0)
        {
            producers.multiReturn = callOp;
            producers.multiReturnStart = targetReg;
            producers.invalidAfter = 255;
        }
        else
        {
            producers.invalidAfter = static_cast<int>(targetReg) - 1 + nresults;
        }
    }

    void addImmInput(BcRef<BcInst> inst, bool value)
    {
        BcOp op{BcOpKind::Imm, 0};
        func.immediates.push_back({BcImmKind::Boolean});
        func.immediates.back().valueBoolean = value;
        op.index = func.immediates.size() - 1;
        func.addUse(inst, op);
    }

    void addImmInput(BcRef<BcInst> inst, int32_t value)
    {
        BcOp op{BcOpKind::Imm, 0};
        func.immediates.push_back({BcImmKind::Int});
        func.immediates.back().valueInt = value;
        op.index = func.immediates.size() - 1;
        func.addUse(inst, op);
    }

    void addImmInput(BcRef<BcInst> inst, uint32_t value)
    {
        BcOp op{BcOpKind::Imm, 0};
        func.immediates.push_back({BcImmKind::Import});
        func.immediates.back().valueImport = value;
        op.index = func.immediates.size() - 1;
        func.addUse(inst, op);
    }

    void addVmConstInput(BcRef<BcInst> inst, uint32_t idx)
    {
        LUAU_ASSERT(idx < func.constants.size());
        func.addUse(inst, BcOp{BcOpKind::VmConst, idx});
    }

    void addUpvalInput(BcRef<BcInst> inst, uint32_t idx)
    {
        LUAU_ASSERT(idx < func.nups);
        func.addUse(inst, BcOp{BcOpKind::VmUpvalue, idx});
    }

    void addProtoInput(BcRef<BcInst> inst, uint32_t idx)
    {
        func.addUse(inst, BcOp{BcOpKind::VmProto, idx});
    }

    void addVmRegInput(BcRef<BcInst> inst, Reg reg)
    {
        std::optional<BcOp> source = readVariable(currentBlock, reg);
        if (!source && isUnreachable(currentBlock))
        {
            func.addUse(inst, BcOp{BcOpKind::VmReg, reg});
            return;
        }
        LUAU_ASSERT(source);
        func.addUse(inst, resolveRemovedPhi(*source));
    }

    void addJumpInput(BcRef<BcInst> inst, int target)
    {
        LUAU_ASSERT(!isFastCall(inst->op));
        if (target < 0)
        {
            LUAU_ASSERT(inst->op == LOP_LOADB);
            return;
        }
        const BcOp* block = blockByPC.find(target);
        LUAU_ASSERT(block);
        func.addUse(inst, *block);
    }

    void addEmptyInput(BcRef<BcInst> inst)
    {
        func.addUse(inst, BcOp{BcOpKind::None, 0});
    }

    static const uint32_t kMaxCFGBlocks = 1000;

    bool rebuildGraph(const Instruction code[], uint32_t codesize, std::vector<uint32_t>& lines, std::vector<uint32_t>& pcs)
    {
        size_t instructionsCount = rebuildBlocks(code, codesize);
        if (blockByPC.size() > kMaxCFGBlocks)
            return false;

        producers.resize(func.blocks.size());
        pcs.resize(codesize);

        currentBlock = func.entryBlock;

        for (Reg i = 0; i < func.numparams; i++)
            addProducer(i, {BcOpKind::VmReg, i});

        // a block is sealable once all its predecessors are emitted; seed the counts from the CFG
        // (already fully built by rebuildBlocks) and seal blocks with no predecessors immediately
        for (BcBlock& block : func.blocks)
            producers.at(func.getBlockIndex(block)).unsealedPreds = uint32_t(block.predecessors.size());
        for (uint32_t blockIdx = 0; blockIdx < func.blocks.size(); blockIdx++)
            if (producers.at(blockIdx).unsealedPreds == 0)
                sealBlock(BcOp{BcOpKind::Block, blockIdx});

        // Create instructions.
        currentBlock = blockByPC[0];
        if (currentBlock != func.entryBlock)
            finalizeBlock(func.entryBlock);
        func.instructions.reserve(instructionsCount);

        for (uint32_t i = 0; i < codesize;)
        {
            // Unwrap the trampoline before decoding so the trampolined op is parsed from its own instruction word
            if (isJumpTrampoline(i, code, codesize))
            {
                i += getOpLength(LOP_JUMP) + getOpLength(LOP_JUMPX);
                if (blockByPC.contains(i))
                {
                    finalizeBlock(currentBlock);
                    currentBlock = blockByPC[i];
                }
            }

            Instruction insn = code[i];
            LuauOpcode op = LuauOpcode(LUAU_INSN_OP(insn));
            int opLength = getOpLength(op);
            uint32_t aux = (opLength > 1 && i + 1 < codesize) ? code[i + 1] : 0;
            BcOp nodeOp = func.addInst();
            func.blockOp(currentBlock).appendInstruction(nodeOp);
            BcRef<BcInst> node = func.inst(nodeOp);
            node->block = currentBlock;
            if (i < lines.size())
                node->line = lines[i];
            node->op = op;

            pcs[i] = nodeOp.index;

            auto jumpTarget = [&]() -> int
            {
                return resolveJumpTarget(code, i);
            };

            auto parseJump = [&](LuauOpcode op, int jumpTarget) -> void
            {
                node->op = op;
                switch (op)
                {
                case LOP_JUMPXEQKNIL:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addImmInput(node, static_cast<bool>(aux >> 31));
                    addJumpInput(node, jumpTarget);
                    break;

                case LOP_JUMPXEQKB:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addImmInput(node, static_cast<bool>(aux >> 31));
                    addJumpInput(node, jumpTarget);
                    addImmInput(node, static_cast<bool>(aux & 0x1));
                    break;

                case LOP_JUMPXEQKN:
                case LOP_JUMPXEQKS:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addImmInput(node, static_cast<bool>(aux >> 31));
                    addJumpInput(node, jumpTarget);
                    addVmConstInput(node, aux & 0xFFFFFF);
                    break;

                case LOP_JUMPXISA:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addImmInput(node, static_cast<bool>(aux & LBC_JUMPXISA_JUMPIFINSTANCE));
                    addJumpInput(node, jumpTarget);
                    addVmRegInput(node, aux & 0xff);
                    addImmInput(node, static_cast<bool>(aux & LBC_JUMPXISA_CHECKCLASS));
                    break;

                case LOP_JUMPXTYPE:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addImmInput(node, static_cast<bool>(aux >> 31));
                    addJumpInput(node, jumpTarget);
                    addImmInput(node, static_cast<int32_t>(aux & 0xff));
                    break;

                case LOP_JUMPXMATCH:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addImmInput(node, static_cast<bool>(aux >> 31));
                    addJumpInput(node, jumpTarget);
                    addVmRegInput(node, aux & 0xff);
                    break;

                case LOP_JUMPIF:
                case LOP_JUMPIFNOT:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addJumpInput(node, jumpTarget);
                    break;

                case LOP_JUMPIFEQ:
                case LOP_JUMPIFLE:
                case LOP_JUMPIFLT:
                case LOP_JUMPIFNOTEQ:
                case LOP_JUMPIFNOTLE:
                case LOP_JUMPIFNOTLT:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addVmRegInput(node, aux);
                    addJumpInput(node, jumpTarget);
                    break;

                case LOP_FORNPREP:
                case LOP_FORGPREP:
                case LOP_FORGPREP_NEXT:
                case LOP_FORGPREP_INEXT:
                    // for loop prep: A..A+2 carry iterator state for both numeric loops and generalized
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addVmRegInput(node, LUAU_INSN_A(insn) + 1);
                    addVmRegInput(node, LUAU_INSN_A(insn) + 2);
                    addJumpInput(node, jumpTarget);
                    func.regs[nodeOp] = LUAU_INSN_A(insn);
                    for (int offset = 0; offset < 3; ++offset)
                        addProducer(LUAU_INSN_A(insn) + offset, func.addProj(nodeOp, offset));
                    break;

                case LOP_FORNLOOP:
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addVmRegInput(node, LUAU_INSN_A(insn) + 1);
                    addVmRegInput(node, LUAU_INSN_A(insn) + 2);
                    addJumpInput(node, jumpTarget);
                    func.regs[nodeOp] = LUAU_INSN_A(insn);
                    addProducer(LUAU_INSN_A(insn) + 2, func.addProj(nodeOp, 2));
                    break;

                // FORGLOOP updates A+2 for the iterator register and A+3..A+vars for loop variables
                case LOP_FORGLOOP:
                {
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addVmRegInput(node, LUAU_INSN_A(insn) + 1);
                    addVmRegInput(node, LUAU_INSN_A(insn) + 2);
                    addImmInput(node, static_cast<bool>(aux >> 31));
                    int32_t vars = aux & 0xFF;
                    addImmInput(node, vars);
                    addJumpInput(node, jumpTarget);
                    func.regs[nodeOp] = LUAU_INSN_A(insn);
                    for (int offset = 2; offset <= 2 + std::max(vars, 2); ++offset)
                        addProducer(LUAU_INSN_A(insn) + offset, func.addProj(nodeOp, offset));
                    break;
                }

                default:
                    LUAU_UNREACHABLE();
                }
            };
            switch (op)
            {
            case LOP_NOP:
            case LOP_BREAK:
            case LOP_NATIVECALL:
                break;

            case LOP_LOADNIL:
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_LOADB:
                addImmInput(node, static_cast<bool>(LUAU_INSN_B(insn)));
                addJumpInput(node, getJumpTarget(insn, i));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_LOADN:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_D(insn)));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_LOADK:
                addVmConstInput(node, LUAU_INSN_D(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_MOVE:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_GETGLOBAL:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                addVmConstInput(node, aux);
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETGLOBAL:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addImmInput(node, static_cast<uint8_t>(LUAU_INSN_C(insn)));
                addVmConstInput(node, aux);
                break;

            case LOP_GETUPVAL:
                addUpvalInput(node, LUAU_INSN_B(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETUPVAL:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addUpvalInput(node, LUAU_INSN_B(insn));
                break;

            case LOP_CLOSEUPVALS:
                func.addUse(node, BcOp{BcOpKind::VmReg, LUAU_INSN_A(insn)});
                break;

            case LOP_GETIMPORT:
            {
                addVmConstInput(node, LUAU_INSN_D(insn));
                int32_t componentsCount = aux >> 30;
                addImmInput(node, componentsCount);
                for (int32_t i = 0; i < componentsCount; i++)
                    addVmConstInput(node, (aux >> (20 - 10 * i)) & 0x3FF);
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;
            }

            case LOP_GETTABLE:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETTABLE:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                break;

            case LOP_GETUDATAKS:
            case LOP_GETTABLEKS:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                if (op == LOP_GETUDATAKS)
                {
                    addVmConstInput(node, LUAU_INSN_AUX_KV16(aux));
                    addImmInput(node, static_cast<int32_t>(LUAU_INSN_AUX_SLOT(aux)));
                }
                else
                    addVmConstInput(node, aux);
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETUDATAKS:
            case LOP_SETTABLEKS:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                if (op == LOP_SETUDATAKS)
                {
                    addVmConstInput(node, LUAU_INSN_AUX_KV16(aux));
                    addImmInput(node, static_cast<int32_t>(LUAU_INSN_AUX_SLOT(aux)));
                }
                else
                    addVmConstInput(node, aux);
                break;

            case LOP_GETTABLEN:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn) + 1));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETTABLEN:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn) + 1));
                break;

            case LOP_NEWCLOSURE:
                addProtoInput(node, LUAU_INSN_D(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_NAMECALLUDATA:
            case LOP_NAMECALL:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                if (op == LOP_NAMECALLUDATA)
                {
                    addVmConstInput(node, LUAU_INSN_AUX_KV16(aux));
                    addImmInput(node, static_cast<int32_t>(LUAU_INSN_AUX_SLOT(aux)));
                }
                else
                    addVmConstInput(node, aux);
                func.regs[nodeOp] = LUAU_INSN_A(insn);
                addProducer(LUAU_INSN_A(insn), func.addProj(nodeOp, 0));
                addProducer(LUAU_INSN_A(insn) + 1, func.addProj(nodeOp, 1));
                break;

            case LOP_CALL:
            case LOP_CALLFB:
            {
                int nparams = LUAU_INSN_B(insn) - 1;
                int nresults = LUAU_INSN_C(insn) - 1;
                addImmInput(node, static_cast<int32_t>(nparams));
                addImmInput(node, static_cast<int32_t>(nresults));
                if (op == LOP_CALLFB)
                    addImmInput(node, static_cast<int32_t>(aux));

                // Call target.
                addVmRegInput(node, LUAU_INSN_A(insn));
                // Fixed arguments.
                for (int i = 1; i <= nparams; i++)
                    addVmRegInput(node, LUAU_INSN_A(insn) + i);

                if (nparams < 0)
                {
                    // all arguments prepared before call in the same block
                    for (auto& inp : findProducersUpToTop(currentBlock, LUAU_INSN_A(insn) + 1))
                    {
                        func.addUse(node, inp);
                    }
                }

                BlockProducers& blockProducers = producers[currentBlock.index];
                applyCall(blockProducers, nodeOp, LUAU_INSN_A(insn), nresults);

                func.regs[nodeOp] = LUAU_INSN_A(insn);
                for (int i = 0; i < nresults; i++)
                    addProducer(LUAU_INSN_A(insn) + i, func.addProj(nodeOp, i));
                break;
            }

            case LOP_RETURN:
            {
                int nresults = LUAU_INSN_B(insn) - 1;
                addImmInput(node, static_cast<int32_t>(nresults));
                for (int i = 0; i < nresults; i++)
                    addVmRegInput(node, LUAU_INSN_A(insn) + i);
                if (nresults < 0)
                    for (auto& inp : findProducersUpToTop(currentBlock, LUAU_INSN_A(insn)))
                        func.addUse(node, inp);
                if (nresults == 0)
                    func.addUse(node, BcOp{BcOpKind::VmReg, LUAU_INSN_A(insn)});
                break;
            }

            case LOP_TAILCALL:
            {
                int nparams = LUAU_INSN_B(insn) - 1;
                addImmInput(node, static_cast<int32_t>(nparams));

                // Call target.
                addVmRegInput(node, LUAU_INSN_A(insn));
                // Fixed arguments.
                for (int j = 1; j <= nparams; j++)
                    addVmRegInput(node, LUAU_INSN_A(insn) + j);

                if (nparams < 0)
                {
                    // all arguments prepared before call in the same block
                    for (auto& inp : findProducersUpToTop(currentBlock, LUAU_INSN_A(insn) + 1))
                    {
                        func.addUse(node, inp);
                    }
                }
                break;
            }

            case LOP_JUMP:
            {
                addJumpInput(node, jumpTarget());
                break;
            }

            case LOP_JUMPBACK:
                // repeat .. until loops use it for back edge.
                addJumpInput(node, jumpTarget());
                break;

            case LOP_JUMPXEQKNIL:
            case LOP_JUMPXEQKB:
            case LOP_JUMPXEQKN:
            case LOP_JUMPXEQKS:
            case LOP_JUMPXISA:
            case LOP_JUMPXTYPE:
            case LOP_JUMPXMATCH:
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
            case LOP_FORGPREP_NEXT:
            case LOP_FORGPREP_INEXT:
            case LOP_FORGLOOP:
                parseJump(op, jumpTarget());
                break;

            case LOP_INITTRAITS:
                // Luwu Traits (rfcs/classes/traits.md): lays out the frame of the CALL after it from the registers that CALL
                // names, which the graph pipeline can't express yet, so a function using it isn't rebuilt
                return false;

            case LOP_GETTABLEBUNDLE:
            case LOP_SETTABLEBUNDLE:
                // Luwu bundles: not supported by the graph pipeline yet
                return false;

            case LOP_ADD:
            case LOP_SUB:
            case LOP_MUL:
            case LOP_DIV:
            case LOP_MOD:
            case LOP_POW:
            case LOP_AND:
            case LOP_OR:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_ADDK:
            case LOP_SUBK:
            case LOP_MULK:
            case LOP_DIVK:
            case LOP_MODK:
            case LOP_POWK:
            case LOP_ANDK:
            case LOP_ORK:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmConstInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_CONCAT:
            {
                LUAU_ASSERT(LUAU_INSN_B(insn) <= LUAU_INSN_C(insn));
                for (Reg param = LUAU_INSN_B(insn); param <= LUAU_INSN_C(insn); param++)
                    addVmRegInput(node, param);
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;
            }

            case LOP_NOT:
            case LOP_MINUS:
            case LOP_LENGTH:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_NEWTABLE:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_B(insn)));
                addImmInput(node, static_cast<int32_t>(aux));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_DUPTABLE:
                addProducer(LUAU_INSN_A(insn), nodeOp);
                addVmConstInput(node, LUAU_INSN_D(insn));
                break;

            case LOP_SETLIST:
            {
                int count = LUAU_INSN_C(insn) - 1;
                addImmInput(node, static_cast<int32_t>(aux));
                addImmInput(node, static_cast<int32_t>(count));
                addVmRegInput(node, LUAU_INSN_A(insn));
                for (Reg param = 0; param < count; param++)
                    addVmRegInput(node, LUAU_INSN_B(insn) + param);
                if (count < 0)
                    for (auto inp : findProducersUpToTop(currentBlock, LUAU_INSN_B(insn)))
                        func.addUse(node, inp);
                break;
            }

            case LOP_FASTCALL:
                // Note that FASTCALL will read the actual call arguments, such as argument/result registers and counts, from the CALL instruction
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_A(insn)));
                // turn it in BcOp to CALL BcInst&.
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_FASTCALL1:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_A(insn)));
                addVmRegInput(node, LUAU_INSN_B(insn));
                // turn it in BcOp to CALL BcInst&.
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_FASTCALL2:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_A(insn)));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, aux & 0xFF);
                // turn it in BcOp to CALL BcInst&.
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_FASTCALL2K:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_A(insn)));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmConstInput(node, aux);
                // turn it in BcOp to CALL BcInst&.
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_FASTCALL3:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_A(insn)));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, aux & 0xFF);
                addVmRegInput(node, (aux >> 8) & 0xFF);
                // turn it in BcOp to CALL BcInst&.
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_GETVARARGS:
            {
                func.addUse(node, BcOp{BcOpKind::VmReg, LUAU_INSN_A(insn)});
                int count = LUAU_INSN_B(insn) - 1;
                addImmInput(node, static_cast<int32_t>(count));
                func.regs[nodeOp] = LUAU_INSN_A(insn);
                if (count < 0)
                {
                    BlockProducers& blockProducers = producers[currentBlock.index];
                    blockProducers.multiReturn = nodeOp;
                    blockProducers.multiReturnStart = LUAU_INSN_A(insn);
                    blockProducers.invalidAfter = 255;
                }
                else
                    for (int i = 0; i < count; i++)
                        addProducer(LUAU_INSN_A(insn) + i, func.addProj(nodeOp, i));
                break;
            }

            case LOP_DUPCLOSURE:
                addVmConstInput(node, LUAU_INSN_D(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_PREPVARARGS:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_A(insn)));
                break;

            case LOP_LOADKX:
                addVmConstInput(node, aux);
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_JUMPX:
                LUAU_ASSERT(!"Shouldn't parse it directly");
                addJumpInput(node, getJumpTarget(insn, i));
                break;

            case LOP_COVERAGE:
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_E(insn)));
                break;

            case LOP_CAPTURE:
            {
                uint8_t captureType = LUAU_INSN_A(insn);
                addImmInput(node, static_cast<int32_t>(captureType));
                if (captureType == LCT_VAL || captureType == LCT_REF)
                    addVmRegInput(node, LUAU_INSN_B(insn));
                else
                    addUpvalInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;
            }

            case LOP_SUBRK:
            case LOP_DIVRK:
                addVmConstInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_IDIV:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_IDIVK:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmConstInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_CMPPROTO:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addImmInput(node, static_cast<int32_t>(aux));
                addJumpInput(node, jumpTarget());
                break;

            case LOP_CHECKSELFCLASS:
                addVmRegInput(node, LUAU_INSN_A(insn));
                // operand B is a register, or LBC_SELFCLASS_OWNER meaning "take the class from
                // Proto::ownerclass". Only a real register is an input; the sentinel takes its slot as an
                // immediate, and the next immediate records which of the two the slot holds.
                if (LUAU_INSN_B(insn) == LBC_SELFCLASS_OWNER)
                    addImmInput(node, static_cast<int32_t>(LBC_SELFCLASS_OWNER));
                else
                    addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_B(insn) == LBC_SELFCLASS_OWNER ? 1 : 0));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                addVmConstInput(node, aux);
                break;

            case LOP_GETCLOSUREUPVAL:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_GETOBJECTMEMBER:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(aux));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_GETQUALIFIED:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addVmConstInput(node, aux);
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETQUALIFIED:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addVmConstInput(node, aux);
                break;

            case LOP_DECLARETAG:
            {
                uint8_t flags = LUAU_INSN_B(insn);
                addImmInput(node, int32_t(flags));
                // without NEW, the tag is already in A
                if (flags & LBC_DECLARETAG_NEW)
                    addVmConstInput(node, aux);
                else
                    addVmRegInput(node, LUAU_INSN_A(insn));
                if (flags & LBC_DECLARETAG_DEFAULT)
                    addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;
            }

            case LOP_MAKETAG:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_SETOBJECTMEMBER:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(aux));
                break;

            case LOP_SETPOSITIONAL:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_GETPOSITIONAL:
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_APPENDTABLE:
                // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): reads the table and the value, and
                // updates the count in C
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addProducer(LUAU_INSN_C(insn), nodeOp);
                break;

            case LOP_PRESIZETABLE:
                // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): writes no register. The registers above B that
                // the iterator and range forms also read belong to the loop that follows, which reads them too.
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(LUAU_INSN_C(insn)));
                break;

            case LOP_PUSH:
            {
                // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): reads the container and the values, writes
                // no register. Like SETLIST, a multret value list runs up to the stack top.
                int count = LUAU_INSN_C(insn) - 1;
                addImmInput(node, static_cast<int32_t>(count));
                addVmRegInput(node, LUAU_INSN_A(insn));
                for (Reg param = 0; param < count; param++)
                    addVmRegInput(node, LUAU_INSN_B(insn) + param);
                if (count < 0)
                    for (auto inp : findProducersUpToTop(currentBlock, LUAU_INSN_B(insn)))
                        func.addUse(node, inp);
                break;
            }

            case LOP_POP:
                // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): reads the container, writes the target
                addVmRegInput(node, LUAU_INSN_B(insn));
                addProducer(LUAU_INSN_A(insn), nodeOp);
                break;

            case LOP_GLOBDESTRUCTURE:
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmConstInput(node, aux);
                break;

            case LOP_NEWOBJECT:
            {
                // Luwu Classes (rfcs/classes): A is only written. What else is read and written depends on the
                // form in C (see LOP_NEWOBJECT in Bytecode.h).
                Reg base = LUAU_INSN_A(insn);
                int form = LUAU_INSN_C(insn);

                // the APPLY form reads the instance it finishes from A, which the graph pipeline can't express yet, so
                // a function using it isn't rebuilt
                if (form == LBC_NEWOBJECT_APPLY)
                    return false;

                addVmRegInput(node, LUAU_INSN_B(insn));
                addImmInput(node, static_cast<int32_t>(form));
                addImmInput(node, static_cast<int32_t>(aux));

                if (form == LBC_NEWOBJECT_INIT)
                {
                    // lays out the frame of the CALL that follows: `__init` in A + 1 and the instance again in A + 2
                    func.regs[nodeOp] = base;
                    for (uint32_t slot = 0; slot < 3; slot++)
                        addProducer(base + slot, func.addProj(nodeOp, slot));
                }
                else
                {
                    // DEFAULT reads its optional argument table and FIELDS one value per member, from A + 1 up
                    for (uint32_t slot = 1; slot <= aux; slot++)
                        addVmRegInput(node, base + slot);

                    addProducer(base, nodeOp);
                }
                break;
            }

            case LOP_NEWCLASSMEMBER:
                LUAU_ASSERT(FFlag::LuwuClasses);
                // Luwu Classes (rfcs/classes): the constructor reads the same registers as a plain member add, and has no
                // name constant. Its form goes in as an immediate in the name's place.
                if (LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_CONSTRUCTOR)
                {
                    addVmRegInput(node, LUAU_INSN_A(insn));
                    addVmRegInput(node, LUAU_INSN_C(insn));
                    addImmInput(node, int32_t(LBC_NEWCLASSMEMBER_CONSTRUCTOR));
                    break;
                }

                // Luwu Classes (rfcs/classes): the only form that writes a register. It replaces the class constant there
                // with a new class.
                if (LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_NEWCLASS)
                {
                    addVmRegInput(node, LUAU_INSN_C(insn));
                    addImmInput(node, int32_t(LBC_NEWCLASSMEMBER_NEWCLASS));
                    addProducer(LUAU_INSN_A(insn), nodeOp);
                    break;
                }

                // Luwu Traits (rfcs/classes/traits.md): the graph pipeline doesn't support the IMPLEMENTS and TRAITCOPY
                // forms yet, so a function using them isn't rebuilt. They read other operands than a plain member add.
                if (LUAU_INSN_B(insn) != 0)
                    return false;
                addVmRegInput(node, LUAU_INSN_A(insn));
                addVmRegInput(node, LUAU_INSN_C(insn));
                addVmConstInput(node, aux);
                break;

            case LOP_WRAPRESULT:
            case LOP_RESULTGET:
                // Luwu try expressions: a function with protected ranges isn't rebuilt, since the graph has nowhere to
                // keep them
                return false;

            case LOP_OKTEST:
                // Luwu ok operators: the graph pipeline doesn't support OKTEST. A function using `?` isn't rebuilt.
                return false;


            case LOP__COUNT:
                LUAU_UNREACHABLE();
            }

            i += opLength;
            if (blockByPC.contains(i))
            {
                // currentBlock is fully emitted: release it so its successors can seal once all their
                // predecessors are emitted (a loop header seals here, after its back-edge source)
                finalizeBlock(currentBlock);
                currentBlock = blockByPC[i];
            }
        }

        finalizeBlock(currentBlock);
        sealAllRemaining(); // seal any block whose predecessors were never all emitted

        LUAU_ASSERT(noOperandReferencesRemovedPhi());
        return true;
    }

    bool noOperandReferencesRemovedPhi()
    {
        std::unordered_set<BcOp, BcOpHash> livePhis;
        for (const BcBlock& block : func.blocks)
        {
            if (block.flags & BcBlockFlag::Dead)
                continue;
            for (BcOp phiOp : block.phis)
                livePhis.insert(phiOp);
        }

        auto operandsOk = [&](const BcOps& ops)
        {
            for (BcOp op : ops)
                if (op.kind == BcOpKind::Phi && livePhis.count(op) == 0)
                    return false;
            return true;
        };

        for (const BcBlock& block : func.blocks)
        {
            if (block.flags & BcBlockFlag::Dead)
                continue;
            for (BcOp phiOp : block.phis)
            {
                if (!operandsOk(func.phiOp(phiOp).ops))
                    return false;
            }
            for (BcOp instOp : block.ops)
            {
                if (!operandsOk(func.instOp(instOp).ops))
                    return false;
            }
        }
        return true;
    }
};

} // namespace Bytecode
} // namespace Luau
