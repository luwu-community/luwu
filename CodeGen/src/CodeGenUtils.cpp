// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "CodeGenUtils.h"

#include "lvm.h"

#include "lbuiltins.h"
#include "lbytecode.h"
#include "lclass.h"
#include "ldebug.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lnumutils.h"
#include "lstate.h"
#include "lstring.h"
#include "ltag.h"
#include "ltable.h"
#include "ludata.h"
#include "lvector.h"

#include <string.h>

LUAU_FASTFLAG(LuauDirectFieldGet)
LUAU_FASTFLAG(LuauCIProto)
LUAU_FASTFLAG(LuauPromoteProto)
LUAU_FASTFLAG(LuwuClasses)

// All external function calls that can cause stack realloc or Lua calls have to be wrapped in VM_PROTECT
// This makes sure that we save the pc (in case the Lua call needs to generate a backtrace) before the call,
// and restores the stack pointer after in case stack gets reallocated
// Should only be used on the slow paths.
#define VM_PROTECT(x) \
    { \
        L->ci->savedpc = pc; \
        { \
            x; \
        }; \
        base = L->base; \
    }

// Some external functions can cause an error, but never reallocate the stack; for these, VM_PROTECT_PC() is
// a cheaper version of VM_PROTECT that can be called before the external call.
#define VM_PROTECT_PC() L->ci->savedpc = pc

#define VM_REG(i) (LUAU_ASSERT(unsigned(i) < unsigned(L->top - base)), &base[i])
#define VM_KV(i) (LUAU_ASSERT(unsigned(i) < unsigned((FFlag::LuauCIProto ? L->ci->p : cl->l.p)->sizek)), &k[i])
#define VM_UV(i) (LUAU_ASSERT(unsigned(i) < unsigned(cl->nupvalues)), &cl->l.uprefs[i])

#define VM_PATCH_C(pc, slot) *const_cast<Instruction*>(pc) = ((uint8_t(slot) << 24) | (0x00ffffffu & *(pc)))
#define VM_PATCH_E(pc, slot) *const_cast<Instruction*>(pc) = ((uint32_t(slot) << 8) | (0x000000ffu & *(pc)))

// Luwu Classes (rfcs/classes): caches a member offset in operand C, as the interpreter's
// VM_PATCH_MEMBER_SLOT does (see LUAR_MAX_CACHED_MEMBER_SLOT).
static void patchCachedMemberSlot(const Instruction* pc, uint32_t offset)
{
    if (offset <= LUAR_MAX_CACHED_MEMBER_SLOT)
        VM_PATCH_C(pc, offset);
}

#define VM_INTERRUPT() \
    { \
        if (LUAU_UNLIKELY(!!L->global->cb.interrupt)) \
        { /* the interrupt hook is called right before we advance pc */ \
            VM_PROTECT(L->ci->savedpc++; luaD_callinterrupt(L)); \
            if (L->status != 0) \
            { \
                L->ci->savedpc--; \
                return NULL; \
            } \
        } \
    }

namespace Luau
{
namespace CodeGen
{

void barrierTag(lua_State* L, uint64_t value, int extra, int tag)
{
    TValue v;
    memcpy(&v.value, &value, sizeof(value));
    v.extra[0] = extra;
    v.tt = tag;
    luaC_barriertag(L, &v);
}

bool forgLoopTableIter(lua_State* L, LuaTable* h, int index, TValue* ra)
{
    int sizearray = h->sizearray;

    // first we advance index through the array portion
    while (unsigned(index) < unsigned(sizearray))
    {
        TValue* e = &h->array[index];

        if (!ttisnil(e))
        {
            setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(index + 1)), LU_TAG_ITERATOR);
            setnvalue(ra + 3, double(index + 1));
            setobj2s(L, ra + 4, e);

            return true;
        }

        index++;
    }

    int sizenode = 1 << h->lsizenode;

    // then we advance index through the hash portion
    while (unsigned(index - h->sizearray) < unsigned(sizenode))
    {
        LuaNode* n = &h->node[index - sizearray];

        if (!ttisnil(gval(n)))
        {
            setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(index + 1)), LU_TAG_ITERATOR);
            getnodekey(L, ra + 3, n);
            setobj(L, ra + 4, gval(n));

            return true;
        }

        index++;
    }

    return false;
}

bool forgLoopNodeIter(lua_State* L, LuaTable* h, int index, TValue* ra)
{
    int sizearray = h->sizearray;
    int sizenode = 1 << h->lsizenode;

    // then we advance index through the hash portion
    while (unsigned(index - sizearray) < unsigned(sizenode))
    {
        LuaNode* n = &h->node[index - sizearray];

        if (!ttisnil(gval(n)))
        {
            setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(index + 1)), LU_TAG_ITERATOR);
            getnodekey(L, ra + 3, n);
            setobj(L, ra + 4, gval(n));

            return true;
        }

        index++;
    }

    return false;
}

// One step of a loop over a builtin container: 1 to repeat, 0 at the end
static int forgLoopCollection(lua_State* L, TValue* ra, int aux)
{
    return luaR_collectionnext(L, ra, aux) ? 1 : 0;
}

/*
 * Luwu collections: runs the fast method (luaR_FastMethod) of the NAMECALL at `pcpos` on `object`, for INVOKE_FAST_METHOD.
 * The arguments start at `ra + 2` and the results go to `ra`; missing ones up to `nresults` become nil. Returns how many
 * the method gave, or -1 when the NAMECALL's cached member has no fast method or the method bails. Then native code
 * makes the call, and the fallback it misses into caches the member for the next time.
 */
int invokeFastMethod(lua_State* L, LuauObject* object, uint32_t pcpos, int ra, int nargs, int nresults)
{
    const LuauClass* classdef = object->lclass;
    if (!classdef->fastmethods)
        return -1;

    const Proto* proto = clvalue(L->ci->func)->l.p;
    const Instruction* pc = proto->code + pcpos;
    LUAU_ASSERT(LUAU_INSN_OP(*pc) == LOP_NAMECALL);
    uint8_t slot = LUAU_INSN_C(*pc);
    uint32_t nameconstant = pc[1];
    // the interpreter's NAMECALL takes only a slot objects read, and a private member makes the call that checks access
    bool cached = slot < classdef->numberofobjectmembers && classdef->offsettomember[slot] == tsvalue(&proto->k[nameconstant]);
    if (!cached || !classdef->fastmethods[slot] || (classdef->memberflags[slot] & LBC_CLASSMEMBER_PRIVATE))
        return -1;

    StkId res = L->base + ra;
    int n = classdef->fastmethods[slot](L, object, res, res + 2, nargs);
    if (n < 0)
        return -1;

    for (int i = n; i < nresults; i++)
        setnilvalue(res + i);
    return n;
}

int forgLoopNonTableFallback(lua_State* L, int insnA, int aux)
{
    TValue* base = L->base;
    TValue* ra = VM_REG(insnA);

    // Luwu collections: a builtin container's loop (luaR_collectionprep), stepped without a call
    if (LUAU_UNLIKELY(ttisboolean(ra)))
        return forgLoopCollection(L, ra, aux);

    // note: it's safe to push arguments past top for complicated reasons (see lvmexecute.cpp)
    setobj2s(L, ra + 3 + 2, ra + 2);
    setobj2s(L, ra + 3 + 1, ra + 1);
    setobj2s(L, ra + 3, ra);

    L->top = ra + 3 + 3; // func + 2 args (state and index)
    LUAU_ASSERT(L->top <= L->stack_last);

    if (luaD_performcally(L, ra + 3, uint8_t(aux)))
        return -1; // yield/break, caller must exit native execution

    L->top = L->ci->top;

    // recompute ra since stack might have been reallocated
    base = L->base;
    ra = VM_REG(insnA);

    // copy first variable back into the iteration index
    setobj2s(L, ra + 2, ra + 3);

    return ttisnil(ra + 3) ? 0 : 1;
}

