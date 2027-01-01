// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "ldebug.h"

#include "lapi.h"
#include "lfunc.h"
#include "lmem.h"
#include "lgc.h"
#include "ldo.h"
#include "lbytecode.h"
#include "lvm.h"
#include "lclass.h"
#include "lstring.h"
#include "ltable.h"
#include "ltag.h"
#include "lualib.h"

#include <limits.h>
#include <string.h>
#include <stdio.h>

LUAU_FASTFLAG(LuauCIProto)

static const char* getfuncname(Closure* cl);

// inlining at runtime replaces a function's proto, and new calls run the replacement
static Proto* getlatestproto(Proto* p)
{
    while (p->optimized)
        p = p->optimized;

    return p;
}

static int currentpc(lua_State* L, CallInfo* ci)
{
    if (FFlag::LuauCIProto)
        return pcRel(ci->savedpc, ci->p);
    else
        return pcRel(ci->savedpc, ci_func(ci)->l.p);
}

static int currentline(lua_State* L, CallInfo* ci)
{
    if (FFlag::LuauCIProto)
        return luaG_getline(ci->p, currentpc(L, ci));
    else
        return luaG_getline(ci_func(ci)->l.p, currentpc(L, ci));
}

static Proto* getluaproto(CallInfo* ci)
{
    if (FFlag::LuauCIProto)
        return cast_to(Proto*, ci->p);
    else
        return (isLua(ci) ? cast_to(Proto*, ci_func(ci)->l.p) : NULL);
}

// Returns how many functions are nested in p. The list of a proto made by inlining continues with the ones nested in inlined functions.
static int getownprotocount(Proto* p)
{
    while (p->deoptimized)
        p = p->deoptimized;

    return p->sizep;
}

// Returns the range that holds pc, or NULL when nothing up to there was inlined.
static const InlineRange* getinlinerange(const Proto* p, int pc)
{
    int lo = 0;
    int hi = p->sizeinlineranges;

    while (lo < hi)
    {
        int mid = (lo + hi) / 2;

        if (p->inlineranges[mid].startpc <= pc)
            lo = mid + 1;
        else
            hi = mid;
    }

    return lo > 0 ? &p->inlineranges[lo - 1] : NULL;
}

// Returns the site whose code is at pc, or -1 when it wasn't inlined.
static int getinlinesite(const Proto* p, int pc)
{
    const InlineRange* range = getinlinerange(p, pc);
    return range ? range->site : -1;
}

// Returns the frame of the code that ci is running. That code can belong to an inlined function.
static StackFrame getinnermostframe(lua_State* L, CallInfo* ci)
{
    Proto* p = getluaproto(ci);

    StackFrame frame;
    frame.ci = ci;
    frame.site = p && p->sizeinlineranges ? getinlinesite(p, currentpc(L, ci)) : -1;
    frame.calleesite = -1;
    frame.elided = false;
    return frame;
}

bool luaG_callerframe(lua_State* L, StackFrame* frame)
{
    if (frame->site != -1)
    {
        frame->calleesite = frame->site;
        frame->site = getluaproto(frame->ci)->inlinesites[frame->calleesite].parent;
        return true;
    }

    // a tail call replaced the function that called this one
    if (!frame->elided && (frame->ci->flags & LUA_CALLINFO_TAIL) && frame->ci->tailp)
    {
        frame->calleesite = -1;
        frame->elided = true;
        return true;
    }

    // Luwu sandboxed calls: the walk stops at the sandbox boundary
    if (frame->ci - 1 <= L->base_ci + L->sandboxboundary)
        return false;

    *frame = getinnermostframe(L, frame->ci - 1);
    return true;
}

bool luaG_getframe(lua_State* L, int level, StackFrame* frame)
{
    if (level < 0 || L->ci <= L->base_ci + L->sandboxboundary)
        return false;

    *frame = getinnermostframe(L, L->ci);

    for (; level > 0; level--)
    {
        if (!luaG_callerframe(L, frame))
            return false;
    }

    return true;
}

// Returns the CallInfo of the function at `level`, or NULL past the end of the stack and for a shadow frame. A shadow frame has no
// registers to read: other code can reuse them before the function returns.
static CallInfo* getframeci(lua_State* L, int level)
{
    StackFrame frame;
    if (!luaG_getframe(L, level, &frame) || frame.site != -1 || frame.elided)
        return NULL;

    return frame.ci;
}

// Returns the function a frame runs, or NULL for a C function.
static Proto* getframeproto(const StackFrame* frame)
{
    if (frame->elided)
        return frame->ci->tailp;

    Proto* p = getluaproto(frame->ci);
    return frame->site == -1 ? p : p->inlinesites[frame->site].p;
}

static int getframeline(lua_State* L, const StackFrame* frame)
{
    if (frame->elided)
    {
        Proto* p = frame->ci->tailp;
        const Instruction* savedpc = frame->ci->tailsavedpc;
        return savedpc ? luaG_getline(p, pcRel(savedpc, p)) : p->linedefined;
    }

    if (frame->calleesite != -1)
        return getluaproto(frame->ci)->inlinesites[frame->calleesite].callline;

    return currentline(L, frame->ci);
}

int lua_getargument(lua_State* L, int level, int n)
{
    CallInfo* ci = getframeci(L, level);
    if (!ci)
        return 0;

    // changing tables in native functions externally may invalidate safety contracts wrt table state (metatable/size/readonly)
    if (ci->flags & LUA_CALLINFO_NATIVE)
        return 0;

    Proto* fp = getluaproto(ci);
    int res = 0;

    if (fp && n > 0)
    {
        if (n <= fp->numparams)
        {
            luaC_threadbarrier(L);
            luaA_pushvalue(L, ci->base + (n - 1));
            res = 1;
        }
        else if (fp->is_vararg && n < ci->base - ci->func)
        {
            luaC_threadbarrier(L);
            luaA_pushvalue(L, ci->func + n);
            res = 1;
        }
    }

    return res;
}

const char* lua_getlocal(lua_State* L, int level, int n)
{
    CallInfo* ci = getframeci(L, level);
    if (!ci)
        return NULL;

    // changing tables in native functions externally may invalidate safety contracts wrt table state (metatable/size/readonly)
    if (ci->flags & LUA_CALLINFO_NATIVE)
        return NULL;

    Proto* fp = getluaproto(ci);
    const LocVar* var = fp ? luaF_getlocal(fp, n, currentpc(L, ci)) : NULL;
    if (var)
    {
        luaC_threadbarrier(L);
        luaA_pushvalue(L, ci->base + var->reg);
    }
    const char* name = var ? getstr(var->varname) : NULL;
    return name;
}

const char* lua_setlocal(lua_State* L, int level, int n)
{
    api_check(L, L->top - L->base >= 1);

    CallInfo* ci = getframeci(L, level);
    if (!ci)
        return NULL;

    // changing registers in native functions externally may invalidate safety contracts wrt register type tags
    if (ci->flags & LUA_CALLINFO_NATIVE)
        return NULL;

    Proto* fp = getluaproto(ci);
    const LocVar* var = fp ? luaF_getlocal(fp, n, currentpc(L, ci)) : NULL;
    if (var)
        setobj2s(L, ci->base + var->reg, L->top - 1);
    L->top--; // pop value
    const char* name = var ? getstr(var->varname) : NULL;
    return name;
}

// Pass a NULL `frame` for a function that isn't running, or a NULL `f` for a shadow frame. Returns whether `what` asks for the function itself.
static bool auxgetinfo(lua_State* L, const char* what, lua_Debug* ar, Closure* f, const StackFrame* frame)
{
    LUAU_ASSERT(f || frame);

    const bool isC = f && f->isC;
    Proto* p = frame ? getframeproto(frame) : (isC ? NULL : f->l.p);
    bool wantsfunction = false;
    for (; *what; what++)
    {
        switch (*what)
        {
        case 's':
        {
            if (isC)
            {
                ar->source = "=[C]";
                ar->what = "C";
                ar->linedefined = -1;
                ar->short_src = "[C]";
            }
            else
            {
                TString* source = p->source;
                ar->source = getstr(source);
                ar->what = "Lua";
                ar->linedefined = p->linedefined;
                ar->short_src = luaO_chunkid(ar->ssbuf, sizeof(ar->ssbuf), getstr(source), source->len);
            }
            break;
        }
        case 'l':
        {
            if (isC)
                ar->currentline = -1;
            else
                ar->currentline = frame ? getframeline(L, frame) : p->linedefined;

            break;
        }
        case 'u':
        {
            ar->nupvals = f ? f->nupvalues : p->nups;
            break;
        }
        case 'a':
        {
            if (isC)
            {
                ar->isvararg = 1;
                ar->nparams = 0;
            }
            else
            {
                ar->isvararg = p->is_vararg;
                ar->nparams = p->numparams;
            }
            break;
        }
        case 'n':
        {
            if (f)
                ar->name = getfuncname(f);
            else
                ar->name = p->debugname ? getstr(p->debugname) : NULL;
            break;
        }
        case 't':
        {
            ar->istailcall = f && frame && (frame->ci->flags & LUA_CALLINFO_TAIL) != 0;
            break;
        }
        case 'e':
        {
            ar->iselided = frame && frame->elided;
            break;
        }
        case 'f':
        {
            wantsfunction = true;
            break;
        }
        default:;
        }
    }
    return wantsfunction;
}

void lua_callhook(lua_State* L, lua_Hook hook, void* userdata)
{
    api_check(L, hook != nullptr);
    api_check(L, L->ci != L->base_ci);

    return luau_callhook(L, hook, userdata);
}

int lua_stackdepth(lua_State* L)
{
    StackFrame frame;
    int depth = 0;
    for (bool found = luaG_getframe(L, 0, &frame); found; found = luaG_callerframe(L, &frame))
        depth++;

    return depth;
}

// Pushes the function that lua_getinfo's 'f' option asks for
static void pushvisiblefunction(lua_State* L, Closure* f)
{
    luaC_threadbarrier(L);

    // Luwu Classes (rfcs/classes): a function only the VM calls is never handed out; its frame still counts as a level,
    // and the option gives nil in its place
    if (luaR_isvminternalfunction(L, f))
        setnilvalue(L->top);
    else
        setclvalue(L, L->top, f);

    incr_top(L);
}

// Stops runtime inlining of p. Copies that were already inlined stay.
static void neverinline(Proto* p)
{
    while (p->deoptimized)
        p = p->deoptimized;

    for (; p; p = p->optimized)
        p->flags &= ~(LPF_INLINABLE | LPF_INLINABLE_WITH_UPVALUES);
}

void luaG_getframeinfo(lua_State* L, const StackFrame* frame, const char* what, lua_Debug* ar)
{
    LUAU_ASSERT(ttisfunction(frame->ci->func));
    const bool isshadow = frame->site != -1 || frame->elided;
    Closure* f = isshadow ? NULL : clvalue(frame->ci->func);

    if (auxgetinfo(L, what, ar, f, frame))
    {
        // code that asks for the function at a level usually asks again, and gets nil once that function is inlined
        if (Proto* p = getframeproto(frame))
            neverinline(p);

        // the closure of a shadow frame isn't kept
        if (f)
        {
            pushvisiblefunction(L, f);
        }
        else
        {
            setnilvalue(L->top);
            incr_top(L);
        }
    }
}

int lua_getinfo(lua_State* L, int level, const char* what, lua_Debug* ar)
{
    if (level >= 0)
    {
        StackFrame frame;
        if (!luaG_getframe(L, level, &frame))
            return 0;

        luaG_getframeinfo(L, &frame, what, ar);
        return 1;
    }

    // element has to be within stack
    if (-level > L->top - L->base)
        return 0;

    StkId func = L->top + level;

    // and it has to be a function
    if (!ttisfunction(func))
        return 0;

    Closure* f = clvalue(func);

    // auxgetinfo fills ar and tells whether to put the closure on the stack
    if (auxgetinfo(L, what, ar, f, NULL))
        pushvisiblefunction(L, f);

    return 1;
}

static const char* getfuncname(Closure* cl)
{
    if (cl->isC)
    {
        if (cl->c.debugname)
        {
            return cl->c.debugname;
        }
    }
    else
    {
        Proto* p = cl->l.p;

        if (p->debugname)
        {
            return getstr(p->debugname);
        }
    }
    return nullptr;
}

