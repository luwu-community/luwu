// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/RuntimeInliner.h"

#include "Luau/Bytecode.h"
#include "Luau/BytecodeCallInliner.h"
#include "Luau/BytecodeGraph.h"
#include "Luau/BytecodeSlotAllocation.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/BytecodeWire.h"
#include "Luau/Common.h"
#include "Luau/Sccp.h"

#include "BytecodeGraphParser.h"
#include "BytecodeGraphSerializer.h"
#include "RuntimeBytecodeBuilder.h"
#include "TValueVmConstImpl.h"

#include "lclass.h"
#include "ldebug.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"

#include <algorithm>
#include <optional>

LUAU_FASTINTVARIABLE(LuauJitInlineThreshold, 25)
LUAU_FASTINTVARIABLE(LuauJitInlineThresholdMaxBoost, 300)
LUAU_FASTINTVARIABLE(LuauJitInlineSmallFunSize, 128)
LUAU_FASTINTVARIABLE(LuauJitInlineTooLongFunSize, 0xFFFF);
LUAU_FASTFLAGVARIABLE(LuauBytecodeFold)
LUAU_FASTFLAGVARIABLE(LuauBytecodeSlotAlloc)

using namespace Luau::Bytecode;

namespace Luau
{
namespace RuntimeInliner
{

using RuntimeBcFunction = BcFunction<TValue*>;

constexpr uint32_t kUnassignedPC = ~0;

// Luwu: the largest function marked `@[inline(reason)]` that is inlined. The compiler counts a marked function at a third of its size
// against a limit of 256 instructions.
constexpr int kEncouragedInlineMaxSize = 3 * 256;

// Where the code being built came from. Covers the caller and the function being inlined.
struct SourceMap
{
    std::vector<CodeLocation> locations{CodeLocation{}}; // starts with the entry for kNoLocation
    std::vector<InlineSite> sites;
};

// Adds a location for each instruction word of p and returns their indices. The code of p goes to inline site `site`, or to the
// function being built for -1.
std::vector<uint32_t> addLocations(SourceMap& sourceMap, Proto* p, int site)
{
    // p can have functions inlined into it already
    const int firstNestedSite = int(sourceMap.sites.size());
    for (int i = 0; i < p->sizeinlinesites; i++)
    {
        InlineSite nested = p->inlinesites[i];
        nested.parent = nested.parent == -1 ? site : nested.parent + firstNestedSite;
        sourceMap.sites.push_back(nested);
    }

    std::vector<uint32_t> indices(p->sizecode);
    int nextRange = 0;
    InlineRange range{0, -1, -1, 0};
    for (int i = 0; i < p->sizecode; i++)
    {
        while (nextRange < p->sizeinlineranges && p->inlineranges[nextRange].startpc <= i)
            range = p->inlineranges[nextRange++];

        CodeLocation location;
        location.line = luaG_getline(p, i);
        location.site = range.site == -1 ? site : range.site + firstNestedSite;
        location.originsite = range.originsite == -1 ? site : range.originsite + firstNestedSite;
        location.originpc = range.originpc + (i - range.startpc);

        indices[i] = uint32_t(sourceMap.locations.size());
        sourceMap.locations.push_back(location);
    }

    return indices;
}

std::optional<std::pair<RuntimeBcFunction, BcOp>> buildGraphFromProto(
    Proto* p,
    std::vector<uint32_t> locations,
    std::optional<uint32_t> callPc = {}
)
{
    RuntimeBcFunction fn;

    fn.maxstacksize = p->maxstacksize;
    fn.numparams = p->numparams;
    fn.nups = p->nups;
    fn.is_vararg = static_cast<bool>(p->is_vararg);
    fn.flags = p->flags;
    fn.linedefined = p->linedefined;

    uint8_t* typeinfo = p->typeinfo;
    fn.typeInfo = std::string_view(reinterpret_cast<char*>(typeinfo), p->sizetypeinfo);

    fn.constants.resize(p->sizek);
    for (int i = 0; i < p->sizek; i++)
        fn.constants[i] = &p->k[i];

    fn.protos.resize(p->sizep);
    for (int i = 0; i < p->sizep; i++)
        fn.protos[i] = i;

    fn.feedbackSlots.resize(p->feedbackvecsize);
    for (uint32_t i = 0; i < p->feedbackvecsize; ++i)
    {
        FeedbackVectorSlot& runtimeSlot = p->feedbackvec[i];
        BcFeedbackSlot& graphSlot = fn.feedbackSlots[i];

        if (runtimeSlot.kind == FeedbackVectorSlotKind::CALL_TARGET)
        {
            graphSlot.kind = LFT_CALLTARGET;
            graphSlot.callTarget.inst = runtimeSlot.call_target.pc;
        }
        else
        {
            LUAU_ASSERT(!"unknown feedback slot kind");
        }
    }

    std::vector<uint32_t> insnsPC;
    BytecodeGraphParser<TValue*> graphParser(fn);

    Instruction* code = p->code;
    const LuauOpcode callFbOpcode = static_cast<LuauOpcode>(LOP_CALLFB);
    if (!graphParser.rebuildGraph(code, p->sizecode, locations, insnsPC))
        return {};

    for (BcFeedbackSlot& graphSlot : fn.feedbackSlots)
    {
        if (graphSlot.kind == LFT_CALLTARGET)
        {
            if (graphSlot.callTarget.inst == kUnassignedPC)
                continue;

            LUAU_ASSERT(graphSlot.callTarget.inst < uint32_t(insnsPC.size()));
            LUAU_ASSERT(LUAU_INSN_OP(code[graphSlot.callTarget.inst]) == callFbOpcode);
            graphSlot.callTarget.inst = insnsPC[graphSlot.callTarget.inst];
        }
    }

    BcOp callOp;
    if (callPc)
    {
        if (*callPc == kUnassignedPC)
            return {};

        LUAU_ASSERT(*callPc < uint32_t(insnsPC.size()));
        LUAU_ASSERT(LUAU_INSN_OP(code[*callPc]) == callFbOpcode);
        callOp = BcOp{BcOpKind::Inst, insnsPC[*callPc]};
        LUAU_ASSERT(fn.inst(callOp)->op == LOP_CALLFB);
    }

    return {{std::move(fn), callOp}};
}

std::optional<CodeData> emitCode(
    RuntimeBcFunction& graph,
    std::vector<Proto*>& protos,
    const std::vector<CodeLocation>& locations
)
{
    RuntimeBytecodeBuilder bcb(graph.constants, protos);
    bcb.beginFunction(graph.numparams, graph.is_vararg);

    BytecodeGraphSerializer<TValue*> serializer(bcb, graph);
    std::vector<uint32_t> insnsPC = serializer.emitBytecode();

    if (insnsPC.size() == 0)
        return {};

    bcb.foldJumps();

    bool hasLongJumpError = false;
    std::vector<uint32_t> remap = bcb.expandJumps(hasLongJumpError);

    if (hasLongJumpError)
        return {};

    if (remap.size() > 0)
    {
        LUAU_ASSERT(insnsPC.size() <= remap.size());
        for (size_t i = 0; i < insnsPC.size(); i++)
            insnsPC[i] = insnsPC[i] == kUnassignedPC ? kUnassignedPC : remap[insnsPC[i]];
    }

    for (uint32_t i = 0; i < graph.feedbackSlots.size(); ++i)
    {
        BcFeedbackSlot& slot = graph.feedbackSlots[i];
        uint32_t slotId = ~0u;

        if (slot.kind == LFT_CALLTARGET)
        {
            uint32_t pc = kUnassignedPC;

            if (slot.callTarget.inst != kUnassignedPC)
                pc = insnsPC[slot.callTarget.inst];

            slotId = bcb.addCallTargetSlot(pc);
        }
        else
        {
            LUAU_ASSERT(!"unknown feedback slot kind");
        }

        LUAU_ASSERT(slotId == i);
    }

    auto res = bcb.finishAndDumpCode(graph.maxstacksize, graph.nups, locations);

    for (uint32_t i = 0; i < graph.instructions.size(); i++)
    {
        BcInst& insn = graph.instructions[i];
        if (insn.op == LOP_CALLFB && (graph.blockOp(insn.block).flags & BcBlockFlag::Dead) == 0)
        {
            BcCallFB<TValue*> callFB = graph.template as<BcCallFB<TValue*>>(BcOp{BcOpKind::Inst, i});
            if (callFB.FbSlot() >= 0)
            {
                uint32_t fbSlot = static_cast<uint32_t>(callFB.FbSlot());
                if (fbSlot >= res.fbSlotPCs.size())
                    res.fbSlotPCs.resize(fbSlot + 1, kUnassignedPC);

                res.fbSlotPCs[fbSlot] = insnsPC[i];
            }
        }
    }

    return {res};
}

bool runsNatively(Proto* p)
{
    // a breakpoint or disableNativeExecutionForFunction can leave native code unused
    return p->execdata != nullptr && p->codeentry != p->code;
}

// Native code is specialized on the types of arguments and upvalues. Inlining keeps both. The types of locals are left out because
// they name registers and instructions of the original code.
void copyArgumentAndUpvalueTypes(lua_State* L, Proto* p, Proto* original)
{
    if (original->typeinfo == nullptr)
        return;

    LUAU_ASSERT(p->numparams == original->numparams && p->nups == original->nups);

    std::string_view info(reinterpret_cast<const char*>(original->typeinfo), original->sizetypeinfo);
    size_t offset = 0;
    uint32_t functionTypeSize = readVarInt(info.data(), offset);
    uint32_t upvalueCount = readVarInt(info.data(), offset);
    size_t countsSize = offset;
    readVarInt(info.data(), offset); // number of locals

    std::string types(info.substr(0, countsSize));
    types += '\0'; // no locals
    types += info.substr(offset, functionTypeSize + upvalueCount);

    p->typeinfo = luaM_newarray(L, types.size(), uint8_t, p->memcat);
    p->sizetypeinfo = int(types.size());
    memcpy(p->typeinfo, types.data(), types.size());
}

// Returns null when the caller has native code and the new version could not be compiled.
Proto* createInlinedProto(
    lua_State* L,
    Proto* caller,
    Proto* target,
    RuntimeBcFunction& graph,
    CodeData& codeData,
    const std::vector<InlineSite>& sites
)
{
    Proto* p = luaF_newproto(L);

    p->debugname = caller->debugname;
    p->maxstacksize = graph.maxstacksize;
    p->numparams = graph.numparams;
    p->nups = graph.nups;
    p->is_vararg = graph.is_vararg;
    p->flags = graph.flags;
    p->gclist = nullptr;
    p->funid = caller->funid;
    p->userdata = caller->userdata;
    p->source = caller->source;
    p->linedefined = caller->linedefined;
    p->ownerclass = caller->ownerclass;

    p->k = luaM_newarray(L, graph.constants.size(), TValue, L->activememcat);
    p->sizek = int(graph.constants.size());
    for (int i = 0; i < p->sizek; i++)
        p->k[i] = *graph.constants[i];

    p->p = luaM_newarray(L, graph.protos.size(), Proto*, L->activememcat);
    p->sizep = int(graph.protos.size());
    LUAU_ASSERT(p->sizep == (caller->sizep + target->sizep));
    std::copy_n(caller->p, caller->sizep, p->p);
    std::copy_n(target->p, target->sizep, p->p + caller->sizep);

    p->code = luaM_newarray(L, codeData.code.size(), Instruction, L->activememcat);
    p->sizecode = int(codeData.code.size());
    memcpy(p->code, codeData.code.data(), p->sizecode * sizeof(Instruction));
    // one allocation holds the line offset of each instruction and, after padding, the baselines
    const size_t baselinesOffset = (codeData.code.size() + 3) & ~size_t(3);
    const size_t sizelineinfo = baselinesOffset + codeData.baselines.size() * sizeof(int);
    p->lineinfo = luaM_newarray(L, sizelineinfo, uint8_t, L->activememcat);
    p->sizelineinfo = int(sizelineinfo);
    p->linegaplog2 = codeData.linegaplog2;
    p->abslineinfo = reinterpret_cast<int*>(p->lineinfo + baselinesOffset);
    std::copy(codeData.lineOffsets.begin(), codeData.lineOffsets.end(), p->lineinfo);
    std::copy(codeData.baselines.begin(), codeData.baselines.end(), p->abslineinfo);

    p->inlinesites = luaM_newarray(L, sites.size(), InlineSite, L->activememcat);
    p->sizeinlinesites = int(sites.size());
    std::copy(sites.begin(), sites.end(), p->inlinesites);

    p->inlineranges = luaM_newarray(L, codeData.inlineRanges.size(), InlineRange, L->activememcat);
    p->sizeinlineranges = int(codeData.inlineRanges.size());
    std::copy(codeData.inlineRanges.begin(), codeData.inlineRanges.end(), p->inlineranges);

    p->codeentry = p->code;
    p->bytecodeid = caller->bytecodeid;
    p->cost = caller->cost;

    uint32_t feedbackvecsize = caller->feedbackvecsize + target->feedbackvecsize;
    p->feedbackvec = luaM_newarray(L, feedbackvecsize, FeedbackVectorSlot, L->activememcat);
    p->feedbackvecsize = feedbackvecsize;
    std::copy_n(caller->feedbackvec, caller->feedbackvecsize, p->feedbackvec);
    std::copy_n(target->feedbackvec, target->feedbackvecsize, p->feedbackvec + caller->feedbackvecsize);

    LUAU_ASSERT(graph.feedbackSlots.size() == p->feedbackvecsize);
    for (uint32_t i = 0; i < p->feedbackvecsize; ++i)
    {
        BcFeedbackSlot& graphSlot = graph.feedbackSlots[i];
        FeedbackVectorSlot& runtimeSlot = p->feedbackvec[i];

        if (graphSlot.kind == LFT_CALLTARGET)
        {
            LUAU_ASSERT(runtimeSlot.kind == FeedbackVectorSlotKind::CALL_TARGET);
            // fbSlotPCs carries the remapped pc only for slots that survived into the new code
            // slots whose call site was sealed or folded away get kUnassignedPC so the
            // feedback vector never carries a stale pc from a previous code layout
            if (i < codeData.fbSlotPCs.size() && codeData.fbSlotPCs[i] != kUnassignedPC)
                runtimeSlot.call_target.pc = codeData.fbSlotPCs[i];
            else
                runtimeSlot.call_target.pc = kUnassignedPC;
        }
        else
        {
            LUAU_ASSERT(!"unknown feedback slot kind");
        }
    }

    copyArgumentAndUpvalueTypes(L, p, caller);

    if (runsNatively(caller) && !L->global->ecb.compileinlined(L, p))
        return nullptr;

    p->deoptimized = caller;
    caller->optimized = p;
    luaC_objbarrier(L, caller, p);
    L->global->hasinlinedcode = true;

    return p;
}

void sealAllSlots(Instruction* code, uint32_t codesize)
{
    Instruction* codeend = code + codesize;
    for (Instruction* pc = code; pc < codeend;)
    {
        if (LUAU_INSN_OP(*pc) == LOP_CALLFB)
            *(pc + 1) = 0xFFFFFFFF;
        pc += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*pc)));
    }
}