bool forgLoopNonTableFallback_DEPRECATED(lua_State* L, int insnA, int aux)
{
    TValue* base = L->base;
    TValue* ra = VM_REG(insnA);

    // Luwu collections: a builtin container's loop (luaR_collectionprep), stepped without a call
    if (LUAU_UNLIKELY(ttisboolean(ra)))
        return forgLoopCollection(L, ra, aux);

    // note: it's safe to push arguments past top for complicated reasons (see lvmexecute.cpp)
    setobj2s(L, ra + 3 + 2, ra + 2);
    setobj2s(L, ra + 3 + 1, ra + 1);
    setobj2s(L, ra + 3, ra);

    L->top = ra + 3 + 3; // func + 2 args (state and index)
    LUAU_ASSERT(L->top <= L->stack_last);

    luaD_call(L, ra + 3, uint8_t(aux));
    L->top = L->ci->top;

    // recompute ra since stack might have been reallocated
    base = L->base;
    ra = VM_REG(insnA);

    // copy first variable back into the iteration index
    setobj2s(L, ra + 2, ra + 3);

    return !ttisnil(ra + 3);
}

void forgPrepXnextFallback(lua_State* L, TValue* ra, int pc)
{
    if (!ttisfunction(ra))
    {
        if (FFlag::LuauCIProto)
            L->ci->savedpc = L->ci->p->code + pc;
        else
        {
            Closure* cl = clvalue(L->ci->func);
            L->ci->savedpc = cl->l.p->code + pc;
        }

        luaG_typeerror(L, ra, "iterate over");
    }
}

Closure* callProlog(lua_State* L, TValue* ra, StkId argtop, int nresults)
{
    // slow-path: not a function call
    if (LUAU_UNLIKELY(!ttisfunction(ra)))
    {
        argtop += luaV_tryfuncTM(L, ra, argtop); // __call adds an extra self
    }

    Closure* ccl = clvalue(ra);

    CallInfo* ci = incr_ci(L);
    if (FFlag::LuauCIProto)
        ci->p = getproto(ccl);
    ci->func = ra;
    ci->base = ra + 1;
    ci->top = argtop + ccl->stacksize; // note: technically UB since we haven't reallocated the stack yet
    ci->savedpc = NULL;
    ci->flags = 0;
    ci->nresults = nresults;

    L->base = ci->base;
    L->top = argtop;

    // note: this reallocs stack, but we don't need to VM_PROTECT this
    // this is because we're going to modify base/savedpc manually anyhow
    // crucially, we can't use ra/argtop after this line
    luaD_checkstackfornewci(L, ccl->stacksize);

    return ccl;
}

void callEpilogC(lua_State* L, int nresults, int n)
{
    // ci is our callinfo, cip is our parent
    CallInfo* ci = L->ci;
    CallInfo* cip = ci - 1;

    // copy return values into parent stack (but only up to nresults!), fill the rest with nil
    // note: in MULTRET context nresults starts as -1 so i != 0 condition never activates intentionally
    StkId res = ci->func;
    StkId vali = L->top - n;
    StkId valend = L->top;

    int i;
    for (i = nresults; i != 0 && vali < valend; i--)
        setobj2s(L, res++, vali++);
    while (i-- > 0)
        setnilvalue(res++);

    // pop the stack frame
    L->ci = cip;
    L->base = cip->base;
    L->top = (nresults == LUA_MULTRET) ? res : cip->top;
}

Udata* newUserdata(lua_State* L, size_t s, int tag)
{
    Udata* u = luaU_newudata(L, s, tag);

    if (LuaTable* h = L->global->udatamt[tag])
    {
        // currently, we always allocate unmarked objects, so forward barrier can be skipped
        LUAU_ASSERT(!isblack(obj2gco(u)));

        u->metatable = h;
    }

    return u;
}

LuauVector* newVector(lua_State* L, double x, double y, double z)
{
    return luaVec_newvector(L, x, y, z, 0.0);
}

void getImport(lua_State* L, StkId res, unsigned id, unsigned pc)
{
    if (FFlag::LuauCIProto)
    {
        Proto* p = L->ci->p;
        L->ci->savedpc = p->code + pc;

        luaV_getimport(L, clvalue(L->ci->func)->env, p->k, res, id, /*propagatenil*/ false);
    }
    else
    {
        Closure* cl = clvalue(L->ci->func);
        L->ci->savedpc = cl->l.p->code + pc;

        luaV_getimport(L, cl->env, cl->l.p->k, res, id, /*propagatenil*/ false);
    }
}

// Extracted as-is from lvmexecute.cpp with the exception of control flow (reentry) and removed interrupts/savedpc
Closure* callFallback(lua_State* L, StkId ra, StkId argtop, int nresults)
{
    // slow-path: not a function call
    if (LUAU_UNLIKELY(!ttisfunction(ra)))
    {
        argtop += luaV_tryfuncTM(L, ra, argtop); // __call adds an extra self
    }

    Closure* ccl = clvalue(ra);

    CallInfo* ci = incr_ci(L);
    if (FFlag::LuauCIProto)
        ci->p = getproto(ccl);
    ci->func = ra;
    ci->base = ra + 1;
    ci->top = argtop + ccl->stacksize; // note: technically UB since we haven't reallocated the stack yet
    ci->savedpc = NULL;
    ci->flags = 0;
    ci->nresults = nresults;

    L->base = ci->base;
    L->top = argtop;

    // note: this reallocs stack, but we don't need to VM_PROTECT this
    // this is because we're going to modify base/savedpc manually anyhow
    // crucially, we can't use ra/argtop after this line
    luaD_checkstackfornewci(L, ccl->stacksize);

    LUAU_ASSERT(ci->top <= L->stack_last);

    if (!ccl->isC)
    {
        Proto* p = ccl->l.p;

        // fill unused parameters with nil
        StkId argi = L->top;
        StkId argend = L->base + p->numparams;
        while (argi < argend)
            setnilvalue(argi++); // complete missing arguments
        L->top = p->is_vararg ? argi : ci->top;

        // keep executing new function
        ci->savedpc = p->code;

        if (LUAU_LIKELY(p->exectarget != 0))
            ci->flags = LUA_CALLINFO_NATIVE;

        return ccl;
    }
    else
    {
        int n = luaD_callcfunction(L, ccl);

        // yield or error
        if (n < 0)
        {
            luaD_checkraised(L, n);
            return (Closure*)CALL_FALLBACK_YIELD;
        }

        // ci is our callinfo, cip is our parent
        CallInfo* ci = L->ci;
        CallInfo* cip = ci - 1;

        // copy return values into parent stack (but only up to nresults!), fill the rest with nil
        // note: in MULTRET context nresults starts as -1 so i != 0 condition never activates intentionally
        StkId res = ci->func;
        StkId vali = L->top - n;
        StkId valend = L->top;

        int i;
        for (i = nresults; i != 0 && vali < valend; i--)
            setobj2s(L, res++, vali++);
        while (i-- > 0)
            setnilvalue(res++);

        // pop the stack frame
        L->ci = cip;
        L->base = cip->base;
        L->top = (nresults == LUA_MULTRET) ? res : cip->top;

        // keep executing current function
        return NULL;
    }
}