/*
** Luwu structured runtime errors: the VM and the libraries record an error (global_State::errorrecord) and throw a
** sentinel in its place. Nothing is formatted at the raise. The first catch turns the record into what its catcher
** gets: a variant object (luaR_newerrorvariant) for `try`, `rawpcall`, and `debug.rescue`, and a message for `pcall` and the
** other protected calls. Those get the variant too when code raised it on purpose (LuwuErrorRecord::onpurpose).
*/

void luaG_clearerrorrecord(global_State* g)
{
    LuwuErrorRecord& record = g->errorrecord;
    record.active = false;
    record.variant = 0;
    record.subkind = 0;
    record.onpurpose = false;
    record.blame = LUWU_BLAME_FAILURE;
    record.count = 0;
    for (int i = 0; i < LUWU_ERROR_MAXFIELDS; i++)
    {
        setnilvalue(&record.fields[i]);
        record.opaquetypes[i] = NULL;
    }
    record.source = NULL;
    record.line = 0;
    record.prefix = NULL;
    record.message = NULL;
}

bool luaG_iserrorrecord(lua_State* L, const TValue* value)
{
    LuwuErrorRecord* record = &L->global->errorrecord;
    return record->active && ttislightuserdata(value) && pvalue(value) == record;
}

// Starts recording an error of `variant` raised by the code running in `ci`. Only a Lua frame gives it a position.
static LuwuErrorRecord& beginerrorrecord(lua_State* L, LuwuBuiltinClass variant, CallInfo* ci)
{
    global_State* g = L->global;
    luaG_clearerrorrecord(g);

    LuwuErrorRecord& record = g->errorrecord;
    record.variant = uint8_t(variant);
    record.blame = uint8_t(luaR_variantblame(variant));
    if (ci && isLua(ci))
    {
        // the code running in ci can belong to an inlined function
        StackFrame frame = getinnermostframe(L, ci);
        record.source = getframeproto(&frame)->source;
        record.line = getframeline(L, &frame);
    }
    return record;
}

// Luwu opaque values: the shared frozen table an error record holds in place of an opaque value, made the first time
// one is recorded
static LuaTable* opaqueplaceholder(lua_State* L)
{
    global_State* g = L->global;
    if (!g->opaqueplaceholder)
    {
        LuaTable* placeholder = luaH_new(L, 0, 0);
        placeholder->readonly = true;
        g->opaqueplaceholder = placeholder;
    }
    return g->opaqueplaceholder;
}

// Adds the next position of the error being recorded. Luwu opaque values: an opaque value is recorded as the placeholder,
// with its type name kept for the message. A class stays itself: it's what names an opaque object's missing members.
static void adderrorfield(lua_State* L, LuwuErrorRecord& record, const TValue* value)
{
    LUAU_ASSERT(record.count < LUWU_ERROR_MAXFIELDS);
    TValue* field = &record.fields[record.count];
    if (!ttisclass(value) && luaR_isopaque(L, value))
    {
        record.opaquetypes[record.count] = luaS_new(L, luaT_objtypename(L, value));
        sethvalue(L, field, opaqueplaceholder(L));
    }
    else
    {
        setobj(L, field, value);
    }
    record.count++;
}

// Sets `o` to `s`, or to nil when `s` is NULL
static void setoptionalstring(lua_State* L, TValue* o, TString* s)
{
    if (s)
    {
        setsvalue(L, o, s);
    }
    else
    {
        setnilvalue(o);
    }
}

// Sets `o` to `value`, or to nil when `value` is NULL
static void setoptionalobj(lua_State* L, TValue* o, const TValue* value)
{
    if (value)
    {
        setobj(L, o, value);
    }
    else
    {
        setnilvalue(o);
    }
}

// Pushes `s`, or nil when it's NULL
static void pushoptionalstring(lua_State* L, TString* s)
{
    setoptionalstring(L, L->top, s);
    L->top++;
}

// Throws the error being recorded
static l_noret throwerrorrecord(lua_State* L)
{
    LuwuErrorRecord& record = L->global->errorrecord;
    lua_rawcheckstack(L, 1);
    record.active = true;
    setpvalue(L->top, &record, 0);
    L->top++;
    luaD_throw(L, LUA_ERRRUN);
}

// The nearest frame of Luwu code, which a C function raises on behalf of
static CallInfo* nearestluaframe(lua_State* L)
{
    // a frame below the sandbox boundary gives no position; C frames have none
    int level = 0;
    CallInfo* ci = luaG_levelci(L, level);
    while (ci && !isLua(ci))
        ci = luaG_levelci(L, ++level);
    return ci;
}

// Adds the fields of an error's context. They're all unset when `context` is NULL. An unset value is luaR_setnovalue's marker.
static void adderrorcontext(lua_State* L, LuwuErrorRecord& record, const TValue* context)
{
    TValue novalue;
    luaR_setnovalue(&novalue);
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
        adderrorfield(L, record, context ? &context[i] : i == LUWU_CONTEXT_VALUE ? &novalue : luaO_nilobject);
}

// Raises an `Error.Runtime` with `message` at the code running in `ci`
static l_noret raiseruntime(lua_State* L, CallInfo* ci, TString* message)
{
    LuwuErrorRecord& record = beginerrorrecord(L, LUWU_BUILTIN_ERR_RUNTIME, ci);

    adderrorcontext(L, record, NULL);
    // the `kind` position is written at the catch (luaR_fillerrorsubkind)
    adderrorfield(L, record, luaO_nilobject);
    TValue text;
    setsvalue(L, &text, message);
    adderrorfield(L, record, &text);
    throwerrorrecord(L);
}

// The frame whose position a raise reports (LuwuErrorAt), or NULL for none
static CallInfo* errorframe(lua_State* L, LuwuErrorAt at)
{
    switch (at)
    {
    case LUWU_ERRORAT_RUNNING:
        return L->ci;
    case LUWU_ERRORAT_NEARESTLUA:
        return nearestluaframe(L);
    case LUWU_ERRORAT_CALLER:
    {
        // luaL_where's rule: the caller's position, when it's Luwu code that has one
        CallInfo* caller = L->ci > L->base_ci ? L->ci - 1 : NULL;
        bool positioned = caller && caller > L->base_ci && isLua(caller) && currentline(L, caller) > 0;
        return positioned ? caller : NULL;
    }
    }

    LUAU_ASSERT(!"unknown error position");
    return NULL;
}

l_noret luaG_runerrorcallerv(lua_State* L, const char* fmt, va_list args)
{
    lua_rawcheckstack(L, 1);
    luaO_pushvfstring(L, fmt, args);
    TString* message = tsvalue(L->top - 1);
    L->top--;

    raiseruntime(L, errorframe(L, LUWU_ERRORAT_CALLER), message);
}

static l_noret raiseerror(
    lua_State* L,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    LuwuErrorAt at,
    const TValue* context,
    const TValue* own,
    int count,
    bool onpurpose,
    bool failure = false
)
{
    LUAU_ASSERT(variant >= LUWU_BUILTIN_ERR_FIRST && variant <= LUWU_BUILTIN_ERR_LAST);
    LuwuErrorRecord& record = beginerrorrecord(L, variant, errorframe(L, at));
    record.subkind = subkind;
    record.onpurpose = onpurpose;
    if (failure)
        record.blame = LUWU_BLAME_FAILURE;
    adderrorcontext(L, record, context);
    for (int i = 0; i < count; i++)
        adderrorfield(L, record, &own[i]);
    throwerrorrecord(L);
}

l_noret luaG_raiseerror(
    lua_State* L,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    LuwuErrorAt at,
    const TValue* context,
    const TValue* own,
    int count
)
{
    raiseerror(L, variant, subkind, at, context, own, count, /* onpurpose= */ false);
}

l_noret luaG_raisefailure(
    lua_State* L,
    LuwuBuiltinClass variant,
    LuwuErrorAt at,
    const TValue* context
)
{
    raiseerror(L, variant, 0, at, context, NULL, 0, /* onpurpose= */ false, /* failure= */ true);
}

l_noret luaG_raiseonpurpose(
    lua_State* L,
    LuwuBuiltinClass variant,
    const TValue* context,
    const TValue* own,
    int count
)
{
    raiseerror(L, variant, 0, LUWU_ERRORAT_CALLER, context, own, count, /* onpurpose= */ true);
}

TString* luaG_errortext(lua_State* L, const char* fmt, ...)
{
    char text[LUA_BUFFERSIZE];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    return luaS_new(L, text);
}

// Raises `variant` with `message` as its message and `blame` in place of the variant's own blame
static l_noret raiseblamed(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    LuwuErrorBlame blame,
    uint8_t subkind,
    const TValue* context,
    const TValue* own,
    int count,
    TString* message
)
{
    LuwuErrorRecord& record = beginerrorrecord(L, variant, errorframe(L, at));
    record.subkind = subkind;
    record.message = message;
    record.blame = uint8_t(blame);
    adderrorcontext(L, record, context);
    for (int i = 0; i < count; i++)
        adderrorfield(L, record, &own[i]);
    throwerrorrecord(L);
}

// Raises `variant` with `message` as its message
static l_noret raisetext(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    const TValue* context,
    const TValue* own,
    int count,
    TString* message
)
{
    // a variant that starts as a failure is a bug here: `try` doesn't catch the errors of the VM and the base libraries
    LuwuErrorBlame blame = LuwuErrorBlame(luaR_variantblame(variant));
    if (blame == LUWU_BLAME_FAILURE)
        blame = LUWU_BLAME_DEFECT;
    raiseblamed(L, at, variant, blame, subkind, context, own, count, message);
}

void luaG_setvaluecontext(lua_State* L, TValue* context, const TValue* value)
{
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
        setnilvalue(&context[i]);
    luaR_setnovalue(&context[LUWU_CONTEXT_VALUE]);
    if (value)
    {
        setobj(L, &context[LUWU_CONTEXT_VALUE], value);
    }
}

l_noret luaG_raiseabout(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const TValue* value,
    TString* message
)
{
    TValue context[LUWU_CONTEXT__COUNT];
    luaG_setvaluecontext(L, context, value);
    raisetext(L, at, variant, 0, context, NULL, 0, message);
}

l_noret luaG_raiseaboutclass(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const Class* classdef,
    TString* message
)
{
    TValue value;
    setclassvalue(L, &value, const_cast<Class*>(classdef));
    luaG_raiseabout(L, at, variant, &value, message);
}

l_noret luaG_contracterror(
    lua_State* L,
    const Class* classdef,
    TString* message
)
{
    luaG_raiseaboutclass(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_CONTRACTBROKEN, classdef, message);
}

l_noret luaG_raiseexpected(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const char* subject,
    const char* expected,
    const TValue* value,
    TString* message
)
{
    LUAU_ASSERT(variant == LUWU_BUILTIN_ERR_INVALIDVALUE || variant == LUWU_BUILTIN_ERR_INVALIDTYPE);
    TValue context[LUWU_CONTEXT__COUNT];
    luaG_setvaluecontext(L, context, value);
    setsvalue(L, &context[LUWU_CONTEXT_SUBJECT], luaS_new(L, subject));
    TValue own[1];
    setsvalue(L, &own[0], luaS_new(L, expected));
    raisetext(L, at, variant, 0, context, own, 1, message);
}

l_noret luaG_raiseoutofrange(
    lua_State* L,
    LuwuErrorAt at,
    double value,
    double min,
    double max,
    TString* message
)
{
    TValue given;
    setnvalue(&given, value);
    TValue context[LUWU_CONTEXT__COUNT];
    luaG_setvaluecontext(L, context, &given);
    TValue own[2];
    setnvalue(&own[0], min);
    setnvalue(&own[1], max);
    raisetext(L, at, LUWU_BUILTIN_ERR_OUTOFRANGE, 0, context, own, 2, message);
}

l_noret luaG_raisetoolarge(
    lua_State* L,
    LuwuErrorAt at,
    double size,
    TString* message
)
{
    TValue given;
    setnvalue(&given, size);
    TValue context[LUWU_CONTEXT__COUNT];
    luaG_setvaluecontext(L, context, &given);
    raisetext(L, at, LUWU_BUILTIN_ERR_OVERFLOW, 0, context, NULL, 0, message);
}

l_noret luaG_raisemember(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const TValue* target,
    TString* name,
    TString* message
)
{
    LUAU_ASSERT(variant == LUWU_BUILTIN_ERR_MISSINGMEMBER || variant == LUWU_BUILTIN_ERR_READONLY);
    TValue own[2];
    setobj(L, &own[0], target);
    setoptionalstring(L, &own[1], name);
    luaG_raisewithvalues(L, at, variant, 0, own, 2, message);
}

