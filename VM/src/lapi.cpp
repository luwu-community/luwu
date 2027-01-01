// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lapi.h"

#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "lmem.h"
#include "lfunc.h"
#include "lgc.h"
#include "ldo.h"
#include "ltm.h"
#include "ludata.h"
#include "lvm.h"
#include "lnumutils.h"
#include "lbuffer.h"
#include "lvector.h"
#include "lclass.h"
#include "linteger.h"
#include "ltag.h"

#include "Luau/ClassMemberNames.h"
#include "Luau/NativeNames.h"

#include <string.h>

LUAU_FASTFLAG(LuauDirectFieldGet)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAGVARIABLE(LuwuExternallyManagedBuffers)
LUAU_FASTFLAGVARIABLE(LuwuExternalString)
LUAU_FASTFLAGVARIABLE(DebugLuwuAllowNonNullTerminatedStrings)
LUAU_FASTFLAGVARIABLE(LuwuFatCClosure)
LUAU_FASTFLAGVARIABLE(LuwuManagedReferences2)
LUAU_FASTFLAGVARIABLE(LuwuPcallMulti)
LUAU_FASTFLAG(LuauGcTraceUdata)
LUAU_FASTFLAG(LuwuNoFenv)

/*
 * This file contains most implementations of core Lua APIs from lua.h.
 *
 * These implementations should use api_check macros to verify that stack and type contracts hold; it's the callers
 * responsibility to, for example, pass a valid table index to lua_rawgetfield. Generally errors should only be raised
 * for conditions caller can't predict such as an out-of-memory error.
 *
 * The caller is expected to handle stack reservation (by using less than LUA_MINSTACK slots or by calling lua_checkstack).
 * To ensure this is handled correctly, use api_incr_top(L) when pushing values to the stack.
 *
 * Functions that push any collectable objects to the stack *should* call luaC_threadbarrier. Failure to do this can result
 * in stack references that point to dead objects since black threads don't get rescanned.
 *
 * Functions that push newly created objects to the stack *should* call luaC_checkGC in addition to luaC_threadbarrier.
 * Failure to do this can result in OOM since GC may never run.
 *
 * Note that luaC_checkGC may mark the thread and paint it black; functions that call both before pushing objects must
 * therefore call luaC_checkGC before luaC_threadbarrier to guarantee the object is pushed to a gray thread.
 */

const char* lua_ident = "$Lua: Lua 5.1.4 Copyright (C) 1994-2008 Lua.org, PUC-Rio $\n"
                        "$Authors: R. Ierusalimschy, L. H. de Figueiredo & W. Celes $\n"
                        "$URL: www.lua.org $\n";

const char* luau_ident = "$Luau: Copyright (C) 2019-2024 Roblox Corporation $\n"
                         "$URL: luau.org $\n";

const char* luwu_ident = "$Luwu: Copyright (C) 2026 Luwu contributors $\n"
                         "$URL: luwu.org $\n";

#define api_checknelems(L, n) api_check(L, (n) <= (L->top - L->base))

#define api_checkvalidindex(L, i) api_check(L, (i) != luaO_nilobject)

// The table at `o`. Raises for any other value because reading an object or a userdata as a table corrupts memory.
LUAU_FORCEINLINE static LuaTable* checktable(lua_State* L, const TValue* o)
{
    if (LUAU_UNLIKELY(!ttistable(o)))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "table", o,
            luaG_errortext(L, "expected a table, got %s", luaT_objtypename(L, o))
        );
    return hvalue(o);
}

#define ensure_stack_impl(L, errorL, size) \
    { \
        if (L->top + (size) > L->ci->top && !lua_checkstack(L, (size))) \
        { \
            luaO_pushfstring(errorL, "stack overflow"); \
            lua_error(errorL); \
        } \
    }

#define ensure_stack(L, size) ensure_stack_impl(L, L, size)

#define api_incr_top(L) \
    { \
        api_check(L, L->top < L->ci->top); \
        L->top++; \
    }

#define api_update_top(L, p) \
    { \
        api_check(L, p >= L->base && p <= L->ci->top); \
        L->top = p; \
    }

static LuaTable* getcurrenv(lua_State* L)
{
    if (L->ci == L->base_ci) // no enclosing function?
        return L->gt;        // use global table as environment
    else
        return curr_func(L)->env;
}

static LUAU_NOINLINE TValue* pseudo2addr(lua_State* L, int idx)
{
    api_check(L, lua_ispseudo(idx));
    switch (idx)
    { // pseudo-indices
    case LUA_REGISTRYINDEX:
        return registry(L);
    case LUA_ENVIRONINDEX:
    {
        sethvalue(L, &L->global->pseudotemp, getcurrenv(L));
        return &L->global->pseudotemp;
    }
    case LUA_GLOBALSINDEX:
    {
        sethvalue(L, &L->global->pseudotemp, L->gt);
        return &L->global->pseudotemp;
    }
    default:
    {
        Closure* func = curr_func(L);
        idx = LUA_GLOBALSINDEX - idx;
        return (idx <= func->nupvalues) ? &func->c.upvals[idx - 1] : cast_to(TValue*, luaO_nilobject);
    }
    }
}

static LUAU_FORCEINLINE TValue* index2addr(lua_State* L, int idx)
{
    if (idx > 0)
    {
        TValue* o = L->base + (idx - 1);
        api_check(L, idx <= L->ci->top - L->base);
        if (o >= L->top)
            return cast_to(TValue*, luaO_nilobject);
        else
            return o;
    }
    else if (idx > LUA_REGISTRYINDEX)
    {
        api_check(L, idx != 0 && -idx <= L->top - L->base);
        return L->top + idx;
    }
    else
    {
        return pseudo2addr(L, idx);
    }
}

const TValue* luaA_toobject(lua_State* L, int idx)
{
    StkId p = index2addr(L, idx);
    return (p == luaO_nilobject) ? NULL : p;
}

void luaA_pushvalue(lua_State* L, const TValue* o)
{
    // `o` can point into the stack, and growing the stack moves it
    TValue value;
    setobj(L, &value, o);
    ensure_stack(L, 1);
    setobj2s(L, L->top, &value);
    api_incr_top(L);
}

void luaA_pushclass(lua_State* L, Class* lco)
{
    ensure_stack(L, 1);
    api_check(L, lco != nullptr);
    setclassvalue(L, L->top, lco);
    api_incr_top(L);
}

int lua_checkstack(lua_State* L, int size)
{
    api_check(L, size >= 0);

    int res = 1;
    if (size > LUAI_MAXCSTACK || (L->top - L->base + size) > LUAI_MAXCSTACK)
        res = 0; // stack overflow
    else if (size > 0)
    {
        if (stacklimitreached(L, size))
        {
            struct CallContext
            {
                int size;

                static void run(lua_State* L, void* ud)
                {
                    CallContext* ctx = (CallContext*)ud;

                    luaD_growstack(L, ctx->size);
                }
            } ctx = {size};

            // there could be no memory to extend the stack
            // Luwu structured runtime errors: a discarded error mustn't end an error that's still recorded
            if (luaD_rawrunprotectedrecorded(L, &CallContext::run, &ctx) != LUA_OK)
                return 0;
        }
        else
        {
            condhardstacktests(luaD_reallocstack(L, L->stacksize - EXTRA_STACK, 0));
        }

        expandstacklimit(L, L->top + size);
    }
    return res;
}

void lua_rawcheckstack(lua_State* L, int size)
{
    api_check(L, size >= 0);

    luaD_checkstack(L, size);
    expandstacklimit(L, L->top + size);
}

void lua_xmove(lua_State* from, lua_State* to, int n)
{
    api_check(from, n >= 0);

    if (from == to)
        return;

    api_checknelems(from, n);
    api_check(from, from->global == to->global);
    luaC_threadbarrier(to);
    ensure_stack_impl(to, from, n);

    StkId ttop = to->top;
    StkId ftop = from->top - n;
    for (int i = 0; i < n; i++)
        setobj2s(to, ttop + i, ftop + i);

    from->top = ftop;
    to->top = ttop + n;
}

void lua_xpush(lua_State* from, lua_State* to, int idx)
{
    api_check(from, from->global == to->global);
    luaC_threadbarrier(to);
    ensure_stack_impl(to, from, 1);
    setobj2s(to, to->top, index2addr(from, idx));
    api_incr_top(to);
}

lua_State* lua_newthread(lua_State* L)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    lua_State* L1 = luaE_newthread(L);
    setthvalue(L, L->top, L1);
    api_incr_top(L);
    global_State* g = L->global;
    if (g->cb.userthread)
        g->cb.userthread(L, L1);
    return L1;
}

lua_State* lua_mainthread(lua_State* L)
{
    return L->global->mainthread;
}

/*
** basic stack manipulation
*/

int lua_absindex(lua_State* L, int idx)
{
    api_check(L, (idx > 0 && idx <= L->top - L->base) || (idx < 0 && -idx <= L->top - L->base) || lua_ispseudo(idx));
    return idx > 0 || lua_ispseudo(idx) ? idx : cast_int(L->top - L->base) + idx + 1;
}

int lua_gettop(lua_State* L)
{
    return cast_int(L->top - L->base);
}

void lua_settop(lua_State* L, int idx)
{
    if (idx >= 0)
    {
        ensure_stack(L, idx - int(L->top - L->base));
        while (L->top < L->base + idx)
            setnilvalue(L->top++);
        L->top = L->base + idx;
    }
    else
    {
        api_check(L, -(idx + 1) <= (L->top - L->base));
        L->top += idx + 1; // `subtract' index (index is negative)
    }
}

void lua_remove(lua_State* L, int idx)
{
    StkId p = index2addr(L, idx);
    api_checkvalidindex(L, p);
    while (++p < L->top)
        setobj2s(L, p - 1, p);
    L->top--;
}

void lua_insert(lua_State* L, int idx)
{
    luaC_threadbarrier(L);
    StkId p = index2addr(L, idx);
    api_checkvalidindex(L, p);
    for (StkId q = L->top; q > p; q--)
        setobj2s(L, q, q - 1);
    setobj2s(L, p, L->top);
}

void lua_replace(lua_State* L, int idx)
{
    api_checknelems(L, 1);
    luaC_threadbarrier(L);
    StkId o = index2addr(L, idx);
    api_checkvalidindex(L, o);
    if (idx == LUA_ENVIRONINDEX)
    {
        api_check(L, L->ci != L->base_ci);
        Closure* func = curr_func(L);
        func->env = checktable(L, L->top - 1);
        luaC_barrier(L, func, L->top - 1);
    }
    else if (idx == LUA_GLOBALSINDEX)
    {
        L->gt = checktable(L, L->top - 1);
    }
    else
    {
        setobj(L, o, L->top - 1);
        if (idx < LUA_GLOBALSINDEX) // function upvalue?
            luaC_barrier(L, curr_func(L), L->top - 1);
    }
    L->top--;
}

void lua_pushvalue(lua_State* L, int idx)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId o = index2addr(L, idx);
    setobj2s(L, L->top, o);
    api_incr_top(L);
}

/*
** access functions (stack -> C)
*/

int lua_type(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    return (o == luaO_nilobject) ? LUA_TNONE : ttype(o);
}

const char* lua_typename(lua_State* L, int t)
{
    api_check(L, t >= LUA_TNONE && t < LUA_T_COUNT);
    if (t == LUA_TNONE)
        return "no value";
    return luaT_typenames[t];
}

int lua_iscfunction(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    return iscfunction(o);
}

int lua_isLfunction(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    return isLfunction(o);
}

int lua_isnumber(lua_State* L, int idx)
{
    TValue n;
    const TValue* o = index2addr(L, idx);
    return tonumber(o, &n);
}

int lua_isstring(lua_State* L, int idx)
{
    int t = lua_type(L, idx);
    return (t == LUA_TSTRING || t == LUA_TNUMBER);
}

int lua_isuserdata(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    return (ttisuserdata(o) || ttislightuserdata(o));
}

int lua_rawequal(lua_State* L, int index1, int index2)
{
    StkId o1 = index2addr(L, index1);
    StkId o2 = index2addr(L, index2);
    return (o1 == luaO_nilobject || o2 == luaO_nilobject) ? 0 : luaO_rawequalObj(o1, o2);
}

int lua_equal(lua_State* L, int index1, int index2)
{
    StkId o1, o2;
    int i;
    o1 = index2addr(L, index1);
    o2 = index2addr(L, index2);
    i = (o1 == luaO_nilobject || o2 == luaO_nilobject) ? 0 : equalobj(L, o1, o2);
    return i;
}

int lua_lessthan(lua_State* L, int index1, int index2)
{
    StkId o1, o2;
    int i;
    o1 = index2addr(L, index1);
    o2 = index2addr(L, index2);
    i = (o1 == luaO_nilobject || o2 == luaO_nilobject) ? 0 : luaV_lessthan(L, o1, o2);
    return i;
}

double lua_tonumberx(lua_State* L, int idx, int* isnum)
{
    TValue n;
    const TValue* o = index2addr(L, idx);
    if (tonumber(o, &n))
    {
        if (isnum)
            *isnum = 1;
        return nvalue(o);
    }
    else
    {
        if (isnum)
            *isnum = 0;
        return 0;
    }
}

int lua_tointegerx(lua_State* L, int idx, int* isnum)
{
    TValue n;
    const TValue* o = index2addr(L, idx);
    if (tonumber(o, &n))
    {
        int res;
        double num = nvalue(o);

        // NaN and anything outside int's range has no defined integer value, and converting it with luai_num2int is
        // undefined behavior. INT_MIN is what the UB conversion actually produced on every platform this ran on
        // before, so callers that compare the result against a buffer or string length keep rejecting it.
        if (num >= -2147483648.0 && num < 2147483648.0)
            luai_num2int(res, num);
        else
            res = INT_MIN;

        if (isnum)
            *isnum = 1;
        return res;
    }
    else
    {
        if (isnum)
            *isnum = 0;
        return 0;
    }
}

unsigned lua_tounsignedx(lua_State* L, int idx, int* isnum)
{
    TValue n;
    const TValue* o = index2addr(L, idx);
    if (tonumber(o, &n))
    {
        unsigned res;
        double num = nvalue(o);
        luai_num2unsigned(res, num);
        if (isnum)
            *isnum = 1;
        return res;
    }
    else
    {
        if (isnum)
            *isnum = 0;
        return 0;
    }
}

int lua_toboolean(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    return !l_isfalse(o);
}

int64_t lua_tointeger64(lua_State* L, int idx, int* isinteger)
{
    const TValue* o = index2addr(L, idx);
    // Luwu Integers (rfcs/integers.md): the bits of an inline integer of any mode; a bigint has no 64-bit value
    if (ttype(o) == LUA_TINTEGER)
    {
        if (isinteger)
            *isinteger = 1;
        return lvalue(o);
    }
    else
    {
        if (isinteger)
            *isinteger = 0;
        return 0;
    }
}

const char* lua_tolstring(lua_State* L, int idx, size_t* len)
{
    StkId o = index2addr(L, idx);
    if (!ttisstring(o))
    {
        luaC_threadbarrier(L);
        if (!luaV_tostring(L, o))
        { // conversion failed?
            if (len != NULL)
                *len = 0;
            return NULL;
        }
        luaC_checkGC(L);
        o = index2addr(L, idx); // previous call may reallocate the stack
    }
    if (len != NULL)
        *len = tsvalue(o)->len;
    return svalue(o);
}

const char* lua_tostringatom(lua_State* L, int idx, int* atom)
{
    StkId o = index2addr(L, idx);
    if (!ttisstring(o))
        return NULL;
    TString* s = tsvalue(o);
    if (atom)
    {
        luaS_updateatom(L, s);
        *atom = s->atom;
    }
    return getstr(s);
}

const char* lua_tolstringatom(lua_State* L, int idx, size_t* len, int* atom)
{
    StkId o = index2addr(L, idx);

    if (!ttisstring(o))
    {
        if (len)
            *len = 0;
        return NULL;
    }

    TString* s = tsvalue(o);
    if (len)
        *len = s->len;
    if (atom)
    {
        luaS_updateatom(L, s);
        *atom = s->atom;
    }

    return getstr(s);
}

const char* lua_namecallatom(lua_State* L, int* atom)
{
    TString* s = L->namecall;
    if (!s)
        return NULL;
    if (atom)
    {
        luaS_updateatom(L, s);
        *atom = s->atom;
    }
    return getstr(s);
}

const LUA_VECTOR_TYPE* lua_tovector(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    if (!ttisvector(o))
        return NULL;
    return vvalue(o);
}

int lua_objlen(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    switch (ttype(o))
    {
    case LUA_TSTRING:
        return tsvalue(o)->len;
    case LUA_TUSERDATA:
        return uvalue(o)->len;
    case LUA_TBUFFER:
        return bufvalue(o)->len;
    case LUA_TTABLE:
        return luaH_getn(hvalue(o));
    default:
        return 0;
    }
}

lua_CFunction lua_tocfunction(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    return (!iscfunction(o)) ? NULL : cast_to(lua_CFunction, clvalue(o)->c.f);
}

void* lua_tolightuserdata(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    return (!ttislightuserdata(o)) ? NULL : pvalue(o);
}

void* lua_tolightuserdatatagged(lua_State* L, int idx, int tag)
{
    StkId o = index2addr(L, idx);
    return (!ttislightuserdata(o) || lightuserdatatag(o) != tag) ? NULL : pvalue(o);
}

void* lua_touserdata(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    if (ttisuserdata(o))
        return uvalue(o)->data;
    else if (ttislightuserdata(o))
        return pvalue(o);
    else
        return NULL;
}

