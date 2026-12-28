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

#include <string.h>
#include <stdio.h>

LUAU_FASTFLAG(LuauCIProto)

static const char* getfuncname(Closure* cl);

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

// Returns the site whose code is at pc, or -1 when it wasn't inlined.
static int getinlinesite(const Proto* p, int pc)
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

    return lo > 0 ? p->inlineranges[lo - 1].site : -1;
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

    if (frame->ci - 1 <= L->base_ci)
        return false;

    *frame = getinnermostframe(L, frame->ci - 1);
    return true;
}

bool luaG_getframe(lua_State* L, int level, StackFrame* frame)
{
    if (level < 0 || L->ci <= L->base_ci)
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

void luaG_getframeinfo(lua_State* L, const StackFrame* frame, const char* what, lua_Debug* ar)
{
    LUAU_ASSERT(ttisfunction(frame->ci->func));
    const bool isshadow = frame->site != -1 || frame->elided;
    Closure* f = isshadow ? NULL : clvalue(frame->ci->func);

    if (auxgetinfo(L, what, ar, f, frame))
    {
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

l_noret luaG_typeerrorL(lua_State* L, const TValue* o, const char* op)
{
    const char* t = luaT_objtypename(L, o);

    luaG_runerror(L, "attempt to %s a %s value", op, t);
}

l_noret luaG_forerrorL(lua_State* L, const TValue* o, const char* what)
{
    const char* t = luaT_objtypename(L, o);

    luaG_runerror(L, "invalid 'for' %s (number expected, got %s)", what, t);
}

l_noret luaG_concaterror(lua_State* L, StkId p1, StkId p2)
{
    const char* t1 = luaT_objtypename(L, p1);
    const char* t2 = luaT_objtypename(L, p2);

    luaG_runerror(L, "attempt to concatenate %s with %s", t1, t2);
}

l_noret luaG_aritherror(lua_State* L, const TValue* p1, const TValue* p2, TMS op)
{
    const char* t1 = luaT_objtypename(L, p1);
    const char* t2 = luaT_objtypename(L, p2);
    const char* opname = luaT_eventname[op] + 2; // skip __ from metamethod name

    if (t1 == t2)
        luaG_runerror(L, "attempt to perform arithmetic (%s) on %s", opname, t1);
    else
        luaG_runerror(L, "attempt to perform arithmetic (%s) on %s and %s", opname, t1, t2);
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
    luaG_runerror(L, "'%s' needs a '__r%s' method to be on the right of '%s'", t2, luaT_eventname[op] + 2, symbol);
}

l_noret luaG_ordererror(lua_State* L, const TValue* p1, const TValue* p2, TMS op)
{
    const char* t1 = luaT_objtypename(L, p1);
    const char* t2 = luaT_objtypename(L, p2);
    const char* opname = (op == TM_LT) ? "<" : (op == TM_LE) ? "<=" : "==";

    luaG_runerror(L, "attempt to compare %s %s %s", t1, opname, t2);
}

// Luwu builtin classes: luaG_indexerror's message, shared with luaG_indexerroratlua
static void formatindexerror(lua_State* L, char* result, size_t size, const TValue* p1, const TValue* p2)
{
    const char* t1 = luaT_objtypename(L, p1);
    const char* t2 = luaT_objtypename(L, p2);
    const TString* key = ttisstring(p2) ? tsvalue(p2) : 0;

    if (key && key->len <= 64) // limit length to make sure we don't generate very long error messages for very long keys
        snprintf(result, size, "attempt to index %s with '%s'", t1, getstr(key));
    else
        snprintf(result, size, "attempt to index %s with %s", t1, t2);
}

l_noret luaG_indexerror(lua_State* L, const TValue* p1, const TValue* p2)
{
    char result[LUA_BUFFERSIZE];
    formatindexerror(L, result, sizeof(result), p1, p2);
    luaG_runerror(L, "%s", result);
}

// Luwu Classes (rfcs/classes): a name the value does not have. The RFC's glossary splits the two
// halves of this: objects carry *fields*, while a class's namespace holds *members* -- its static
// functions plus the field names its objects are laid out with. Neither is a table, so neither has
// "keys". A class also gets pointed at the object case, because reaching for a field through the
// class (`Cat.age`) is by far the most common way to land here.
l_noret luaG_missingmembererror(lua_State* L, const TValue* p1, const TValue* p2)
{
    if (!ttisstring(p2))
        luaG_runerrorL(L, "cannot index %s with a %s", luaT_objtypename(L, p1), luaT_objtypename(L, p2));

    if (ttisclass(p1))
        luaG_classmembererror(L, classvalue(p1), false, tsvalue(p2));

    if (ttisobject(p1))
        luaG_classmembererror(L, objectvalue(p1)->lclass, true, tsvalue(p2));

    luaG_runerrorL(L, "this %s does not have a field named '%s'", luaT_objtypename(L, p1), getstr(tsvalue(p2)));
}

l_noret luaG_classmembererror(lua_State* L, const LuauClass* classdef, bool onobject, const TString* key)
{
    const char* name = getstr(classdef->name);

    if (onobject)
    {
        // Luwu Traits (rfcs/classes/traits.md): the class has the member, but only for reads through the class value
        const char* kind = luaR_staticmemberkind(classdef, const_cast<TString*>(key));
        if (kind)
            luaG_runerrorL(
                L,
                "objects of class '%s' can't reach its static %s '%s'; use it through the class, or declare it 'shared'",
                name,
                kind,
                getstr(key)
            );

        luaG_runerrorL(L, "objects of class '%s' do not have a field or function named '%s'", name, getstr(key));
    }

    // Luwu Traits (rfcs/classes/traits.md): a trait has no objects of its own to point at
    if (classdef->istrait)
        luaG_runerrorL(L, "trait '%s' does not have a member named '%s'", name, getstr(key));

    luaG_runerrorL(
        L,
        "class '%s' does not have a member named '%s'; did you mean to access a field of an object of this class instead?",
        name,
        getstr(key)
    );
}

// Luwu Classes (rfcs/classes): `Cat.age` where `age` is one of Cat's *fields*. The class knows the
// name perfectly well -- it lays its objects out with it -- so this deserves better than being told
// the class has never heard of it.
l_noret luaG_instancefieldonclasserror(lua_State* L, const TValue* p1, const TValue* p2)
{
    const char* className = getstr(classvalue(p1)->name);

    // Luwu Traits (rfcs/classes/traits.md): a trait's fields only exist in the objects of implementing classes
    if (classvalue(p1)->istrait)
        luaG_runerrorL(
            L,
            "cannot read field '%s' of trait '%s': fields exist only on objects",
            getstr(tsvalue(p2)),
            className
        );

    luaG_runerrorL(
        L,
        "'%s' is a field of objects of class '%s', not a member of the class itself; did you mean to access it on an object of '%s' instead?",
        getstr(tsvalue(p2)),
        className,
        className
    );
}

l_noret luaG_methoderror(lua_State* L, const TValue* p1, const TString* p2)
{
    const char* t1 = luaT_objtypename(L, p1);

    luaG_runerror(L, "attempt to call missing method '%s' of %s", getstr(p2), t1);
}

// Luwu Destructuring (rfcs/destructuring.md): a positional pattern `.(a, b)` on an object without that position
l_noret luaG_positionalerror(lua_State* L, const LuauClass* classdef, int position)
{
    const char* className = getstr(classdef->name);

    if (classdef->numberofpositional < 0)
        luaG_runerrorL(L, "can't destructure an object of class '%s' positionally: '%s' has no primary constructor", className, className);

    luaG_runerrorL(
        L,
        "can't destructure an object of class '%s' at position %d: its primary constructor has %d parameter%s",
        className,
        position + 1,
        classdef->numberofpositional,
        classdef->numberofpositional == 1 ? "" : "s"
    );
}

l_noret luaG_readonlyerror(lua_State* L)
{
    luaG_runerror(L, "attempt to modify a readonly table");
}

l_noret luaG_privateaccesserror(lua_State* L, const TValue* p2, const TString* className)
{
    const char* t1 = getstr(className);
    luaG_runerrorL(L, "'%s' is a private member of '%s', it cannot be accessed outside %s's class scope", getstr(tsvalue(p2)), t1, t1);
}

l_noret luaG_constassignerror(lua_State* L, const TValue* p2, const TString* className)
{
    const char* t1 = getstr(className);
    luaG_runerrorL(L, "'%s' is a const member of '%s' and cannot be assigned outside %s's '__init' constructor", getstr(tsvalue(p2)), t1, t1);
}

l_noret luaG_constassignnotselferror(lua_State* L, const TValue* p2, const TString* className)
{
    const char* t1 = getstr(className);
    luaG_runerrorL(
        L, "'%s' is a const member of '%s'; %s's '__init' can only assign it on the object it is constructing", getstr(tsvalue(p2)), t1, t1
    );
}

l_noret luaG_blockedinitaccesserror(lua_State* L, const TString* className)
{
    const char* t1 = getstr(className);
    luaG_runerrorL(L, "'__init' of '%s' cannot be accessed or called explicitly; construct a new object with %s(...) instead", t1, t1);
}

static void pusherrorat(lua_State* L, CallInfo* ci, const char* msg);

l_noret luaG_runerroratlua(lua_State* L, const char* msg)
{
    CallInfo* ci = L->ci;
    while (ci > L->base_ci && !isLua(ci))
        ci--;

    lua_rawcheckstack(L, 1);
    pusherrorat(L, ci, msg);
    luaD_throw(L, LUA_ERRRUN);
}

// Luwu builtin classes: luaG_indexerror for an `__index` written in C (`none`'s), at the Lua code that indexed
l_noret luaG_indexerroratlua(lua_State* L, const TValue* p1, const TValue* p2)
{
    char result[LUA_BUFFERSIZE];
    formatindexerror(L, result, sizeof(result), p1, p2);
    luaG_runerroratlua(L, result);
}

// Luwu Classes (rfcs/classes): raised by construction, which may be running in the class's C
// constructor (`pcall(C)`), so the location is the Lua code constructing rather than the running frame.
l_noret luaG_privateconstructorerror(lua_State* L, const TString* className)
{
    const char* t1 = getstr(className);
    char result[LUA_BUFFERSIZE];
    snprintf(result, sizeof(result), "the constructor of '%s' is private; '%s' can only be constructed inside %s's class scope", t1, t1, t1);
    luaG_runerroratlua(L, result);
}

// Luwu Classes (rfcs/classes): raised by CHECKSELFCLASS when `self` isn't an object of the method's class.
// `selfCall` is true when the check was emitted at an O2 inline site for a `:` call, and only changes the message.
//
// An inline site fails when the receiver's annotation names the wrong class, e.g. a VecDeque passed to
// `function push(list: List, v) list:push(v) end`: O0/O1 dispatch to `VecDeque:push`, but O2 inlined
// `List:push`. Erroring rather than falling back to a dynamic call keeps inline sites small, and tells the
// user their call site or annotation is wrong and isn't getting the O2 optimization they asked for.
l_noret luaG_classmethoderror(lua_State* L, const TValue* self, const LuauClass* expected, const TString* methodName)
{
    const char* expectedName = getstr(expected->name);
    const char* method = getstr(methodName);

    if (ttisclass(self))
        luaG_runerrorL(
            L, "attempt to call class method '%s.%s' with 'Self' of class '%s'", expectedName, method, getstr(classvalue(self)->name)
        );

    luaG_runerrorL(
        L,
        "attempt to call class method '%s.%s' with 'Self' of type '%s'; call it on the class: '%s:%s()'",
        expectedName,
        method,
        luaT_objtypename(L, self),
        expectedName,
        method
    );
}

l_noret luaG_selfclasserror(lua_State* L, const TValue* self, const LuauClass* expected, const TString* methodName, bool selfCall)
{
    const char* expectedName = getstr(expected->name);
    const char* method = getstr(methodName);
    char result[LUA_BUFFERSIZE];

    if (!ttisobject(self))
    {
        int specificIndexingSyntax = selfCall ? ':' : '.';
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
    luaG_runerroratlua(L, result);
}

static void pusherrorat(lua_State* L, CallInfo* ci, const char* msg)
{
    if (isLua(ci))
    {
        TString* source = getluaproto(ci)->source;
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

l_noret luaG_runerrorL(lua_State* L, const char* fmt, ...)
{
    va_list argp;
    va_start(argp, fmt);
    char result[LUA_BUFFERSIZE];
    vsnprintf(result, sizeof(result), fmt, argp);
    va_end(argp);

    lua_rawcheckstack(L, 1);

    pusherror(L, result);
    luaD_throw(L, LUA_ERRRUN);
}

void luaG_pusherror(lua_State* L, const char* error)
{
    lua_rawcheckstack(L, 1);

    pusherror(L, error);
}

void luaG_breakpoint(lua_State* L, Proto* p, int line, bool enable)
{
    void (*ondisable)(lua_State*, Proto*) = L->global->ecb.disable;

    // since native code doesn't support breakpoints, we would need to update all call frames with LUAU_CALLINFO_NATIVE that refer to p
    if (p->lineinfo && (ondisable || !p->execdata))
    {
        for (int i = 0; i < p->sizecode; ++i)
        {
            // note: we keep prologue as is, instead opting to break at the first meaningful instruction
            if (LUAU_INSN_OP(p->code[i]) == LOP_PREPVARARGS)
                continue;

            if (luaG_getline(p, i) != line)
                continue;

            // lazy copy of the original opcode array; done when the first breakpoint is set
            if (!p->debuginsn)
            {
                p->debuginsn = luaM_newarray(L, p->sizecode, uint8_t, p->memcat);
                for (int j = 0; j < p->sizecode; ++j)
                    p->debuginsn[j] = LUAU_INSN_OP(p->code[j]);
            }

            uint8_t op = enable ? LOP_BREAK : LUAU_INSN_OP(p->debuginsn[i]);

            // patch just the opcode byte, leave arguments alone
            p->code[i] &= ~0xff;
            p->code[i] |= op;
            LUAU_ASSERT(LUAU_INSN_OP(p->code[i]) == op);

            // currently we don't restore native code when breakpoint is disabled.
            // this will be addressed in the future.
            if (enable && p->execdata && ondisable)
                ondisable(L, p);

            // note: this is important!
            // we only patch the *first* instruction in each proto that's attributed to a given line
            // this can be changed, but if requires making patching a bit more nuanced so that we don't patch AUX words
            break;
        }
    }

    for (int i = 0; i < p->sizep; ++i)
    {
        luaG_breakpoint(L, p->p[i], line, enable);
    }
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

static int getmaxline(Proto* p)
{
    int result = -1;

    for (int i = 0; i < p->sizecode; ++i)
    {
        int line = luaG_getline(p, i);
        result = result < line ? line : result;
    }

    for (int i = 0; i < p->sizep; ++i)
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

            int candidate = luaG_getline(p, i);

            if (candidate == line)
                return line;

            if (candidate > line && (closest == -1 || candidate < closest))
                closest = candidate;
        }
    }

    for (int i = 0; i < p->sizep; ++i)
    {
        int candidate = getnextline(p->p[i], line);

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

    Proto* p = clvalue(func)->l.p;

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

    for (int i = 0; i < p->sizep; ++i)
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

                int line = pcpos == ~0u ? p->linedefined : luaG_getline(p, pcpos);

                countervisit(context, kind, line, hits);
            }
        }
    }

    for (int i = 0; i < p->sizep; ++i)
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

const char* lua_debugtrace(lua_State* L)
{
    static char buf[4096];

    const int limit1 = 10;
    const int limit2 = 10;

    int depth = lua_stackdepth(L);
    size_t offset = 0;

    lua_Debug ar;
    StackFrame frame;
    bool found = luaG_getframe(L, 0, &frame);
    for (int level = 0; found; ++level)
    {
        luaG_getframeinfo(L, &frame, "slnt", &ar);

        if (ar.source)
            offset = append(buf, sizeof(buf), offset, ar.short_src);

        if (ar.currentline > 0)
        {
            char line[32];
            snprintf(line, sizeof(line), ":%d", ar.currentline);

            offset = append(buf, sizeof(buf), offset, line);
        }

        if (ar.name)
        {
            offset = append(buf, sizeof(buf), offset, " function ");
            offset = append(buf, sizeof(buf), offset, ar.name);
        }

        offset = append(buf, sizeof(buf), offset, "\n");

        if (ar.istailcall)
            offset = append(buf, sizeof(buf), offset, "(...tail calls...)\n");

        found = luaG_callerframe(L, &frame);

        if (depth > limit1 + limit2 && level == limit1 - 1)
        {
            char skip[32];
            snprintf(skip, sizeof(skip), "... (+%d frames)\n", int(depth - limit1 - limit2));

            offset = append(buf, sizeof(buf), offset, skip);

            for (; level < depth - limit2 - 1; ++level)
                found = luaG_callerframe(L, &frame);
        }
    }

    LUAU_ASSERT(offset < sizeof(buf));
    buf[offset] = '\0';

    return buf;
}