l_noret luaG_raiseclassmember(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const Class* classdef,
    TString* name,
    TString* message
)
{
    TValue target;
    setclassvalue(L, &target, const_cast<Class*>(classdef));
    luaG_raisemember(L, at, variant, &target, name, message);
}

l_noret luaG_raisenotfoundmember(
    lua_State* L,
    const TValue* target,
    TString* name,
    TString* message
)
{
    TValue own[2];
    setobj(L, &own[0], target);
    setsvalue(L, &own[1], name);
    raiseblamed(L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_MISSINGMEMBER, LUWU_BLAME_FAILURE, 0, NULL, own, 2, message);
}

l_noret luaG_raisedenied(
    lua_State* L,
    const TValue* value,
    TString* message
)
{
    TValue context[LUWU_CONTEXT__COUNT];
    luaG_setvaluecontext(L, context, value);
    raiseblamed(L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_PERMISSIONDENIED, LUWU_BLAME_FAILURE, 0, context, NULL, 0, message);
}

l_noret luaG_raiseclassdenied(
    lua_State* L,
    const Class* classdef,
    TString* message
)
{
    TValue value;
    setclassvalue(L, &value, const_cast<Class*>(classdef));
    luaG_raisedenied(L, &value, message);
}

l_noret luaG_raisewithvalues(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    const TValue* own,
    int count,
    TString* message
)
{
    raisetext(L, at, variant, subkind, NULL, own, count, message);
}

// The Luwu function at call level `level`, or NULL for a C function and past the end of the stack
static const Proto* levelproto(lua_State* L, int level)
{
    // a function that was inlined at runtime or replaced by a tail call has a level too
    StackFrame frame;
    if (!luaG_getframe(L, level, &frame))
        return NULL;

    return getframeproto(&frame);
}

void luaG_pushlevelname(lua_State* L, int level)
{
    const Proto* p = levelproto(L, level);
    if (!p || !p->debugname)
    {
        lua_pushnil(L);
        return;
    }

    // a function nested in a class's function has the same owner, so only a name the class has as a member is qualified
    const Class* owner = p->ownerclass;
    if (!owner || ttisnil(luaH_getstr(owner->offsetsbyname, p->debugname)))
    {
        lua_rawcheckstack(L, 1);
        pushoptionalstring(L, p->debugname);
        return;
    }

    const char* classname = getstr(owner->name);
    const char* name = getstr(p->debugname);
    if (strcmp(name, "__init") == 0)
        lua_pushstring(L, classname);
    else
        lua_pushfstring(L, "%s%s%s", classname, luaR_protochecksself(p) ? ":" : ".", name);
}

/*
** Luwu structured runtime errors: names for the values NotIndexable and NotCallable errors are about, read from the
** bytecode that loaded them, like Lua 5.4's getobjname
*/

// The opcode of the instruction at `pc`, looking through a breakpoint
static LuauOpcode opcodeat(const Proto* p, int pc)
{
    uint8_t op = uint8_t(LUAU_INSN_OP(p->code[pc]));
    if (op == LOP_BREAK && p->debuginsn)
        op = p->debuginsn[pc];
    return LuauOpcode(op);
}

// Whether the instruction at `pc` can write register `reg`. Anything this doesn't know writes nothing is taken to write
// every register from its A up, so an unknown instruction only loses a name.
static bool writesregister(const Proto* p, int pc, int reg)
{
    uint32_t insn = p->code[pc];
    int a = LUAU_INSN_A(insn);

    switch (opcodeat(p, pc))
    {
    case LOP_NOP:
    case LOP_BREAK:
    case LOP_SETGLOBAL:
    case LOP_SETUPVAL:
    case LOP_CLOSEUPVALS:
    case LOP_SETTABLE:
    case LOP_SETTABLEKS:
    case LOP_SETTABLEN:
    case LOP_RETURN:
    case LOP_JUMP:
    case LOP_JUMPBACK:
    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_JUMPX:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_SETLIST:
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
    case LOP_PREPVARARGS:
    case LOP_COVERAGE:
    case LOP_CAPTURE:
    case LOP_SETUDATAKS:
        return false;

    case LOP_LOADNIL:
    case LOP_LOADB:
    case LOP_LOADN:
    case LOP_LOADK:
    case LOP_LOADKX:
    case LOP_MOVE:
    case LOP_GETGLOBAL:
    case LOP_GETUPVAL:
    case LOP_GETIMPORT:
    case LOP_GETTABLE:
    case LOP_GETTABLEKS:
    case LOP_GETTABLEN:
    case LOP_NEWCLOSURE:
    case LOP_DUPCLOSURE:
    case LOP_ADD:
    case LOP_SUB:
    case LOP_MUL:
    case LOP_DIV:
    case LOP_IDIV:
    case LOP_MOD:
    case LOP_POW:
    case LOP_ADDK:
    case LOP_SUBK:
    case LOP_MULK:
    case LOP_DIVK:
    case LOP_IDIVK:
    case LOP_MODK:
    case LOP_POWK:
    case LOP_SUBRK:
    case LOP_DIVRK:
    case LOP_AND:
    case LOP_OR:
    case LOP_ANDK:
    case LOP_ORK:
    case LOP_CONCAT:
    case LOP_NOT:
    case LOP_MINUS:
    case LOP_LENGTH:
    case LOP_NEWTABLE:
    case LOP_DUPTABLE:
    case LOP_GETUDATAKS:
        return a == reg;

    case LOP_NAMECALL:
        return reg == a || reg == a + 1;

    default:
        return reg >= a;
    }
}

// The call inlined into the function at `site` whose code has `pc`, or -1 when no such call does. `site` is -1 for
// `p` itself.
static int getinlinedcall(const Proto* p, int site, int pc)
{
    int inner = getinlinesite(p, pc);
    while (inner != site && inner != -1)
    {
        int parent = p->inlinesites[inner].parent;
        if (parent == site)
            return inner;
        inner = parent;
    }
    return -1;
}

// The last instruction before `lastpc` that wrote register `reg`, or -1 when there's none or a jump could skip it
static int findsetreg(const Proto* p, int lastpc, int reg)
{
    int setreg = -1;
    int jumptarget = 0;
    int site = getinlinesite(p, lastpc);
    for (int pc = 0; pc < lastpc;)
    {
        LuauOpcode op = opcodeat(p, pc);
        uint32_t insn = (p->code[pc] & ~0xffu) | uint32_t(op);

        // every path through a builtin's fast call or an inlined call writes the call's result
        bool insidecall = Luau::isFastCall(op) || getinlinedcall(p, site, pc) != -1;
        int target = insidecall ? -1 : Luau::getJumpTarget(insn, uint32_t(pc));
        if (target > pc && target <= lastpc && target > jumptarget)
            jumptarget = target;

        if (writesregister(p, pc, reg))
            setreg = pc < jumptarget ? -1 : pc;

        pc += Luau::getOpLength(op);
    }
    return setreg;
}

// The string constant `index` of `p`, or NULL
static TString* stringconstant(const Proto* p, uint32_t index)
{
    if (index >= uint32_t(p->sizek) || !ttisstring(&p->k[index]))
        return NULL;
    return tsvalue(&p->k[index]);
}

// The first word of the instruction that the word at `pc` belongs to. A frame's saved pc can point at an instruction's
// auxiliary word.
static int instructionstart(const Proto* p, int pc)
{
    int start = 0;
    while (start < pc)
    {
        int next = start + Luau::getOpLength(opcodeat(p, start));
        if (next > pc)
            break;
        start = next;
    }
    return start;
}

// The name of the value in register `reg` at `pc`, and in `kind` how it was reached; NULL when it can't be named
static TString* getobjname(const Proto* p, int pc, int reg, LuwuNameKind* kind)
{
    if (const LocVar* local = luaF_findlocal(p, reg, pc))
    {
        *kind = LUWU_NAME_LOCAL;
        return local->varname;
    }

    int setpc = findsetreg(p, pc, reg);
    if (setpc < 0)
        return NULL;

    int inlinedcall = getinlinedcall(p, getinlinesite(p, pc), setpc);
    if (inlinedcall != -1)
    {
        *kind = LUWU_NAME_RESULT;
        return p->inlinesites[inlinedcall].p->debugname;
    }

    uint32_t insn = p->code[setpc];
    uint32_t aux = setpc + 1 < p->sizecode ? p->code[setpc + 1] : 0;
    switch (opcodeat(p, setpc))
    {
    case LOP_LOADNIL:
    {
        Luau::FoldedName folded = Luau::getFoldedName(insn);
        if (folded.constant < 0)
            return NULL;
        *kind = folded.isUpvalue ? LUWU_NAME_UPVALUE : LUWU_NAME_LOCAL;
        return stringconstant(p, uint32_t(folded.constant));
    }
    case LOP_CALL:
    case LOP_CALLFB:
    {
        // the function was in the register that has the first result
        if (reg != int(LUAU_INSN_A(insn)))
            return NULL;
        TString* function = getobjname(p, setpc, reg, kind);
        *kind = LUWU_NAME_RESULT;
        return function;
    }
    case LOP_MOVE:
    {
        int source = LUAU_INSN_B(insn);
        return source < reg ? getobjname(p, setpc, source, kind) : NULL;
    }
    case LOP_GETGLOBAL:
        *kind = LUWU_NAME_GLOBAL;
        return stringconstant(p, aux);
    case LOP_GETIMPORT:
    {
        // an import id holds its path's length and up to three constant indices, 10 bits each
        int length = int(aux >> 30);
        uint32_t last = length == 1 ? (aux >> 20) & 1023 : length == 2 ? (aux >> 10) & 1023 : aux & 1023;
        *kind = length == 1 ? LUWU_NAME_GLOBAL : LUWU_NAME_FIELD;
        return stringconstant(p, last);
    }
    case LOP_GETTABLEKS:
        *kind = LUWU_NAME_FIELD;
        return stringconstant(p, aux);
    case LOP_NAMECALL:
        if (reg != int(LUAU_INSN_A(insn)))
            return NULL;
        *kind = LUWU_NAME_METHOD;
        return stringconstant(p, aux);
    case LOP_GETUPVAL:
    {
        int upvalue = LUAU_INSN_B(insn);
        if (!p->upvalues || upvalue >= p->sizeupvalues)
            return NULL;
        *kind = LUWU_NAME_UPVALUE;
        return p->upvalues[upvalue];
    }
    default:
        return NULL;
    }
}

// The name of the value in register `reg` that the GETIMPORT at `pc` failed to index with `index`: the part of its path before
// `index`. NULL when it can't be named.
static TString* getimportname(const Proto* p, int pc, int reg, const TValue* index, LuwuNameKind* kind)
{
    uint32_t path = p->code[pc + 1];
    int length = int(path >> 30);
    if (reg != int(LUAU_INSN_A(p->code[pc])) || length < 2 || !ttisstring(index))
        return NULL;

    TString* root = stringconstant(p, (path >> 20) & 1023);
    TString* first = stringconstant(p, (path >> 10) & 1023);
    TString* second = length == 3 ? stringconstant(p, path & 1023) : NULL;

    bool failedfirst = first == tsvalue(index);
    bool failedsecond = second == tsvalue(index);
    // in `a.b.b` either one could have failed
    if (failedfirst == failedsecond)
        return NULL;

    *kind = failedfirst ? LUWU_NAME_GLOBAL : LUWU_NAME_FIELD;
    return failedfirst ? root : first;
}

// The register of the value that an instruction indexes or calls, or -1
static int getfailingregister(const Proto* p, int pc, LuwuBuiltinClass variant)
{
    // this one has a constant in place of B
    if (opcodeat(p, pc) == LOP_GETIMPORT)
        return -1;

    uint32_t insn = p->code[pc];
    return variant == LUWU_BUILTIN_ERR_NOTCALLABLE ? LUAU_INSN_A(insn) : LUAU_INSN_B(insn);
}

// Names the value in register `reg` that the instruction at `pc` failed to index or call. In code made by runtime inlining, the
// instruction it was copied from gives the name: the copy can keep the value in another register, and has no names of locals.
static TString* getfailingname(const Proto* p, int pc, int reg, LuwuBuiltinClass variant, LuwuNameKind* kind)
{
    if (!p->deoptimized)
        return getobjname(p, pc, reg, kind);

    const InlineRange* range = getinlinerange(p, pc);
    // a metamethod's value isn't in the instruction's register
    if (!range || reg != getfailingregister(p, pc, variant))
        return NULL;

    const Proto* origin = range->originsite == -1 ? p : p->inlinesites[range->originsite].p;
    while (origin->deoptimized)
        origin = origin->deoptimized;

    int originpc = range->originpc + (pc - range->startpc);
    LUAU_ASSERT(originpc < origin->sizecode);

    int originreg = getfailingregister(origin, originpc, variant);
    return originreg == -1 ? NULL : getobjname(origin, originpc, originreg, kind);
}