void* lua_touserdatatagged(lua_State* L, int idx, int tag)
{
    StkId o = index2addr(L, idx);
    return (ttisuserdata(o) && uvalue(o)->tag == tag) ? uvalue(o)->data : NULL;
}

int lua_userdatatag(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    if (ttisuserdata(o))
        return uvalue(o)->tag;
    return -1;
}

int lua_lightuserdatatag(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    if (ttislightuserdata(o))
        return lightuserdatatag(o);
    return -1;
}

lua_State* lua_tothread(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    return (!ttisthread(o)) ? NULL : thvalue(o);
}

void* lua_tobuffer(lua_State* L, int idx, size_t* len)
{
    StkId o = index2addr(L, idx);

    if (!ttisbuffer(o))
        return NULL;

    Buffer* b = bufvalue(o);

    if (len)
        *len = b->len;

    return b->data;
}

const void* lua_topointer(lua_State* L, int idx)
{
    StkId o = index2addr(L, idx);
    switch (ttype(o))
    {
    case LUA_TUSERDATA:
        return uvalue(o)->data;
    case LUA_TLIGHTUSERDATA:
        return pvalue(o);
    default:
        return iscollectable(o) ? gcvalue(o) : NULL;
    }
}

/*
** push functions (C -> stack)
*/

void lua_pushnil(lua_State* L)
{
    ensure_stack(L, 1);
    setnilvalue(L->top);
    api_incr_top(L);
}

void lua_pushsymnone(lua_State* L)
{
    LUAU_ASSERT(FFlag::LuwuNonePrimitive);
    ensure_stack(L, 1);
    setsymnonevalue(L->top);
    api_incr_top(L);
}

void lua_pushnumber(lua_State* L, double n)
{
    ensure_stack(L, 1);
    setnvalue(L->top, n);
    api_incr_top(L);
}

void lua_pushinteger(lua_State* L, int n)
{
    ensure_stack(L, 1);
    setnvalue(L->top, cast_num(n));
    api_incr_top(L);
}

void lua_pushinteger64(lua_State* L, int64_t n)
{
    ensure_stack(L, 1);
    setlvalue(L->top, n);
    api_incr_top(L);
}

int lua_pushintegerliteral(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    if (!ttisinteger(o))
        return 0;

    luaC_threadbarrier(L);
    ensure_stack(L, 2);
    luaZ_pushliteral(L, o);
    return 1;
}

void lua_pushparsedinteger(lua_State* L, const char* s, size_t len)
{
    luaC_threadbarrier(L);
    // parsing pushes the cleaned digits and the integer above the text
    ensure_stack(L, LUA_MINSTACK);
    lua_pushlstring(L, s, len);
    luaZ_pushparsedliteral(L, -1);
    lua_remove(L, -2);
}

void lua_pushunsigned(lua_State* L, unsigned u)
{
    ensure_stack(L, 1);
    setnvalue(L->top, cast_num(u));
    api_incr_top(L);
}

#if LUA_VECTOR_SIZE == 4
void lua_pushvector(lua_State* L, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z, LUA_VECTOR_TYPE w)
{
    if (LUA_VECTOR_DOUBLE == 1)
    {
        luaC_checkGC(L);
        luaC_threadbarrier(L);
    }
    ensure_stack(L, 1);
    setvvalue(L, L->top, x, y, z, w);
    api_incr_top(L);
}
#else
void lua_pushvector(lua_State* L, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z)
{
    if (LUA_VECTOR_DOUBLE == 1)
    {
        luaC_checkGC(L);
        luaC_threadbarrier(L);
    }
    ensure_stack(L, 1);
    setvvalue(L, L->top, x, y, z, LUA_VECTOR_TYPE(0.0));
    api_incr_top(L);
}
#endif

void lua_pushlstring(lua_State* L, const char* s, size_t len)
{
    api_check(L, s != nullptr);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    setsvalue(L, L->top, luaS_newlstr(L, s, len));
    api_incr_top(L);
}

void lua_pushstring(lua_State* L, const char* s)
{
    if (s == NULL)
        lua_pushnil(L);
    else
        lua_pushlstring(L, s, strlen(s));
}

const char* lua_pushvfstring(lua_State* L, const char* fmt, va_list argp)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    const char* ret = luaO_pushvfstring(L, fmt, argp);
    return ret;
}

const char* lua_pushfstringL(lua_State* L, const char* fmt, ...)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    va_list argp;
    va_start(argp, fmt);
    const char* ret = luaO_pushvfstring(L, fmt, argp);
    va_end(argp);
    return ret;
}

// Luwu Classes (rfcs/classes): whether a C function pushed now is a builtin (Closure::isbuiltin). A function a standard
// library opens is one, and so is a function a builtin makes while it runs (coroutine.wrap's wrapper). Any other comes
// from the embedder.
static bool pushingbuiltin(lua_State* L)
{
    const TValue* running = L->ci->func;
    bool inbuiltin = ttisfunction(running) && clvalue(running)->isC && clvalue(running)->isbuiltin;
    return L->global->openingbuiltins > 0 || inbuiltin;
}

void lua_pushcclosurek(lua_State* L, lua_CFunction fn, const char* debugname, int nup, lua_Continuation cont)
{
    api_check(L, fn != nullptr);
    api_check(L, nup >= 0);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    api_checknelems(L, nup);
    Closure* cl = luaF_newCclosure(L, nup, getcurrenv(L));
    cl->isbuiltin = pushingbuiltin(L);
    cl->c.f = fn;
    cl->c.cont = cont;
    cl->c.debugname = debugname;
    L->top -= nup;
    while (nup--)
        setobj2n(L, &cl->c.upvals[nup], L->top + nup);
    setclvalue(L, L->top, cl);
    LUAU_ASSERT(iswhite(obj2gco(cl)));
    api_incr_top(L);
}

void* lua_pushcclosurewithdatak(lua_State* L, lua_CFunction fn, const char* debugname, lua_Continuation cont, size_t size, lua_ClosureWithDataFree dtor)
{
    LUAU_ASSERT(FFlag::LuwuFatCClosure);
    
    api_check(L, fn != nullptr);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    Closure* cl = luaF_newFatCclosure(L, size, getcurrenv(L));
    cl->isbuiltin = pushingbuiltin(L);
    cl->fatc.f = fn;
    cl->fatc.cont = cont;
    cl->fatc.debugname = debugname;
    cl->fatc.dtor = dtor;
    cl->fatc.size = size;
    setclvalue(L, L->top, cl);
    LUAU_ASSERT(iswhite(obj2gco(cl)));
    api_incr_top(L);
    return (void*)cl->fatc.data;
}

void* lua_pushdatacfunctionk(
    lua_State* L,
    lua_DataCFunction fn,
    const char* debugname,
    lua_Continuation cont,
    size_t size,
    lua_ClosureWithDataFree dtor
)
{
    api_check(L, fn != nullptr);
    void* data = lua_pushcclosurewithdatak(L, luaF_calldatacfunction, debugname, cont, size, dtor);
    clvalue(L->top - 1)->fatc.df = fn;
    return data;
}

void* lua_getcclosuredata(lua_State* L)
{
    LUAU_ASSERT(FFlag::LuwuFatCClosure);
        
    Closure* cl = curr_func(L);
    if (cl && cl->isC == 2)
        return (void*)cl->fatc.data;
    return nullptr;
}

void lua_pushboolean(lua_State* L, int b)
{
    ensure_stack(L, 1);
    setbvalue(L->top, (b != 0)); // ensure that true is 1
    api_incr_top(L);
}

void lua_pushlightuserdatatagged(lua_State* L, void* p, int tag)
{
    ensure_stack(L, 1);
    api_check(L, unsigned(tag) < LUA_LUTAG_LIMIT);
    setpvalue(L->top, p, tag);
    api_incr_top(L);
}

int lua_pushthread(lua_State* L)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    setthvalue(L, L->top, L);
    api_incr_top(L);
    return L->global->mainthread == L;
}

/*
** get functions (Lua -> stack)
*/

int lua_gettable(lua_State* L, int idx)
{
    api_checknelems(L, 1);
    luaC_threadbarrier(L);
    StkId t = index2addr(L, idx);
    api_checkvalidindex(L, t);
    luaV_gettable(L, t, L->top - 1, L->top - 1);
    return ttype(L->top - 1);
}

int lua_getfield(lua_State* L, int idx, const char* k)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId t = index2addr(L, idx);
    api_checkvalidindex(L, t);
    TValue key;
    setsvalue(L, &key, luaS_new(L, k));
    luaV_gettable(L, t, &key, L->top);
    api_incr_top(L);
    return ttype(L->top - 1);
}

int lua_rawgetfield(lua_State* L, int idx, const char* k)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId t = index2addr(L, idx);
    LuaTable* h = checktable(L, t);
    TValue key;
    setsvalue(L, &key, luaS_new(L, k));
    setobj2s(L, L->top, luaH_getstr(h, tsvalue(&key)));
    api_incr_top(L);
    return ttype(L->top - 1);
}

int lua_rawget(lua_State* L, int idx)
{
    luaC_threadbarrier(L);
    StkId t = index2addr(L, idx);
    setobj2s(L, L->top - 1, luaH_get(checktable(L, t), L->top - 1));
    return ttype(L->top - 1);
}

int lua_rawgeti(lua_State* L, int idx, int n)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId t = index2addr(L, idx);
    setobj2s(L, L->top, luaH_getnum(checktable(L, t), n));
    api_incr_top(L);
    return ttype(L->top - 1);
}

int lua_rawgetptagged(lua_State* L, int idx, void* p, int tag)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId t = index2addr(L, idx);
    setobj2s(L, L->top, luaH_getp(checktable(L, t), p, tag));
    api_incr_top(L);
    return ttype(L->top - 1);
}

void lua_createtable(lua_State* L, int narray, int nrec)
{
    api_check(L, narray >= 0 && nrec >= 0);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    sethvalue(L, L->top, luaH_new(L, narray, nrec));
    api_incr_top(L);
}

void lua_createstringarray(lua_State* L, const char* const* data, const size_t* lens, int n)
{
    api_check(L, n >= 0);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    LuaTable* t = luaH_new(L, n, 0);
    sethvalue(L, L->top, t);
    api_incr_top(L);

    // The table is on the stack and holds every finished batch, so the GC can step between batches
    TString* batch[LUAS_BATCH];
    for (int first = 0; first < n; first += LUAS_BATCH)
    {
        int count = n - first < LUAS_BATCH ? n - first : LUAS_BATCH;
        luaS_newlstrbatch(L, data + first, lens + first, count, batch);
        for (int i = 0; i < count; i++)
        {
            TValue* slot = &t->array[first + i];
            setsvalue(L, slot, batch[i]);
            luaC_barriert(L, t, slot);
        }
        luaC_checkGC(L);
    }
}

void lua_setreadonly(lua_State* L, int objindex, int enabled)
{
    const TValue* o = index2addr(L, objindex);
    LuaTable* t = checktable(L, o);
    api_check(L, t != hvalue(registry(L)));
    t->readonly = bool(enabled);
}

int lua_getreadonly(lua_State* L, int objindex)
{
    const TValue* o = index2addr(L, objindex);
    LuaTable* t = checktable(L, o);
    int res = t->readonly;
    return res;
}

void lua_setsafeenv(lua_State* L, int objindex, int enabled)
{
    const TValue* o = index2addr(L, objindex);
    LuaTable* t = checktable(L, o);
    t->safeenv = bool(enabled);
}

int lua_getmetatable(lua_State* L, int objindex)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    LuaTable* mt = NULL;
    const TValue* obj = index2addr(L, objindex);
    switch (ttype(obj))
    {
    case LUA_TTABLE:
        mt = hvalue(obj)->metatable;
        break;
    case LUA_TUSERDATA:
        mt = uvalue(obj)->metatable;
        break;
    case LUA_TOBJECT:
    case LUA_TCLASS:
        // Luwu Classes (rfcs/classes): class and object metatables are locked down and never
        // exposed, so these behave like a primitive without a metatable (such as `number`). Upstream
        // returns an object's class's instance metatable, and the global metatable of the type for a class.
        mt = NULL;
        break;
    default:
        mt = L->global->mt[ttype(obj)];
        break;
    }
    if (mt)
    {
        sethvalue(L, L->top, mt);
        api_incr_top(L);
    }
    return mt != NULL;
}

void lua_getfenv(lua_State* L, int idx)
{
    if (FFlag::LuwuNoFenv)
        luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_UNSUPPORTED, NULL, luaG_errortext(L, "'getfenv' is disabled"));

    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId o = index2addr(L, idx);
    api_checkvalidindex(L, o);
    switch (ttype(o))
    {
    case LUA_TFUNCTION:
        sethvalue(L, L->top, clvalue(o)->env);
        break;
    case LUA_TTHREAD:
        sethvalue(L, L->top, thvalue(o)->gt);
        break;
    default:
        setnilvalue(L->top);
        break;
    }
    api_incr_top(L);
}

/*
** set functions (stack -> Lua)
*/

void lua_settable(lua_State* L, int idx)
{
    api_checknelems(L, 2);
    StkId t = index2addr(L, idx);
    api_checkvalidindex(L, t);
    luaV_settable(L, t, L->top - 2, L->top - 1);
    L->top -= 2; // pop index and value
}

void lua_setfield(lua_State* L, int idx, const char* k)
{
    api_checknelems(L, 1);
    StkId t = index2addr(L, idx);
    api_checkvalidindex(L, t);
    TValue key;
    setsvalue(L, &key, luaS_new(L, k));
    luaV_settable(L, t, &key, L->top - 1);
    L->top--;
}

void lua_rawsetfield(lua_State* L, int idx, const char* k)
{
    api_checknelems(L, 1);
    StkId t = index2addr(L, idx);
    if (checktable(L, t)->readonly)
        luaG_readonlyerror(L);
    setobj2t(L, luaH_setstr(L, hvalue(t), luaS_new(L, k)), L->top - 1);
    luaC_barriert(L, hvalue(t), L->top - 1);
    L->top--;
}

void lua_rawset(lua_State* L, int idx)
{
    api_checknelems(L, 2);
    StkId t = index2addr(L, idx);
    if (checktable(L, t)->readonly)
        luaG_readonlyerror(L);
    setobj2t(L, luaH_set(L, hvalue(t), L->top - 2), L->top - 1);
    luaC_barriert(L, hvalue(t), L->top - 1);
    L->top -= 2;
}

void lua_rawseti(lua_State* L, int idx, int n)
{
    api_checknelems(L, 1);
    StkId o = index2addr(L, idx);
    if (checktable(L, o)->readonly)
        luaG_readonlyerror(L);
    setobj2t(L, luaH_setnum(L, hvalue(o), n), L->top - 1);
    luaC_barriert(L, hvalue(o), L->top - 1);
    L->top--;
}

void lua_rawsetptagged(lua_State* L, int idx, void* p, int tag)
{
    api_checknelems(L, 1);
    StkId o = index2addr(L, idx);
    if (checktable(L, o)->readonly)
        luaG_readonlyerror(L);
    setobj2t(L, luaH_setp(L, hvalue(o), p, tag), L->top - 1);
    luaC_barriert(L, hvalue(o), L->top - 1);
    L->top--;
}

int lua_setmetatable(lua_State* L, int objindex)
{
    api_checknelems(L, 1);
    TValue* obj = index2addr(L, objindex);
    api_checkvalidindex(L, obj);
    LuaTable* mt = NULL;
    if (!ttisnil(L->top - 1))
    {
        mt = checktable(L, L->top - 1);
    }
    switch (ttype(obj))
    {
    case LUA_TTABLE:
    {
        if (hvalue(obj)->readonly)
            luaG_readonlyerror(L);
        hvalue(obj)->metatable = mt;
        if (mt)
            luaC_objbarrier(L, hvalue(obj), mt);
        break;
    }
    case LUA_TUSERDATA:
    {
        uvalue(obj)->metatable = mt;
        if (mt)
            luaC_objbarrier(L, uvalue(obj), mt);
        break;
    }
    case LUA_TOBJECT:
    case LUA_TCLASS:
    {
        // Luwu Classes (rfcs/classes): the default case would install a metatable for every value
        // of the type, which the language doesn't allow for classes and objects. Upstream takes the
        // default case for both.
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_UNSUPPORTED, obj,
            luaG_errortext(L, "cannot set the metatable of a %s", luaT_typenames[ttype(obj)])
        );
    }
    default:
    {
        L->global->mt[ttype(obj)] = mt;
        break;
    }
    }
    L->top--;
    return 1;
}

int lua_setfenv(lua_State* L, int idx)
{
    if (FFlag::LuwuNoFenv)
        luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_UNSUPPORTED, NULL, luaG_errortext(L, "'setfenv' is disabled"));

    int res = 1;
    api_checknelems(L, 1);
    StkId o = index2addr(L, idx);
    api_checkvalidindex(L, o);
    checktable(L, L->top - 1);
    switch (ttype(o))
    {
    case LUA_TFUNCTION:
        clvalue(o)->env = hvalue(L->top - 1);
        break;
    case LUA_TTHREAD:
        thvalue(o)->gt = hvalue(L->top - 1);
        break;
    default:
        res = 0;
        break;
    }
    if (res)
    {
        luaC_objbarrier(L, &gcvalue(o)->gch, hvalue(L->top - 1));
    }
    L->top--;
    return res;
}

/*
** `load' and `call' functions (run Lua code)
*/

#define adjustresults(L, nres) \
    { \
        if (nres == LUA_MULTRET && L->top >= L->ci->top) \
            L->ci->top = L->top; \
    }