Closure* tailcallFallback(lua_State* L, StkId ra, StkId argtop)
{
    L->top = argtop;

    // slow-path: not a function call
    if (LUAU_UNLIKELY(!ttisfunction(ra)))
    {
        ptrdiff_t raOffset = savestack(L, ra);
        luaV_tryfuncTM(L, ra, argtop);
        ra = restorestack(L, raOffset);
        argtop = L->top;
    }

    Closure* ccl = clvalue(ra);

    if (!ccl->isC)
    {
        // Grow the stack before the frame changes: running out of memory here must leave the caller's frame whole.
        // The shift below only moves values down: room past argtop is also room past the callee's top.
        ptrdiff_t raOffset = savestack(L, ra);
        ptrdiff_t argtopOffset = savestack(L, argtop);
        luaD_checkstack(L, ccl->stacksize);
        ra = restorestack(L, raOffset);
        argtop = restorestack(L, argtopOffset);

        // Close open upvalues in the current frame before reusing it
        luaF_close(L, L->base);

        CallInfo* ci = L->ci;
        ci->tailp = FFlag::LuauCIProto ? ci->p : clvalue(ci->func)->l.p;
        ci->tailsavedpc = ci->savedpc;

        // Shift closure and arguments down to ci->func
        StkId dst = ci->func;
        StkId src = ra;
        while (src < argtop)
            setobj2s(L, dst++, src++);
        argtop = dst;

        ci->base = ci->func + 1;

        L->base = ci->base;
        L->top = argtop;
        ci->top = L->top + ccl->stacksize;
        Proto* p = ccl->l.p;

        if (FFlag::LuauCIProto)
            ci->p = p;

        ci->flags |= LUA_CALLINFO_TAIL;
        if (LUAU_LIKELY(p->exectarget != 0))
            ci->flags |= LUA_CALLINFO_NATIVE;
        else
            ci->flags &= ~LUA_CALLINFO_NATIVE;

        // fill unused parameters with nil
        StkId argi = L->top;
        StkId argend = L->base + p->numparams;
        while (argi < argend)
            setnilvalue(argi++); // complete missing arguments
        L->top = p->is_vararg ? argi : ci->top;

        ci->savedpc = p->code;

        return ccl;
    }
    else
    {
        // For C callees, push a temporary CallInfo frame
        CallInfo* ci = incr_ci(L);
        if (FFlag::LuauCIProto)
            ci->p = nullptr;
        ci->func = ra;
        ci->base = ra + 1;
        ci->top = argtop + ccl->stacksize;
        ci->savedpc = NULL;
        ci->flags = 0;
        ci->nresults = LUA_MULTRET;

        L->base = ci->base;
        L->top = argtop;

        luaD_checkstackfornewci(L, ccl->stacksize);

        lua_CFunction func = ccl->c.f;
        int n = func(L);

        // yield or error
        if (n < 0)
        {
            luaD_checkraised(L, n);
            return (Closure*)CALL_FALLBACK_YIELD;
        }

        // ci is our callinfo, cip is our parent
        CallInfo* cci = L->ci;
        CallInfo* cip = cci - 1;

        // copy return values into parent stack, updating top
        StkId res = cci->func;
        StkId vali = L->top - n;
        StkId valend = L->top;

        while (vali < valend)
            setobj2s(L, res++, vali++);

        // pop the C stack frame
        L->ci = cip;
        L->base = cip->base;
        L->top = res;

        // continue in caller: native code falls through to landing RETURN
        return NULL;
    }
}

// Counts a native call towards runtime inlining, like LOP_CALLFB does in the interpreter. Native code has already moved savedpc past
// the call. The word before savedpc is the call's feedback slot.
static void recordCallHit(lua_State* L, const TValue* callee)
{
    Instruction* slot = const_cast<Instruction*>(L->ci->savedpc) - 1;
    LUAU_ASSERT(LUAU_INSN_OP(slot[-1]) == LOP_CALLFB);

    if (LUAU_LIKELY(*slot == LUAU_INSN_FBSLOT_SEALED))
        return;

    bool countsMore = ttisfunction(callee) && luaF_recordhit(L, clvalue(L->ci->func), clvalue(callee), *slot);
    if (!countsMore)
        *slot = LUAU_INSN_FBSLOT_SEALED;
}

Closure* callPrologRecordHit(lua_State* L, TValue* ra, StkId argtop, int nresults)
{
    recordCallHit(L, ra);
    return callProlog(L, ra, argtop, nresults);
}

Closure* callFallbackRecordHit(lua_State* L, StkId ra, StkId argtop, int nresults)
{
    recordCallHit(L, ra);
    return callFallback(L, ra, argtop, nresults);
}

const Instruction* executeGETGLOBAL(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    uint32_t aux = *pc++;
    TValue* kv = VM_KV(aux);
    LUAU_ASSERT(ttisstring(kv));

    // fast-path should already have been checked, so we skip checking for it here
    LuaTable* h = cl->env;
    int slot = LUAU_INSN_C(insn) & h->nodemask8;

    // slow-path, may invoke Lua calls via __index metamethod
    TValue g;
    sethvalue(L, &g, h);
    L->cachedslot = slot;
    VM_PROTECT(luaV_gettable(L, &g, kv, ra));
    // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
    VM_PATCH_C(pc - 2, L->cachedslot);
    return pc;
}

const Instruction* executeSETGLOBAL(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    uint32_t aux = *pc++;
    TValue* kv = VM_KV(aux);
    LUAU_ASSERT(ttisstring(kv));

    // fast-path should already have been checked, so we skip checking for it here
    LuaTable* h = cl->env;
    int slot = LUAU_INSN_C(insn) & h->nodemask8;

    // slow-path, may invoke Lua calls via __newindex metamethod
    TValue g;
    sethvalue(L, &g, h);
    L->cachedslot = slot;
    VM_PROTECT(luaV_settable(L, &g, kv, ra));
    // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
    VM_PATCH_C(pc - 2, L->cachedslot);
    return pc;
}