// Raises a NotIndexable or NotCallable error about `value`, named when it's a register of the running Luwu code
static l_noret raisenamederror(lua_State* L, LuwuBuiltinClass variant, const TValue* value, const TValue* index)
{
    TString* name = NULL;
    LuwuNameKind kind = LUWU_NAME_NONE;
    CallInfo* ci = L->ci;
    if (isLua(ci) && value >= ci->base && value < ci->top)
    {
        const Proto* p = getluaproto(ci);
        int pc = instructionstart(p, currentpc(L, ci));
        int reg = int(value - ci->base);
        if (index && opcodeat(p, pc) == LOP_GETIMPORT)
            name = getimportname(p, pc, reg, index, &kind);
        else
            name = getfailingname(p, pc, reg, variant, &kind);
    }

    TValue fields[4];
    setoptionalstring(L, &fields[0], name);
    // the kind is written from the subkind at the catch
    setnilvalue(&fields[1]);
    setobj(L, &fields[2], value);
    int count = 3;
    if (index)
    {
        setobj(L, &fields[3], index);
        count = 4;
    }

    luaG_raiseerror(L, variant, uint8_t(name ? kind : LUWU_NAME_NONE), LUWU_ERRORAT_RUNNING, NULL, fields, count);
}

void luaG_prefixerrorrecord(lua_State* L)
{
    LuwuErrorRecord& record = L->global->errorrecord;
    LUAU_ASSERT(record.active);

    // a coroutine wrapped in another adds its position in front of the inner one's, as for an error that's a string
    luaL_where(L, 1);
    if (record.prefix)
    {
        setsvalue(L, L->top, record.prefix);
        L->top++;
        lua_concat(L, 2);
    }
    record.prefix = tsvalue(L->top - 1);
    L->top--;
}

// Pushes the recorded error's variant, or its message (luaG_replaceerrorrecord). The record's values move
// onto the stack and the record is cleared before formatting because formatting can run a `__tostring` that raises.
static void pusherrorrecord(lua_State* L, void* ud)
{
    global_State* g = L->global;
    if (g->errorrecord.onpurpose)
    {
        // no variant can be made when the result library isn't open: the message is pushed instead
        if (Object* variant = luaR_newerrorvariant(L))
        {
            luaD_checkstack(L, 1);
            setobjectvalue(L, L->top, variant);
            L->top++;
            return;
        }
    }

    luaR_fillerrorsubkind(L, g->errorrecord);
    LuwuErrorRecord record = g->errorrecord;

    // the record's values, then the room the C API calls formatting makes have
    lua_rawcheckstack(L, 2 * LUWU_ERROR_MAXFIELDS + 3 + LUA_MINSTACK);
    for (int i = 0; i < LUWU_ERROR_MAXFIELDS; i++)
    {
        setobj2s(L, L->top, &record.fields[i]);
        L->top++;
        pushoptionalstring(L, record.opaquetypes[i]);
    }
    pushoptionalstring(L, record.prefix);
    pushoptionalstring(L, record.source);
    pushoptionalstring(L, record.message);
    luaG_clearerrorrecord(g);

    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    if (record.prefix)
        luaL_addlstring(&b, getstr(record.prefix), record.prefix->len);
    if (record.source)
    {
        char chunkbuf[LUA_IDSIZE];
        const char* chunkid = luaO_chunkid(chunkbuf, sizeof(chunkbuf), getstr(record.source), record.source->len);
        char line[32];
        snprintf(line, sizeof(line), ":%d: ", record.line);
        luaL_addstring(&b, chunkid);
        luaL_addstring(&b, line);
    }
    luaR_adderrorrecord(&b, record);
    luaL_pushresult(&b);
}

int luaG_replaceerrorrecord(lua_State* L, StkId slot)
{
    LUAU_ASSERT(luaG_iserrorrecord(L, slot));
    ptrdiff_t saved = savestack(L, slot);
    ptrdiff_t oldci = saveci(L, L->ci);
    unsigned short oldnCcalls = L->nCcalls;
    unsigned short oldbaseCcalls = L->baseCcalls;
    L->recordblame = L->global->errorrecord.blame;
    int status = luaD_rawrunprotectedrecorded(L, pusherrorrecord, NULL);
    luaG_clearerrorrecord(L->global);

    slot = restorestack(L, saved);
    if (status != LUA_OK)
    {
        // A failed format leaves the thread in its frames above the slot, which the next push overwrites
        luaF_close(L, slot + 1);
        L->ci = restoreci(L, oldci);
        L->base = L->ci->base;
        L->nCcalls = oldnCcalls;
        L->baseCcalls = oldbaseCcalls;

        // an error raised while formatting is an error in error handling, as in an `xpcall` handler
        status = status == LUA_ERRMEM ? LUA_ERRMEM : LUA_ERRERR;
        luaD_seterrorobj(L, status, slot);
        return status;
    }

    setobj2s(L, slot, L->top - 1);
    L->top = slot + 1;
    return LUA_ERRRUN;
}

// Raises an InvalidOperation for operator `op` applied to `left` and, for a binary operator, `right`
static l_noret operationerror(lua_State* L, TMS op, const TValue* left, const TValue* right)
{
    TValue fields[3];
    // the operator is written from the subkind at the catch
    setnilvalue(&fields[0]);
    setobj(L, &fields[1], left);
    int count = 2;
    if (right)
    {
        setobj(L, &fields[2], right);
        count = 3;
    }
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_INVALIDOPERATION, uint8_t(op), LUWU_ERRORAT_RUNNING, NULL, fields, count);
}

l_noret luaG_typeerrorL(lua_State* L, const TValue* o, const char* op)
{
    if (strcmp(op, "call") == 0)
        raisenamederror(L, LUWU_BUILTIN_ERR_NOTCALLABLE, o, NULL);
    if (strcmp(op, "get length of") == 0)
        operationerror(L, TM_LEN, o, NULL);

    TMS event = TM_ITER;
    if (strcmp(op, "push to") == 0)
        event = TM_PUSH;
    else if (strcmp(op, "pop from") == 0)
        event = TM_POP;
    else
        LUAU_ASSERT(strcmp(op, "iterate over") == 0);

    TString* message = luaG_errortext(L, "attempt to %s a %s value", op, luaT_objtypename(L, o));
    luaG_raiseoperation(L, LUWU_ERRORAT_RUNNING, event, o, NULL, message);
}

l_noret luaG_forerrorL(lua_State* L, const TValue* o, const char* what)
{
    TString* message = luaG_errortext(L, "invalid 'for' %s (number expected, got %s)", what, luaT_objtypename(L, o));
    luaG_raiseexpected(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, what, "number", o, message);
}

l_noret luaG_concaterror(lua_State* L, StkId p1, StkId p2)
{
    operationerror(L, TM_CONCAT, p1, p2);
}

l_noret luaG_aritherror(lua_State* L, const TValue* p1, const TValue* p2, TMS op)
{
    operationerror(L, op, p1, p2);
}

l_noret luaG_raiseoperation(
    lua_State* L,
    LuwuErrorAt at,
    TMS op,
    const TValue* left,
    const TValue* right,
    TString* message
)
{
    TValue fields[3];
    // the operator is written from the subkind at the catch
    setnilvalue(&fields[0]);
    setobj(L, &fields[1], left);
    setoptionalobj(L, &fields[2], right);
    luaG_raisewithvalues(L, at, LUWU_BUILTIN_ERR_INVALIDOPERATION, uint8_t(op), fields, 3, message);
}

// Luwu Classes (rfcs/classes): an operand's class name for an object, its type name otherwise
static const char* operandname(lua_State* L, const TValue* o)
{
    if (ttisobject(o))
        return getstr(objectvalue(o)->lclass->name);

    return luaT_objtypename(L, o);
}

// Luwu Classes (rfcs/classes): `3 - size` when `size`'s class has a `__sub` method but no `__rsub`
l_noret luaG_noreflectederror(lua_State* L, const TValue* p1, const TValue* p2, TMS op)
{
    static const char* const symbols[] = {"+", "-", "*", "/", "//", "%", "^"};
    LUAU_ASSERT((op >= TM_ADD && op <= TM_POW) || op == TM_CONCAT);
    const char* symbol = op == TM_CONCAT ? ".." : symbols[op - TM_ADD];

    const char* t2 = operandname(L, p2);
    TString* message = luaG_errortext(L, "'%s' needs a '__r%s' method to be on the right of '%s'", t2, luaT_eventname[op] + 2, symbol);
    luaG_raiseoperation(L, LUWU_ERRORAT_RUNNING, op, p1, p2, message);
}

l_noret luaG_ordererror(lua_State* L, const TValue* p1, const TValue* p2, TMS op)
{
    operationerror(L, op, p1, p2);
}

l_noret luaG_indexerror(lua_State* L, const TValue* p1, const TValue* p2)
{
    raisenamederror(L, LUWU_BUILTIN_ERR_NOTINDEXABLE, p1, p2);
}

l_noret luaG_invalidkeyerror(lua_State* L, const TValue* indexed, const TValue* key)
{
    TValue fields[2];
    setobj(L, &fields[0], indexed);
    setobj(L, &fields[1], key);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_INVALIDKEY, 0, LUWU_ERRORAT_RUNNING, NULL, fields, 2);
}

// Luwu Classes (rfcs/classes): a name the value does not have. The RFC's glossary splits the two
// halves of this: objects carry *fields*, while a class's namespace holds *members* -- its static
// functions plus the field names its objects are laid out with. Neither is a table, so neither has
// "keys". A class also gets pointed at the object case, because reaching for a field through the
// class (`Cat.age`) is by far the most common way to land here.
l_noret luaG_missingmembererror(lua_State* L, const TValue* p1, const TValue* p2)
{
    if (!ttisstring(p2))
    {
        TValue fields[2];
        setobj(L, &fields[0], p1);
        setobj(L, &fields[1], p2);
        TString* message = luaG_errortext(L, "cannot index %s with a %s", luaT_objtypename(L, p1), luaT_objtypename(L, p2));
        luaG_raisewithvalues(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDKEY, 0, fields, 2, message);
    }

    // Luwu opaque values: an opaque class's objects stay out of the error, which names their class instead. A private
    // member of one raises the same error (luaR_checkprivateaccess).
    if (ttisobject(p1) && objectvalue(p1)->lclass->isopaque)
        luaG_classmembererror(L, objectvalue(p1)->lclass, true, tsvalue(p2));

    TValue fields[2];
    setobj(L, &fields[0], p1);
    setobj(L, &fields[1], p2);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_MISSINGMEMBER, 0, LUWU_ERRORAT_RUNNING, NULL, fields, 2);
}

l_noret luaG_classmembererror(lua_State* L, const Class* classdef, bool onobject, const TString* key)
{
    // the class stands for one of its objects with subkind 1 (luaR_adderrorrecord's MissingMember message)
    TValue fields[2];
    setclassvalue(L, &fields[0], const_cast<Class*>(classdef));
    setsvalue(L, &fields[1], const_cast<TString*>(key));
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_MISSINGMEMBER, uint8_t(onobject ? 1 : 0), LUWU_ERRORAT_RUNNING, NULL, fields, 2);
}

// Luwu Classes (rfcs/classes): `Cat.age` where `age` is one of Cat's *fields*. The class knows the
// name perfectly well -- it lays its objects out with it -- so this deserves better than being told
// the class has never heard of it.
l_noret luaG_instancefieldonclasserror(lua_State* L, const TValue* p1, const TValue* p2)
{
    TString* name = tsvalue(p2);
    const char* className = getstr(classvalue(p1)->name);

    // Luwu Traits (rfcs/classes/traits.md): a trait's fields only exist in the objects of implementing classes
    if (classvalue(p1)->istrait)
        luaG_raisemember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, p1, name,
            luaG_errortext(L, "cannot read field '%s' of trait '%s': fields exist only on objects", getstr(name), className)
        );

    luaG_raisemember(
        L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, p1, name,
        luaG_errortext(
            L,
            // prose: checked
            "'%s' is a field of objects of class '%s', not a member of the class itself; did you mean to access it on an object of '%s' instead?",
            getstr(name),
            className,
            className
        )
    );
}