// Extracted from Compiler/src/CostModel.cpp
int computeCost(uint64_t model, std::vector<bool> varsConst)
{
    int cost = int(model & 0x7f);

    // don't apply discounts to what is likely a saturated sum
    if (cost == 0x7f)
        return cost;

    for (size_t i = 0; i < varsConst.size() && i < 7; ++i)
        cost -= int((model >> (i * 8 + 8)) & 0x7f) * static_cast<int>(varsConst[i]);

    return cost;
}

bool isConstOp(RuntimeBcFunction& graph, BcOp op)
{
    if (op.kind == BcOpKind::Inst)
    {
        BcInst& inst = graph.instOp(op);
        switch (inst.op)
        {
        case LOP_LOADB:
        case LOP_LOADNIL:
        case LOP_LOADN:
        case LOP_LOADK:
        case LOP_LOADKX:
            return true;
        case LOP_MOVE:
            return isConstOp(graph, inst.ops[0]);
        default:
            return false;
        }
    }
    return false;
}

bool hasFoldableConstants(const RuntimeBcFunction& func)
{
    for (const BcInst& inst : func.instructions)
    {
        switch (inst.op)
        {
        case LOP_LOADK:
        case LOP_LOADKX:
        case LOP_LOADN:
        case LOP_LOADB:
        case LOP_LOADNIL:
            return true;
        default:
            break;
        }
    }
    return false;
}