const Instruction* executeGETTABLEKS(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    int op = LUAU_INSN_OP(insn);
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));
    uint32_t aux = *pc++;
    TValue* kv = VM_KV(op == LOP_GETUDATAKS ? LUAU_INSN_AUX_KV16(aux) : aux);
    LUAU_ASSERT(ttisstring(kv));

    // fast-path: built-in table
    if (ttistable(rb))
    {
        LuaTable* h = hvalue(rb);

        // we ignore the fast path that checks for the cached slot since IrTranslation already checks for it.

        if (!h->metatable)
        {
            // fast-path: value is not in expected slot, but the table lookup doesn't involve metatable
            const TValue* res = luaH_getstr(h, tsvalue(kv));

            if (res != luaO_nilobject)
            {
                int cachedslot = gval2slot(h, res);
                // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
                VM_PATCH_C(pc - 2, cachedslot);
            }

            setobj2s(L, ra, res);
            return pc;
        }
        else
        {
            // slow-path, may invoke Lua calls via __index metamethod
            int slot = LUAU_INSN_C(insn) & h->nodemask8;
            L->cachedslot = slot;
            VM_PROTECT(luaV_gettable(L, rb, kv, ra));
            // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
            VM_PATCH_C(pc - 2, L->cachedslot);
            return pc;
        }
    }
    else
    {
        // fast-path: registered direct field handler
        if (FFlag::LuauDirectFieldGet && ttisuserdata(rb))
        {
            LuaTable* dispatch = L->global->udatadirectfields[uvalue(rb)->tag];
            if (dispatch)
            {
                int slot = LUAU_INSN_C(insn) & dispatch->nodemask8;
                LuaNode* n = &dispatch->node[slot];

#if LUA_VECTOR_DOUBLE == 1
                DirectFieldResult dfr{L, ra};
                void* resultarg = &dfr;
#else
                void* resultarg = ra;
#endif

                if (LUAU_LIKELY(ttisstring(gkey(n)) && tsvalue(gkey(n)) == tsvalue(kv) && !ttisnil(gval(n))))
                {
                    lua_UserdataDirectFieldGet fn = reinterpret_cast<lua_UserdataDirectFieldGet>(pvalue(gval(n)));
                    fn(L, uvalue(rb)->data, resultarg);
                    return pc;
                }

                const TValue* fptr = luaH_getstr(dispatch, tsvalue(kv));
                if (!ttisnil(fptr))
                {
                    // cache slot for future lookups
                    VM_PATCH_C(pc - 2, gval2slot(dispatch, fptr));
                    lua_UserdataDirectFieldGet fn = reinterpret_cast<lua_UserdataDirectFieldGet>(pvalue(fptr));
                    fn(L, uvalue(rb)->data, resultarg);
                    return pc;
                }
            }

            // fall through to slow path
        }

        // fast-path: user data with C __index TM
        const TValue* fn = 0;
        if (ttisuserdata(rb) && (fn = fasttm(L, uvalue(rb)->metatable, TM_INDEX)) && ttisfunction(fn) && clvalue(fn)->isC)
        {
            // note: it's safe to push arguments past top for complicated reasons (see top of the file)
            LUAU_ASSERT(L->top + 3 < L->stack + L->stacksize);
            StkId top = L->top;
            setobj2s(L, top + 0, fn);
            setobj2s(L, top + 1, rb);
            setobj2s(L, top + 2, kv);
            L->top = top + 3;

            L->cachedslot = LUAU_INSN_C(insn);
            VM_PROTECT(luaV_callTM(L, 2, LUAU_INSN_A(insn)));
            // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
            VM_PATCH_C(pc - 2, L->cachedslot);
            return pc;
        }
        else if (ttisvector(rb))
        {
            // fast-path: quick case-insensitive comparison with "X"/"Y"/"Z"
            const char* name = getstr(tsvalue(kv));
            int ic = (name[0] | ' ') - 'x';

#if LUA_VECTOR_SIZE == 4
            // 'w' is before 'x' in ascii, so ic is -1 when indexing with 'w'
            if (ic == -1)
                ic = 3;
#endif

            if (unsigned(ic) < LUA_VECTOR_SIZE && name[1] == '\0')
            {
                const LUA_VECTOR_TYPE* v = vvalue(rb); // silences ubsan when indexing v[]
                setnvalue(ra, v[ic]);
                return pc;
            }

            fn = fasttm(L, L->global->mt[LUA_TVECTOR], TM_INDEX);

            if (fn && ttisfunction(fn) && clvalue(fn)->isC)
            {
                // note: it's safe to push arguments past top for complicated reasons (see top of the file)
                LUAU_ASSERT(L->top + 3 < L->stack + L->stacksize);
                StkId top = L->top;
                setobj2s(L, top + 0, fn);
                setobj2s(L, top + 1, rb);
                setobj2s(L, top + 2, kv);
                L->top = top + 3;

                L->cachedslot = LUAU_INSN_C(insn);
                VM_PROTECT(luaV_callTM(L, 2, LUAU_INSN_A(insn)));
                // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
                VM_PATCH_C(pc - 2, L->cachedslot);
                return pc;
            }

            // fall through to slow path
        }

        // Luwu Classes (rfcs/classes): the native TRY_OBJECT_MEMBER_ADDR/TRY_CLASS_MEMBER_ADDR
        // fast paths bail here on a stale cached slot. Mirror the interpreter's LOP_GETTABLEKS object/
        // class handling and patch the cached slot, which the native fast paths only read: this
        // fallback is the only place native code learns it.
        if (FFlag::LuwuClasses && ttisobject(rb))
        {
            uint8_t slot = LUAU_INSN_C(insn);
            LuauObject* inst = objectvalue(rb);

            VM_PROTECT_PC(); // private-member auth / missing-member checks can raise

            if (slot < inst->lclass->numberofobjectmembers && tsvalue(kv) == inst->lclass->offsettomember[slot])
            {
                luaR_checkobjectreadfast(L, kv, inst, cl, slot);
                setobj2s(L, ra, luaR_lookupmemberatoffset(inst, slot));
                return pc;
            }
            else
            {
                const TValue* offset = luaH_getstr(inst->lclass->memberstooffset, tsvalue(kv));
                // Luwu Traits (rfcs/classes/traits.md): a member only the class value reads is missing here
                if (ttisnil(offset) || uint32_t(nvalue(offset)) >= inst->lclass->numberofobjectmembers)
                {
                    setobj2s(L, ra, luaR_objectmiss(L, rb, kv, cl));
                    return pc;
                }
                const uint32_t offsetnum = uint32_t(nvalue(offset));
                luaR_checkobjectreadfast(L, kv, inst, cl, offsetnum);
                setobj2s(L, ra, luaR_lookupmemberatoffset(inst, offsetnum));
                patchCachedMemberSlot(pc - 2, offsetnum);
                return pc;
            }
        }
        else if (FFlag::LuwuClasses && ttisclass(rb))
        {
            uint8_t slot = LUAU_INSN_C(insn);
            LuauClass* lco = classvalue(rb);

            VM_PROTECT_PC(); // private-member auth / missing-member checks can raise

            if (slot < lco->numberofallmembers && slot >= lco->numberofinstancemembers && tsvalue(kv) == lco->offsettomember[slot] &&
                !luaR_readsshadowedslot(lco, slot))
            {
                luaR_checkclassvalueaccessfast(L, kv, lco, cl, slot);
                setobj2s(L, ra, &lco->staticmembers[slot - lco->numberofinstancemembers]);
                return pc;
            }
            else
            {
                const TValue* offset = luaR_classvalueoffset(lco, tsvalue(kv));
                // Luwu Traits (rfcs/classes/traits.md): a trait's copies of needed traits' members may run code to resolve
                if (ttisnil(offset) && lco->istrait)
                {
                    VM_PROTECT(luaV_gettable(L, rb, kv, ra));
                    return pc;
                }
                if (ttisnil(offset))
                    luaG_missingmembererror(L, rb, kv);
                const uint32_t offsetnum = uint32_t(nvalue(offset));
                // accessing an instance member (field) through the class object itself is an error
                if (offsetnum < lco->numberofinstancemembers)
                    luaG_instancefieldonclasserror(L, rb, kv);
                luaR_checkclassvalueaccessfast(L, kv, lco, cl, offsetnum);
                setobj2s(L, ra, &lco->staticmembers[offsetnum - lco->numberofinstancemembers]);
                patchCachedMemberSlot(pc - 2, offsetnum);
                return pc;
            }
        }

        // fall through to slow path
    }

    // slow-path, may invoke Lua calls via __index metamethod
    VM_PROTECT(luaV_gettable(L, rb, kv, ra));
    return pc;
}

const Instruction* executeSETTABLEKS(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    int op = LUAU_INSN_OP(insn);
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));
    uint32_t aux = *pc++;
    TValue* kv = VM_KV(op == LOP_SETUDATAKS ? LUAU_INSN_AUX_KV16(aux) : aux);
    LUAU_ASSERT(ttisstring(kv));

    // fast-path: built-in table
    if (ttistable(rb))
    {
        LuaTable* h = hvalue(rb);

        // we ignore the fast path that checks for the cached slot since IrTranslation already checks for it.

        if (fastnotm(h->metatable, TM_NEWINDEX) && !h->readonly)
        {
            VM_PROTECT_PC(); // set may fail

            TValue* res = luaH_setstr(L, h, tsvalue(kv));
            int cachedslot = gval2slot(h, res);
            // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
            VM_PATCH_C(pc - 2, cachedslot);
            setobj2t(L, res, ra);
            luaC_barriert(L, h, ra);
            return pc;
        }
        else
        {
            // slow-path, may invoke Lua calls via __newindex metamethod
            int slot = LUAU_INSN_C(insn) & h->nodemask8;
            L->cachedslot = slot;
            VM_PROTECT(luaV_settable(L, rb, kv, ra));
            // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
            VM_PATCH_C(pc - 2, L->cachedslot);
            return pc;
        }
    }
    else
    {
        // fast-path: user data with C __newindex TM
        const TValue* fn = 0;
        if (ttisuserdata(rb) && (fn = fasttm(L, uvalue(rb)->metatable, TM_NEWINDEX)) && ttisfunction(fn) && clvalue(fn)->isC)
        {
            // note: it's safe to push arguments past top for complicated reasons (see top of the file)
            LUAU_ASSERT(L->top + 4 < L->stack + L->stacksize);
            StkId top = L->top;
            setobj2s(L, top + 0, fn);
            setobj2s(L, top + 1, rb);
            setobj2s(L, top + 2, kv);
            setobj2s(L, top + 3, ra);
            L->top = top + 4;

            L->cachedslot = LUAU_INSN_C(insn);
            VM_PROTECT(luaV_callTM(L, 3, -1));
            // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
            VM_PATCH_C(pc - 2, L->cachedslot);
            return pc;
        }

        // Luwu Classes (rfcs/classes): the native TRY_OBJECT_MEMBER_ADDR (write mode) fast path
        // bails here on a stale cached slot. Mirror the interpreter's LOP_SETTABLEKS object handling
        // and patch the cached slot, as executeGETTABLEKS does.
        if (FFlag::LuwuClasses && ttisobject(rb))
        {
            uint8_t slot = LUAU_INSN_C(insn);
            LuauObject* inst = objectvalue(rb);

            VM_PROTECT_PC(); // private/const auth and missing/index errors can raise

            if (slot < inst->lclass->numberofinstancemembers && tsvalue(kv) == inst->lclass->offsettomember[slot])
            {
                luaR_checkprivateaccessfast(L, kv, inst->lclass, cl, slot);
                if (LUAU_UNLIKELY(inst->lclass->hasconstmembers))
                    luaR_checkconstassignfast(L, kv, inst, cl, slot);
                setobj2class(L, &luaR_members(inst)[slot], ra);
                luaC_barrier(L, inst, ra);
                return pc;
            }
            else
            {
                const TValue* offset = luaH_getstr(inst->lclass->memberstooffset, tsvalue(kv));
                if (ttisnil(offset) || uint32_t(nvalue(offset)) >= inst->lclass->numberofobjectmembers)
                    luaG_missingmembererror(L, rb, kv);
                const uint32_t offsetnum = uint32_t(nvalue(offset));
                if (offsetnum >= inst->lclass->numberofinstancemembers && (inst->lclass->memberflags[offsetnum] & LBC_CLASSMEMBER_FIELD))
                    luaR_sharedfieldwriteerror(L, inst, kv);
                if (offsetnum >= inst->lclass->numberofinstancemembers)
                    luaG_indexerror(L, rb, kv);
                luaR_checkprivateaccessfast(L, kv, inst->lclass, cl, offsetnum);
                if (LUAU_UNLIKELY(inst->lclass->hasconstmembers))
                    luaR_checkconstassignfast(L, kv, inst, cl, offsetnum);
                setobj2class(L, &luaR_members(inst)[offsetnum], ra);
                luaC_barrier(L, inst, ra);
                patchCachedMemberSlot(pc - 2, offsetnum);
                return pc;
            }
        }

        // slow-path, may invoke Lua calls via __newindex metamethod
        VM_PROTECT(luaV_settable(L, rb, kv, ra));
        return pc;
    }
}