l_noret luaG_methoderror(lua_State* L, const TValue* p1, const TString* p2)
{
    TString* message = luaG_errortext(L, "attempt to call missing method '%s' of %s", getstr(p2), luaT_objtypename(L, p1));
    luaG_raisemember(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, p1, const_cast<TString*>(p2), message);
}

// Luwu Destructuring (rfcs/destructuring.md): a positional pattern `.(a, b)` on an object without that position
l_noret luaG_positionalerror(lua_State* L, const Class* classdef, int position, bool onvalue)
{
    const char* className = getstr(classdef->name);
    const char* kind = classdef->istrait ? "trait" : "class";
    int count = onvalue ? classdef->valuepositioncount : classdef->objectpositioncount;
    const char* plural = count == 1 ? "" : "s";

    TString* message = NULL;
    if (onvalue && count < 0)
        message = luaG_errortext(L, "can't destructure %s '%s' positionally: it has no positions of its own", kind, className);
    else if (onvalue)
        message = luaG_errortext(L, "can't destructure %s '%s' at position %d: it has %d position%s", kind, className, position + 1, count, plural);
    else if (count < 0)
        message = luaG_errortext(L, "can't destructure an object of class '%s' positionally: '%s' has no positions", className, className);
    else
        message = luaG_errortext(
            L, "can't destructure an object of class '%s' at position %d: it has %d position%s", className, position + 1, count, plural
        );

    // `class.member` names a position the same way
    TString* name = luaG_errortext(L, "%d", position + 1);
    luaG_raiseclassmember(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, name, message);
}

l_noret luaG_readonlyerror(lua_State* L, const TValue* target)
{
    TValue fields[1];
    setoptionalobj(L, &fields[0], target);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_READONLY, 0, LUWU_ERRORAT_RUNNING, NULL, fields, 1);
}

// Where the statement of `origin` is, as seen from a class in module `from`
static void describeorigin(
    char* result,
    size_t size,
    const ClassOrigin& origin,
    const TString* from
)
{
    if (origin.source == from)
    {
        snprintf(result, size, "on line %d", origin.line);
        return;
    }

    char chunkbuf[LUA_IDSIZE];
    snprintf(result, size, "in module %s:%d", luaO_chunkid(chunkbuf, sizeof(chunkbuf), getstr(origin.source), origin.source->len), origin.line);
}

// Luwu Classes (rfcs/classes): describes `other` when its name alone can't tell it apart from `expected`: another run of the
// same statement made it, or a different statement declares the same name. Returns false when the names differ. `kind` is
// "tag" for the traits of two `with` bodies, and otherwise NULL.
static bool describesamename(
    char* result,
    size_t size,
    const Class* other,
    const Class* expected,
    const char* kind = NULL
)
{
    const ClassOrigin& origin = other->origin;
    if (other == expected || other->name != expected->name || !origin.source || !expected->origin.source)
        return false;

    const char* kinds = kind ? "tags" : "classes";
    kind = kind ? kind : luaR_kindname(other);
    const char* name = getstr(other->name);
    if (luaR_isfromanotherrun(other, expected))
    {
        const char* article = strcmp(kind, "enum") == 0 ? "an" : "a";
        const char* place = origin.isinloop ? "iteration of its enclosing loop" : "call to its enclosing function";
        snprintf(result, size, "%s %s '%s' from a different %s", article, kind, name, place);
        return true;
    }

    char otherplace[LUA_IDSIZE + 32];
    char expectedplace[LUA_IDSIZE + 32];
    describeorigin(otherplace, sizeof(otherplace), origin, expected->origin.source);
    describeorigin(expectedplace, sizeof(expectedplace), expected->origin, origin.source);
    snprintf(
        result,
        size,
        "the %s '%s' defined %s, not the one defined %s (different %s with the same name)",
        kind,
        name,
        otherplace,
        expectedplace,
        kinds
    );
    return true;
}

// Raises a PermissionDenied for the private member `key` of `owner`, a class, trait, enum, or tag. `kind` says which.
static l_noret privateaccesserror(
    lua_State* L,
    const TValue* key,
    const TValue* owner,
    const TString* ownername,
    const char* kind
)
{
    const char* name = getstr(ownername);
    TString* message = luaG_errortext(
        L, "'%s' is a private member of '%s', it cannot be accessed outside %s's %s scope", getstr(tsvalue(key)), name, name, kind
    );
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, owner, message);
}

l_noret luaG_privateaccesserror(lua_State* L, const TValue* p2, const Class* classdef, const Class* accessor)
{
    TValue owner;
    setclassvalue(L, &owner, const_cast<Class*>(classdef));

    char described[LUA_IDSIZE * 3];
    if (accessor && describesamename(described, sizeof(described), classdef, accessor))
    {
        TString* message = luaG_errortext(L, "'%s' is private to %s", getstr(tsvalue(p2)), described); // prose: user's wording
        luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, &owner, message);
    }

    privateaccesserror(L, p2, &owner, classdef->name, luaR_kindname(classdef));
}

l_noret luaG_privatetagaccesserror(
    lua_State* L,
    const TValue* p2,
    const TValue* tag,
    const Closure* accessor
)
{
    const LuaTable* traits = luaY_traitsof(L->global, tag);
    const Class* body = traits ? luaR_tagbody(traits) : NULL;
    const Class* owner = luaR_ownerof(accessor);

    char described[LUA_IDSIZE * 3];
    if (body && owner && describesamename(described, sizeof(described), body, owner, "tag"))
    {
        TString* message = luaG_errortext(L, "'%s' is private to %s", getstr(tsvalue(p2)), described); // prose: user's wording
        luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, tag, message);
    }

    privateaccesserror(L, p2, tag, luaY_name(L->global, tagid(tag)), "tag");
}

l_noret luaG_constassignerror(lua_State* L, const TValue* object, const TValue* key)
{
    TValue fields[2];
    setobj(L, &fields[0], object);
    setobj(L, &fields[1], key);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_READONLY, 0, LUWU_ERRORAT_RUNNING, NULL, fields, 2);
}

l_noret luaG_constassignnotselferror(lua_State* L, const TValue* object, const TValue* key)
{
    const char* name = getstr(tsvalue(key));
    const char* owner = getstr(objectvalue(object)->lclass->name);
    TString* message = luaG_errortext(
        L, "'%s' is a const member of '%s'; %s's '__init' can only assign it on the object it is constructing", name, owner, owner
    );
    luaG_raisemember(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, object, tsvalue(key), message);
}

l_noret luaG_stackoverflowerror(lua_State* L, bool cstack)
{
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_STACKOVERFLOW, uint8_t(cstack ? 1 : 0), LUWU_ERRORAT_RUNNING, NULL, NULL, 0);
}

l_noret luaG_notyieldableerror(lua_State* L)
{
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_NOTYIELDABLE, 0, LUWU_ERRORAT_RUNNING, NULL, NULL, 0);
}

// The context of an error about argument `narg` of the function `fname`: its position and value, with no label
static void setargumentcontext(lua_State* L, TValue* fields, int narg, const char* fname)
{
    setoptionalstring(L, &fields[LUWU_CONTEXT_OPERATION], fname ? luaS_new(L, fname) : NULL);
    setnvalue(&fields[LUWU_CONTEXT_SUBJECT], narg);
    setnilvalue(&fields[LUWU_CONTEXT_KIND]);
    setnilvalue(&fields[LUWU_CONTEXT_LABEL]);
    // only a missing argument has no value: a nil one is a value
    const TValue* value = luaA_toobject(L, narg);
    if (value)
    {
        setobj(L, &fields[LUWU_CONTEXT_VALUE], value);
    }
    else
    {
        luaR_setnovalue(&fields[LUWU_CONTEXT_VALUE]);
    }
}

l_noret luaG_argumenterror(lua_State* L, int narg, const char* fname, const char* extramsg)
{
    TValue context[LUWU_CONTEXT__COUNT];
    setargumentcontext(L, context, narg, fname);
    TValue expected;
    setsvalue(L, &expected, luaS_new(L, extramsg));
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_INVALIDVALUE, 0, LUWU_ERRORAT_CALLER, context, &expected, 1);
}

l_noret luaG_invalidtypeerror(lua_State* L, int narg, const char* fname, const char* tname)
{
    TValue context[LUWU_CONTEXT__COUNT];
    setargumentcontext(L, context, narg, fname);
    TValue expected;
    setsvalue(L, &expected, luaS_new(L, tname));
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_INVALIDTYPE, 0, LUWU_ERRORAT_CALLER, context, &expected, 1);
}

l_noret luaG_missingargumenterror(lua_State* L, int narg, const char* fname)
{
    TValue context[LUWU_CONTEXT__COUNT];
    setargumentcontext(L, context, narg, fname);
    TValue expected;
    setsvalue(L, &expected, luaS_newliteral(L, "any value"));
    raisetext(L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDTYPE, 0, context, &expected, 1, luaG_errortext(L, "missing argument #%d", narg));
}

l_noret luaG_wrongargumentcounterror(lua_State* L, LuwuErrorAt at, int count, const char* expected, TString* message)
{
    TValue given;
    setnvalue(&given, count);
    luaG_raiseexpected(L, at, LUWU_BUILTIN_ERR_INVALIDVALUE, "the number of arguments", expected, &given, message);
}

l_noret luaG_bitfielderror(lua_State* L, double field, double width, int bits)
{
    luaG_raiseoutofrange(L, LUWU_ERRORAT_CALLER, field + width, 1, bits, luaS_newliteral(L, "trying to access non-existent bits"));
}

l_noret luaG_assertionerror(lua_State* L, const TValue* message)
{
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_ASSERTIONFAILED, 0, LUWU_ERRORAT_CALLER, NULL, message, 1);
}

l_noret luaG_isinstanceerror(lua_State* L, const TValue* classvalue)
{
    TValue context[LUWU_CONTEXT__COUNT];
    luaG_setvaluecontext(L, context, classvalue);
    setsvalue(L, &context[LUWU_CONTEXT_OPERATION], luaS_newliteral(L, "isinstance"));
    setnvalue(&context[LUWU_CONTEXT_SUBJECT], 2);
    TValue expected;
    setsvalue(L, &expected, luaS_newliteral(L, "class"));
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_INVALIDTYPE, 0, LUWU_ERRORAT_RUNNING, context, &expected, 1);
}

l_noret luaG_blockedinitaccesserror(lua_State* L, const Class* classdef)
{
    const char* t1 = getstr(classdef->name);
    TString* message =
        luaG_errortext(L, "'__init' of '%s' cannot be accessed or called explicitly; construct a new object with %s(...) instead", t1, t1);
    luaG_raiseaboutclass(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, classdef, message);
}

// Luwu builtin classes: luaG_indexerror for an `__index` written in C (`none`'s), at the Lua code that indexed
l_noret luaG_indexerroratlua(lua_State* L, const TValue* p1, const TValue* p2)
{
    TValue fields[4];
    setnilvalue(&fields[0]);
    setnilvalue(&fields[1]);
    setobj(L, &fields[2], p1);
    setobj(L, &fields[3], p2);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_NOTINDEXABLE, LUWU_NAME_NONE, LUWU_ERRORAT_NEARESTLUA, NULL, fields, 4);
}
// Luwu Classes (rfcs/classes): raised by construction, which may be running in the class's C
// constructor (`pcall(C)`), so the location is the Lua code constructing rather than the running frame.
l_noret luaG_privateconstructorerror(
    lua_State* L,
    const TValue* owner,
    const TString* name,
    const Class* accessor
)
{
    const char* t1 = getstr(name);
    const LuaTable* tagtraits = ttistag(owner) ? luaY_traitsof(L->global, owner) : NULL;
    const Class* ownerclass = tagtraits ? luaR_tagbody(tagtraits) : ttisclass(owner) ? classvalue(owner) : NULL;

    char described[LUA_IDSIZE * 3];
    TString* message = accessor && ownerclass && describesamename(described, sizeof(described), ownerclass, accessor, tagtraits ? "tag" : NULL)
        ? luaG_errortext(L, "the constructor is private to %s", described) // prose: user's wording
        : luaG_errortext(L, "the constructor of '%s' is private; '%s' can only be constructed inside %s's class scope", t1, t1, t1);
    luaG_raiseabout(L, LUWU_ERRORAT_NEARESTLUA, LUWU_BUILTIN_ERR_PERMISSIONDENIED, owner, message);
}