bool isEnvDependentOrUsesSelect(Proto* proto, bool crossEnv)
{
    Instruction* codeend = proto->code + proto->sizecode;
    for (Instruction* pc = proto->code; pc < codeend;)
    {
        switch (LUAU_INSN_OP(*pc))
        {
        case LOP_GETIMPORT:
        {
            uint16_t importKIndex = LUAU_INSN_D(*pc);
            LUAU_ASSERT(importKIndex < static_cast<uint16_t>(proto->sizek));
            // if import is unresolved we cannot inline target, because globals can differ in the caller's env.
            if (crossEnv && ttisnil(proto->k + importKIndex))
                return true;
            break;
        }
        case LOP_GETGLOBAL:
        case LOP_SETGLOBAL:
        case LOP_NEWCLOSURE:
        case LOP_DUPCLOSURE:
        {
            if (crossEnv)
                return true;
            break;
        }
        case LOP_FASTCALL1:
        case LOP_FASTCALL2:
        case LOP_FASTCALL2K:
        case LOP_FASTCALL3:
        case LOP_FASTCALL:
        {
            if (LUAU_INSN_A(*pc) == LBF_SELECT_VARARG)
                return true;
            break;
        }
        default:
            break;
        }
        pc += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*pc)));
    }
    return false;
}