const Instruction* executeNAMECALL(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    int op = LUAU_INSN_OP(insn);
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));
    uint32_t aux = *pc++;
    TValue* kv = VM_KV(op == LOP_NAMECALLUDATA ? LUAU_INSN_AUX_KV16(aux) : aux);
    LUAU_ASSERT(ttisstring(kv));

    if (ttistable(rb))
    {
        // note: lvmexecute.cpp version of NAMECALL has two fast paths, but both fast paths are inlined into IR
        // as such, if we get here we can just use the generic path which makes the fallback path a little faster

        // slow-path: handles full table lookup
        setobj2s(L, ra + 1, rb);
        L->cachedslot = LUAU_INSN_C(insn);
        VM_PROTECT(luaV_gettable(L, rb, kv, ra));
        // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
        VM_PATCH_C(pc - 2, L->cachedslot);
        // recompute ra since stack might have been reallocated
        ra = VM_REG(LUAU_INSN_A(insn));
        if (ttisnil(ra))
            luaG_methoderror(L, ra + 1, tsvalue(kv));
    }
    else if (FFlag::LuwuClasses && ttisobject(rb))
    {
        // Luwu Classes (rfcs/classes): the native TRY_OBJECT_NAMECALL_ADDR fast path bails here on a
        // stale cached slot. Mirror the interpreter's LOP_NAMECALL object handling and patch the cached
        // slot, as executeGETTABLEKS does.
        uint8_t slot = LUAU_INSN_C(insn);
        LuauObject* inst = objectvalue(rb);

        VM_PROTECT_PC(); // private-member auth / missing-member checks can raise

        uint32_t offset = slot;

        if (slot >= inst->lclass->numberofobjectmembers || tsvalue(kv) != inst->lclass->offsettomember[slot])
        {
            const TValue* found = luaH_getstr(inst->lclass->memberstooffset, tsvalue(kv));
            if (ttisnil(found) || uint32_t(nvalue(found)) >= inst->lclass->numberofobjectmembers)
            {
                const TValue* value = luaR_objectmiss(L, rb, kv, cl);
                setobj2s(L, ra + 1, rb);
                setobj2s(L, ra, value);
                return pc;
            }
            offset = uint32_t(nvalue(found));
        }

        luaR_checkobjectreadfast(L, kv, inst, cl, offset);

        // note: order of copies allows rb to alias ra+1 or ra
        setobj2s(L, ra + 1, rb);
        setobj2s(L, ra, luaR_lookupmemberatoffset(inst, offset));

        if (offset != slot)
            patchCachedMemberSlot(pc - 2, offset);
    }
    else
    {
        LuaTable* mt = ttisuserdata(rb) ? uvalue(rb)->metatable : L->global->mt[ttype(rb)];
        const TValue* tmi = 0;

        // fast-path: metatable with __namecall
        if (const TValue* fn = fasttm(L, mt, TM_NAMECALL))
        {
            // note: order of copies allows rb to alias ra+1 or ra
            setobj2s(L, ra + 1, rb);
            setobj2s(L, ra, fn);

            L->namecall = tsvalue(kv);
        }
        else if ((tmi = fasttm(L, mt, TM_INDEX)) && ttistable(tmi))
        {
            LuaTable* h = hvalue(tmi);
            int slot = LUAU_INSN_C(insn) & h->nodemask8;
            LuaNode* n = &h->node[slot];

            // fast-path: metatable with __index that has method in expected slot
            if (LUAU_LIKELY(ttisstring(gkey(n)) && tsvalue(gkey(n)) == tsvalue(kv) && !ttisnil(gval(n))))
            {
                // note: order of copies allows rb to alias ra+1 or ra
                setobj2s(L, ra + 1, rb);
                setobj2s(L, ra, gval(n));
            }
            else
            {
                // slow-path: handles slot mismatch
                setobj2s(L, ra + 1, rb);
                L->cachedslot = slot;
                VM_PROTECT(luaV_gettable(L, rb, kv, ra));
                // save cachedslot to accelerate future lookups; patches currently executing instruction since pc-2 rolls back two pc++
                VM_PATCH_C(pc - 2, L->cachedslot);
                // recompute ra since stack might have been reallocated
                ra = VM_REG(LUAU_INSN_A(insn));
                if (ttisnil(ra))
                    luaG_methoderror(L, ra + 1, tsvalue(kv));
            }
        }
        else
        {
            // slow-path: handles non-table __index
            setobj2s(L, ra + 1, rb);
            VM_PROTECT(luaV_gettable(L, rb, kv, ra));
            // recompute ra since stack might have been reallocated
            ra = VM_REG(LUAU_INSN_A(insn));
            if (ttisnil(ra))
                luaG_methoderror(L, ra + 1, tsvalue(kv));
        }
    }

    // intentional fallthrough to CALL, or to the guard that runtime inlining puts before it
    LUAU_ASSERT(
        LUAU_INSN_OP(*pc) == LOP_CALL || LUAU_INSN_OP(*pc) == LOP_CALLFB || LUAU_INSN_OP(*pc) == LOP_TAILCALL || LUAU_INSN_OP(*pc) == LOP_CMPPROTO
    );
    return pc;
}

const Instruction* executeSETLIST(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = &base[LUAU_INSN_B(insn)]; // note: this can point to L->top if c == LUA_MULTRET making VM_REG unsafe to use
    int c = LUAU_INSN_C(insn) - 1;
    uint32_t index = *pc++;

    if (c == LUA_MULTRET)
    {
        c = int(L->top - rb);
        L->top = L->ci->top;
    }

    LuaTable* h = hvalue(ra);

    // TODO: we really don't need this anymore
    if (!ttistable(ra))
        return NULL; // temporary workaround to weaken a rather powerful exploitation primitive in case of a MITM attack on bytecode

    int last = index + c - 1;
    if (last > h->sizearray)
    {
        VM_PROTECT_PC(); // luaH_resizearray may fail due to OOM

        luaH_resizearray(L, h, last);
    }

    TValue* array = h->array;

    for (int i = 0; i < c; ++i)
        setobj2t(L, &array[index + i - 1], rb + i);

    luaC_barrierfast(L, h);
    return pc;
}