void lua_call(lua_State* L, int nargs, int nresults)
{
    api_check(L, nargs >= 0);
    api_check(L, nresults >= LUA_MULTRET);
    api_checknelems(L, nargs + 1);
    api_check(L, L->status == 0);

    if (nresults > nargs + 1)
        ensure_stack(L, nresults - (nargs + 1));

    StkId func = L->top - (nargs + 1);

    luaD_call(L, func, nresults);

    adjustresults(L, nresults);
}

/*
** Execute a protected call.
*/
// data to `f_call'
struct CallS
{
    StkId func;
    int nresults;
};

static void f_call(lua_State* L, void* ud)
{
    struct CallS* c = cast_to(struct CallS*, ud);
    luaD_callint(L, c->func, c->nresults, /* preparereentry */ false);
}

int lua_pcall(lua_State* L, int nargs, int nresults, int errfunc)
{
    api_check(L, nargs >= 0);
    api_check(L, nresults >= LUA_MULTRET);
    api_checknelems(L, nargs + 1);
    api_check(L, L->status == 0);

    if (nresults > nargs + 1)
        ensure_stack(L, nresults - (nargs + 1));

    ptrdiff_t func = 0;
    if (errfunc != 0)
    {
        StkId o = index2addr(L, errfunc);
        api_checkvalidindex(L, o);
        func = savestack(L, o);
    }
    struct CallS c;
    c.func = L->top - (nargs + 1); // function to be called
    c.nresults = nresults;

    int status = luaD_pcall(L, f_call, &c, savestack(L, c.func), func);

    adjustresults(L, nresults);
    return status;
}

int lua_pcallmulti(lua_State* L, int nargs, int nresults, int errfunc)
{
    LUAU_ASSERT(FFlag::LuwuPcallMulti);
    api_check(L, nargs >= 0);
    api_check(L, nresults >= LUA_MULTRET);
    api_checknelems(L, nargs + 1);
    api_check(L, L->status == 0);

    if (nresults > nargs + 1)
        ensure_stack(L, nresults - (nargs + 1));

    ptrdiff_t func = 0;
    if (errfunc != 0)
    {
        StkId o = index2addr(L, errfunc);
        api_checkvalidindex(L, o);
        func = savestack(L, o);
    }
    struct CallS c;
    c.func = L->top - (nargs + 1); // function to be called
    c.nresults = nresults;

    int status = luaD_pcall_multi(L, f_call, &c, savestack(L, c.func), func);

    adjustresults(L, nresults);
    return status;
}

/*
** Execute a protected C call.
*/
// data to `f_Ccall'
struct CCallS
{
    lua_CFunction func;
    void* ud;
};

static void f_Ccall(lua_State* L, void* ud)
{
    struct CCallS* c = cast_to(struct CCallS*, ud);

    if (!lua_checkstack(L, 2))
        luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_STACKOVERFLOW, NULL, luaG_errortext(L, "stack limit"));

    lua_pushcclosurek(L, c->func, nullptr, 0, nullptr);
    lua_pushlightuserdata(L, c->ud);
    luaD_call(L, L->top - 2, 0);
}

int lua_cpcall(lua_State* L, lua_CFunction func, void* ud)
{
    api_check(L, L->status == 0);
    api_check(L, func != nullptr);

    struct CCallS c;
    c.func = func;
    c.ud = ud;

    return luaD_pcall(L, f_Ccall, &c, savestack(L, L->top), 0);
}

int lua_rawpcall(lua_State* L, int nargs, void (*func)(lua_State* L, void* ud), void* ud)
{
    api_check(L, func != nullptr);
    api_checknelems(L, nargs);
    return luaD_pcall(L, func, ud, savestack(L, L->top - nargs), 0);
}

int lua_status(lua_State* L)
{
    return L->status;
}

int lua_costatus(lua_State* L, lua_State* co)
{
    api_check(L, co != nullptr);
    api_check(L, L->global == co->global);

    if (co == L)
        return LUA_CORUN;
    if (co->status == LUA_YIELD)
        return LUA_COSUS;
    if (co->status == LUA_BREAK)
        return LUA_CONOR;
    if (co->status != 0) // some error occurred
        return LUA_COERR;
    if (co->ci != co->base_ci) // does it have frames?
        return LUA_CONOR;
    if (co->top == co->base)
        return LUA_COFIN;
    return LUA_COSUS; // initial state
}

int lua_hasfinalizers(lua_State* L)
{
    return L->finalizers ? 1 : 0;
}

// Raises an `Error.InvalidState` with `message`, for a coroutine whose finalizers can't run or that can't get another one
static l_noret raisefinalizererror(lua_State* L, const char* message)
{
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, NULL, luaG_errortext(L, "%s", message));
}

static int runfinalizery(lua_State* L)
{
    lua_State* co = lua_tothread(L, lua_upvalueindex(1));
    FinallyResult result = (FinallyResult)lua_tointeger(L, lua_upvalueindex(2));

    if (!co)
    {
        raisefinalizererror(L, "finalizer function has already been called");
    }

    if (co == L)
    {
        raisefinalizererror(L, "cannot finalize running thread");
    }

    if (!co->finalizers)
    {
        raisefinalizererror(L, "coroutine has no pending finalizers");
    }

    // luaD_runfinalizers expects a thread, followed by the finalizer state
    lua_settop(L, 0);
    lua_pushvalue(L, lua_upvalueindex(1));

    // clear the thread upvalue so that future calls will error immediately
    setnilvalue(index2addr(L, lua_upvalueindex(1)));

    if (result == FinallyResult::Cancelled)
    {
        luaD_preparefinalizestate(L, co, result);
        lua_resetthread(co);
    }
    else
    {
        luaD_preparefinalize(L, co, result);
    }

    return luaD_runfinalizers(L, /* returnstatus */ false);
}

static int runfinalizercont(lua_State* L, int status)
{
    if (status != LUA_OK)
        luaD_throw(L, status);

    return luaD_runfinalizers(L, /* returnstatus */ false);
}

void lua_pushfinalizerfunction(lua_State* L, lua_State* co, int toclose)
{
    api_check(L, L->status == LUA_OK);
    api_check(L, co != nullptr && co != L);
    api_check(L, L->global == co->global);
    api_check(L, co->finalizers != nullptr);

    if (toclose)
        api_check(L, co->status == LUA_OK || co->status == LUA_YIELD);
    else
        api_check(L, co->status != LUA_YIELD && co->status != LUA_BREAK);

    // push thread
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    setthvalue(L, L->top, co);
    api_incr_top(L);

    lua_pushinteger(L, toclose ? FinallyResult::Cancelled : (co->status == LUA_OK ? FinallyResult::Finished : FinallyResult::Error));

    lua_pushcclosurek(L, runfinalizery, "finalize", 2, runfinalizercont);
}

void lua_addfinalizer(lua_State* L, lua_State* co, int idx)
{
    api_check(L, co != nullptr);
    api_check(L, !lua_isnoneornil(L, idx));

    if (co == lua_mainthread(L))
    {
        raisefinalizererror(L, "cannot register a finalizer on the main thread");
    }

    int status = lua_costatus(L, co);
    if (status == LUA_COFIN || status == LUA_COERR)
    {
        raisefinalizererror(L, "cannot register a finalizer on dead coroutine");
    }

    if (LUAU_UNLIKELY(!!L->global->cb.userfinalizer))
        L->global->cb.userfinalizer(L, co);

    StkId cb = index2addr(L, idx);

    // create a callback table if it's not ready
    if (co->finalizers == nullptr)
    {
        co->finalizers = luaH_new(L, 1, 0);
        luaC_objbarrier(L, co, co->finalizers);
    }

    // add a new item
    TValue* slot = luaH_setnum(L, co->finalizers, luaH_getn(co->finalizers) + 1);
    setobj2t(L, slot, cb);
    luaC_barriert(L, co->finalizers, cb);
}

void* lua_getthreaddata(lua_State* L)
{
    return L->userdata;
}

void lua_setthreaddata(lua_State* L, void* data)
{
    L->userdata = data;
}

lua_ThreadStateChangeCb lua_getthreadstatechangecb(lua_State* L)
{
    return L->statechangecb;
}

void lua_setthreadstatechangecb(lua_State* L, lua_ThreadStateChangeCb cb)
{
    L->statechangecb = cb;
} 

/*
** Garbage-collection function
*/

int lua_gc(lua_State* L, int what, int data)
{
    int res = 0;
    condhardmemtests(luaC_validate(L), 1);
    global_State* g = L->global;
    switch (what)
    {
    case LUA_GCSTOP:
    {
        g->GCthreshold = SIZE_MAX;
        break;
    }
    case LUA_GCRESTART:
    {
        g->GCthreshold = g->totalbytes;
        break;
    }
    case LUA_GCCOLLECT:
    {
        if (g->gcdisabled != 0)
            break;

        luaC_fullgc(L);
        break;
    }
    case LUA_GCCOUNT:
    {
        // GC values are expressed in Kbytes: #bytes/2^10
        res = cast_int(g->totalbytes >> 10);
        break;
    }
    case LUA_GCCOUNTB:
    {
        res = cast_int(g->totalbytes & 1023);
        break;
    }
    case LUA_GCISRUNNING:
    {
        res = (g->GCthreshold != SIZE_MAX);
        break;
    }
    case LUA_GCSTEP:
    {
        if (g->gcdisabled != 0)
            break;

        size_t amount = (cast_to(size_t, data) << 10);
        ptrdiff_t oldcredit = g->gcstate == GCSpause ? 0 : g->GCthreshold - g->totalbytes;

        // temporarily adjust the threshold so that we can perform GC work
        if (amount <= g->totalbytes)
            g->GCthreshold = g->totalbytes - amount;
        else
            g->GCthreshold = 0;

#ifdef LUAI_GCMETRICS
        double startmarktime = g->gcmetrics.currcycle.marktime;
        double startsweeptime = g->gcmetrics.currcycle.sweeptime;
#endif

        // track how much work the loop will actually perform
        size_t actualwork = 0;

        while (g->GCthreshold <= g->totalbytes)
        {
            size_t stepsize = luaC_step(L, false);

            actualwork += stepsize;

            if (g->gcstate == GCSpause)
            {            // end of cycle?
                res = 1; // signal it
                break;
            }
        }

#ifdef LUAI_GCMETRICS
        // record explicit step statistics
        GCCycleMetrics* cyclemetrics = g->gcstate == GCSpause ? &g->gcmetrics.lastcycle : &g->gcmetrics.currcycle;

        double totalmarktime = cyclemetrics->marktime - startmarktime;
        double totalsweeptime = cyclemetrics->sweeptime - startsweeptime;

        if (totalmarktime > 0.0)
        {
            cyclemetrics->markexplicitsteps++;

            if (totalmarktime > cyclemetrics->markmaxexplicittime)
                cyclemetrics->markmaxexplicittime = totalmarktime;
        }

        if (totalsweeptime > 0.0)
        {
            cyclemetrics->sweepexplicitsteps++;

            if (totalsweeptime > cyclemetrics->sweepmaxexplicittime)
                cyclemetrics->sweepmaxexplicittime = totalsweeptime;
        }
#endif

        // if cycle hasn't finished, advance threshold forward for the amount of extra work performed
        if (g->gcstate != GCSpause)
        {
            // if a new cycle was triggered by explicit step, old 'credit' of GC work is 0
            ptrdiff_t newthreshold = g->totalbytes + actualwork + oldcredit;
            g->GCthreshold = newthreshold < 0 ? 0 : newthreshold;
        }
        break;
    }
    case LUA_GCSETGOAL:
    {
        res = g->gcgoal;
        g->gcgoal = data;
        break;
    }
    case LUA_GCSETSTEPMUL:
    {
        res = g->gcstepmul;
        g->gcstepmul = data;
        break;
    }
    case LUA_GCSETSTEPSIZE:
    {
        // GC values are expressed in Kbytes: #bytes/2^10
        res = g->gcstepsize >> 10;
        g->gcstepsize = data << 10;
        break;
    }
    case LUA_GCISPAUSED:
    {
        res = g->gcstate == GCSpause;
        break;
    }
    default:
        res = -1; // invalid option
    }
    return res;
}

void lua_memorydump(lua_State* L, void* file, lua_CategoryName categoryName)
{
    api_check(L, file != nullptr);

    luaC_dump(L, file, categoryName);
}

/*
** miscellaneous functions
*/

l_noret lua_error(lua_State* L)
{
    api_checknelems(L, 1);

    luaR_writefirstraise(L, L->top - 1);
    luaD_throw(L, LUA_ERRRUN);
}

int lua_raise(lua_State* L)
{
    api_checknelems(L, 1);

    luaR_writefirstraise(L, L->top - 1);

#if LUA_USE_RAISE_BY_RETURN
    return C_CALL_RAISE;
#else
    luaD_throw(L, LUA_ERRRUN);
#endif
}

void lua_pusherror(lua_State* L, lua_ErrorVariant variant, int nargs)
{
    api_check(L, variant >= 0 && variant < LUA_ERROR_COUNT);
    api_check(L, nargs >= 0);
    api_checknelems(L, nargs);

    Class* classdef = luaR_errorvariantclass(L, "lua_pusherror", variant, nargs);
    luaC_threadbarrier(L);
    luaA_pushclass(L, classdef);
    lua_insert(L, -(nargs + 1));
    lua_newobject(L, -(nargs + 1));
}

void lua_seterrorcontext(lua_State* L, int idx, lua_ErrorContext field)
{
    api_check(L, field >= 0 && field < LUA_ERRORCONTEXT_COUNT);
    api_checknelems(L, 1);

    // This runs before anything points into the stack because a GC step can shrink it
    luaC_checkGC(L);
    luaR_seterrorcontext(L, "lua_seterrorcontext", index2addr(L, idx), LuwuContextField(field), L->top - 1);
    L->top--;
}

void lua_seterrorblame(lua_State* L, int idx, lua_ErrorBlame blame)
{
    api_check(L, blame >= 0 && blame < LUA_BLAME_COUNT);

    const TValue* error = index2addr(L, idx);
    if (!luaR_seterrorblame(L, error, LuwuErrorBlame(blame)))
        luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDTYPE, "lua_seterrorblame", "idx", error, "object that implements Error");
}

int lua_next(lua_State* L, int idx)
{
    api_checknelems(L, 1);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId t = index2addr(L, idx);
    int more = luaH_next(L, checktable(L, t), L->top - 1);
    if (more)
    {
        api_incr_top(L);
    }
    else             // no more elements
        L->top -= 1; // remove key
    return more;
}

int lua_arraylength(lua_State* L, int idx)
{
    StkId t = index2addr(L, idx);
    api_check(L, ttistable(t));
    LuaTable* h = hvalue(t);

    int length = luaH_getn(h);
    int count = 0;
    for (int i = 0; i < h->sizearray; i++)
    {
        if (ttisnil(&h->array[i]))
            continue;
        if (i >= length)
            return -1;
        count++;
    }

    // items past the array part are in the hash part, under the numbers after it
    int sizenode = 1 << h->lsizenode;
    for (int i = 0; i < sizenode; i++)
    {
        LuaNode* n = &h->node[i];
        if (ttisnil(gval(n)))
            continue;
        if (!ttisnumber(gkey(n)))
            return -1;
        double key = nvalue(gkey(n));
        bool item = key >= double(h->sizearray + 1) && key <= double(length) && key == double(int(key));
        if (!item)
            return -1;
        count++;
    }

    return count == length ? length : -1;
}

// Reads `o` into `out` for lua_rawiterscalars and lua_rawgetiscalar
static void readscalar(const TValue* o, lua_Scalar* out)
{
    out->type = ttype(o);
    switch (ttype(o))
    {
    case LUA_TBOOLEAN:
        out->boolean = bvalue(o);
        break;
    case LUA_TNUMBER:
        out->number = nvalue(o);
        break;
    case LUA_TINTEGER:
        out->integer = lvalue(o);
        break;
    case LUA_TSTRING:
        out->string = svalue(o);
        out->length = tsvalue(o)->len;
        break;
    default:
        break;
    }
}

int lua_rawiterscalars(lua_State* L, int idx, int iter, lua_Scalar* key, lua_Scalar* value)
{
    StkId t = index2addr(L, idx);
    api_check(L, ttistable(t));
    api_check(L, iter >= 0);

    LuaTable* h = hvalue(t);
    int sizearray = h->sizearray;

    for (; unsigned(iter) < unsigned(sizearray); ++iter)
    {
        TValue* e = &h->array[iter];
        if (!ttisnil(e))
        {
            key->type = LUA_TNUMBER;
            key->number = double(iter + 1);
            readscalar(e, value);
            return iter + 1;
        }
    }

    int sizenode = 1 << h->lsizenode;
    for (; unsigned(iter - sizearray) < unsigned(sizenode); ++iter)
    {
        LuaNode* n = &h->node[iter - sizearray];
        if (!ttisnil(gval(n)))
        {
            TValue k;
            getnodekey(L, &k, n);
            readscalar(&k, key);
            readscalar(gval(n), value);
            return iter + 1;
        }
    }

    return -1;
}

int lua_rawgetiscalar(lua_State* L, int idx, int n, lua_Scalar* value)
{
    StkId t = index2addr(L, idx);
    api_check(L, ttistable(t));
    readscalar(luaH_getnum(hvalue(t), n), value);
    return value->type;
}