bool recordsCoverage(Proto* proto)
{
    Instruction* codeend = proto->code + proto->sizecode;
    for (Instruction* pc = proto->code; pc < codeend;)
    {
        if (LUAU_INSN_OP(*pc) == LOP_COVERAGE)
            return true;
        pc += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*pc)));
    }
    return false;
}

// Whether running this code could check access to a private member by the member's name.
// GETOBJECTMEMBER and SETOBJECTMEMBER don't check: the compiler emits them only where it has proven the access is allowed.
bool accessesMembersByName(Proto* proto)
{
    Instruction* codeend = proto->code + proto->sizecode;
    for (Instruction* pc = proto->code; pc < codeend;)
    {
        switch (LUAU_INSN_OP(*pc))
        {
        // a `for` loop calls the iterator function without a CALL
        case LOP_FORGPREP:
        case LOP_FORGPREP_INEXT:
        case LOP_FORGPREP_NEXT:
        case LOP_FORGLOOP:
        case LOP_GETIMPORT:
        case LOP_GETTABLE:
        case LOP_SETTABLE:
        case LOP_GETTABLEKS:
        case LOP_SETTABLEKS:
        case LOP_GETUDATAKS:
        case LOP_SETUDATAKS:
        case LOP_NAMECALL:
        case LOP_NAMECALLUDATA:
        case LOP_GETQUALIFIED:
        case LOP_SETQUALIFIED:
        case LOP_GETPOSITIONAL:
        case LOP_SETPOSITIONAL:
        // a container's push and pop methods can be private
        case LOP_PUSH:
        case LOP_POP:
        // constructing an object from another one reads the other one's fields by name
        case LOP_CALL:
        case LOP_CALLFB:
        case LOP_TAILCALL:
        case LOP_NEWOBJECT:
            return true;
        default:
            break;
        }
        pc += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*pc)));
    }
    return false;
}