const Instruction* executeFORGPREP(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));

    if (ttisfunction(ra))
    {
        // will be called during FORGLOOP
    }
    else
    {
        LuaTable* mt = ttistable(ra) ? hvalue(ra)->metatable : ttisuserdata(ra) ? uvalue(ra)->metatable : cast_to(LuaTable*, NULL);
        const TValue* fn = fasttm(L, mt, TM_ITER);

        // Luwu Classes (rfcs/classes): an object's __iter lives on its class's instance metatable. Native code
        // runs every generic for loop's prep through here, so this has to match VM_CASE(LOP_FORGPREP) in
        // lvmexecute.cpp.
        // Luwu collections: a builtin container's loop needs no `__iter` (luaR_collectionprep)
        bool collection = false;
        // Luwu Traits (rfcs/classes/traits.md): a class or trait value's `__iter` is in the value's metatable
        if (FFlag::LuwuClasses && LUAU_UNLIKELY(fn == NULL && (ttisobject(ra) || ttisclass(ra))))
        {
            // a `v:groups(n)` loop raises when its container doesn't split into whole groups
            VM_PROTECT_PC();
            collection = ttisobject(ra) && luaR_collectionprep(L, ra);
            fn = collection ? NULL : luaT_gettmbyobj(L, ra, TM_ITER);
            // if the metamethod is not present, error.
            if (!collection && ttisnil(fn))
            {
                VM_PROTECT_PC();
                luaG_typeerror(L, ra, "iterate over");
            }
        }

        if (collection)
        {
            // luaR_collectionprep set up the registers
        }
        else if (fn)
        {
            setobj2s(L, ra + 1, ra);
            setobj2s(L, ra, fn);

            L->top = ra + 2; // func + self arg
            LUAU_ASSERT(L->top <= L->stack_last);

            VM_PROTECT(luaD_call(L, ra, 3));
            L->top = L->ci->top;

            // recompute ra since stack might have been reallocated
            ra = VM_REG(LUAU_INSN_A(insn));

            // protect against __iter returning nil, since nil is used as a marker for builtin iteration in FORGLOOP
            // Luwu collections: booleans too, which mark a builtin container's loop (luaR_collectionprep). It raises the
            // same error before the first step that calling it in FORGLOOP would.
            if (ttisnil(ra) || ttisboolean(ra))
            {
                VM_PROTECT_PC(); // next call always errors
                luaG_typeerror(L, ra, "call");
            }
        }
        else if (fasttm(L, mt, TM_CALL))
        {
            // table or userdata with __call, will be called during FORGLOOP
            // TODO: we might be able to stop supporting this depending on whether it's used in practice
        }
        else if (ttistable(ra))
        {
            // set up registers for builtin iteration
            setobj2s(L, ra + 1, ra);
            setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(0)), LU_TAG_ITERATOR);
            setnilvalue(ra);
        }
        else
        {
            VM_PROTECT_PC(); // next call always errors
            luaG_typeerror(L, ra, "iterate over");
        }
    }

    pc += LUAU_INSN_D(insn);
    LUAU_ASSERT(unsigned(pc - (FFlag::LuauCIProto ? L->ci->p : cl->l.p)->code) < unsigned((FFlag::LuauCIProto ? L->ci->p : cl->l.p)->sizecode));
    return pc;
}

// Luwu Classes (rfcs/classes): LOP_NEWOBJECT for native code. It handles the non-FIELDS forms, and
// FIELDS-form guard misses. This must not be a bare exit to the interpreter. An unconditional
// `JUMP vmExit` carries no register liveness, so the analysis would eliminate stores to registers the
// rest of the bytecode still reads, such as a numeric for loop's limit, step or index. The interpreter
// would then resume on top of garbage. Running construction as an ordinary fallback keeps the register
// state honest, and native execution continues past the construction.
//
// Kept in step with VM_CASE(LOP_NEWOBJECT) in lvmexecute.cpp -- see there for the shape rules.
const Instruction* executeNEWOBJECT(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    uint32_t aux = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId classReg = VM_REG(LUAU_INSN_B(insn));
    int form = LUAU_INSN_C(insn);
    bool custominit = form == LBC_NEWOBJECT_INIT;
    bool fieldsform = form == LBC_NEWOBJECT_FIELDS;
    bool allocform = form == LBC_NEWOBJECT_ALLOC;
    bool applyform = form == LBC_NEWOBJECT_APPLY;

    // The compiler picked the form from the class's own declaration; asserted, as in the interpreter.
    LUAU_ASSERT(ttisclass(classReg));

    LuauClass* classdef = classvalue(classReg);

    // Luwu Tags (rfcs/tags.md): see VM_CASE(LOP_NEWOBJECT)
    if (form == LBC_NEWOBJECT_TAG)
    {
        VM_PROTECT(luaY_newclasstag(L, classdef, ra, form, aux));
        return pc;
    }

    // See VM_CASE(LOP_NEWOBJECT): the APPLY form finishes a POD object the ALLOC form started
    if (applyform)
    {
        LUAU_ASSERT(ttisobject(ra) && objectvalue(ra)->lclass == classdef && !classdef->hascustominit && aux <= 1);

        if (aux == 1)
            VM_PROTECT(luaR_applyobjectargument(L, classdef, objectvalue(ra), ra + 1));

        return pc;
    }

    bool onlyprimaryinit = !(classdef->hascustominit && !classdef->hasprimaryinit);
    LUAU_ASSERT((fieldsform || allocform) ? onlyprimaryinit : classdef->hascustominit == custominit);
    LUAU_ASSERT(custominit || allocform || !classdef->haspoddefaultsfn);
    LUAU_ASSERT(!classdef->istrait);
    // Luwu Tags (rfcs/tags.md): a tag class builds its values without the ALLOC form, traits or not
    LUAU_ASSERT(custominit || allocform || classdef->numtraits == 0 || classdef->tagid >= 0);
    LUAU_ASSERT(!fieldsform || classdef->numberofinstancemembers == aux);
    LUAU_ASSERT(!allocform || aux == 0);
    // the POD form takes at most one argument; more compile to a call, which raises
    LUAU_ASSERT(form != LBC_NEWOBJECT_DEFAULT || aux <= 1);

    // Luwu Traits (rfcs/classes/traits.md): see VM_CASE(LOP_NEWOBJECT)
    if (LUAU_UNLIKELY(classdef->traitspending))
    {
        VM_PROTECT_PC();
        luaR_checktraitsimplemented(L, classdef);
    }

    // See VM_CASE(LOP_NEWOBJECT): a private constructor is only callable from inside its own class,
    // and NEWOBJECT skips the call on the class that would check it. `cl` is the executing closure,
    // which is the code doing the constructing.
    if (LUAU_UNLIKELY(luaR_hasprivateconstructor(classdef)))
    {
        VM_PROTECT_PC();
        luaR_checkprivateconstructor(L, classdef, cl);
    }

    VM_PROTECT_PC(); // the allocation below may fail due to OOM

    // Luwu Tags (rfcs/tags.md): see VM_CASE(LOP_NEWOBJECT)
    if (LUAU_UNLIKELY(classdef->tagid >= 0 && !custominit))
    {
        luaY_newclasstag(L, classdef, ra, form, aux);
        return pc;
    }

    // When the construction site supplies every member and the class has no constant defaults to
    // preserve, the members are written here from registers, so the nil-fill luaR_newobject would do
    // first is dead. Nothing between the allocation and the fill can collect.
    if (fieldsform && !classdef->memberdefaults)
    {
        LuauObject* object = luaR_newobjectuninit(L, classdef);

        for (uint32_t idx = 0; idx < aux; idx++)
            setobj(L, &luaR_members(object)[idx], ra + 1 + idx);

        setobjectvalue(L, ra, object);

        luaC_barrierfast(L, object);

        VM_PROTECT(luaC_checkGC(L));
        return pc;
    }

    LuauObject* object = luaR_newobject(L, classdef);

    // Anchor the object on the stack before anything else: applying fields can run an __index
    // metamethod, which can run the collector.
    setobjectvalue(L, ra, object);

    if (custominit)
    {
        // Lay out `__init`'s frame for the CALL that follows.
        LUAU_ASSERT(classdef->initoffset >= classdef->numberofinstancemembers);
        setobj2s(L, ra + 1, &classdef->staticmembers[classdef->initoffset - classdef->numberofinstancemembers]);
        setobjectvalue(L, ra + 2, object);
    }
    else if (fieldsform)
    {
        // one value per member in declaration order; nil keeps the member's default
        for (uint32_t idx = 0; idx < aux; idx++)
        {
            StkId value = ra + 1 + idx;

            if (!ttisnil(value))
                setobj(L, &luaR_members(object)[idx], value);
        }
    }
    else if (aux == 1)
    {
        VM_PROTECT(luaR_applyobjectargument(L, classdef, object, ra + 1));
    }

    luaC_barrierfast(L, object);

    VM_PROTECT(luaC_checkGC(L));
    return pc;
}