// Luwu Classes (rfcs/classes): raised by CHECKSELFCLASS when `self` isn't an object of the method's class.
// `selfCall` is true when the check was emitted at an O2 inline site for a `:` call, and only changes the message.
//
// An inline site fails when the receiver's annotation names the wrong class, e.g. a VecDeque passed to
// `function push(list: List, v) list:push(v) end`: O0/O1 dispatch to `VecDeque:push`, but O2 inlined
// `List:push`. Erroring rather than falling back to a dynamic call keeps inline sites small, and tells the
// user their call site or annotation is wrong and isn't getting the O2 optimization they asked for.
l_noret luaG_classmethoderror(lua_State* L, const TValue* self, const Class* expected, const TString* methodName)
{
    const char* expectedName = getstr(expected->name);
    const char* method = getstr(methodName);

    TString* message = NULL;
    if (ttisclass(self))
    {
        char actual[LUA_IDSIZE * 3];
        if (!describesamename(actual, sizeof(actual), classvalue(self), expected))
            snprintf(actual, sizeof(actual), "class '%s'", getstr(classvalue(self)->name));
        message = luaG_errortext(L, "attempt to call class method '%s.%s' with 'Self' of %s", expectedName, method, actual);
    }
    // Luwu Tags (rfcs/tags.md): only the tag itself can be `Self`. A value of the tag can't.
    else if (ttistag(self))
    {
        const char* tagName = getstr(luaY_name(L->global, tagid(self)));
        bool isvalue = luaY_field(L->global, tagid(self)) && !ttistagconstructor(self) && luaY_implements(L->global, self, expected);
        if (isvalue)
            message = luaG_errortext(
                L,
                "call '%s:%s()' on the tag: class method '%s.%s' got a value of tag '%s' as 'Self'",
                tagName,
                method,
                expectedName,
                method,
                tagName
            );
        else
            message = luaG_errortext(L, "attempt to call class method '%s.%s' with 'Self' of tag '%s'", expectedName, method, tagName);
    }
    else
    {
        message = luaG_errortext(
            L,
            "attempt to call class method '%s.%s' with 'Self' of type '%s'; call it on the class: '%s:%s()'",
            expectedName,
            method,
            luaT_objtypename(L, self),
            expectedName,
            method
        );
    }
    luaG_raiseexpected(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "Self", expectedName, self, message);
}

l_noret luaG_selfclasserror(lua_State* L, const TValue* self, const Class* expected, const TString* methodName, bool selfCall)
{
    const char* expectedName = getstr(expected->name);
    const char* method = getstr(methodName);
    char result[LUA_BUFFERSIZE];
    char described[LUA_IDSIZE * 3];

    int specificIndexingSyntax = selfCall ? ':' : '.';

    // Luwu Tags (rfcs/tags.md): `Some` of `tag Some(value: T)` isn't one of the values that have the method
    if (ttistag(self))
    {
        const char* tagName = getstr(luaY_name(L->global, tagid(self)));
        const LuaTable* traits = luaY_traitsof(L->global, self);
        const Class* body = traits ? luaR_tagbody(traits) : NULL;
        if (body && describesamename(described, sizeof(described), body, expected, "tag"))
            snprintf(
                result, sizeof(result), "attempt to call method '%s%c%s' with 'self' of %s", expectedName, specificIndexingSyntax, method, described
            );
        else if (ttistagconstructor(self) && luaY_implements(L->global, self, expected))
            snprintf(
                result,
                sizeof(result),
                "attempt to call method '%s%c%s' with tag '%s' itself as 'self'; call it on a value of the tag, like '%s(...)'",
                expectedName,
                specificIndexingSyntax,
                method,
                tagName,
                tagName
            );
        else
            snprintf(
                result, sizeof(result), "attempt to call method '%s%c%s' with 'self' of tag '%s'", expectedName, specificIndexingSyntax, method, tagName
            );
    }
    else if (!ttisobject(self))
    {
        snprintf(
            result,
            sizeof(result),
            "attempt to call method '%s%c%s' with 'self' of type '%s'",
            expectedName,
            specificIndexingSyntax,
            method,
            luaT_objtypename(L, self)
        );
    }
    else if (describesamename(described, sizeof(described), objectvalue(self)->lclass, expected))
    {
        snprintf(result, sizeof(result), "attempt to call method '%s.%s' with 'self' of %s", expectedName, method, described);
    }
    else if (selfCall)
    {
        const char* actualName = getstr(objectvalue(self)->lclass->name);
        snprintf(
            result,
            sizeof(result),
            "attempt to call inlined method '%s:%s' on an object of class '%s'; this occurred because inlining optimizations are enabled "
            "and the passed 'self' did not match the expected type annotation '%s'",
            expectedName,
            method,
            actualName,
            expectedName
        );
    }
    else
    {
        const char* actualName = getstr(objectvalue(self)->lclass->name);
        snprintf(result, sizeof(result), "attempt to call method '%s.%s' with 'self' of class '%s'", expectedName, method, actualName);
    }

    // A builtin class's C method checks `self` itself (luaR_checknativeself), so the location is the Lua code calling it
    luaG_raiseexpected(L, LUWU_ERRORAT_NEARESTLUA, LUWU_BUILTIN_ERR_INVALIDTYPE, "self", expectedName, self, luaS_new(L, result));
}

static void pusherrorat(lua_State* L, CallInfo* ci, const char* msg)
{
    if (isLua(ci))
    {
        StackFrame frame = getinnermostframe(L, ci);
        TString* source = getframeproto(&frame)->source;
        char chunkbuf[LUA_IDSIZE]; // add file:line information
        const char* chunkid = luaO_chunkid(chunkbuf, sizeof(chunkbuf), getstr(source), source->len);
        int line = currentline(L, ci);
        luaO_pushfstring(L, "%s:%d: %s", chunkid, line, msg);
    }
    else
    {
        lua_pushstring(L, msg);
    }
}

static void pusherror(lua_State* L, const char* msg)
{
    pusherrorat(L, L->ci, msg);
}

void luaG_pusherror(lua_State* L, const char* error)
{
    lua_rawcheckstack(L, 1);

    pusherror(L, error);
}

static void setbreakpointat(lua_State* L, Proto* p, int pc, bool enable)
{
    void (*ondisable)(lua_State*, Proto*) = L->global->ecb.disable;

    // lazy copy of the original opcode array; done when the first breakpoint is set
    if (!p->debuginsn)
    {
        p->debuginsn = luaM_newarray(L, p->sizecode, uint8_t, p->memcat);
        for (int j = 0; j < p->sizecode; ++j)
            p->debuginsn[j] = LUAU_INSN_OP(p->code[j]);
    }

    uint8_t op = enable ? LOP_BREAK : LUAU_INSN_OP(p->debuginsn[pc]);

    // patch just the opcode byte, leave arguments alone
    p->code[pc] &= ~0xff;
    p->code[pc] |= op;
    LUAU_ASSERT(LUAU_INSN_OP(p->code[pc]) == op);

    // currently we don't restore native code when breakpoint is disabled.
    // this will be addressed in the future.
    if (enable && p->execdata && ondisable)
        ondisable(L, p);
}

// Sets the breakpoint on the first instruction for the line in the code of one inline site. Site -1 is the code that wasn't inlined.
static void setsitebreakpoint(lua_State* L, Proto* p, int site, int line, bool enable)
{
    // since native code doesn't support breakpoints, we would need to update all call frames with LUAU_CALLINFO_NATIVE that refer to p
    if (!p->lineinfo || (p->execdata && !L->global->ecb.disable))
        return;

    for (int i = 0; i < p->sizecode; ++i)
    {
        // note: we keep prologue as is, instead opting to break at the first meaningful instruction
        if (LUAU_INSN_OP(p->code[i]) == LOP_PREPVARARGS)
            continue;

        if (luaG_getline(p, i) != line || getinlinesite(p, i) != site)
            continue;

        setbreakpointat(L, p, i, enable);

        // note: this is important!
        // we only patch the *first* instruction in each proto that's attributed to a given line
        // this can be changed, but if requires making patching a bit more nuanced so that we don't patch AUX words
        break;
    }
}

typedef struct InlinedBreakpoint
{
    lua_State* L;
    uint32_t funid; // the function that has the breakpoint
    int line;
    bool enable;
} InlinedBreakpoint;

static bool setinlinedbreakpoint(void* context, lua_Page* page, GCObject* gco)
{
    InlinedBreakpoint* breakpoint = static_cast<InlinedBreakpoint*>(context);

    if (gco->gch.tt != LUA_TPROTO || isdead(breakpoint->L->global, gco))
        return false;

    Proto* p = gco2p(gco);

    for (int site = 0; site < p->sizeinlinesites; ++site)
    {
        if (p->inlinesites[site].p->funid == breakpoint->funid)
            setsitebreakpoint(breakpoint->L, p, site, breakpoint->line, breakpoint->enable);
    }

    return false;
}

void luaG_breakpoint(lua_State* L, Proto* p, int line, bool enable)
{
    setsitebreakpoint(L, p, -1, line, enable);

    if (L->global->hasinlinedcode)
    {
        InlinedBreakpoint breakpoint = {L, p->funid, line, enable};
        luaM_visitgco(L, &breakpoint, setinlinedbreakpoint);
    }

    int sizep = getownprotocount(p);
    for (int i = 0; i < sizep; ++i)
        luaG_breakpoint(L, getlatestproto(p->p[i]), line, enable);
}

bool luaG_onbreak(lua_State* L)
{
    if (L->ci == L->base_ci)
        return false;

    if (!isLua(L->ci))
        return false;

    return LUAU_INSN_OP(*L->ci->savedpc) == LOP_BREAK;
}

int luaG_getline(Proto* p, int pc)
{
    LUAU_ASSERT(pc >= 0 && pc < p->sizecode);

    if (!p->lineinfo)
        return 0;

    return p->abslineinfo[pc >> p->linegaplog2] + p->lineinfo[pc];
}

int luaG_isnative(lua_State* L, int level)
{
    StackFrame frame;
    if (!luaG_getframe(L, level, &frame) || frame.elided)
        return 0;

    return (frame.ci->flags & LUA_CALLINFO_NATIVE) != 0 ? 1 : 0;
}

int luaG_hasnative(lua_State* L, int level)
{
    StackFrame frame;
    if (!luaG_getframe(L, level, &frame))
        return 0;

    // an inlined function runs as part of the function that ci called
    Proto* proto = frame.elided ? frame.ci->tailp : getluaproto(frame.ci);
    if (proto == nullptr)
        return 0;

    return (proto->execdata != nullptr);
}

void lua_singlestep(lua_State* L, int enabled)
{
    L->singlestep = bool(enabled);
}

// The line in p itself that an instruction belongs to. For inlined code that's the line of the call.
static int getownline(Proto* p, int pc)
{
    int site = getinlinesite(p, pc);

    if (site == -1)
        return luaG_getline(p, pc);

    while (p->inlinesites[site].parent != -1)
        site = p->inlinesites[site].parent;

    return p->inlinesites[site].callline;
}

// The last line any instruction has, including the lines of inlined functions
static int getmaxline(Proto* p)
{
    int result = -1;

    for (int i = 0; i < p->sizecode; ++i)
    {
        int line = luaG_getline(p, i);
        result = result < line ? line : result;
    }

    int sizep = getownprotocount(p);
    for (int i = 0; i < sizep; ++i)
    {
        int psize = getmaxline(p->p[i]);
        result = result < psize ? psize : result;
    }

    return result;
}

// Find the line number with instructions. If the provided line doesn't have any instruction, it should return the next valid line number.
static int getnextline(Proto* p, int line)
{
    int closest = -1;

    if (p->lineinfo)
    {
        for (int i = 0; i < p->sizecode; ++i)
        {
            // note: we keep prologue as is, instead opting to break at the first meaningful instruction
            if (LUAU_INSN_OP(p->code[i]) == LOP_PREPVARARGS)
                continue;

            int candidate = getownline(p, i);

            if (candidate == line)
                return line;

            if (candidate > line && (closest == -1 || candidate < closest))
                closest = candidate;
        }
    }

    int sizep = getownprotocount(p);
    for (int i = 0; i < sizep; ++i)
    {
        int candidate = getnextline(getlatestproto(p->p[i]), line);

        if (candidate == line)
            return line;

        if (candidate > line && (closest == -1 || candidate < closest))
            closest = candidate;
    }

    return closest;
}