// Luwu proper tail calls: whether `proto` lets a call replace its frame. Inlined code has no frame to replace.
bool makesTailCalls(Proto* proto)
{
    Instruction* codeend = proto->code + proto->sizecode;
    for (Instruction* pc = proto->code; pc < codeend;)
    {
        if (LUAU_INSN_OP(*pc) == LOP_TAILCALL)
            return true;
        pc += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*pc)));
    }
    return false;
}

// Whether `proto` has only instructions that never call a function and never check access to a private member.
// Builtins check access with the rights of the function that called them, and an operator calls one when a metatable has it as
// the metamethod (`__concat = tostring`). An instruction missing from this list counts as one that can.
bool neverChecksAccess(Proto* proto)
{
    Instruction* codeend = proto->code + proto->sizecode;
    for (Instruction* pc = proto->code; pc < codeend;)
    {
        switch (LUAU_INSN_OP(*pc))
        {
        case LOP_NOP:
        case LOP_LOADNIL:
        case LOP_LOADB:
        case LOP_LOADN:
        case LOP_LOADK:
        case LOP_LOADKX:
        case LOP_MOVE:
        case LOP_GETUPVAL:
        case LOP_SETUPVAL:
        case LOP_GETCLOSUREUPVAL:
        case LOP_CLOSEUPVALS:
        case LOP_NEWCLOSURE:
        case LOP_DUPCLOSURE:
        case LOP_CAPTURE:
        case LOP_RETURN:
        case LOP_JUMP:
        case LOP_JUMPBACK:
        case LOP_JUMPX:
        case LOP_JUMPIF:
        case LOP_JUMPIFNOT:
        case LOP_JUMPXEQKNIL:
        case LOP_JUMPXEQKB:
        case LOP_JUMPXEQKN:
        case LOP_JUMPXEQKS:
        case LOP_AND:
        case LOP_ANDK:
        case LOP_OR:
        case LOP_ORK:
        case LOP_NOT:
        case LOP_NEWTABLE:
        case LOP_DUPTABLE:
        case LOP_SETLIST:
        case LOP_FORNPREP:
        case LOP_FORNLOOP:
        case LOP_GETVARARGS:
        case LOP_PREPVARARGS:
        case LOP_CMPPROTO:
        case LOP_CHECKSELFCLASS:
        case LOP_JUMPXISA:
        case LOP_GETOBJECTMEMBER:
        case LOP_SETOBJECTMEMBER:
            break;
        default:
            return false;
        }
        pc += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*pc)));
    }
    return true;
}