// Luwu Classes (rfcs/classes): the native lowering of LOP_NEWCLASSMEMBER. Like construction, this
// runs as a C fallback rather than a bare exit to the interpreter -- see executeNEWOBJECT for why.
// Kept in step with VM_CASE(LOP_NEWCLASSMEMBER) in lvmexecute.cpp.
const Instruction* executeNEWCLASSMEMBER(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    uint32_t aux = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rc = VM_REG(LUAU_INSN_C(insn));

    // Luwu Traits (rfcs/classes/traits.md): the class's `implements` list
    if (LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_IMPLEMENTS)
    {
        VM_PROTECT(luaR_implementtraits(L, classvalue(ra), rc, aux));
        return pc;
    }

    // Luwu Traits (rfcs/classes/traits.md): the trait's copies of the `inherit(traits)` members of the traits it needs
    if (LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_RESOLVETRAITCOPIES)
    {
        VM_PROTECT(luaR_resolvetraitcopies(L, classvalue(ra)));
        return pc;
    }

    // Luwu Traits (rfcs/classes/traits.md): the `__implemented` hooks of the class's traits
    if (LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_IMPLEMENTED)
    {
        VM_PROTECT(luaR_runimplementedhooks(L, classvalue(ra)));
        return pc;
    }

    // Luwu Traits (rfcs/classes/traits.md): the class's qualified implementation of a trait's function, or its value of a
    // trait's scoped field
    bool qualified = LBC_NEWCLASSMEMBER_ISQUALIFIED(LUAU_INSN_B(insn));
    if (qualified)
    {
        TValue* name = VM_KV(aux);
        LUAU_ASSERT(ttisstring(name));
        VM_PROTECT(luaR_addqualified(L, classvalue(ra), rc + 1, tsvalue(name), rc, LUAU_INSN_B(insn)));
        return pc;
    }

    // Luwu Classes (rfcs/classes): the function a call on the class runs
    if (LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_CONSTRUCTOR)
    {
        VM_PROTECT_PC();
        luaR_setconstructor(L, classvalue(ra), rc);
        return pc;
    }

    // Luwu Traits (rfcs/classes/traits.md): a metamethod of the class value itself
    if (LBC_NEWCLASSMEMBER_ISVALUEMETAMETHOD(LUAU_INSN_B(insn)))
    {
        TValue* name = VM_KV(aux);
        LUAU_ASSERT(ttisstring(name));
        luaR_addvaluemetamethod(L, classvalue(ra), tsvalue(name), rc, LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_PRIVATEVALUEMETAMETHOD);
        return pc;
    }

    // Luwu Traits (rfcs/classes/traits.md): the value of a field on the class value
    if (LBC_NEWCLASSMEMBER_ISFIELD(LUAU_INSN_B(insn)))
    {
        TValue* name = VM_KV(aux);
        LUAU_ASSERT(ttisstring(name));
        luaR_addclassfield(L, classvalue(ra), tsvalue(name), rc, luaR_newmemberlookup(LUAU_INSN_B(insn)));
        return pc;
    }

    // Luwu Traits (rfcs/classes/traits.md): the class's compiled copy of a trait's function
    if (LBC_NEWCLASSMEMBER_ISTRAITCOPY(LUAU_INSN_B(insn)))
    {
        TValue* name = VM_KV(aux);
        LUAU_ASSERT(ttisstring(name) && ttisclass(rc + 1));
        VM_PROTECT_PC();
        luaR_addcompiledtraitcopy(L, classvalue(ra), classvalue(rc + 1), tsvalue(name), rc, luaR_newmemberlookup(LUAU_INSN_B(insn)));
        return pc;
    }

    TValue* membername = VM_KV(aux);
    LUAU_ASSERT(ttisstring(membername));
    LUAU_ASSERT(LUAU_INSN_B(insn) == 0 || LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_SCOPED || LUAU_INSN_B(insn) == LBC_NEWCLASSMEMBER_OBJECTS);

    VM_PROTECT_PC();
    luaR_addclassmember(L, classvalue(ra), tsvalue(membername), rc, luaR_newmemberlookup(LUAU_INSN_B(insn)));

    return pc;
}

// Luwu Traits (rfcs/classes/traits.md): LOP_GETQUALIFIED for native code (see FALLBACK_GETQUALIFIED). Kept in step with
// VM_CASE(LOP_GETQUALIFIED) in lvmexecute.cpp.
const Instruction* executeGETQUALIFIED(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    uint32_t aux = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));
    StkId rc = VM_REG(LUAU_INSN_C(insn));
    TValue* name = VM_KV(aux);
    LUAU_ASSERT(ttisstring(name));

    VM_PROTECT(luaR_getqualified(L, ra, rb, rc, tsvalue(name)));
    return pc;
}

// Luwu Tags (rfcs/tags.md): LOP_DECLARETAG for native code (see FALLBACK_DECLARETAG)
const Instruction* executeDECLARETAG(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    uint32_t aux = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    uint8_t flags = LUAU_INSN_B(insn);

    VM_PROTECT(luaY_declare(
        L,
        ra,
        flags & LBC_DECLARETAG_NEW ? VM_KV(aux) : NULL,
        flags & LBC_DECLARETAG_DEFAULT ? VM_REG(LUAU_INSN_C(insn)) : NULL
    ));
    return pc;
}

// Luwu Traits (rfcs/classes/traits.md): LOP_SETQUALIFIED for native code (see FALLBACK_SETQUALIFIED). Kept in step with
// VM_CASE(LOP_SETQUALIFIED) in lvmexecute.cpp.
const Instruction* executeSETQUALIFIED(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    uint32_t aux = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));
    StkId rc = VM_REG(LUAU_INSN_C(insn));
    TValue* name = VM_KV(aux);
    LUAU_ASSERT(ttisstring(name));

    VM_PROTECT(luaR_setqualified(L, rb, rc, tsvalue(name), ra));
    return pc;
}

// Luwu Traits (rfcs/classes/traits.md): the test half of LOP_INITTRAITS for native code (see FALLBACK_INITTRAITS). Kept in
// step with VM_CASE(LOP_INITTRAITS) in lvmexecute.cpp.
const Instruction* executeINITTRAITS(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));

    Instruction call = *pc;
    LUAU_ASSERT(LUAU_INSN_OP(call) == LOP_CALL);
    StkId frame = VM_REG(LUAU_INSN_A(call));

    // the jump after this leaves the loop on nil
    if (!luaR_nexttraitinit(L, ra, frame, LUAU_INSN_B(call) - 2))
        setnilvalue(frame);

    return pc;
}