int lua_breakpoint(lua_State* L, int funcindex, int line, int enabled)
{
    const TValue* func = luaA_toobject(L, funcindex);
    api_check(L, ttisfunction(func) && !clvalue(func)->isC);

    Proto* p = getlatestproto(clvalue(func)->l.p);

    // set the breakpoint to the next closest line with valid instructions
    int target = getnextline(p, line);

    if (target != -1)
        luaG_breakpoint(L, p, target, bool(enabled));

    return target;
}

int lua_atbreakpoint(lua_State* L)
{
    return luaG_onbreak(L) ? 1 : 0;
}

static void getcoverage(Proto* p, int depth, int* buffer, size_t size, void* context, lua_Coverage callback)
{
    memset(buffer, -1, size * sizeof(int));

    for (int i = 0; i < p->sizecode; ++i)
    {
        Instruction insn = p->code[i];
        if (LUAU_INSN_OP(insn) != LOP_COVERAGE)
            continue;

        int line = luaG_getline(p, i);
        int hits = LUAU_INSN_E(insn);

        LUAU_ASSERT(size_t(line) < size);
        buffer[line] = buffer[line] < hits ? hits : buffer[line];
    }

    const char* debugname = p->debugname ? getstr(p->debugname) : NULL;
    int linedefined = p->linedefined;

    callback(context, debugname, linedefined, depth, buffer, size);

    int sizep = getownprotocount(p);
    for (int i = 0; i < sizep; ++i)
        getcoverage(p->p[i], depth + 1, buffer, size, context, callback);
}

void lua_getcoverage(lua_State* L, int funcindex, void* context, lua_Coverage callback)
{
    const TValue* func = luaA_toobject(L, funcindex);
    api_check(L, ttisfunction(func) && !clvalue(func)->isC);

    Proto* p = clvalue(func)->l.p;

    size_t size = getmaxline(p) + 1;
    if (size == 0)
        return;

    int* buffer = luaM_newarray(L, size, int, 0);

    getcoverage(p, 0, buffer, size, context, callback);

    luaM_freearray(L, buffer, size, int, 0);
}

static void getcounters(lua_State* L, Proto* p, void* context, lua_CounterFunction functionvisit, lua_CounterValue countervisit)
{
    if (p->execdata != nullptr && L->global->ecb.getcounterdata != nullptr)
    {
        size_t count = 0;
        char* data = L->global->ecb.getcounterdata(L, p, &count);

        if (data != nullptr && count != 0)
        {
            const char* debugname = p->debugname ? getstr(p->debugname) : nullptr;
            int linedefined = p->linedefined;

            functionvisit(context, debugname, linedefined);

            for (size_t i = 0; i < count; i++)
            {
                uint32_t kind = 0;
                memcpy(&kind, data + 0, sizeof(kind));
                data += sizeof(kind);

                uint32_t pcpos = 0;
                memcpy(&pcpos, data + 0, sizeof(pcpos));
                data += sizeof(pcpos);

                uint64_t hits = 0;
                memcpy(&hits, data + 0, sizeof(hits));
                data += sizeof(hits);

                int line = pcpos == ~0u ? p->linedefined : getownline(p, pcpos);

                countervisit(context, kind, line, hits);
            }
        }
    }

    int sizep = getownprotocount(p);
    for (int i = 0; i < sizep; ++i)
        getcounters(L, p->p[i], context, functionvisit, countervisit);
}

void lua_getcounters(lua_State* L, int funcindex, void* context, lua_CounterFunction functionvisit, lua_CounterValue countervisit)
{
    const TValue* func = luaA_toobject(L, funcindex);
    api_check(L, ttisfunction(func) && !clvalue(func)->isC);

    if (L->global->ecb.getcounterdata == nullptr)
        return;

    Proto* p = clvalue(func)->l.p;

    getcounters(L, p, context, functionvisit, countervisit);
}

static size_t append(char* buf, size_t bufsize, size_t offset, const char* data)
{
    size_t size = strlen(data);
    size_t copy = offset + size >= bufsize ? bufsize - offset - 1 : size;
    memcpy(buf + offset, data, copy);
    return offset + copy;
}

// A trace of more frames than these shows the first ones and the last ones
static const int kTraceFirst = 10;
static const int kTraceLast = 10;
static_assert(kTraceFirst + kTraceLast == LUWU_MAXSAVEDFRAMES, "room for every saved frame");

// One line of a trace without its newline, such as "main.luau:4 function f"
static size_t appendframe(char* buf, size_t bufsize, size_t offset, const char* source, int line, const char* name)
{
    if (source)
        offset = append(buf, bufsize, offset, source);

    if (line > 0)
    {
        char text[32];
        snprintf(text, sizeof(text), ":%d", line);

        offset = append(buf, bufsize, offset, text);
    }

    if (name)
    {
        offset = append(buf, bufsize, offset, " function ");
        offset = append(buf, bufsize, offset, name);
    }

    return offset;
}

static size_t appendskipped(char* buf, size_t bufsize, size_t offset, int depth)
{
    char skip[32];
    snprintf(skip, sizeof(skip), "... (+%d frames)\n", depth - kTraceFirst - kTraceLast);

    return append(buf, bufsize, offset, skip);
}

int luaG_savedframecount(int levels)
{
    return levels > kTraceFirst + kTraceLast ? kTraceFirst + kTraceLast : levels;
}

void luaG_setnote(TValue* note, int level, LuwuTryNote kind)
{
    setnilvalue(note);
    note->extra[0] = level * LUWU_TRYNOTE__COUNT + kind;
}

int luaG_notelevel(const TValue* note)
{
    return note->extra[0] / LUWU_TRYNOTE__COUNT;
}

// Whether two notes write the same text on the same line
static bool equalnotes(const TValue* a, const TValue* b)
{
    return a->extra[0] == b->extra[0] && luaO_rawequalObj(a, b);
}

int luaG_mergenotes(
    TValue* notes,
    int numnotes,
    const TValue* added,
    int numadded,
    int start,
    int base
)
{
    for (int i = 0; i < numadded && numnotes < LUWU_MAXTRYNOTES; i++)
    {
        int level = luaG_notelevel(&added[i]);
        int before = base > 0 ? base - 1 : 0;
        int moved = level < start ? before : base + level - start;

        TValue* note = &notes[numnotes];
        *note = added[i];
        note->extra[0] = moved * LUWU_TRYNOTE__COUNT + added[i].extra[0] % LUWU_TRYNOTE__COUNT;

        bool repeated = false;
        for (int j = 0; j < numnotes; j++)
            repeated = repeated || equalnotes(&notes[j], note);
        if (!repeated)
            numnotes++;
    }
    return numnotes;
}

size_t luaG_appendnotes(char* buf, size_t bufsize, size_t offset, const TValue* notes, int numnotes, int level)
{
    static const char* const kTexts[] = {
        // prose: user's wording, except in the texts that say `interrupts by default` or `interrupt caught`
        "catch arms skip this failure",
        "try skips misuse bugs by default",
        "try skips bugs by default; this is a defect",
        "try skips interrupts by default",
        "try bypass: '%s' only catches failures; this is a misuse",
        "try bypass: '%s' only catches failures; this is a defect",
        "try bypass: '%s' only catches failures; this is an interrupt",
        "try bypass: code entered an unreachable state",
        "catch reraise: attempt to catch an uncatchable error",
        "reraise: failure caught by %s",
        "reraise: misuse bug caught by %s",
        "reraise: defect caught by %s",
        "reraise: interrupt caught by %s",
    };
    static_assert(sizeof(kTexts) / sizeof(kTexts[0]) == LUWU_TRYNOTE__COUNT, "a text for every note");
    static const char* const kCatchers[] = {"", "pcall", "xpcall", "coroutine.resume", "debug.rescue", "rawpcall"};
    static_assert(sizeof(kCatchers) / sizeof(kCatchers[0]) == LUWU_CATCHER__COUNT, "a name for every catcher");

    for (int i = 0; i < numnotes; i++)
    {
        const TValue* note = &notes[i];
        if (luaG_notelevel(note) != level)
            continue;

        const char* name = "";
        if (ttisstring(note))
            name = svalue(note);
        else if (ttisnumber(note))
            name = kCatchers[int(nvalue(note))];

        char text[LUA_IDSIZE];
        snprintf(text, sizeof(text), kTexts[note->extra[0] % LUWU_TRYNOTE__COUNT], name);
        offset = append(buf, bufsize, offset, " (");
        offset = append(buf, bufsize, offset, text);
        offset = append(buf, bufsize, offset, ")");
    }
    return offset;
}

static size_t appendsavedframes(
    char* buf,
    size_t bufsize,
    size_t offset,
    const TValue* frames,
    int levels,
    const TValue* notes,
    int numnotes
)
{
    int count = luaG_savedframecount(levels);
    for (int i = 0; i < count; i++)
    {
        const TValue* frame = &frames[i];
        bool istailcall = !ttisnil(frame) && frame->extra[0] < 0;
        if (ttisfunction(frame))
        {
            offset = appendframe(buf, bufsize, offset, "[C]", 0, getfuncname(clvalue(frame)));
        }
        else if (ttype(frame) == LUA_TPROTO)
        {
            Proto* p = gco2p(gcvalue(frame));
            int line = istailcall ? ~frame->extra[0] : frame->extra[0];
            char sourcebuf[LUA_IDSIZE];
            const char* name = p->debugname ? getstr(p->debugname) : NULL;
            const char* source = luaO_chunkid(sourcebuf, sizeof(sourcebuf), getstr(p->source), p->source->len);
            offset = appendframe(buf, bufsize, offset, source, line, name);
        }

        if (!ttisnil(frame))
        {
            int level = i < kTraceFirst ? i : i + levels - count;
            offset = luaG_appendnotes(buf, bufsize, offset, notes, numnotes, level);
            offset = append(buf, bufsize, offset, "\n");
        }

        if (istailcall)
            offset = append(buf, bufsize, offset, "(...tail calls...)\n");

        if (levels > count && i == kTraceFirst - 1)
            offset = appendskipped(buf, bufsize, offset, levels);
    }
    return offset;
}

const Object* luaG_errraisedagain(lua_State* L, CallInfo* ci)
{
    // the error is only known in the frame a coroutine died in
    bool died = L->status == LUA_ERRRUN && ci == L->ci && L->top > L->base;
    // the frames of that raise are the ones on the stack
    if (died && L->deathtrace == LUWU_DEATHTRACE_FIRST)
        return NULL;

    return luaR_firsterr(L, ci, died ? L->top - 1 : NULL);
}

// Whether the frame `ci` is where a coroutine died and the error's saved frames have all of the coroutine's
static bool hassaveddeath(lua_State* L, CallInfo* ci)
{
    return L->status == LUA_ERRRUN && ci == L->ci && L->deathtrace == LUWU_DEATHTRACE_AGAIN;
}

int luaG_savelivenotes(lua_State* L, CallInfo* ci, int level, const Object* err, TValue* notes)
{
    if (hassaveddeath(L, ci))
        return 0;

    int numnotes = luaG_savepassedtries(L, ci, NULL, NULL, luaR_firsttrace(err).error, notes);
    return luaG_addraisednote(L, err, level + 1, notes, numnotes);
}

int luaG_firstaddedlevel(lua_State* L, int level, const Object* err)
{
    StackFrame raising;
    bool found = luaG_getframe(L, level, &raising);
    LUAU_ASSERT(found);

    if (hassaveddeath(L, raising.ci))
        return lua_stackdepth(L);

    // the last saved frame is the function whose `try` raises the error: the caller of `Err.raise`
    if (luaR_raisedbytry(raising.ci))
        return level + 2;

    // so do the ones of a function that caught the error and raises it itself
    const TValue* last = luaR_firsttrace(err).last;
    StackFrame caller;
    bool samefunction = last && ttype(last) == LUA_TPROTO && luaG_getframe(L, level + 1, &caller) && getframeproto(&caller) == gco2p(gcvalue(last));
    return samefunction ? level + 2 : level + 1;
}

size_t luaG_firstraisetrace(
    const Object* err,
    const TValue* live,
    int numlive,
    int start,
    char* buf,
    size_t bufsize,
    size_t offset
)
{
    LuwuFirstTrace first = luaR_firsttrace(err);
    TValue notes[LUWU_MAXTRYNOTES];
    int numnotes = 0;
    for (int i = 0; i < first.numnotes; i++)
        notes[numnotes++] = first.notes[i];

    int levels = first.text ? 1 : first.levels;
    for (int i = 0; i < numlive; i++)
    {
        if (luaG_notelevel(&live[i]) < start)
            numnotes = luaG_mergenotes(notes, numnotes, &live[i], 1, start, levels);
    }

    if (!first.text)
        return appendsavedframes(buf, bufsize, offset, first.frames, first.levels, notes, numnotes);

    offset = append(buf, bufsize, offset, getstr(first.text));
    offset = luaG_appendnotes(buf, bufsize, offset, notes, numnotes, 0);
    return append(buf, bufsize, offset, "\n");
}