int lua_rawiter(lua_State* L, int idx, int iter)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 2);
    StkId t = index2addr(L, idx);
    api_check(L, iter >= 0);

    LuaTable* h = checktable(L, t);
    int sizearray = h->sizearray;

    // first we advance iter through the array portion
    for (; unsigned(iter) < unsigned(sizearray); ++iter)
    {
        TValue* e = &h->array[iter];

        if (!ttisnil(e))
        {
            StkId top = L->top;
            setnvalue(top + 0, double(iter + 1));
            setobj2s(L, top + 1, e);
            api_update_top(L, top + 2);
            return iter + 1;
        }
    }

    int sizenode = 1 << h->lsizenode;

    // then we advance iter through the hash portion
    for (; unsigned(iter - sizearray) < unsigned(sizenode); ++iter)
    {
        LuaNode* n = &h->node[iter - sizearray];

        if (!ttisnil(gval(n)))
        {
            StkId top = L->top;
            getnodekey(L, top + 0, n);
            setobj2s(L, top + 1, gval(n));
            api_update_top(L, top + 2);
            return iter + 1;
        }
    }

    // traversal finished
    return -1;
}

void lua_concat(lua_State* L, int n)
{
    api_check(L, n >= 0);
    api_checknelems(L, n);
    if (n >= 2)
    {
        luaC_checkGC(L);
        luaC_threadbarrier(L);
        luaV_concat(L, n, cast_int(L->top - L->base) - 1);
        L->top -= (n - 1);
    }
    else if (n == 0)
    { // push empty string
        luaC_threadbarrier(L);
        ensure_stack(L, 1);
        setsvalue(L, L->top, luaS_newlstr(L, "", 0));
        api_incr_top(L);
    }
    // else n == 1; nothing to do
}

void lua_arith(lua_State* L, int op)
{
    api_check(L, op >= LUA_OPADD && op <= LUA_OPUNM);
    bool unary = op == LUA_OPUNM;
    api_checknelems(L, unary ? 1 : 2);
    luaC_threadbarrier(L);

    // the result replaces the first operand, as the VM writes it over a register
    StkId a = L->top - (unary ? 1 : 2);
    StkId b = L->top - 1;
    switch (op)
    {
    case LUA_OPADD:
        luaV_doarithimpl<TM_ADD>(L, a, a, b);
        break;
    case LUA_OPSUB:
        luaV_doarithimpl<TM_SUB>(L, a, a, b);
        break;
    case LUA_OPMUL:
        luaV_doarithimpl<TM_MUL>(L, a, a, b);
        break;
    case LUA_OPDIV:
        luaV_doarithimpl<TM_DIV>(L, a, a, b);
        break;
    case LUA_OPIDIV:
        luaV_doarithimpl<TM_IDIV>(L, a, a, b);
        break;
    case LUA_OPMOD:
        luaV_doarithimpl<TM_MOD>(L, a, a, b);
        break;
    case LUA_OPPOW:
        luaV_doarithimpl<TM_POW>(L, a, a, b);
        break;
    case LUA_OPUNM:
        luaV_doarithimpl<TM_UNM>(L, a, a, a);
        break;
    }
    if (!unary)
        L->top--;
}

void* lua_newuserdatatagged(lua_State* L, size_t sz, int tag)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT || tag == UTAG_PROXY);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    Udata* u = luaU_newudata(L, sz, tag);
    setuvalue(L, L->top, u);
    api_incr_top(L);
    return u->data;
}

void* lua_newuserdatataggedwithmetatable(lua_State* L, size_t sz, int tag)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    Udata* u = luaU_newudata(L, sz, tag);

    // currently, we always allocate unmarked objects, so forward barrier can be skipped
    LUAU_ASSERT(!isblack(obj2gco(u)));

    LuaTable* h = L->global->udatamt[tag];
    api_check(L, h != nullptr);

    u->metatable = h;

    setuvalue(L, L->top, u);
    api_incr_top(L);
    return u->data;
}

void* lua_newuserdatadtor(lua_State* L, size_t sz, lua_Destructor dtor)
{
    api_check(L, dtor != nullptr);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    // make sure sz + sizeof(dtor) doesn't overflow; luaU_newdata will reject SIZE_MAX correctly
    size_t as = sz < SIZE_MAX - sizeof(dtor) ? sz + sizeof(dtor) : SIZE_MAX;
    Udata* u = luaU_newudata(L, as, UTAG_IDTOR);
    memcpy(&u->data + sz, &dtor, sizeof(dtor));
    setuvalue(L, L->top, u);
    api_incr_top(L);
    return u->data;
}

void* lua_newbuffer(lua_State* L, size_t sz)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    Buffer* b = luaB_newbuffer(L, sz);
    setbufvalue(L, L->top, b);
    api_incr_top(L);
    return b->data;
}

void* lua_newexternalbuffer(lua_State* L, size_t sz, void* data, void* userdata, lua_BufferFree free_cb, int mode)
{
    LUAU_ASSERT(FFlag::LuwuExternallyManagedBuffers);
    api_check(L, mode == 1 || mode == 2);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    Buffer* b = luaB_newexternalbuffer(L, sz, data, userdata, free_cb, mode);
    setbufvalue(L, L->top, b);
    api_incr_top(L);
    return b->data;
}

int lua_getbuffermode(lua_State* L, int idx)
{
    StkId p = index2addr(L, idx);
    return ttisbuffer(p) ? bufvalue(p)->mode : LUA_BLUAU;
}

void* lua_getbufferuserdata(lua_State* L, int idx)
{
    StkId p = index2addr(L, idx);
    return ttisbuffer(p) ? bufvalue(p)->userdata : nullptr;
}

const char* lua_pushexternalstring(lua_State* L, const char* data, size_t len, void* userdata, lua_StringFree free_cb)
{
    LUAU_ASSERT(FFlag::LuwuExternalString);
    if (!FFlag::DebugLuwuAllowNonNullTerminatedStrings)
        api_check(L, data[len] == '\0');
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    TString* ts = luaS_newexternallstr(L, data, len, userdata, free_cb);
    setsvalue(L, L->top, ts);
    api_incr_top(L);
    return getstr(ts);
}

int lua_isstringexternal(lua_State* L, int idx)
{
    LUAU_ASSERT(FFlag::LuwuExternalString);
    StkId p = index2addr(L, idx);
    return ttisstring(p) ? (!tsisinline(tsvalue(p))) : 0;
}

void* lua_getstringexternaluserdata(lua_State* L, int idx)
{
    LUAU_ASSERT(FFlag::LuwuExternalString);
    StkId p = index2addr(L, idx);
    if (ttisstring(p) && !tsisinline(tsvalue(p)))
    {
        return tsvalue(p)->ext.userdata;
    }
    return nullptr;
}

// Luwu Classes (rfcs/classes): the class a class-or-object value belongs to, or NULL for any other
// value.
static Class* classofvalue(const TValue* o)
{
    if (ttisclass(o))
        return classvalue(o);
    return ttisobject(o) ? objectvalue(o)->lclass : NULL;
}

// classofvalue, for a value that has to be a class or an object
static Class* checkclassofvalue(lua_State* L, const TValue* o)
{
    Class* classdef = classofvalue(o);
    if (!classdef)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "class or object", o,
            luaG_errortext(L, "expected a class or object, got %s", luaT_objtypename(L, o))
        );
    return classdef;
}

// The offset of the member in `*classdef`, the class or trait that has it, or LUAR_NOMEMBER
static uint32_t findclassmember(lua_State* L, int idx, const char* membername, Class** classdef)
{
    const TValue* o = index2addr(L, idx);
    TString* name = luaS_new(L, membername);

    // Luwu Tags (rfcs/tags.md): the member is the one of the trait the tag gets it from
    const LuaTable* tagtraits = ttistag(o) ? luaY_traitsof(L->global, o) : NULL;
    if (tagtraits)
        return luaR_tagmember(o, tagtraits, name, classdef);

    *classdef = checkclassofvalue(L, o);

    return ttisclass(o) ? luaR_classvalueoffset(*classdef, name) : luaR_memberoffset(*classdef, name);
}

void lua_setclassopaque(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    Class* classdef = checkclassofvalue(L, o);

    // every opaque class implements an opaque trait (luaR_implements) and none of them has the trait's members
    if (classdef->istrait)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "class or object", o,
            luaG_errortext(L, "lua_setclassopaque expects a class or object, got the trait '%s'", getstr(classdef->name))
        );

    classdef->isopaque = true;
}

int lua_istrait(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    return ttisclass(o) && classvalue(o)->istrait;
}

void lua_packbundle(lua_State* L, int n)
{
    api_checknelems(L, n);
    // an empty bundle is a net push
    ensure_stack(L, 1);
    luaC_checkGC(L);
    luaC_threadbarrier(L);

    // A new object is white, so storing into it needs no barrier
    Object* bundle = luaR_newbundleuninit(L, n, "lua_packbundle");
    TValue* members = luaR_members(bundle);
    for (int i = 0; i < n; i++)
        setobj(L, &members[i], L->top - n + i);
    luaR_sealbundle(bundle);

    L->top -= n;
    setobjectvalue(L, L->top, bundle);
    api_incr_top(L);
}

int lua_unpackbundle(lua_State* L, int idx)
{
    const TValue* value = index2addr(L, idx);
    int size = luaR_bundlesize(value);
    if (size < 0)
        return -1;

    // the bundle is on the heap, so growing the stack doesn't move it
    const Object* bundle = objectvalue(value);
    lua_rawcheckstack(L, size);
    luaC_threadbarrier(L);
    for (int i = 0; i < size; i++)
    {
        setobj2s(L, L->top, &luaR_members(bundle)[i]);
        api_incr_top(L);
    }
    return size;
}

int lua_isbundle(lua_State* L, int idx)
{
    return luaR_bundlesize(index2addr(L, idx)) >= 0;
}

void lua_newobject(lua_State* L, int idx)
{
    // a GC step can shrink the stack, so it runs before `cls` points into it
    luaC_checkGC(L);
    luaC_threadbarrier(L);

    StkId cls = index2addr(L, idx);
    int nargs = cast_int(L->top - (cls + 1));
    api_check(L, nargs >= 0);

    // Luwu Tags (rfcs/tags.md): `Some` of `tag Some(value: T)`
    if (ttistagconstructor(cls))
    {
        // The constructor runs `__wrap` or a field default. Neither can yield because nothing here finishes the
        // construction after one. The extra C call level makes lua_yield refuse (see luaR_initpodobject)
        L->nCcalls++;
        lua_call(L, nargs, 1);
        L->nCcalls--;
        return;
    }

    if (!ttisclass(cls))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "class", cls,
            luaG_errortext(L, "attempt to construct a %s value", luaT_objtypename(L, cls))
        );

    Class* classdef = classvalue(cls);

    luaR_checktraitsimplemented(L, classdef);

    // Luwu Traits (rfcs/classes/traits.md): constructing a trait calls its `__create`, which replaces the trait in its slot with its result
    if (classdef->istrait)
    {
        setobj2s(L, cls, luaR_traitcreate(L, classdef));
        // `__create` can't yield: a yield returns from lua_call early and the host carries on as if it had finished.
        // The extra C call level makes lua_yield refuse (see luaR_initpodobject)
        L->nCcalls++;
        lua_call(L, nargs, 1);
        L->nCcalls--;
        return;
    }

    // Construction runs here instead of through the class's `__call`. Doing it here skips the private
    // constructor check, because the embedder is trusted. It also reads `__init` by offset rather than
    // as a member, since `__init` is never readable by name. The object replaces the class in its stack
    // slot. That anchors it during construction, and once the arguments are dropped it ends up exactly
    // where the class was.
    ptrdiff_t objectslot = savestack(L, cls);
    Object* object = luaR_newobject(L, classdef);
    setobjectvalue(L, cls, object);

    if (!luaR_hasinit(classdef))
    {
        // an object argument's private fields are read with the embedder's rights, like any access it makes
        luaR_initpodobject(L, classdef, object, cls + 1, nargs, NULL);
        L->top = restorestack(L, objectslot) + 1;
        return;
    }

    const TValue* init = &classdef->slots[classdef->initoffset - classdef->fieldcount];

    if (!lua_checkstack(L, 2 + nargs))
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_STACKOVERFLOW, NULL,
            luaG_errortext(L, "stack overflow (class constructor arguments)")
        );
    cls = restorestack(L, objectslot);
    setobj2s(L, L->top, init);
    setobj2s(L, L->top + 1, cls);
    for (int i = 0; i < nargs; i++)
        setobj2s(L, L->top + 2 + i, cls + 1 + i);
    L->top += 2 + nargs;

    // `__init` can't yield: a yield returns from lua_call early, and nothing here finishes the construction after it.
    // The extra C call level makes lua_yield refuse (see luaR_initpodobject)
    L->nCcalls++;
    lua_call(L, 1 + nargs, 0);
    L->nCcalls--;

    L->top = restorestack(L, objectslot) + 1;
}

int lua_getmemberaccess(lua_State* L, int idx, const char* membername)
{
    Class* classdef;
    uint32_t offset = findclassmember(L, idx, membername, &classdef);
    if (offset == LUAR_NOMEMBER)
        return LUA_MEMBERMISSING;

    return (classdef->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) ? LUA_MEMBERPRIVATE : LUA_MEMBERPUBLIC;
}

int lua_ismemberconst(lua_State* L, int idx, const char* membername)
{
    Class* classdef;
    uint32_t offset = findclassmember(L, idx, membername, &classdef);
    if (offset == LUAR_NOMEMBER)
        return 0;

    // functions (static members) are always immutable; a field on the class value is unless it's const
    bool function = offset >= classdef->fieldcount && !(classdef->members[offset].flags & LBC_CLASSMEMBER_FIELD);
    return function || (classdef->members[offset].flags & LBC_CLASSMEMBER_CONST) != 0;
}

// Whether a trait the class implements, directly or through `needs`, declares `name` final. The class's own copy of a
// trait's function doesn't carry the trait's `final` flag.
static bool finalintrait(const Class* classdef, TString* name)
{
    for (uint32_t i = 0; i < classdef->traitcount; i++)
    {
        const Class* trait = classdef->traits[i].trait;
        uint32_t offset = luaR_instanceoffset(trait, name, Luau::PlacementWord::Objects);
        if (offset != LUAR_NOMEMBER && (trait->members[offset].flags & LBC_CLASSMEMBER_FINAL))
            return true;
    }

    return false;
}

int lua_ismemberfinal(lua_State* L, int idx, const char* membername)
{
    Class* classdef;
    uint32_t offset = findclassmember(L, idx, membername, &classdef);
    if (offset == LUAR_NOMEMBER)
        return 0;

    if (classdef->members[offset].flags & LBC_CLASSMEMBER_FINAL)
        return 1;

    return finalintrait(classdef, luaS_new(L, membername));
}

int lua_classimplements(lua_State* L, int idx, int traitidx)
{
    const TValue* trait = index2addr(L, traitidx);
    if (!ttisclass(trait) || !classvalue(trait)->istrait)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "trait", trait,
            luaG_errortext(L, "expected a trait, got %s", luaT_objtypename(L, trait))
        );

    return luaR_anyimplements(L, index2addr(L, idx), classvalue(trait));
}

const char* lua_getclassname(lua_State* L, int idx)
{
    Class* classdef = classofvalue(index2addr(L, idx));
    return classdef ? getstr(classdef->name) : NULL;
}

// Whether the class has members that are functions, other than the constructor and the defaults a POD class computes
static bool classhasmethods(const Class* classdef)
{
    if (classdef->objectmetatable)
        return true;

    for (uint32_t offset = classdef->fieldcount; offset < classdef->membercount; offset++)
    {
        bool constructor = offset == classdef->initoffset;
        bool defaults = offset == classdef->poddefaultsoffset;
        if (!constructor && !defaults && ttisfunction(&classdef->slots[offset - classdef->fieldcount]))
            return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): the object fields a data file can name. The slot of a trait's per-object scoped
// field has no name.
static uint32_t namedobjectfields(const Class* classdef)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < classdef->fieldcount; i++)
        count += classdef->members[i].name ? 1 : 0;
    return count;
}

// Luwu Tags (rfcs/tags.md): the field that a call on the tag `o`'s constructor fills with its one argument. NULL for any other
// value, and for a tag whose `__wrap` computes the field.
static TString* tagconstructorfield(lua_State* L, const TValue* o)
{
    TString* field = ttistag(o) ? luaY_field(L->global, tagid(o)) : NULL;
    const LuaTable* traits = field ? luaY_traitsof(L->global, o) : NULL;
    return traits && luaR_tagwrap(L, traits) ? NULL : field;
}

int lua_getclassdatashape(lua_State* L, int idx, int* hasmethods)
{
    const TValue* o = index2addr(L, idx);
    if (ttistag(o))
    {
        *hasmethods = luaY_traitsof(L->global, o) != NULL;
        TString* field = tagconstructorfield(L, o);
        if (!field)
            return LUA_CLASSDATA_NONE;

        lua_createtable(L, 1, 0);
        ensure_stack(L, 1);
        setsvalue(L, L->top, field);
        api_incr_top(L);
        lua_rawseti(L, -2, 1);
        return LUA_CLASSDATA_POSITIONAL;
    }

    const Class* classdef = checkclassofvalue(L, o);
    *hasmethods = classhasmethods(classdef);

    // A data file writes a primary constructor's arguments in parameter order (Class::parameterfields). Luwu
    // Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a class's positions are for
    // destructuring and needn't follow its parameters.
    int shape = LUA_CLASSDATA_TABLE;
    if (classdef->parametercount >= 0)
    {
        bool coversfields = uint32_t(classdef->parametercount) == namedobjectfields(classdef);
        shape = coversfields ? LUA_CLASSDATA_POSITIONAL : LUA_CLASSDATA_NONE;
    }
    else if (luaR_hasinit(classdef))
        shape = LUA_CLASSDATA_NONE;

    if (shape == LUA_CLASSDATA_NONE)
        return shape;

    uint32_t slots = shape == LUA_CLASSDATA_POSITIONAL ? uint32_t(classdef->parametercount) : classdef->fieldcount;
    lua_createtable(L, int(slots), 0);
    int count = 0;
    for (uint32_t i = 0; i < slots; i++)
    {
        uint32_t offset = shape == LUA_CLASSDATA_POSITIONAL ? classdef->parameterfields[i] : i;

        TString* name = classdef->members[offset].name;
        if (!name)
            continue;

        ensure_stack(L, 1);
        setsvalue(L, L->top, name);
        api_incr_top(L);
        lua_rawseti(L, -2, ++count);
    }

    return shape;
}