// Whether code that `owner` owns can use private members that other code can't
bool ownsPrivateMembers(Class* owner)
{
    // Luwu Traits (rfcs/classes/traits.md): a trait's code can use private members of every class that implements it
    if (owner && owner->istrait)
        return true;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): code can use the private classes nested in every class around it
    for (Class* classdef = owner; classdef; classdef = classdef->outerclass)
    {
        if (classdef->hasprivatemembers)
            return true;
    }

    return false;
}

// Luwu Classes (rfcs/classes): the VM allows private access and const writes based on the class that owns the running
// function. Inlined code runs as part of the caller, so it may be inlined only when the caller's class gives it the same answers.
bool hasSameClassAccessWhenInlined(Closure* caller, Proto* targetProto)
{
    Class* callerClass = caller->l.p->ownerclass;
    Class* targetClass = targetProto->ownerclass;

    // a class's `__init` may write const fields, and the functions it calls may not
    if (callerClass && luaR_closureisinit(callerClass, caller))
        return false;

    // the inlined code would get the caller's rights
    if (callerClass != targetClass && ownsPrivateMembers(callerClass) && !neverChecksAccess(targetProto))
        return false;

    if (callerClass == targetClass)
        return true;

    for (Class* owner : {callerClass, targetClass})
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait's code can use private members of every class that implements it
        if (owner && owner->istrait && accessesMembersByName(targetProto))
            return false;

        // Luwu Nested Declarations (rfcs/nested-declarations.md): code can use the private classes nested in every class around it
        for (Class* classdef = owner; classdef; classdef = classdef->outerclass)
        {
            // a private constructor checks which class the constructing function belongs to
            if (luaR_hasprivateconstructor(classdef))
                return false;

            if (classdef->hasprivatemembers && accessesMembersByName(targetProto))
                return false;
        }
    }

    return true;
}