const char* lua_debugtrace(lua_State* L)
{
    static char buf[4096];

    size_t offset = 0;
    int depth = lua_stackdepth(L);
    int start = 0;
    const Object* err = NULL;

    // Luwu try expressions: a coroutine that died keeps the frames that its error passed
    TValue notes[LUWU_MAXTRYNOTES];
    int numnotes = 0;
    if (L->status == LUA_ERRRUN && L->top > L->base)
        numnotes = luaG_savepassedtries(L, L->ci, NULL, NULL, L->top - 1, notes);

    lua_Debug ar;
    for (int level = 0; lua_getinfo(L, level, "slnt", &ar); ++level)
    {
        // Luwu try expressions: the frames of the first raise replace the ones that raise the error again
        StackFrame frame;
        bool found = !err && luaG_getframe(L, level, &frame);
        const Object* again = found ? luaG_errraisedagain(L, frame.ci) : NULL;
        if (again)
        {
            err = again;
            start = luaG_firstaddedlevel(L, level, err);
            numnotes = luaG_savelivenotes(L, frame.ci, level, err, notes);
            offset = luaG_firstraisetrace(err, notes, numnotes, start, buf, sizeof(buf), offset);
            // the frames after the saved ones are still on the stack
            level = start - 1;
            continue;
        }

        offset = appendframe(buf, sizeof(buf), offset, ar.source ? ar.short_src : NULL, ar.currentline, ar.name);
        offset = luaG_appendnotes(buf, sizeof(buf), offset, notes, numnotes, level);
        offset = append(buf, sizeof(buf), offset, "\n");

        if (ar.istailcall)
            offset = append(buf, sizeof(buf), offset, "(...tail calls...)\n");

        if (depth - start > kTraceFirst + kTraceLast && level - start == kTraceFirst - 1)
        {
            offset = appendskipped(buf, sizeof(buf), offset, depth - start);
            level = depth - kTraceLast - 1;
        }
    }

    LUAU_ASSERT(offset < sizeof(buf));
    buf[offset] = '\0';

    return buf;
}

// Gives the frame's line, or 0
static int saveframe(lua_State* L, const StackFrame* frame, TValue* saved)
{
    CallInfo* ci = frame->ci;
    Proto* p = getframeproto(frame);
    int line = p ? getframeline(L, frame) : 0;

    if (p)
    {
        saved->value.gc = obj2gco(p);
        saved->tt = LUA_TPROTO;
    }
    else
    {
        setclvalue(L, saved, ci_func(ci));
    }

    // Luwu proper tail calls: `~line` tells luaG_savedtraceback that the frame replaced its caller's
    bool istailcall = !frame->elided && frame->site == -1 && (ci->flags & LUA_CALLINFO_TAIL);
    saved->extra[0] = istailcall ? ~line : line;
    return line;
}

int luaG_levelsdownto(lua_State* L, CallInfo* ci, int pc)
{
    // functions inlined into the one at `pc` share its CallInfo and are levels above it
    Proto* p = getluaproto(ci);
    int site = p && p->sizeinlineranges ? getinlinesite(p, pc) : -1;

    int levels = 1;
    StackFrame frame;
    for (bool found = luaG_getframe(L, 0, &frame); found; found = luaG_callerframe(L, &frame))
    {
        if (frame.ci < ci || (frame.ci == ci && frame.site == site))
            break;
        levels++;
    }

    return levels;
}

void luaG_saveframes(lua_State* L, int first, int levels, TValue* frames)
{
    int count = luaG_savedframecount(levels);
    int skipped = levels - count;
    int saved = 0;

    StackFrame frame;
    bool found = luaG_getframe(L, first, &frame);
    for (int level = 0; found && saved < count; level++)
    {
        if (level < kTraceFirst || level >= kTraceFirst + skipped)
            saveframe(L, &frame, &frames[saved++]);

        found = luaG_callerframe(L, &frame);
    }

    // Luwu sandboxed calls: the walk stops at the sandbox boundary, which can be above the catching frame
    for (; saved < count; saved++)
        setnilvalue(&frames[saved]);
}

void luaG_addsavedframes(
    lua_State* L,
    const TValue* saved,
    int levels,
    int first,
    int callers,
    TValue* frames
)
{
    TValue added[kTraceFirst + kTraceLast];
    luaG_saveframes(L, first, callers, added);

    int total = levels + callers;
    int count = luaG_savedframecount(total);
    for (int i = 0; i < count; i++)
    {
        int level = i < kTraceFirst ? i : i + total - count;
        bool issaved = level < levels;
        const TValue* source = issaved ? saved : added;
        int depth = issaved ? levels : callers;
        int index = issaved ? level : level - levels;
        // a deep stack's saved frames skip the ones in the middle
        if (index >= kTraceFirst)
            index -= depth - luaG_savedframecount(depth);
        setobj(L, &frames[i], &source[index]);
    }
}

static bool sameframe(const TValue* a, const TValue* b)
{
    if (ttype(a) != ttype(b))
        return false;

    return ttisnil(a) || (gcvalue(a) == gcvalue(b) && a->extra[0] == b->extra[0]);
}

// Whether `traceback` has `line` on a line. Notes don't count.
static bool hasline(const TString* traceback, const char* line, size_t length)
{
    const char* text = getstr(traceback);
    for (const char* found = strstr(text, line); found; found = strstr(found + 1, line))
    {
        bool starts = found == text || found[-1] == '\n';
        char after = found[length];
        if (starts && (after == '\0' || after == '\n' || strncmp(found + length, " (", 2) == 0))
            return true;
    }
    return false;
}

bool luaG_hassavedframe(lua_State* L, const Object* err, int level)
{
    TValue frame;
    luaG_saveframes(L, level, 1, &frame);
    if (ttisnil(&frame))
        return false;

    LuwuFirstTrace first = luaR_firsttrace(err);
    if (first.text)
    {
        char line[LUA_IDSIZE * 2];
        size_t size = appendsavedframes(line, sizeof(line), 0, &frame, 1, NULL, 0);
        // without the newline
        line[size - 1] = '\0';
        return hasline(first.text, line, size - 1);
    }

    int count = luaG_savedframecount(first.levels);
    for (int i = 0; i < count; i++)
    {
        if (sameframe(&first.frames[i], &frame))
            return true;
    }
    return false;
}

bool luaG_endswithframes(lua_State* L, const TValue* saved, int levels, int start, int callers)
{
    // a deep stack's saved frames only have the last ones without a gap
    if (callers > kTraceLast || callers > levels)
        return false;

    TValue frames[kTraceLast];
    luaG_saveframes(L, start, callers, frames);

    const TValue* tail = saved + luaG_savedframecount(levels) - callers;
    for (int i = 0; i < callers; i++)
    {
        if (!sameframe(&frames[i], &tail[i]))
            return false;
    }
    return true;
}

int luaG_raiseatlevel(lua_State* L, int level)
{
    LUAU_ASSERT(!isLua(L->ci));
    // the slots are the value, then the level, then the value again for lua_raise
    lua_insert(L, 1);
    lua_settop(L, 1);
    lua_pushinteger(L, level);
    lua_pushvalue(L, 1);
    L->ci->flags |= LUA_CALLINFO_RAISELEVEL;
    return lua_raise(L);
}

int luaG_saveraisingframe(lua_State* L, TValue* saved)
{
    StackFrame frame;
    if (L->ci->flags & LUA_CALLINFO_RAISELEVEL)
    {
        int level = int(nvalue(L->ci->base + 1));
        if (level > 0 && luaG_getframe(L, level, &frame) && getframeproto(&frame))
            return saveframe(L, &frame, saved);
    }

    for (bool found = luaG_getframe(L, 0, &frame); found; found = luaG_callerframe(L, &frame))
    {
        if (getframeproto(&frame))
            return saveframe(L, &frame, saved);
    }

    setnilvalue(saved);
    return 0;
}

TString* luaG_savedmodule(lua_State* L, const TValue* frame)
{
    if (ttype(frame) != LUA_TPROTO)
        return NULL;

    return luaG_chunkmodule(L, gco2p(gcvalue(frame))->source);
}

TString* luaG_chunkmodule(lua_State* L, const TString* source)
{
    char buf[LUA_IDSIZE];
    return luaS_new(L, luaO_chunkid(buf, sizeof(buf), getstr(source), source->len));
}

int luaG_savepassedtries(
    lua_State* L,
    CallInfo* raising,
    CallInfo* catcher,
    const LuauTryRange* range,
    const TValue* error,
    TValue* notes
)
{
    int count = 0;
    CallInfo* last = catcher ? catcher : L->base_ci + 1;
    for (CallInfo* ci = raising; ci >= last; ci--)
    {
        if (!isLua(ci))
            continue;

        const Proto* p = clvalue(ci->func)->l.p;
        uint32_t pc = uint32_t(pcRel(ci->savedpc, p));
        for (int i = 0; i < p->sizetryranges; i++)
        {
            const LuauTryRange& passed = p->tryranges[i];
            if (pc < passed.startpc || pc >= passed.endpc)
                continue;
            // the ranges around an instruction are in order, innermost first
            if (&passed == range)
                return count;

            // an error only passes a `try` without arms, and only when it isn't a failure
            TValue note;
            luaG_setnote(&note, luaG_levelsdownto(L, ci, int(passed.handlerpc)) - 1, luaR_passednote(L, error, LuwuErrorBlame(L->recordblame)));
            if (count > 0 && equalnotes(&note, &notes[count - 1]))
                continue;
            if (count == LUWU_MAXTRYNOTES)
                return count;
            setobj(L, &notes[count], &note);
            count++;
        }
    }
    return count;
}

int luaG_addraisednote(lua_State* L, const Object* err, int level, TValue* notes, int numnotes)
{
    LuwuCatcher catcher = luaR_catcher(err);
    if (catcher == LUWU_CATCHER_NONE)
        return numnotes;

    if (numnotes == LUWU_MAXTRYNOTES)
        numnotes--;
    for (int i = numnotes; i > 0; i--)
        notes[i] = notes[i - 1];

    luaG_setnote(&notes[0], level, luaR_raisednote(L, luaR_firsttrace(err).error));
    setnvalue(&notes[0], catcher);
    return numnotes + 1;
}

// A string of the `size` characters in `buf` without the last line's newline
static TString* newtraceback(lua_State* L, const char* buf, size_t size)
{
    if (size > 0 && buf[size - 1] == '\n')
        size--;

    return luaS_newlstr(L, buf, size);
}

TString* luaG_savedtraceback(lua_State* L, const TValue* frames, int levels, const TValue* notes, int numnotes)
{
    char buf[4096];
    size_t offset = appendsavedframes(buf, sizeof(buf), 0, frames, levels, notes, numnotes);
    return newtraceback(L, buf, offset);
}

static bool endswith(const TString* text, const char* ending, size_t size)
{
    return text->len >= size && memcmp(getstr(text) + text->len - size, ending, size) == 0;
}

TString* luaG_addtotraceback(
    lua_State* L,
    TString* traceback,
    const TValue* last,
    int numlast,
    const TValue* frames,
    int levels,
    const TValue* notes,
    int numnotes
)
{
    char added[4096];
    size_t size = appendsavedframes(added, sizeof(added), 0, frames, levels, notes, numnotes);
    TString* lines = newtraceback(L, added, size);
    if (!traceback || traceback->len == 0)
        return lines;

    char buf[4096];
    size_t offset = append(buf, sizeof(buf), 0, getstr(traceback));
    if (lines->len == 0)
    {
        char texts[1024];
        size_t length = luaG_appendnotes(texts, sizeof(texts), 0, last, numlast, 0);
        texts[length] = '\0';
        if (endswith(traceback, texts, length))
            return traceback;

        return luaS_newlstr(L, buf, append(buf, sizeof(buf), offset, texts));
    }
    if (endswith(traceback, getstr(lines), lines->len))
        return traceback;

    offset = luaG_appendnotes(buf, sizeof(buf), offset, last, numlast, 0);
    offset = append(buf, sizeof(buf), offset, "\n");
    return luaS_newlstr(L, buf, append(buf, sizeof(buf), offset, getstr(lines)));
}