const char* lua_getclasstypeof(lua_State* L, int idx)
{
    Class* classdef = classofvalue(index2addr(L, idx));
    return classdef && classdef->typeofname ? getstr(classdef->typeofname) : NULL;
}

int lua_classof(lua_State* L, int idx)
{
    // growing the stack moves it, so this goes before `o` points into it
    ensure_stack(L, 1);
    const TValue* o = index2addr(L, idx);
    if (!ttisobject(o))
        return 0;

    luaC_threadbarrier(L);
    setclassvalue(L, L->top, objectvalue(o)->lclass);
    api_incr_top(L);
    return 1;
}

// Luwu Destructuring (rfcs/destructuring.md): the class of the class or object at `idx`, or NULL
static void checknotbuiltin(lua_State* L, const Class* classdef);

// The class of the class or object at `idx`, or NULL. Raises for a builtin class, like the field slot functions.
static const Class* positionalclass(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    const Class* classdef = NULL;
    if (ttisobject(o))
        classdef = objectvalue(o)->lclass;
    else if (ttisclass(o))
        classdef = classvalue(o);

    if (classdef)
        checknotbuiltin(L, classdef);
    return classdef;
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the positions of the value at
// `idx`, an object's or a class or trait value's, as the offsets of their members
struct PositionList
{
    const Class* classdef = NULL;
    const uint32_t* members = NULL;
    int count = -1;

    // the offset of the member at `position` (from 1), or UINT32_MAX for none
    uint32_t offset(int position) const
    {
        return position >= 1 && position <= count ? members[position - 1] : UINT32_MAX;
    }
};

static PositionList positionsof(lua_State* L, int idx)
{
    PositionList list;
    list.classdef = positionalclass(L, idx);
    if (!list.classdef)
        return list;

    bool onvalue = ttisclass(index2addr(L, idx));
    list.members = onvalue ? list.classdef->valuepositions : list.classdef->objectpositions;
    list.count = onvalue ? list.classdef->valuepositioncount : list.classdef->objectpositioncount;
    return list;
}

int lua_getpositionalcount(lua_State* L, int idx)
{
    PositionList list = positionsof(L, idx);
    if (!list.classdef)
        return -1;
    return list.count > 0 ? list.count : 0;
}

int lua_getpositionalname(lua_State* L, int idx, int position)
{
    PositionList list = positionsof(L, idx);
    uint32_t offset = list.offset(position);
    if (offset == UINT32_MAX)
        return 0;

    luaC_threadbarrier(L);
    setsvalue(L, L->top, list.classdef->members[offset].name);
    api_incr_top(L);
    return 1;
}

int lua_getposition(lua_State* L, int idx, int position)
{
    PositionList list = positionsof(L, idx);
    uint32_t offset = list.offset(position);
    if (offset == UINT32_MAX)
        return LUA_TNONE;

    const TValue* o = index2addr(L, idx);
    const Class* classdef = list.classdef;
    if (ttisobject(o))
        luaR_writeerrorigin(L, objectvalue(o));

    const TValue* value = ttisobject(o) ? luaR_lookupmemberatoffset(objectvalue(o), offset)
                                        : &classdef->slots[offset - classdef->fieldcount];

    luaC_threadbarrier(L);
    setobj2s(L, L->top, value);
    api_incr_top(L);
    return ttype(L->top - 1);
}

int lua_getconstructorcount(lua_State* L, int idx)
{
    if (tagconstructorfield(L, index2addr(L, idx)))
        return 1;

    const Class* classdef = positionalclass(L, idx);
    return classdef ? classdef->parametercount : -1;
}

int lua_getconstructorname(lua_State* L, int idx, int param)
{
    const Class* classdef = positionalclass(L, idx);
    TString* name = param == 1 ? tagconstructorfield(L, index2addr(L, idx)) : NULL;
    if (classdef && param >= 1 && param <= classdef->parametercount)
        name = classdef->members[classdef->parameterfields[param - 1]].name;
    if (!name)
        return 0;

    luaC_threadbarrier(L);
    setsvalue(L, L->top, name);
    api_incr_top(L);
    return 1;
}

int lua_classis(lua_State* L, int idx, int classidx)
{
    const TValue* cls = index2addr(L, classidx);
    if (!ttisclass(cls))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "class", cls,
            luaG_errortext(L, "expected a class, got %s", luaT_objtypename(L, cls))
        );

    const TValue* o = index2addr(L, idx);
    return ttisobject(o) && objectvalue(o)->lclass == classvalue(cls);
}

static void pushpayload(lua_State* L, LuwuBuiltinClass kind, int idx)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    luaR_setpayload(L, L->top, kind, index2addr(L, idx));
    api_incr_top(L);
}

void lua_pushsome(lua_State* L, int idx)
{
    pushpayload(L, LUWU_BUILTIN_SOME, idx);
}

void lua_pushresultok(lua_State* L, int idx)
{
    pushpayload(L, LUWU_BUILTIN_OK, idx);
}

void lua_pushresulterr(lua_State* L, int idx)
{
    pushpayload(L, LUWU_BUILTIN_ERR, idx);
}

int lua_issome(lua_State* L, int idx)
{
    return luaY_isbuiltin(L->global, index2addr(L, idx), LUWU_BUILTIN_SOME);
}

int lua_isresultok(lua_State* L, int idx)
{
    return luaY_isbuiltin(L->global, index2addr(L, idx), LUWU_BUILTIN_OK);
}

int lua_isresulterr(lua_State* L, int idx)
{
    return luaY_isbuiltin(L->global, index2addr(L, idx), LUWU_BUILTIN_ERR);
}

int lua_getpayload(lua_State* L, int idx)
{
    TValue payload;
    if (!luaR_getpayload(L, index2addr(L, idx), &payload))
        return LUA_TNONE;

    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    setobj2s(L, L->top, &payload);
    api_incr_top(L);
    return ttype(&payload);

}

int lua_newtag(lua_State* L, const char* name)
{
    ensure_stack(L, 1);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    TString* tname = luaS_new(L, name);
    int id = luaY_register(L, tname, NULL, /* pinned= */ true);
    luaY_settag(L, L->top, id, NULL);
    api_incr_top(L);
    return id;
}

int lua_newtagtype(lua_State* L, const char* name, const char* field)
{
    ensure_stack(L, 1);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    TString* tname = luaS_new(L, name);
    TString* tfield = luaS_new(L, field);
    int id = luaY_register(L, tname, tfield, /* pinned= */ true);
    luaY_settag(L, L->top, id, NULL);
    api_incr_top(L);
    return id;
}

void lua_pushtag(lua_State* L, int id, int idx)
{
    api_check(L, luaY_isregistered(L->global, id));
    api_check(L, index2addr(L, idx) != luaO_nilobject);

    if (!luaY_field(L->global, id))
    {
        TValue tag;
        luaY_settag(L, &tag, id, NULL);
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_UNSUPPORTED, &tag,
            luaG_errortext(L, "Tag '%s' has no field to hold a value", getstr(luaY_name(L->global, id)))
        );
    }

    ensure_stack(L, 1);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    // the payload's address is read after the stack has grown, which moves it
    const TValue* payload = index2addr(L, idx);
    TValue sym;
    luaY_settag(L, &sym, id, payload);
    setobj2s(L, L->top, &sym);
    api_incr_top(L);
}

int lua_istag(lua_State* L, int idx)
{
    return ttistag(index2addr(L, idx));
}

int lua_tagid(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    return ttistag(o) ? tagid(o) : -1;
}

int lua_gettagpayload(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    TValue payload;
    if (!ttistag(o) || !luaY_getpayload(o, &payload))
        return LUA_TNONE;

    ensure_stack(L, 1);
    setobj2s(L, L->top, &payload);
    api_incr_top(L);
    return ttype(&payload);
}

const char* lua_gettagname(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    return ttistag(o) ? getstr(luaY_name(L->global, tagid(o))) : NULL;
}

const char* lua_gettagfield(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    if (!ttistag(o))
        return NULL;

    const TString* field = luaY_field(L->global, tagid(o));
    return field ? getstr(field) : NULL;
}

void lua_pushnewtag(lua_State* L, const char* name, const char* field)
{
    ensure_stack(L, 2);
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    luaY_reserveid(L);

    // both strings stay on the stack while the other allocations run
    setsvalue(L, L->top, luaS_new(L, name));
    api_incr_top(L);
    TString* tfield = NULL;
    if (field)
    {
        tfield = luaS_new(L, field);
        setsvalue(L, L->top, tfield);
        api_incr_top(L);
    }
    StkId slot = L->top - (field ? 2 : 1);
    int id = luaY_register(L, tsvalue(slot), tfield, /* pinned= */ false);
    luaY_settag(L, slot, id, NULL);
    L->top = slot + 1;
}


// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): whether `name` is an identifier that isn't a reserved word
static bool isvalidclassname(const char* name)
{
    return Luau::isValidNativeClassName(name, strlen(name));
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): whether `ns` is a require-by-string path, which a declaration's `__type`
// is checked against too
static bool isvalidnamespace(const char* ns)
{
    return Luau::isValidNativeNamespace(ns, strlen(ns));
}

static const int kClassMemberKinds = LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_CLASSMETHOD;

static bool isfunctionmember(const lua_ClassMember& member)
{
    return (member.flags & kClassMemberKinds) != 0;
}

// Luwu Traits (rfcs/classes/traits.md): the member's placement, or the language's default for its kind when it names none:
// a field is OBJECTS, a method SHARED and any other function STATIC
static Luau::Placement memberplacement(const lua_ClassMember& member)
{
    using Luau::PlacementWord;

    Luau::Placement placement;
    if (member.flags & LUA_CLASSMEMBER_OWN)
        placement = placement | PlacementWord::Own;
    if (member.flags & LUA_CLASSMEMBER_CLASSES)
        placement = placement | PlacementWord::Classes;
    if (member.flags & LUA_CLASSMEMBER_OBJECTS)
        placement = placement | PlacementWord::Objects;
    if (member.flags & LUA_CLASSMEMBER_TRAITS)
        placement = placement | PlacementWord::Traits;

    // Luwu Tags (rfcs/tags.md): LUA_CLASSMEMBER_SHARED has no bit for tags, which `shared` includes
    if ((placement | PlacementWord::Tags) == Luau::kSharedPlacement)
        return Luau::kSharedPlacement;
    if (!placement.empty())
        return placement;
    if (!isfunctionmember(member))
        return PlacementWord::Objects;
    return (member.flags & LUA_CLASSMEMBER_METHOD) ? Luau::kSharedPlacement : Luau::kStaticPlacement;
}

// A field each object holds a value of
static bool isobjectfield(const lua_ClassMember& member)
{
    return !isfunctionmember(member) && memberplacement(member).isObjectsOnly();
}

static bool isexpectedmember(const lua_ClassMember& member)
{
    return (member.flags & LUA_CLASSMEMBER_EXPECTED) != 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether two members of one class or trait may have the same name. A scoped member
// and an unscoped one may, and so may a member only the class value reads and an object field.
static bool maysharename(const lua_ClassMember& a, const lua_ClassMember& b)
{
    bool ascoped = (a.flags & LUA_CLASSMEMBER_SCOPED) != 0;
    bool bscoped = (b.flags & LUA_CLASSMEMBER_SCOPED) != 0;
    if (ascoped != bscoped)
        return true;

    return !ascoped && ((isobjectfield(a) && memberplacement(b).isValueOnly()) || (isobjectfield(b) && memberplacement(a).isValueOnly()));
}

// Sets `o` to `name` and returns it
static const TValue* namevalue(lua_State* L, TValue* o, const char* name)
{
    setsvalue(L, o, luaS_new(L, name));
    return o;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): a class or trait that C code declares doesn't meet its
// requirements. The error is about its name because the class doesn't exist yet.
static l_noret nativeclasserror(lua_State* L, const char* classname, TString* message)
{
    TValue name;
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_CONTRACTBROKEN, namevalue(L, &name, classname), message);
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): raises unless `member` follows the rules a class or trait body holds a
// member to: its name, its flags, and the rules of a name the language gives a meaning (Luau/ClassMemberNames.h)
static void checkclassmember(lua_State* L, const char* classname, const lua_ClassMember& member, bool istrait)
{
    const char* name = member.name;
    int flags = member.flags;
    const char* kind = istrait ? "trait" : "class";
    bool isfunction = isfunctionmember(member);
    Luau::Placement placement = memberplacement(member);

    int kinds = member.flags & kClassMemberKinds;
    if ((kinds & (kinds - 1)) != 0)
        nativeclasserror(L, classname, luaG_errortext(L, "member '%s' of %s '%s' takes more than one of METHOD, FUNCTION and CLASSMETHOD", name, kind, classname));

    const int traitflags =
        LUA_CLASSMEMBER_FINAL | LUA_CLASSMEMBER_EXPECTED | LUA_CLASSMEMBER_OPTIONAL | LUA_CLASSMEMBER_SCOPED | LUA_CLASSMEMBER_TRAITS;
    if (!istrait && (flags & traitflags))
        nativeclasserror(L, classname, luaG_errortext(L, "member '%s' of class '%s' can't use FINAL, EXPECTED, OPTIONAL, SCOPED or TRAITS: only traits have those flags", name, classname));

    if ((flags & LUA_CLASSMEMBER_OPTIONAL) && !(flags & LUA_CLASSMEMBER_EXPECTED))
        nativeclasserror(L, classname, luaG_errortext(L, "member '%s' of trait '%s' is optional, so it must be expected", name, classname));

    // a placement's readers pass the first parameter: objects pass `self`, and a class value `Self`
    bool forobjects = placement.isPlacedOn(Luau::PlacementWord::Objects);
    bool classesonly = placement.isPlacedOn(Luau::PlacementWord::Classes) && !forobjects;
    if ((flags & LUA_CLASSMEMBER_METHOD) && classesonly)
        nativeclasserror(L, classname, luaG_errortext(L, "method '%s' of %s '%s' takes 'self', so a placement with CLASSES needs OBJECTS too: a class value can't pass 'self'", name, kind, classname));
    if ((flags & LUA_CLASSMEMBER_CLASSMETHOD) && forobjects)
        nativeclasserror(L, classname, luaG_errortext(L, "class method '%s' of %s '%s' can't have OBJECTS: an object calling it would be passed as 'Self'", name, kind, classname));

    if (isfunction && (flags & LUA_CLASSMEMBER_CONST))
        nativeclasserror(L, classname, luaG_errortext(L, "function '%s' of %s '%s' can't be const", name, kind, classname));

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md)
    if (isfunction && (flags & LUA_CLASSMEMBER_POSITIONAL))
        nativeclasserror(L, classname, luaG_errortext(L, "function '%s' of %s '%s' can't have a position: only fields can", name, kind, classname));
    bool positionfits = member.position >= 1 && member.position <= 254;
    if ((flags & LUA_CLASSMEMBER_POSITIONAL) && !positionfits)
        nativeclasserror(L, classname, luaG_errortext(L, "field '%s' of %s '%s' has position %d: positions go from 1 to 254", name, kind, classname, member.position));

    if ((flags & LUA_CLASSMEMBER_SCOPED) && !isfunction)
        nativeclasserror(L, classname, luaG_errortext(L, "field '%s' of trait '%s' can't be scoped from C yet: only functions can", name, classname));
    if ((flags & LUA_CLASSMEMBER_SCOPED) && placement == Luau::kOwnPlacement)
        nativeclasserror(L, classname, luaG_errortext(L, "member '%s' of trait '%s' can't be both SCOPED and only OWN: a scoped member is on each implementing class", name, classname));

    const Luau::ClassMemberName* special = Luau::findClassMemberName(name);
    bool reserved = name[0] == '_' && name[1] == '_';
    TValue given;
    if (!reserved && !isvalidclassname(name))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDVALUE, "the member's name", "an identifier", namevalue(L, &given, name),
            luaG_errortext(L, "'%s' isn't a valid member name for %s '%s'", name, kind, classname)
        );
    if (!reserved)
        return;

    using Luau::ClassMemberNameKind;
    bool isprivate = (flags & LUA_CLASSMEMBER_PRIVATE) != 0;
    bool traitsown = istrait && isfunction && placement == Luau::kOwnPlacement;
    bool allowed = false;

    if (!special)
        allowed = false;
    else if (special->kind == ClassMemberNameKind::Constructor)
        allowed = !istrait && (flags & LUA_CLASSMEMBER_METHOD);
    else if (special->kind == ClassMemberNameKind::Metamethod)
        allowed = isfunction && (!placement.isValueOnly() || special->onValues);
    // Luwu ok operators: `__ok` can be a method of objects
    else if (special->kind == ClassMemberNameKind::Field)
        allowed = !isfunction || (flags & LUA_CLASSMEMBER_METHOD);
    else if (special->kind == ClassMemberNameKind::TraitHook)
        allowed = traitsown;
    // a native trait says what it needs with the function a trait's `needs` list compiles to
    else if (special->kind == ClassMemberNameKind::Internal)
        allowed = traitsown && strcmp(name, "__needs") == 0;

    if (!allowed)
        nativeclasserror(L, classname, luaG_errortext(L, "%s '%s' can't define '%s'", kind, classname, name));

    if (special->access == Luau::ClassMemberNameAccess::Public && isprivate)
        nativeclasserror(L, classname, luaG_errortext(L, "'%s' of %s '%s' can't be private: operators run from code outside the class", name, kind, classname));
    if (special->access == Luau::ClassMemberNameAccess::Private && !isprivate)
        nativeclasserror(L, classname, luaG_errortext(L, "'%s' of %s '%s' must be private", name, kind, classname));
}