// Luwu Classes (rfcs/classes): a method starts by checking that `self` is an object of the class that owns the running function.
// Inlined into a function another class owns, or none, the check has to name the method's class, so it is loaded from a constant.
// `classConstant` must outlive the graph.
bool loadClassForSelfChecks(RuntimeBcFunction& target, TValue* classConstant)
{
    std::vector<BcOp> checks;
    for (uint32_t i = 0; i < target.instructions.size(); ++i)
    {
        const BcInst& inst = target.instructions[i];
        if (inst.op == LOP_CHECKSELFCLASS && target.immOp(inst.ops[BcCheckSelfClass<TValue*>::kUsesOwner]).valueInt != 0)
            checks.push_back(BcOp{BcOpKind::Inst, i});
    }

    if (checks.empty())
        return true;

    if (target.maxstacksize >= kMaxInlinerCombinedStackSize)
        return false;

    BcOp constant = target.addConst(classConstant);
    Reg classReg = target.maxstacksize++;

    for (BcOp check : checks)
    {
        BcLoadKX<TValue*> load = BcLoadKX<TValue*>::create(target);
        load.setConstant(constant);
        load.setOutReg(classReg);
        load.insertBefore(target.inst(check));

        BcCheckSelfClass<TValue*> selfCheck = target.as<BcCheckSelfClass<TValue*>>(check);
        selfCheck.setClass(load.op());
        selfCheck.setUsesOwner(0);
    }

    return true;
}