// Luwu Destructuring (rfcs/destructuring.md): LOP_GETPOSITIONAL and LOP_GLOBDESTRUCTURE for native code (see
// FALLBACK_GETPOSITIONAL)
const Instruction* executeGETPOSITIONAL(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));

    if (LUAU_INSN_OP(insn) == LOP_GLOBDESTRUCTURE)
    {
        uint32_t aux = *pc++;
        TValue* kv = VM_KV(aux);
        LUAU_ASSERT(ttisstring(kv));

        VM_PROTECT_PC();
        luaG_globdestructureerror(L, ra, tsvalue(kv));
    }

    StkId rb = VM_REG(LUAU_INSN_B(insn));

    int c = LUAU_INSN_C(insn);

    // Luwu Tags (rfcs/tags.md): see VM_CASE(LOP_GETPOSITIONAL)
    if (ttistag(rb) && (c == 0 || c == LBC_POSITION_ZERO) && luaY_readpublicposition(L->global, rb, ra))
        return pc;

    VM_PROTECT(luaV_getpositional(L, rb, c, ra));
    return pc;
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): LOP_PRESIZETABLE for native code (see FALLBACK_PRESIZETABLE)
const Instruction* executePRESIZETABLE(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));

    LUAU_ASSERT(ttistable(ra));

    VM_PROTECT(luaV_presizetable(L, hvalue(ra), rb, LUAU_INSN_C(insn)));
    return pc;
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): LOP_PUSH for native code (see FALLBACK_PUSH)
const Instruction* executePUSH(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = &base[LUAU_INSN_B(insn)]; // note: this can point to L->top if c == LUA_MULTRET making VM_REG unsafe to use
    int c = LUAU_INSN_C(insn) - 1;

    // a multret value list ends at L->top, which luaV_push leaves in place so a __push call goes above it
    if (c == LUA_MULTRET)
        c = int(L->top - rb);

    VM_PROTECT(luaV_push(L, ra, rb, c));
    L->top = L->ci->top;
    return pc;
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): LOP_POP for native code (see FALLBACK_POP)
const Instruction* executePOP(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));

    VM_PROTECT(luaV_pop(L, ra, rb));
    return pc;
}

// Luwu bundles: LOP_GETTABLEBUNDLE and LOP_SETTABLEBUNDLE for native code (see FALLBACK_TABLEBUNDLE). Kept in step with
// their VM_CASEs in lvmexecute.cpp, whose slow paths these are.
const Instruction* executeTABLEBUNDLE(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    uint32_t aux = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));
    StkId rc = VM_REG(LUAU_INSN_C(insn));

    if (LUAU_INSN_OP(insn) == LOP_SETTABLEBUNDLE)
    {
        VM_PROTECT(luaV_settablebundle(L, rb, rc, int(aux), ra));
    }
    else
    {
        VM_PROTECT(luaV_gettablebundle(L, rb, rc, int(aux), ra));
    }

    return pc;
}

// Luwu try expressions: LOP_WRAPRESULT for native code (see FALLBACK_WRAPRESULT). Kept in step with
// VM_CASE(LOP_WRAPRESULT) in lvmexecute.cpp.
const Instruction* executeWRAPRESULT(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));

    VM_PROTECT_PC(); // raises when the result library isn't open, and allocates
    luaR_wrapresult(L, ra, LUAU_INSN_B(insn) == LBC_WRAPRESULT_ERR);
    VM_PROTECT(luaC_checkGC(L));
    return pc;
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): LOP_SETPOSITIONAL for native
// code (see FALLBACK_SETPOSITIONAL)
const Instruction* executeSETPOSITIONAL(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    StkId rb = VM_REG(LUAU_INSN_B(insn));

    VM_PROTECT(luaV_setpositional(L, rb, LUAU_INSN_C(insn), ra));
    return pc;
}

void executeGETVARARGSMultRet(lua_State* L, const Instruction* pc, StkId base, int rai)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    int n = cast_int(base - L->ci->func) - (FFlag::LuauCIProto ? L->ci->p : cl->l.p)->numparams - 1;

    VM_PROTECT(luaD_checkstack(L, n));
    StkId ra = VM_REG(rai); // previous call may change the stack

    for (int j = 0; j < n; j++)
        setobj2s(L, ra + j, base - n + j);

    L->top = ra + n;
}

void executeGETVARARGSConst(lua_State* L, StkId base, int rai, int b)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    int n = cast_int(base - L->ci->func) - (FFlag::LuauCIProto ? L->ci->p : cl->l.p)->numparams - 1;

    StkId ra = VM_REG(rai);

    for (int j = 0; j < b && j < n; j++)
        setobj2s(L, ra + j, base - n + j);
    for (int j = n; j < b; j++)
        setnilvalue(ra + j);
}

const Instruction* executeDUPCLOSURE(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    StkId ra = VM_REG(LUAU_INSN_A(insn));
    TValue* kv = VM_KV(LUAU_INSN_D(insn));

    Closure* kcl = clvalue(kv);

    VM_PROTECT_PC(); // luaF_newLclosure may fail due to OOM

    // clone closure if the environment is not shared
    // note: we save closure to stack early in case the code below wants to capture it by value
    Closure* ncl = (kcl->env == cl->env) ? kcl : luaF_newLclosure(L, kcl->nupvalues, cl->env, FFlag::LuauCIProto ? getproto(kcl) : kcl->l.p);
    setclvalue(L, ra, ncl);

    // this loop does three things:
    // - if the closure was created anew, it just fills it with upvalues
    // - if the closure from the constant table is used, it fills it with upvalues so that it can be shared in the future
    // - if the closure is reused, it checks if the reuse is safe via rawequal, and falls back to duplicating the closure
    // normally this would use two separate loops, for reuse check and upvalue setup, but MSVC codegen goes crazy if you do that
    for (int ui = 0; ui < kcl->nupvalues; ++ui)
    {
        Instruction uinsn = pc[ui];
        LUAU_ASSERT(LUAU_INSN_OP(uinsn) == LOP_CAPTURE);
        LUAU_ASSERT(LUAU_INSN_A(uinsn) == LCT_VAL || LUAU_INSN_A(uinsn) == LCT_UPVAL);

        TValue* uv = (LUAU_INSN_A(uinsn) == LCT_VAL) ? VM_REG(LUAU_INSN_B(uinsn)) : VM_UV(LUAU_INSN_B(uinsn));

        // check if the existing closure is safe to reuse
        if (ncl == kcl && luaO_rawequalObj(&ncl->l.uprefs[ui], uv))
            continue;

        // lazily clone the closure and update the upvalues
        if (ncl == kcl && kcl->preload == 0)
        {
            ncl = luaF_newLclosure(L, kcl->nupvalues, cl->env, FFlag::LuauCIProto ? getproto(kcl) : kcl->l.p);
            setclvalue(L, ra, ncl);

            ui = -1; // restart the loop to fill all upvalues
            continue;
        }

        // this updates a newly created closure, or an existing closure created during preload, in which case we need a barrier
        setobj(L, &ncl->l.uprefs[ui], uv);
        luaC_barrier(L, ncl, uv);
    }

    // this is a noop if ncl is newly created or shared successfully, but it has to run after the closure is preloaded for the first time
    ncl->preload = 0;

    if (kcl != ncl)
        VM_PROTECT(luaC_checkGC(L));

    pc += kcl->nupvalues;
    return pc;
}

const Instruction* executePREPVARARGS(lua_State* L, const Instruction* pc, StkId base, TValue* k)
{
    [[maybe_unused]] Closure* cl = clvalue(L->ci->func);
    Instruction insn = *pc++;
    int numparams = LUAU_INSN_A(insn);

    // all fixed parameters are copied after the top so we need more stack space
    VM_PROTECT(luaD_checkstack(L, cl->stacksize + numparams));

    // the caller must have filled extra fixed arguments with nil
    LUAU_ASSERT(cast_int(L->top - base) >= numparams);

    // move fixed parameters to final position
    StkId fixed = base; // first fixed argument
    base = L->top;      // final position of first argument

    for (int i = 0; i < numparams; ++i)
    {
        setobj2s(L, base + i, fixed + i);
        setnilvalue(fixed + i);
    }

    // rewire our stack frame to point to the new base
    L->ci->base = base;
    L->ci->top = base + cl->stacksize;

    L->base = base;
    L->top = L->ci->top;
    return pc;
}

} // namespace CodeGen
} // namespace Luau