// The LUA_CLASSMEMBER_* flags that mean the same as one LBC_CLASSMEMBER_* bit on every kind of member
struct MemberFlag
{
    int flag;
    uint32_t bit;
};
static const MemberFlag kMemberFlags[] = {
    {LUA_CLASSMEMBER_PRIVATE, LBC_CLASSMEMBER_PRIVATE},
    {LUA_CLASSMEMBER_CONST, LBC_CLASSMEMBER_CONST},
    {LUA_CLASSMEMBER_FINAL, LBC_CLASSMEMBER_FINAL},
    {LUA_CLASSMEMBER_EXPECTED, LBC_CLASSMEMBER_EXPECTED},
    {LUA_CLASSMEMBER_OPTIONAL, LBC_CLASSMEMBER_OPTIONAL},
    {LUA_CLASSMEMBER_SCOPED, LBC_CLASSMEMBER_SCOPED},
};

// The flags of kMemberFlags that `bits` has
static int flagsofbits(uint32_t bits)
{
    int flags = 0;
    for (const MemberFlag& entry : kMemberFlags)
        flags |= (bits & entry.bit) ? entry.flag : 0;
    return flags;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the LBC_CLASSMEMBER_* bits for a member's LUA_CLASSMEMBER_* flags
static uint32_t nativememberflags(const lua_ClassMember& member, bool istrait)
{
    int flags = member.flags;
    Luau::Placement placement = memberplacement(member);
    // Luwu Tags (rfcs/tags.md): a trait's `shared` member reaches the tags that implement it. A class's values are objects.
    uint32_t bits = (istrait ? placement : placement.without(Luau::PlacementWord::Tags)).memberFlags();
    for (const MemberFlag& entry : kMemberFlags)
        bits |= (flags & entry.flag) ? entry.bit : 0;
    if (flags & LUA_CLASSMEMBER_METHOD)
        bits |= LBC_CLASSMEMBER_TAKESSELF;
    if (flags & LUA_CLASSMEMBER_CLASSMETHOD)
        bits |= LBC_CLASSMEMBER_TAKESCLASS;
    return bits;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): where a member goes in the class's layout, which luaR_newnativewith
// takes in order: the object fields, then the members objects can read, then the ones only the class value reads
static int nativememberrank(const lua_ClassMember& member)
{
    if (isobjectfield(member))
        return 0;
    return memberplacement(member).isValueOnly() ? 2 : 1;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the class or trait whose statement declares the function `fn`, or NULL.
// A native class can't take such a function. Its code reads `self` by the slots of the class it was compiled for, and giving it
// another owner takes away its access to that class's private members.
static const Class* declaringclass(const TValue* fn)
{
    const Closure* cl = clvalue(fn);
    const Class* owner = cl->isC ? NULL : cl->l.p->ownerclass;
    return owner && owner->madeby == MadeBy::User ? owner : NULL;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): lua_newclass and lua_newtrait
static void newnativeclass(
    lua_State* L,
    const char* namespacename,
    const char* name,
    const lua_ClassMember* members,
    int count,
    size_t nativedatasize,
    bool istrait
)
{
    const char* kind = istrait ? "trait" : "class";
    TValue given;
    if (!isvalidclassname(name))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDVALUE, "the name", "an identifier", namevalue(L, &given, name),
            luaG_errortext(L, "'%s' isn't a valid %s name: use an identifier", name, kind)
        );
    if (!isvalidnamespace(namespacename))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDVALUE, "the namespace", "a require-by-string path", namevalue(L, &given, namespacename),
            luaG_errortext(L, "'%s' isn't a valid namespace for %s '%s': use a require-by-string path, like '@std/fs'", namespacename, kind, name)
        );
    // Class::nativedatasize is 32 bits
    if (nativedatasize > UINT32_MAX)
        luaG_raisetoolarge(
            L, LUWU_ERRORAT_RUNNING, double(nativedatasize),
            luaG_errortext(L, "class '%s' can't have more than %u bytes of native data", name, unsigned(UINT32_MAX))
        );

    int numfunctions = 0;
    for (int i = 0; i < count; i++)
    {
        checkclassmember(L, name, members[i], istrait);
        numfunctions += isfunctionmember(members[i]) && !isexpectedmember(members[i]) ? 1 : 0;

        for (int j = 0; j < i; j++)
        {
            bool clashes = strcmp(members[i].name, members[j].name) == 0 && !maysharename(members[i], members[j]);
            if (clashes)
                nativeclasserror(L, name, luaG_errortext(L, "%s '%s' has two members named '%s'", kind, name, members[i].name));
        }
    }
    api_checknelems(L, numfunctions);

    // The class builder writes into each function's proto, so every function member's value must be a function
    int checked = 0;
    for (int i = 0; i < count; i++)
    {
        if (!isfunctionmember(members[i]) || isexpectedmember(members[i]))
            continue;

        const TValue* value = L->top - numfunctions + checked++;
        if (!ttisfunction(value))
            nativeclasserror(L, name, luaG_errortext(L, "member '%s' of %s '%s' needs a function, got %s", members[i].name, kind, name, luaT_objtypename(L, value)));
        if (const Class* owner = declaringclass(value))
            nativeclasserror(L, name, luaG_errortext(L, "member '%s' of %s '%s' can't be a function of '%s': wrap the function in a C function", members[i].name, kind, name, getstr(owner->name)));
    }

    luaC_checkGC(L);
    luaC_threadbarrier(L);

    // The functions, in member order, are the top `numfunctions` values
    int firstfunction = cast_int(L->top - L->base) - numfunctions;

    // A VM registers each `typeof` id once
    // the copies of the functions, the id and the member buffer, past whatever room the caller's frame had
    luaD_checkstack(L, numfunctions + 2);
    expandstacklimit(L, L->top + numfunctions + 2);
    luaO_pushfstring(L, "%s.%s", namespacename, name);
    TString* id = tsvalue(L->top - 1);
    global_State* g = L->global;
    if (!g->nativeclassids)
        g->nativeclassids = luaH_new(L, 0, 4);
    if (!ttisnil(luaH_getstr(g->nativeclassids, id)))
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_ALREADYEXISTS, L->top - 1,
            luaG_errortext(L, "native %s '%s' is already registered", kind, getstr(id))
        );

    // The builder takes the members and their functions in layout order, so the members go in a buffer the stack holds
    // and the functions are copied above it in that order. `__init` is added after.
    Buffer* scratch = luaB_newbuffer(L, sizeof(luaR_NativeMember) * size_t(count));
    setbufvalue(L, L->top, scratch);
    api_incr_top(L);
    luaR_NativeMember* ordered = reinterpret_cast<luaR_NativeMember*>(scratch->data);
    int numordered = 0;
    int initfunction = -1;
    int firstcopy = cast_int(L->top - L->base);

    for (int rank = 0; rank <= 2; rank++)
    {
        int function = 0;
        for (int i = 0; i < count; i++)
        {
            const lua_ClassMember& member = members[i];
            bool takesfunction = isfunctionmember(member) && !isexpectedmember(member);
            int position = firstfunction + function;
            function += takesfunction ? 1 : 0;

            if (nativememberrank(member) != rank)
                continue;

            if (strcmp(member.name, "__init") == 0)
            {
                initfunction = position;
                continue;
            }

            luaR_NativeMember native = {member.name, NULL, nativememberflags(member, istrait), NULL, isfunctionmember(member)};
            ordered[numordered++] = native;

            if (takesfunction)
            {
                setobj2s(L, L->top, L->base + position);
                api_incr_top(L);
            }
        }
    }

    Class* classdef = luaR_newnativewith(L, name, ordered, numordered, istrait, L->base + firstcopy);

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a field's position goes
    // where its placement puts it
    for (int i = 0; i < count; i++)
    {
        if (!(members[i].flags & LUA_CLASSMEMBER_POSITIONAL))
            continue;

        TString* membername = luaS_new(L, members[i].name);
        bool onobjects = memberplacement(members[i]).isPlacedOn(Luau::PlacementWord::Objects);
        // `offsetsbyname` has the member objects read when a member of the class value shares its name
        uint32_t offset =
            onobjects ? uint32_t(nvalue(luaH_getstr(classdef->offsetsbyname, membername))) : luaR_classvalueoffset(classdef, membername);
        LUAU_ASSERT(offset != LUAR_NOMEMBER);
        luaR_setmemberposition(classdef, offset, members[i].position);
    }
    luaR_checkclasspositions(L, classdef);
    luaR_buildpositions(L, classdef, /* hasprimaryconstructor= */ false);

    if (initfunction >= 0)
        luaR_addclassmember(L, classdef, luaS_newliteral(L, "__init"), L->base + initfunction, LUAR_NEWMEMBER_CLASSVALUE);

    // A collection step may have run since the class was made, so these writes need barriers
    classdef->madeby = MadeBy::Host;
    classdef->hostnamespace = luaS_new(L, namespacename);
    luaC_objbarrier(L, classdef, classdef->hostnamespace);
    if (!istrait)
    {
        classdef->typeofname = id;
        luaC_objbarrier(L, classdef, id);
        luaR_setclassnativedata(classdef, uint32_t(nativedatasize), NULL);
    }

    TValue key;
    setsvalue(L, &key, id);
    setbvalue(luaH_set(L, g->nativeclassids, &key), true);
    luaC_barriert(L, g->nativeclassids, &key);

    // the class replaces the functions it took
    setobj2s(L, L->base + firstfunction, L->top - 1);
    L->top = L->base + firstfunction + 1;
}

void lua_newclass(
    lua_State* L,
    const char* namespacename,
    const char* name,
    const lua_ClassMember* members,
    int count,
    size_t nativedatasize
)
{
    newnativeclass(L, namespacename, name, members, count, nativedatasize, /* istrait= */ false);
}

void lua_newtrait(
    lua_State* L,
    const char* namespacename,
    const char* name,
    const lua_ClassMember* members,
    int count
)
{
    newnativeclass(L, namespacename, name, members, count, /* nativedatasize= */ 0, /* istrait= */ true);
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the class or trait lua_newclass or lua_newtrait built at `idx`, raising for
// any other value
static Class* checknativeclass(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    if (!ttisclass(o) || classvalue(o)->madeby != MadeBy::Host)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "class or trait from lua_newclass or lua_newtrait", o,
            luaG_errortext(L, "expected a class or trait from lua_newclass or lua_newtrait, got %s", luaT_objtypename(L, o))
        );
    return classvalue(o);
}

void lua_traitneeds(lua_State* L, int idx, int n)
{
    api_checknelems(L, n);
    Class* classdef = checknativeclass(L, idx);
    if (!classdef->istrait)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "trait", index2addr(L, idx),
            luaG_errortext(L, "lua_traitneeds expects a trait, but '%s' is a class; use lua_implementtraits", getstr(classdef->name))
        );

    Trait* trait = luaR_astrait(classdef);
    if (trait->nativeneeds || !ttisnil(luaH_getstr(trait->offsetsbyname, luaS_newliteral(L, "__needs"))))
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, trait,
            luaG_errortext(L, "trait '%s' already says what it needs", getstr(trait->name))
        );
    if (trait->resolvestate != LUAR_TRAITCOPIES_PENDING)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, trait,
            luaG_errortext(L, "call lua_traitneeds on trait '%s' before anything implements or needs it", getstr(trait->name))
        );

    for (int i = 0; i < n; i++)
    {
        const TValue* needed = L->top - n + i;
        if (!ttisclass(needed) || !classvalue(needed)->istrait)
            luaG_contracterror(
                L, trait,
                luaG_errortext(L, "trait '%s' can only need traits, but got %s", getstr(trait->name), luaT_objtypename(L, needed))
            );
    }
    luaR_setneeds(L, trait, n);
}

void lua_setmemberdefault(lua_State* L, int idx, const char* name)
{
    api_checknelems(L, 1);
    Class* classdef = checknativeclass(L, idx);

    TString* fieldname = luaS_new(L, name);
    // LUAR_NOMEMBER is past every field
    bool isobjectfield = luaR_memberoffset(classdef, fieldname) < classdef->fieldcount;

    // Luwu Traits (rfcs/classes/traits.md): a field with OWN or CLASSES has one value, in its class or trait value's slot
    uint32_t valueoffset = luaR_classvalueoffset(classdef, fieldname);
    bool isvaluefield = valueoffset != LUAR_NOMEMBER && (classdef->members[valueoffset].flags & LBC_CLASSMEMBER_FIELD);

    if (isobjectfield)
        luaR_setnativedefault(L, classdef, name, L->top - 1);
    else if (isvaluefield)
        luaR_addclassfield(L, classdef, fieldname, L->top - 1, LUAR_NEWMEMBER_CLASSVALUE);
    else
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, fieldname,
            luaG_errortext(L, "'%s' has no field '%s' to give a value", getstr(classdef->name), name)
        );

    L->top--;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the native class at `idx`, raising unless it can still be given traits
static Class* checknotimplemented(lua_State* L, int idx)
{
    Class* classdef = checknativeclass(L, idx);
    if (classdef->istrait)
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "trait '%s' can't implement traits: give it a '__needs' instead", getstr(classdef->name))
        );
    if (classdef->traitcount > 0)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, classdef,
            luaG_errortext(L, "class '%s' already implements its traits", getstr(classdef->name))
        );
    if (classdef->stage == ClassStage::Constructed)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, classdef,
            luaG_errortext(L, "class '%s' can't implement traits: it has already constructed an object", getstr(classdef->name))
        );
    return classdef;
}

// Luwu Tags (rfcs/tags.md): raises unless `tag` is from lua_newtag or lua_newtagtype and can still be given traits
static void checktagimplementsnone(lua_State* L, const TValue* tag)
{
    int id = tagid(tag);
    // a tag from the C API is never plain
    bool fromapi = !luaY_isplain(id) && luaY_info(L->global, id)->pinned;
    if (!fromapi)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDVALUE, "the value", "class from lua_newclass or tag from lua_newtag or lua_newtagtype", tag,
            luaG_errortext(
                L,
                "lua_implementtraits expects a class from lua_newclass or a tag from lua_newtag or lua_newtagtype, got tag '%s'",
                getstr(luaY_name(L->global, id))
            )
        );
    if (luaY_info(L->global, id)->traits)
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, tag,
            luaG_errortext(L, "tag '%s' already implements its traits", getstr(luaY_name(L->global, id)))
        );
}

void lua_implementtraits(lua_State* L, int idx, int n)
{
    api_checknelems(L, n);
    // copied because the stack can move
    TValue target = *index2addr(L, idx);
    Class* classdef = NULL;
    if (ttistag(&target))
    {
        checktagimplementsnone(L, &target);
    }
    else
    {
        classdef = checknotimplemented(L, idx);
        classdef->stage = ClassStage::AwaitingTraits;
    }

    // the `implements` list as the compiler lays it out: the traits, then how many arguments each takes (none)
    luaD_checkstack(L, n);
    for (int i = 0; i < n; i++)
    {
        setnvalue(L->top, 0);
        api_incr_top(L);
    }

    luaR_implementlisted(L, &target, L->top - 2 * n, uint32_t(n), /* tagflags= */ 0);

    // Construction runs a trait's computed fields from bytecode (LOP_INITTRAITS), which a native class has none of
    bool computesfields = false;
    for (uint32_t i = 0; classdef && i < classdef->traitcount; i++)
        computesfields = computesfields || !ttisnil(&classdef->traits[i].initializer);

    if (computesfields)
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "class '%s' can only implement traits whose fields have constant defaults", getstr(classdef->name))
        );

    L->top -= 2 * n;

    // A class statement runs the traits' `__implemented` hooks once its class value's fields have their values
    // (LBC_NEWCLASSMEMBER_IMPLEMENTED); a native class's fields have theirs by now. A hook can't yield: nothing here
    // finishes after one, and the extra C call level makes lua_yield refuse
    L->nCcalls++;
    luaR_runimplementedhooks(L, &target);
    L->nCcalls--;
}

void lua_setqualified(lua_State* L, int idx, int traitidx, const char* name)
{
    api_checknelems(L, 1);
    Class* classdef = checknotimplemented(L, idx);
    if (!ttisfunction(L->top - 1))
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "class '%s' implements '%s' with a %s instead of a function", getstr(classdef->name), name, luaT_objtypename(L, L->top - 1))
        );
    if (const Class* owner = declaringclass(L->top - 1))
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "class '%s' can't implement '%s' with a function of '%s': wrap the function in a C function", getstr(classdef->name), name, getstr(owner->name))
        );

    // the class can't construct anything until lua_implementtraits checks this against the trait
    classdef->stage = ClassStage::AwaitingTraits;
    luaR_addqualified(L, classdef, index2addr(L, traitidx), luaS_new(L, name), L->top - 1, LBC_NEWCLASSMEMBER_QUALIFIED);
    L->top--;
}