Proto* onInlineFunction(lua_State* L, Closure* caller, Closure* target, uint32_t pc)
{
    LUAU_ASSERT(!caller->isC && !target->isC);

    Proto* callerProto = caller->l.p;
    Proto* targetProto = target->l.p;

    // Checking if a caller was optimized already.
    if (callerProto->optimized != nullptr)
        return nullptr;

    if ((targetProto->flags & (LPF_INLINABLE | LPF_INLINABLE_WITH_UPVALUES)) == 0)
        return nullptr;

    // Luwu try expressions: rebuilding either function's bytecode would lose its protected ranges
    if (callerProto->tryranges || targetProto->tryranges)
        return nullptr;

    // Luwu Classes (rfcs/classes): only the VM calls a class's constructor. Its frame isn't shown.
    if (targetProto->flags & LPF_VM_INTERNAL)
        return nullptr;

    // recursive inlining is not supported yet.
    if (targetProto->funid == callerProto->funid)
        return nullptr;

    if (caller->env->safeenv == 0 || target->env->safeenv == 0)
        return nullptr;

    // pick the latest optimized version for inlining
    while (targetProto->optimized != nullptr)
        targetProto = targetProto->optimized;

    // Luwu: a function that has had a breakpoint has LOP_BREAK in its code, which the graph parser can't read. Upstream records
    // this in Proto::execflags, which Luwu doesn't have.
    if (callerProto->debuginsn != nullptr || targetProto->debuginsn != nullptr)
        return nullptr;

    // The inlined version runs the way the caller does. Interpreting a native target there would be slower than calling it, and a
    // native caller needs a host that lets its new version be compiled.
    if (runsNatively(callerProto) ? L->global->ecb.compileinlined == nullptr : runsNatively(targetProto))
        return nullptr;

    // Luwu: lua_getcoverage reads the counts from the original code and would miss what a copy counts. Upstream inlines these functions.
    if (recordsCoverage(callerProto) || recordsCoverage(targetProto))
        return nullptr;

    if (makesTailCalls(callerProto) || makesTailCalls(targetProto))
        return nullptr;

    if (!hasSameClassAccessWhenInlined(caller, targetProto))
        return nullptr;

    if (isEnvDependentOrUsesSelect(targetProto, caller->env != target->env))
        return nullptr;

    if (callerProto->sizecode > FInt::LuauJitInlineTooLongFunSize || targetProto->sizecode > FInt::LuauJitInlineTooLongFunSize)
        return nullptr;

    const bool encouraged = (targetProto->flags & LPF_INLINE_ENCOURAGED) != 0;
    if (encouraged && targetProto->sizecode > kEncouragedInlineMaxSize)
        return nullptr;

    const bool needsCostCheck = !encouraged && targetProto->sizecode > FInt::LuauJitInlineSmallFunSize;

    // the compiler computes no cost for a function that reads upvalues
    if (needsCostCheck && (targetProto->flags & LPF_INLINABLE_WITH_UPVALUES) != 0)
        return nullptr;

    SourceMap sourceMap;
    auto callerGraph = buildGraphFromProto(callerProto, addLocations(sourceMap, callerProto, -1), pc);
    if (!callerGraph)
        return nullptr;

    if (needsCostCheck && targetProto->cost != 0)
    {
        // Can we calculate constness of arguments before building a caller's graph?
        std::vector<bool> params;
        int baselineCost = computeCost(targetProto->cost, params) + 3;
        BcCallFB<TValue*> call = callerGraph->first.template as<BcCallFB<TValue*>>(callerGraph->second);
        for (BcOp arg : call.params())
        {
            if (params.size() == 7)
                break;
            params.push_back(isConstOp(callerGraph->first, arg));
        }
        int inlinedCost = computeCost(targetProto->cost, params);
        int inlineProfit = (inlinedCost == 0) ? FInt::LuauJitInlineThresholdMaxBoost
                                              : std::min<int>(FInt::LuauJitInlineThresholdMaxBoost, 100 * baselineCost / inlinedCost);
        int threshold = FInt::LuauJitInlineThreshold * inlineProfit / 100;
        if (inlinedCost > threshold)
        {
            return nullptr;
        }
    }

    const CodeLocation callLocation = sourceMap.locations[callerGraph->first.instOp(callerGraph->second).line];
    const int targetSite = int(sourceMap.sites.size());
    sourceMap.sites.push_back({targetProto, callLocation.line, callLocation.site});

    auto targetGraph = buildGraphFromProto(targetProto, addLocations(sourceMap, targetProto, targetSite));

    if (!targetGraph)
        return nullptr;

    // the graph points at this constant until createInlinedProto copies it
    TValue classConstant;
    if (targetProto->ownerclass && targetProto->ownerclass != callerProto->ownerclass)
    {
        setclassvalue(L, &classConstant, targetProto->ownerclass);
        if (!loadClassForSelfChecks(targetGraph->first, &classConstant))
            return nullptr;
    }

    if (!inlineCall(callerGraph->first, targetGraph->first, callerGraph->second, targetProto->funid))
        return nullptr;

    // impl must outlive emitCode and createInlinedProto
    std::optional<TValueVmConstImpl> impl;
    if (FFlag::LuauBytecodeFold && hasFoldableConstants(callerGraph->first))
    {
        impl.emplace(L, callerGraph->first);
        foldConstants(callerGraph->first, *impl);
    }

    if (FFlag::LuauBytecodeSlotAlloc)
        allocateBytecodeSlots(callerGraph->first);

    std::vector<Proto*> protos;
    protos.resize(callerProto->sizep + targetProto->sizep);
    std::copy_n(callerProto->p, callerProto->sizep, protos.data());
    std::copy_n(targetProto->p, targetProto->sizep, protos.data() + callerProto->sizep);

    if (std::optional<CodeData> codeData = emitCode(callerGraph->first, protos, sourceMap.locations))
    {
        createInlinedProto(L, callerProto, targetProto, callerGraph->first, *codeData, sourceMap.sites);
    }

    // To prevent triggering of optimizations in already optimized proto sealing all feedback slots.
    // All hit info was copied to the optimized version and new optimizations will happen there.
    sealAllSlots(callerProto->code, callerProto->sizecode);

    return nullptr;
}

void setup(lua_State* L)
{
    L->global->ecb.inlinefunction = onInlineFunction;
}

void disable(lua_State* L)
{
    L->global->ecb.inlinefunction = nullptr;
}

} // namespace RuntimeInliner
} // namespace Luau