void lua_getqualified(lua_State* L, int idx, int traitidx, const char* name)
{
    ensure_stack(L, 1);
    luaC_threadbarrier(L);
    TString* key = luaS_new(L, name);
    luaR_getqualified(L, L->top, index2addr(L, idx), index2addr(L, traitidx), key);
    api_incr_top(L);
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): a builtin class's layout is the VM's (unboxed elements, an element-mode
// slot, length fields), so a slot write from C would corrupt its objects
static void checknotbuiltin(lua_State* L, const Class* classdef)
{
    if (classdef->madeby == MadeBy::Builtin)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, classdef,
            luaG_errortext(L, "'%s' is a builtin class: its fields aren't accessible by slot from C", getstr(classdef->name))
        );
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the class of the class or object at `idx`, or NULL. Raises for a builtin
// class.
static const Class* fieldsclass(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    const Class* classdef = NULL;
    if (ttisobject(o))
        classdef = objectvalue(o)->lclass;
    else if (ttisclass(o))
        classdef = classvalue(o);

    if (classdef)
        checknotbuiltin(L, classdef);
    return classdef;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the member of the object at `idx` in field slot `slot`, raising for any
// other value or slot
static TValue* objectfieldslot(lua_State* L, int idx, int slot)
{
    const TValue* o = index2addr(L, idx);
    if (!ttisobject(o))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the value", "object", o,
            luaG_errortext(L, "expected an object, got %s", luaT_objtypename(L, o))
        );

    Object* object = objectvalue(o);
    checknotbuiltin(L, object->lclass);
    if (slot < 1 || uint32_t(slot) > object->lclass->fieldcount)
        luaG_raiseoutofrange(
            L, LUWU_ERRORAT_RUNNING, slot, 1, object->lclass->fieldcount,
            luaG_errortext(L, "class '%s' has no field slot %d", getstr(object->lclass->name), slot)
        );

    return &luaR_members(object)[slot - 1];
}

int lua_getfieldcount(lua_State* L, int idx)
{
    const Class* classdef = fieldsclass(L, idx);
    return classdef ? int(classdef->fieldcount) : 0;
}

int lua_getfieldinfo(lua_State* L, int idx, int slot)
{
    const Class* classdef = fieldsclass(L, idx);
    bool inrange = classdef && slot >= 1 && uint32_t(slot) <= classdef->fieldcount;
    TString* name = inrange ? classdef->members[slot - 1].name : NULL;
    if (!name)
        return -1;

    ensure_stack(L, 1);
    luaC_threadbarrier(L);
    setsvalue(L, L->top, name);
    api_incr_top(L);

    uint32_t bits = classdef->members[slot - 1].flags;
    int flags = LUA_CLASSMEMBER_FIELD;
    if (bits & LBC_CLASSMEMBER_PRIVATE)
        flags |= LUA_CLASSMEMBER_PRIVATE;
    if (bits & LBC_CLASSMEMBER_CONST)
        flags |= LUA_CLASSMEMBER_CONST;
    if (bits & LBC_CLASSMEMBER_FINAL)
        flags |= LUA_CLASSMEMBER_FINAL;
    return flags;
}

int lua_getfieldslot(lua_State* L, int idx, int slot)
{
    ensure_stack(L, 1);
    const TValue* value = objectfieldslot(L, idx, slot);
    luaC_threadbarrier(L);
    setobj2s(L, L->top, value);
    api_incr_top(L);
    return ttype(value);
}

void lua_setfieldslot(lua_State* L, int idx, int slot)
{
    api_checknelems(L, 1);
    TValue* member = objectfieldslot(L, idx, slot);
    setobj(L, member, L->top - 1);
    luaC_barrier(L, objectvalue(index2addr(L, idx)), L->top - 1);
    L->top--;
}

// Luwu class reflection (rfcs/classes/reflection.md): the class of the class or object at `idx`, or NULL for any other value
static Class* reflectedclass(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    if (ttisobject(o))
        return objectvalue(o)->lclass;
    return ttisclass(o) ? classvalue(o) : NULL;
}

// Luwu class reflection (rfcs/classes/reflection.md): a member that lua_getmemberinfo numbers
struct ReflectedMember
{
    Class* owner;
    TString* name;
    uint32_t bits; // LBC_CLASSMEMBER_*
    // LUAR_NOMEMBER for an operator of the class value, which has no slot
    uint32_t offset;
    // NULL for a field that each object holds
    const TValue* stored;
};

static bool isfieldmember(const ReflectedMember& member)
{
    return !member.stored || (member.bits & LBC_CLASSMEMBER_FIELD) != 0;
}

// Finds member `number` of the class or object at `idx`. The numbers are the class's slots from 1, followed by the operators
// of the class value. False for a number out of range, and for a slot that holds no member a declaration can write.
static bool findmember(
    lua_State* L,
    int idx,
    int number,
    ReflectedMember* member
)
{
    Class* cls = reflectedclass(L, idx);
    if (!cls || number < 1)
        return false;

    uint32_t offset = uint32_t(number) - 1;
    if (offset < cls->membercount)
    {
        // the slot of `__init` has no name (luaR_sealclassshape)
        TString* name = offset == cls->initoffset ? luaS_newliteral(L, "__init") : cls->members[offset].name;
        bool isinternal = name && offset != cls->initoffset && luaR_isvminternalname(name);
        if (!name || isinternal)
            return false;

        const TValue* stored = offset < cls->fieldcount ? NULL : &cls->slots[offset - cls->fieldcount];
        *member = {cls, name, cls->members[offset].flags, offset, stored};
        return true;
    }

    uint32_t metamethod = offset - cls->membercount;
    if (metamethod >= cls->valuemetamethods.count)
        return false;

    const Member& record = cls->valuemetamethods.records[metamethod];
    // skip an operator that was numbered already because it also has a slot
    for (uint32_t i = cls->fieldcount; i < cls->membercount; i++)
    {
        if (cls->members[i].name == record.name && (cls->members[i].flags & LBC_CLASSMEMBER_VALUEMETAMETHOD))
            return false;
    }

    *member = {cls, record.name, record.flags, LUAR_NOMEMBER, luaH_getstr(cls->classmetatable, record.name)};
    return true;
}

// LUA_CLASSMEMBER_METHOD, LUA_CLASSMEMBER_CLASSMETHOD, or LUA_CLASSMEMBER_FUNCTION for a function member
static int functionkind(const ReflectedMember& member)
{
    const Class* owner = member.owner;
    if (member.offset != LUAR_NOMEMBER && member.offset == owner->initoffset)
        return LUA_CLASSMEMBER_METHOD;
    if (member.bits & LBC_CLASSMEMBER_TAKESSELF)
        return LUA_CLASSMEMBER_METHOD;
    if (member.bits & LBC_CLASSMEMBER_TAKESCLASS)
        return LUA_CLASSMEMBER_CLASSMETHOD;

    // a class statement doesn't say which of its functions are methods, but their prologues do
    bool isluwu = ttisfunction(member.stored) && !clvalue(member.stored)->isC;
    if (isluwu && luaR_protochecksclass(clvalue(member.stored)->l.p))
        return LUA_CLASSMEMBER_CLASSMETHOD;
    if (isluwu && luaR_protochecksself(clvalue(member.stored)->l.p))
        return LUA_CLASSMEMBER_METHOD;

    bool isbuiltinmethod = owner->madeby == MadeBy::Builtin && luaR_placement(member.bits).isPlacedOn(Luau::PlacementWord::Objects);
    return isbuiltinmethod ? LUA_CLASSMEMBER_METHOD : LUA_CLASSMEMBER_FUNCTION;
}

// The LUA_CLASSMEMBER_* flags of a placement
static int placementflags(Luau::Placement placement)
{
    using Luau::PlacementWord;

    int flags = 0;
    if (placement.isPlacedOn(PlacementWord::Own))
        flags |= LUA_CLASSMEMBER_OWN;
    if (placement.isPlacedOn(PlacementWord::Classes))
        flags |= LUA_CLASSMEMBER_CLASSES;
    if (placement.isPlacedOn(PlacementWord::Objects))
        flags |= LUA_CLASSMEMBER_OBJECTS;
    if (placement.isPlacedOn(PlacementWord::Traits))
        flags |= LUA_CLASSMEMBER_TRAITS;
    return flags;
}

int lua_getmembercount(lua_State* L, int idx)
{
    const Class* cls = reflectedclass(L, idx);
    return cls ? int(cls->membercount + cls->valuemetamethods.count) : 0;
}

int lua_getmemberinfo(lua_State* L, int idx, int member)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    ReflectedMember found;
    if (!findmember(L, idx, member, &found))
        return -1;

    bool isfield = isfieldmember(found);
    bool isinit = found.offset != LUAR_NOMEMBER && found.offset == found.owner->initoffset;
    uint32_t bits = found.bits;
    // on `__init`, the bit of OPTIONAL says that a primary constructor implied it
    if (isinit)
        bits &= ~uint32_t(LBC_CLASSMEMBER_OPTIONAL);

    int flags = flagsofbits(bits) | (isfield ? LUA_CLASSMEMBER_FIELD : functionkind(found));
    if (!found.stored)
        flags |= LUA_CLASSMEMBER_OBJECTS;
    else if (!isinit)
        flags |= placementflags(luaR_placement(bits));
    if (found.offset == LUAR_NOMEMBER && luaR_placement(bits).empty())
        flags |= LUA_CLASSMEMBER_OWN;

    // a class's copy of a trait's member keeps bits that only a trait can declare
    if (!found.owner->istrait)
        flags &= ~(LUA_CLASSMEMBER_FINAL | LUA_CLASSMEMBER_EXPECTED | LUA_CLASSMEMBER_OPTIONAL | LUA_CLASSMEMBER_SCOPED | LUA_CLASSMEMBER_TRAITS);

    setsvalue(L, L->top, found.name);
    api_incr_top(L);
    return flags;
}

int lua_getmembervalue(lua_State* L, int idx, int member)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    ReflectedMember found;
    if (!findmember(L, idx, member, &found) || (found.bits & LBC_CLASSMEMBER_EXPECTED))
        return 0;

    const TValue* value = found.stored;
    const TValue* o = index2addr(L, idx);
    if (!value && !ttisobject(o))
        return 0;

    if (!value)
    {
        // the `module` and `traceback` of an `Err` are made from raw stack frames when they're first read
        Object* object = objectvalue(o);
        luaR_writeerrorigin(L, object);
        value = &luaR_members(object)[found.offset];
    }
    else if (found.owner->istrait && !isfieldmember(found) && found.offset != LUAR_NOMEMBER)
    {
        // A trait's Luwu method only works as a class's copy, and the function stored for it calls that copy. A C function
        // works as it is.
        const TValue* own = luaR_traitownfunction(found.owner, found.offset);
        if (clvalue(own)->isC)
            value = own;
    }

    setobj2s(L, L->top, value);
    api_incr_top(L);
    return 1;
}

int lua_getmemberdefault(lua_State* L, int idx, int member)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    ReflectedMember found;
    if (!findmember(L, idx, member, &found) || !isfieldmember(found) || (found.bits & LBC_CLASSMEMBER_EXPECTED))
        return 0;

    const TValue* value = found.stored;
    if (!value)
    {
        if (!(found.bits & LBC_CLASSMEMBER_CONSTDEFAULT))
            return 0;
        LUAU_ASSERT(found.owner->fielddefaults);
        value = &found.owner->fielddefaults[found.offset];
    }

    setobj2s(L, L->top, value);
    api_incr_top(L);
    return 1;
}

int lua_gettraitcount(lua_State* L, int idx)
{
    Class* cls = reflectedclass(L, idx);
    return cls ? luaR_counttraits(L, cls) : 0;
}

int lua_gettrait(lua_State* L, int idx, int trait)
{
    Class* cls = reflectedclass(L, idx);
    if (!cls || trait < 1 || trait > luaR_counttraits(L, cls))
        return 0;

    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    setclassvalue(L, L->top, luaR_traitat(L, cls, trait));
    api_incr_top(L);
    return 1;
}

int lua_isopaque(lua_State* L, int idx)
{
    return luaR_isopaque(L, index2addr(L, idx));
}

void lua_setnativeobjectdtor(lua_State* L, int idx, lua_Destructor dtor)
{
    Class* classdef = checknativeclass(L, idx);
    if (classdef->istrait)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_UNSUPPORTED, classdef,
            luaG_errortext(L, "trait '%s' has no objects to destroy", getstr(classdef->name))
        );

    luaR_setclassnativedata(classdef, classdef->nativedatasize, dtor);
}

void* lua_tonativeobject(lua_State* L, int idx)
{
    const TValue* o = index2addr(L, idx);
    if (!ttisobject(o) || objectvalue(o)->lclass->madeby != MadeBy::Host)
        return NULL;

    return luaR_objectdata(objectvalue(o));
}

int lua_isnativeobject(lua_State* L, int idx, const char* namespacename, const char* name)
{
    const TValue* o = index2addr(L, idx);
    if (!ttisobject(o))
        return 0;

    const Class* classdef = objectvalue(o)->lclass;
    if (classdef->madeby != MadeBy::Host)
        return 0;
    if (namespacename && strcmp(getstr(classdef->hostnamespace), namespacename) != 0)
        return 0;
    if (name && strcmp(getstr(classdef->name), name) != 0)
        return 0;
    return 1;
}

static const char* aux_upvalue(StkId fi, int n, TValue** val)
{
    Closure* f;
    if (!ttisfunction(fi))
        return NULL;
    f = clvalue(fi);
    if (f->isC)
    {
        if (!(1 <= n && n <= f->nupvalues))
            return NULL;
        *val = &f->c.upvals[n - 1];
        return "";
    }
    else
    {
        Proto* p = f->l.p;
        if (!(1 <= n && n <= p->nups)) // not a valid upvalue
            return NULL;
        TValue* r = &f->l.uprefs[n - 1];
        *val = ttisupval(r) ? upvalue(r)->v : r;
        if (!(1 <= n && n <= p->sizeupvalues)) // don't have a name for this upvalue
            return "";
        return getstr(p->upvalues[n - 1]);
    }
}

const char* lua_getupvalue(lua_State* L, int funcindex, int n)
{
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    TValue* val;
    const char* name = aux_upvalue(index2addr(L, funcindex), n, &val);
    if (name)
    {
        setobj2s(L, L->top, val);
        api_incr_top(L);
    }
    return name;
}

const char* lua_setupvalue(lua_State* L, int funcindex, int n)
{
    api_checknelems(L, 1);
    StkId fi = index2addr(L, funcindex);
    TValue* val;
    const char* name = aux_upvalue(fi, n, &val);
    if (name)
    {
        L->top--;
        setobj(L, val, L->top);
        luaC_barrier(L, clvalue(fi), L->top);
    }
    return name;
}


int lua_hascustomexecution(lua_State* L, int level)
{
    return luaG_hasnative(L, level);
}

int lua_incustomexecution(lua_State* L, int level)
{
    return luaG_isnative(L, level);
}

#define siprotate(v, s) v = (((v) << (s)) | ((v) >> (64 - (s))))

#define siphashround(v0, v1, v2, v3) \
    (v0) += (v1); \
    siprotate(v1, 13); \
    (v1) ^= (v0); \
    siprotate(v0, 32); \
    (v2) += (v3); \
    siprotate(v3, 16); \
    (v3) ^= (v2); \
    (v2) += (v1); \
    siprotate(v1, 17); \
    (v1) ^= (v2); \
    siprotate(v2, 32); \
    (v0) += (v3); \
    siprotate(v3, 21); \
    (v3) ^= (v0);

static uint64_t siphash24(uint64_t k0, uint64_t k1, uint32_t input)
{
    uint64_t v0 = k0 ^ 0x736f6d6570736575ull;
    uint64_t v1 = k1 ^ 0x646f72616e646f6dull;
    uint64_t v2 = k0 ^ 0x6c7967656e657261ull;
    uint64_t v3 = k1 ^ 0x7465646279746573ull;

    uint64_t m0 = (4ull << 56ull) | input; // Top byte is the sizeof(input)

    v3 ^= m0;
    siphashround(v0, v1, v2, v3);
    siphashround(v0, v1, v2, v3);
    v0 ^= m0;

    v2 ^= 0xff;
    siphashround(v0, v1, v2, v3);
    siphashround(v0, v1, v2, v3);
    siphashround(v0, v1, v2, v3);
    siphashround(v0, v1, v2, v3);

    return v0 ^ v1 ^ v2 ^ v3;
}

void lua_setpointerencodekey(lua_State* L, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    global_State* g = L->global;

    // Two keys have historically made the encoding an identity
    bool identity = (a == 1 && b == 0 && c == 0 && d == 0) || (a == 0 && b == 1 && c == 0 && d == 0);

    g->ptrencactive = !identity;

    // Derive a 512-bit key from the provided seed
    for (int i = 0; i < 4; i++)
    {
        g->ptrenckey[2 * i + 0] = siphash24(a, b, i);
        g->ptrenckey[2 * i + 1] = siphash24(c, d, i);
    }

    // salt the string interning table to stop a script from crafting strings that share a bucket
    if (g->ptrencactive)
    {
        uint64_t salt = siphash24(a, b, 4);
        luaS_sethashsalt(L, uint32_t(salt), uint32_t(salt >> 32));
    }
}

uintptr_t lua_encodepointer(lua_State* L, uintptr_t p)
{
    global_State* g = L->global;

    if (!g->ptrencactive)
        return p;

    // Feistel cipher transforms the scrambling SipHash into a permutation
    // 64-bit platforms split into two 32-bit pieces, 32-bit platforms into two 16-bit pieces
    int halfbits = int(sizeof(p) * 4);
    uintptr_t mask = (uintptr_t(1) << halfbits) - 1;

    // Split the block into two pieces
    uintptr_t l0 = p & mask;
    uintptr_t r0 = p >> halfbits;

    // Perform the minimal required four rounds
    for (int i = 0; i < 4; i++)
    {
        uintptr_t f = siphash24(g->ptrenckey[i * 2 + 0], g->ptrenckey[i * 2 + 1], uint32_t(r0)) & mask;

        uintptr_t rnext = l0 ^ f;
        l0 = r0;
        r0 = rnext;
    }

    return (r0 << halfbits) | l0;
}

int lua_cstackdepth(lua_State* L)
{
    return L->nCcalls;
}

int lua_cstacklimit(lua_State* L)
{
    return LUAI_MAXCCALLS;
}

void lua_cstackreserve(lua_State* L, int n)
{
    if (n < 0)
        luaG_raiseoutofrange(L, LUWU_ERRORAT_RUNNING, n, 0, LUAI_MAXCCALLS, luaG_errortext(L, "lua_cstackreserve can't reserve %d C stack levels", n));
    if (n >= LUAI_MAXCCALLS - int(L->nCcalls))
        luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_STACKOVERFLOW, NULL, luaG_errortext(L, "C stack overflow"));
    L->nCcalls = (unsigned short)(L->nCcalls + n);
}

void lua_cstackrelease(lua_State* L, int n)
{
    // nCcalls is unsigned, so releasing what nobody reserved would wrap it and turn off the C stack limit
    bool reserved = n >= 0 && int(L->nCcalls) - n >= int(L->baseCcalls);
    if (!reserved)
    {
        luaG_raiseabout(
            L,
            LUWU_ERRORAT_RUNNING,
            LUWU_BUILTIN_ERR_INVALIDSTATE,
            NULL,
            luaG_errortext(L, "lua_cstackrelease can't release %d C stack levels: more than the %d in use", n, int(L->nCcalls) - int(L->baseCcalls))
        );
    }
    L->nCcalls = (unsigned short)(L->nCcalls - n);
}

int lua_refpool(lua_State* L, int idx)
{
    LUAU_ASSERT(FFlag::LuwuManagedReferences2);
    api_check(L, idx != LUA_REGISTRYINDEX); // idx is a stack index for value
    int ref = LUA_REFNIL;
    global_State* g = L->global;
    StkId p = index2addr(L, idx);
    if (!ttisnil(p))
    {
        if (g->ref_free != -1)
        {
            ref = g->ref_free;
            TValue* slot = &g->ref_array[ref];
            g->ref_free = slot->value.p ? (int)(uintptr_t)slot->value.p - 1 : -1;
            setobj2n(L, slot, p);
        }
        else
        {
            if (g->ref_size == INT_MAX)
                return LUA_REFNIL;
            if (g->ref_size >= g->ref_capacity)
            {
                int new_cap = g->ref_capacity == 0 ? 64 : (g->ref_capacity < INT_MAX / 2 ? g->ref_capacity * 2 : INT_MAX);
                luaM_reallocarray(L, g->ref_array, g->ref_capacity, new_cap, TValue, 0);
                g->ref_capacity = new_cap;
            }
            ref = g->ref_size++;
            setobj2n(L, &g->ref_array[ref], p);
        }
        
        // Luwu Tags (rfcs/tags.md): a tag holds its declaration live, and a non-collectable one only gets marked when
        // atomic traverses the ref pool again
        if (iscollectable(p) || ttistag(p))
            g->gc_ref_gray = 1;
    }
    
    return ref;
}

int lua_getrefpool(lua_State* L, int ref)
{
    LUAU_ASSERT(FFlag::LuwuManagedReferences2);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    global_State* g = L->global;
    if (ref == LUA_REFNIL) {
        setnilvalue(L->top);
    } else {
        api_check(L, ref >= 0 && ref < g->ref_size);
        TValue* slot = &g->ref_array[ref];
        api_check(L, slot->tt != LUA_TNONE);
        setobj2s(L, L->top, slot);
    }
    api_incr_top(L);
    return lua_type(L, -1);
}

void lua_unrefpool(lua_State* L, int ref)
{
    LUAU_ASSERT(FFlag::LuwuManagedReferences2);
    if (ref <= LUA_REFNIL)
        return;

    global_State* g = L->global;
    api_check(L, ref >= 0 && ref < g->ref_size);
    TValue* slot = &g->ref_array[ref];
    api_check(L, slot->tt != LUA_TNONE);

    slot->value.p = g->ref_free != -1 ? (void*)(uintptr_t)(g->ref_free + 1) : NULL;
    slot->tt = LUA_TNONE;
    g->ref_free = ref;
}

static int registryref(lua_State* L, int idx, TValue* registry, int& registryfree)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    int ref = LUA_REFNIL;
    StkId p = index2addr(L, idx);
    if (!ttisnil(p))
    {
        LuaTable* reg = hvalue(registry);

        if (registryfree != 0)
        { // reuse existing slot
            ref = registryfree;
        }
        else
        { // no free elements
            ref = luaH_getn(reg);
            ref++; // create new reference
        }

        TValue* slot = luaH_setnum(L, reg, ref);
        if (registryfree != 0)
            registryfree = int(nvalue(slot));
        setobj2t(L, slot, p);
        luaC_barriert(L, reg, p);
    }
    return ref;
}

static void registryunref(lua_State* L, int ref, TValue* registry, int& registryfree)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    if (ref <= LUA_REFNIL)
        return;

    LuaTable* reg = hvalue(registry);

    const TValue* slot = luaH_getnum(reg, ref);
    api_check(L, slot != luaO_nilobject);

    // similar to how 'luaH_setnum' makes non-nil slot value mutable
    TValue* mutableSlot = (TValue*)slot;

    // NB: no barrier needed because value isn't collectable
    setnvalue(mutableSlot, registryfree);

    registryfree = ref;
}

int lua_ref(lua_State* L, int idx)
{
    api_check(L, idx != LUA_REGISTRYINDEX); // idx is a stack index for value
    if (FFlag::LuauGcTraceUdata)
    {
        global_State* g = L->global;
        int registryfree = g->registryfree;
        int ref = registryref(L, idx, registry(L), registryfree);
        g->registryfree = registryfree;
        return ref;
    }
    else
    {
        int ref = LUA_REFNIL;
        global_State* g = L->global;
        StkId p = index2addr(L, idx);
        if (!ttisnil(p))
        {
            LuaTable* reg = hvalue(registry(L));

            if (g->registryfree != 0)
            { // reuse existing slot
                ref = g->registryfree;
            }
            else
            { // no free elements
                ref = luaH_getn(reg);
                ref++; // create new reference
            }

            TValue* slot = luaH_setnum(L, reg, ref);
            if (g->registryfree != 0)
                g->registryfree = int(nvalue(slot));
            setobj2t(L, slot, p);
            luaC_barriert(L, reg, p);
        }
        return ref;
    }
}

int lua_unref(lua_State* L, int ref)
{
    if (FFlag::LuauGcTraceUdata)
    {
        global_State* g = L->global;
        int registryfree = g->registryfree;
        registryunref(L, ref, registry(L), registryfree);
        g->registryfree = registryfree;
        return LUA_NOREF;
    }
    else
    {
        if (ref <= LUA_REFNIL)
            return LUA_NOREF;

        global_State* g = L->global;
        LuaTable* reg = hvalue(registry(L));

        const TValue* slot = luaH_getnum(reg, ref);
        api_check(L, slot != luaO_nilobject);

        // similar to how 'luaH_setnum' makes non-nil slot value mutable
        TValue* mutableSlot = (TValue*)slot;

        // NB: no barrier needed because value isn't collectable
        setnvalue(mutableSlot, g->registryfree);

        g->registryfree = ref;
        return LUA_NOREF;
    }
}

void lua_setuserdatatag(lua_State* L, int idx, int tag)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    StkId o = index2addr(L, idx);
    api_check(L, ttisuserdata(o));
    uvalue(o)->tag = uint8_t(tag);
}

void lua_setuserdatadtor(lua_State* L, int tag, lua_Destructor dtor)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    L->global->udatagc[tag] = dtor;
}

lua_Destructor lua_getuserdatadtor(lua_State* L, int tag)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    return L->global->udatagc[tag];
}

void lua_setuserdatamark(lua_State* L, int tag, lua_UserdataMark markfn)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    L->global->udatamark[tag] = markfn;
}

void lua_setembeddergc(lua_State* L, lua_EmbedderGc fn)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    L->global->embeddergc = fn;
}

int lua_weakref(lua_State* L, int idx)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    api_check(L, idx != LUA_REGISTRYINDEX); // idx is a stack index for value
    int ref = LUA_REFNIL;
    global_State* g = L->global;
    StkId p = index2addr(L, idx);
    if (!ttisnil(p))
    {
        LuaTable* weakregistry = hvalue(&g->weakregistry);
        TValue* slot = nullptr;

        if (g->weakregistryfree != 0)
        { // reuse existing slot
            ref = g->weakregistryfree;
            slot = luaH_setnum(L, weakregistry, ref);
            g->weakregistryfree = int(nvalue(slot));
        }
        else
        { // no free elements
            // must use weakregistrytop here: garbage collection may have made
            // "holes" that are unsafe to reuse until lua_weakunref is called
            ref = ++g->weakregistrytop;
            slot = luaH_setnum(L, weakregistry, ref);
        }

        setobj2t(L, slot, p);
        luaC_barriert(L, weakregistry, p);
    }
    return ref;
}

int lua_weakunref(lua_State* L, int ref)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    if (ref <= LUA_REFNIL)
        return LUA_NOREF;

    global_State* g = L->global;
    api_check(L, ref <= g->weakregistrytop);
    LuaTable* weakregistry = hvalue(&g->weakregistry);

    // the collector may have cleared the slot, so it has to be created again
    TValue* slot = luaH_setnum(L, weakregistry, ref);

    // NB: no barrier needed because value isn't collectable
    setnvalue(slot, g->weakregistryfree);

    g->weakregistryfree = ref;
    return LUA_NOREF;
}

int lua_getweakref(lua_State* L, int ref)
{
    LUAU_ASSERT(FFlag::LuauGcTraceUdata);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    LuaTable* wr = hvalue(&L->global->weakregistry);
    setobj2s(L, L->top, luaH_getnum(wr, ref));
    api_incr_top(L);
    return ttype(L->top - 1);
}

void lua_setuserdatametatable(lua_State* L, int tag)
{
    api_checknelems(L, 1);
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    api_check(L, !L->global->udatamt[tag]); // reassignment not supported
    L->global->udatamt[tag] = checktable(L, L->top - 1);
    L->top--;
}

void lua_getuserdatametatable(lua_State* L, int tag)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);

    if (LuaTable* h = L->global->udatamt[tag])
    {
        sethvalue(L, L->top, h);
    }
    else
    {
        setnilvalue(L->top);
    }

    api_incr_top(L);
}

const char* lua_getuserdataname(lua_State* L, int tag)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    
    const char* tname = "userdata";

    if (LuaTable* mt = L->global->udatamt[tag])
    {
        const TValue* type = luaH_getstr(mt, L->global->tmname[TM_TYPE]);
        if (ttisstring(type))
            tname = getstr(tsvalue(type));
    }

    return tname;
}

int lua_registeruserdatadirectaccess(
    lua_State* L,
    int tag,
    lua_UserdataDirectAccess get,
    lua_UserdataDirectAccess set,
    lua_UserdataDirectNamecall namecall
)
{
    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    luaC_threadbarrier(L);

    if (LuaTable* h = L->global->udatamt[tag])
    {
        // only metamehtods that are present will be called directly
        lua_UdataDirectAccessData& udatadirect = L->global->udatadirect[tag];

        if (const TValue* indextm = fasttm(L, h, TM_INDEX))
        {
            udatadirect.indextm = *indextm;
            udatadirect.index = get;
        }

        if (const TValue* newindextm = fasttm(L, h, TM_NEWINDEX))
        {
            udatadirect.newindextm = *newindextm;
            udatadirect.newindex = set;
        }

        if (const TValue* namecalltm = fasttm(L, h, TM_NAMECALL))
        {
            udatadirect.namecalltm = *namecalltm;
            udatadirect.namecall = namecall;
        }

        return 1;
    }

    return 0;
}

void lua_setlightuserdataname(lua_State* L, int tag, const char* name)
{
    api_check(L, unsigned(tag) < LUA_LUTAG_LIMIT);
    api_check(L, !L->global->lightuserdataname[tag]); // renaming not supported
    if (!L->global->lightuserdataname[tag])
    {
        L->global->lightuserdataname[tag] = luaS_new(L, name);
        luaS_fix(L->global->lightuserdataname[tag]); // never collect these names
    }
}

const char* lua_getlightuserdataname(lua_State* L, int tag)
{
    api_check(L, unsigned(tag) < LUA_LUTAG_LIMIT);
    const TString* name = L->global->lightuserdataname[tag];
    return name ? getstr(name) : nullptr;
}

void lua_clonefunction(lua_State* L, int idx)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    ensure_stack(L, 1);
    StkId p = index2addr(L, idx);
    api_check(L, isLfunction(p));
    Closure* cl = clvalue(p);
    Closure* newcl = luaF_newLclosure(L, cl->nupvalues, L->gt, cl->l.p);
    for (int i = 0; i < cl->nupvalues; ++i)
        setobj2n(L, &newcl->l.uprefs[i], &cl->l.uprefs[i]);
    setclvalue(L, L->top, newcl);
    api_incr_top(L);
}

void lua_cleartable(lua_State* L, int idx)
{
    StkId t = index2addr(L, idx);
    LuaTable* tt = checktable(L, t);
    if (tt->readonly)
        luaG_readonlyerror(L);
    luaH_clear(tt);
}

void lua_clonetable(lua_State* L, int idx)
{
    luaC_checkGC(L);
    luaC_threadbarrier(L);

    ensure_stack(L, 1);
    StkId t = index2addr(L, idx);
    LuaTable* tt = luaH_clone(L, checktable(L, t));
    sethvalue(L, L->top, tt);
    api_incr_top(L);
}

lua_Callbacks* lua_callbacks(lua_State* L)
{
    return &L->global->cb;
}

void lua_setmemcat(lua_State* L, int category)
{
    api_check(L, unsigned(category) < LUA_MEMORY_CATEGORIES);
    L->activememcat = uint8_t(category);
}

size_t lua_totalbytes(lua_State* L, int category)
{
    api_check(L, category < LUA_MEMORY_CATEGORIES);
    return category < 0 ? L->global->totalbytes : L->global->memcatbytes[category];
}

int64_t lua_allocationrate(lua_State* L)
{
    return luaC_allocationrate(L);
}

lua_Alloc lua_getallocf(lua_State* L, void** ud)
{
    lua_Alloc f = L->global->frealloc;
    if (ud)
        *ud = L->global->ud;
    return f;
}

void lua_registeruserdatadirectfieldget(lua_State* L, int tag, const char* field, lua_UserdataDirectFieldGet fn)
{
    if (!FFlag::LuauDirectFieldGet)
        return;

    api_check(L, unsigned(tag) < LUA_UTAG_LIMIT);
    api_check(L, field != nullptr);
    api_check(L, fn != nullptr);

    global_State* g = L->global;

    if (g->udatadirectfields[tag] == nullptr)
        g->udatadirectfields[tag] = luaH_new(L, 0, 1);

    TString* ts = luaS_new(L, field);
    luaS_fix(ts);

    TValue* slot = luaH_setstr(L, g->udatadirectfields[tag], ts);
    setpvalue(slot, reinterpret_cast<void*>(fn), 0);
}

void lua_userdatadirectfield_setnumber(void* result, double n)
{
    LUAU_ASSERT(FFlag::LuauDirectFieldGet);
    TValue* slot = LUA_VECTOR_DOUBLE ? static_cast<DirectFieldResult*>(result)->slot : static_cast<TValue*>(result);
    setnvalue(slot, n);
}

#if LUA_VECTOR_SIZE == 4
void lua_userdatadirectfield_setvector(void* result, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z, LUA_VECTOR_TYPE w)
{
    LUAU_ASSERT(FFlag::LuauDirectFieldGet);

    if (LUA_VECTOR_DOUBLE == 1)
    {
        DirectFieldResult* dfr = static_cast<DirectFieldResult*>(result);
        setvvalue(dfr->L, dfr->slot, x, y, z, w);
    }
    else
    {
        setvvalue((lua_State*)nullptr, static_cast<TValue*>(result), x, y, z, w);
    }
}
#else
void lua_userdatadirectfield_setvector(void* result, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z)
{
    LUAU_ASSERT(FFlag::LuauDirectFieldGet);

    if (LUA_VECTOR_DOUBLE == 1)
    {
        DirectFieldResult* dfr = static_cast<DirectFieldResult*>(result);
        setvvalue(dfr->L, dfr->slot, x, y, z, 0);
    }
    else
    {
        setvvalue((lua_State*)nullptr, static_cast<TValue*>(result), x, y, z, 0);
    }
}
#endif

void lua_userdatadirectfield_setboolean(void* result, int b)
{
    LUAU_ASSERT(FFlag::LuauDirectFieldGet);
    TValue* slot = LUA_VECTOR_DOUBLE ? static_cast<DirectFieldResult*>(result)->slot : static_cast<TValue*>(result);
    setbvalue(slot, b);
}

void lua_userdatadirectfield_setinteger64(void* result, int64_t n)
{
    LUAU_ASSERT(FFlag::LuauDirectFieldGet);
    TValue* slot = LUA_VECTOR_DOUBLE ? static_cast<DirectFieldResult*>(result)->slot : static_cast<TValue*>(result);
    setlvalue(slot, n);
}

void lua_userdatadirectfield_setnil(void* result)
{
    LUAU_ASSERT(FFlag::LuauDirectFieldGet);
    TValue* slot = LUA_VECTOR_DOUBLE ? static_cast<DirectFieldResult*>(result)->slot : static_cast<TValue*>(result);
    setnilvalue(slot);
}
