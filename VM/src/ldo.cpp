// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "ldo.h"

#include "lstring.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "ltable.h"
#include "lvm.h"
#include "ldebug.h"
#include "lclass.h"

#if LUA_USE_LONGJMP
#include <setjmp.h>
#include <stdlib.h>
#else
#include <stdexcept>
#endif

#include <string.h>

LUAU_FASTFLAG(LuwuPcallMulti)

// keep max stack allocation request under 1GB
#define MAX_STACK_SIZE (int(1024 / sizeof(TValue)) * 1024 * 1024)

/*
** Error-recovery functions
*/

#if LUA_USE_LONGJMP
struct lua_jmpbuf
{
    lua_jmpbuf* volatile prev;
    volatile int status;
    jmp_buf buf;
};

// use POSIX versions of setjmp/longjmp if possible: they don't save/restore signal mask and are therefore faster
#if defined(__linux__) || defined(__APPLE__)
#define LUAU_SETJMP(buf) _setjmp(buf)
#define LUAU_LONGJMP(buf, code) _longjmp(buf, code)
#else
#define LUAU_SETJMP(buf) setjmp(buf)
#define LUAU_LONGJMP(buf, code) longjmp(buf, code)
#endif

int luaD_rawrunprotectedrecorded(lua_State* L, Pfunc f, void* ud)
{
    lua_jmpbuf jb;
    jb.prev = L->global->errorjmp;
    jb.status = 0;
    L->global->errorjmp = &jb;

    if (LUAU_SETJMP(jb.buf) == 0)
        f(L, ud);

    L->global->errorjmp = jb.prev;
    return jb.status;
}

l_noret luaD_throw(lua_State* L, int errcode)
{
    if (lua_jmpbuf* jb = L->global->errorjmp)
    {
        jb->status = errcode;
        LUAU_LONGJMP(jb->buf, 1);
    }

    if (L->global->cb.panic)
        L->global->cb.panic(L, errcode);

    abort();
}
#else
class lua_exception : public std::exception
{
public:
    lua_exception(lua_State* L, int status)
        : L(L)
        , status(status)
    {
    }

    const char* what() const throw() override
    {
        // LUA_ERRRUN passes error object on the stack
        if (status == LUA_ERRRUN)
            if (const char* str = lua_tostring(L, -1))
                return str;

        switch (status)
        {
        case LUA_ERRRUN:
            return "lua_exception: runtime error";
        case LUA_ERRSYNTAX:
            return "lua_exception: syntax error";
        case LUA_ERRMEM:
            return "lua_exception: " LUA_MEMERRMSG;
        case LUA_ERRERR:
            return "lua_exception: " LUA_ERRERRMSG;
        default:
            return "lua_exception: unexpected exception status";
        }
    }

    int getStatus() const
    {
        return status;
    }

    const lua_State* getThread() const
    {
        return L;
    }

private:
    lua_State* L;
    int status;
};

int luaD_rawrunprotectedrecorded(lua_State* L, Pfunc f, void* ud)
{
    int status = 0;

    try
    {
        f(L, ud);
        return 0;
    }
    catch (lua_exception& e)
    {
        // It is assumed/required that the exception caught here was thrown from the same Luau state.
        // If this assert fires, it indicates a lua_exception was not properly caught and propagated
        // to the exception handler for a different Luau state. Report this issue to the Luau team if
        // you need more information or assistance resolving this assert.
        LUAU_ASSERT(e.getThread() == L);

        status = e.getStatus();
    }
    catch (std::exception& e)
    {
        // Luau will never throw this, but this can catch exceptions that escape from C++ implementations of external functions
        try
        {
            // there's no exception object on stack; let's push the error on stack so that error handling below can proceed
            luaG_pusherror(L, e.what());
            status = LUA_ERRRUN;
        }
        catch (std::exception&)
        {
            // out of memory while allocating error string
            status = LUA_ERRMEM;
        }
    }

    return status;
}

l_noret luaD_throw(lua_State* L, int errcode)
{
    throw lua_exception(L, errcode);
}
#endif

int luaD_rawrunprotected(lua_State* L, Pfunc f, void* ud)
{
    int status = luaD_rawrunprotectedrecorded(L, f, ud);
    return status == LUA_OK ? status : luaD_finisherror(L, status);
}

int luaD_finisherror(lua_State* L, int status)
{
    if (status == LUA_ERRRUN)
    {
        luaR_recordagain(L);
        if (luaG_iserrorrecord(L, L->top - 1))
            return luaG_replaceerrorrecord(L, L->top - 1);
    }

    // an error that isn't the recorded one ends it: running out of memory while raising it, for one
    luaG_clearerrorrecord(L->global);
    return status;
}


static void correctstack(lua_State* L, TValue* oldstack)
{
    L->top = (L->top - oldstack) + L->stack;
    for (UpVal* up = L->openupval; up != NULL; up = up->u.open.threadnext)
        up->v = (up->v - oldstack) + L->stack;
    for (CallInfo* ci = L->base_ci; ci <= L->ci; ci++)
    {
        ci->top = (ci->top - oldstack) + L->stack;
        ci->base = (ci->base - oldstack) + L->stack;
        ci->func = (ci->func - oldstack) + L->stack;
    }
    L->base = (L->base - oldstack) + L->stack;
}

void luaD_reallocstack(lua_State* L, int newsize, int fornewci)
{
    // throw 'out of memory' error because space for a custom error message cannot be guaranteed here
    if (newsize > MAX_STACK_SIZE)
    {
        // reallocation was performed to setup a new CallInfo frame, which we have to remove
        if (fornewci)
        {
            CallInfo* cip = L->ci - 1;

            L->ci = cip;
            L->base = cip->base;
            L->top = cip->top;
        }

        luaD_throw(L, LUA_ERRMEM);
    }

    TValue* oldstack = L->stack;
    int realsize = newsize + EXTRA_STACK;
    LUAU_ASSERT(L->stack_last - L->stack == L->stacksize - EXTRA_STACK);
    luaM_reallocarray(L, L->stack, L->stacksize, realsize, TValue, L->memcat);
    TValue* newstack = L->stack;
    for (int i = L->stacksize; i < realsize; i++)
        setnilvalue(newstack + i); // erase new segment
    L->stacksize = realsize;
    L->stack_last = newstack + newsize;
    correctstack(L, oldstack);
}

void luaD_reallocCI(lua_State* L, int newsize)
{
    CallInfo* oldci = L->base_ci;
    luaM_reallocarray(L, L->base_ci, L->size_ci, newsize, CallInfo, L->memcat);
    L->size_ci = newsize;
    L->ci = (L->ci - oldci) + L->base_ci;
    L->end_ci = L->base_ci + L->size_ci - 1;
}

void luaD_growstack(lua_State* L, int n)
{
    luaD_reallocstack(L, getgrownstacksize(L, n), 0);
}

CallInfo* luaD_growCI(lua_State* L)
{
    // allow extra stack space to handle stack overflow in xpcall
    const int hardlimit = LUAI_MAXCALLS + (LUAI_MAXCALLS >> 3);

    if (L->size_ci >= hardlimit)
        luaD_throw(L, LUA_ERRERR); // error while handling stack error

    int request = L->size_ci * 2;
    luaD_reallocCI(L, L->size_ci >= LUAI_MAXCALLS ? hardlimit : request < LUAI_MAXCALLS ? request : LUAI_MAXCALLS);

    if (L->size_ci > LUAI_MAXCALLS)
        luaG_stackoverflowerror(L, false);

    return ++L->ci;
}

void luaD_callinterrupt(lua_State* L)
{
    void (*interrupt)(lua_State*, int) = L->global->cb.interrupt;

    // another thread can clear the callback after the native code helpers checked for it
    if (!interrupt)
        return;

    ptrdiff_t frameend = savestack(L, L->ci->top);

    interrupt(L, -1);

    // Luwu: a push from the callback moves the end of the frame up (see lua_checkstack). Upstream leaves it there, and a long loop fails with
    // "stack overflow". Values the callback yielded stay inside the frame.
    StkId end = restorestack(L, frameend);
    L->ci->top = L->top > end ? L->top : end;
}

void luaD_checkCstack(lua_State* L)
{
    // allow extra stack space to handle stack overflow in xpcall
    const int hardlimit = LUAI_MAXCCALLS + (LUAI_MAXCCALLS >> 3);

    if (L->nCcalls == LUAI_MAXCCALLS)
        luaG_stackoverflowerror(L, true);
    else if (L->nCcalls >= hardlimit)
        luaD_throw(L, LUA_ERRERR); // error while handling stack error
}

// Throws the error that a call left with lua_raise, for a caller that can't return it to the VM
static void throwraised(lua_State* L)
{
    if (LUAU_UNLIKELY(L->status == SCHEDULED_RAISE))
    {
        L->status = LUA_OK;
        luaD_throw(L, LUA_ERRRUN);
    }
}

// Runs f like luaD_rawrunprotectedrecorded and also gives LUA_ERRRUN when f left an error from lua_raise
static int runprotectedrecorded(lua_State* L, Pfunc f, void* ud)
{
    int status = luaD_rawrunprotectedrecorded(L, f, ud);
    if (status == LUA_OK && L->status == SCHEDULED_RAISE)
    {
        L->status = LUA_OK;
        return LUA_ERRRUN;
    }
    return status;
}

// The same for luaD_rawrunprotected
static int runprotected(lua_State* L, Pfunc f, void* ud)
{
    int status = runprotectedrecorded(L, f, ud);
    return status == LUA_OK ? status : luaD_finisherror(L, status);
}

// Luwu structured runtime errors: replaces a recorded error on top of the stack with an object of its variant, or with its
// message when the result library that has the variants isn't open. True for an object, whose record is still there.
static bool replacerecord(lua_State* L)
{
    if (!luaG_iserrorrecord(L, L->top - 1))
        return false;

    Object* variant = luaR_newerrorvariant(L);
    if (!variant)
    {
        luaG_replaceerrorrecord(L, L->top - 1);
        return false;
    }

    setobjectvalue(L, L->top - 1, variant);
    return true;
}

static void performcall(lua_State* L, StkId func, int nresults, bool preparereentry)
{
    if (luau_precall(L, func, nresults) == PCRLUA)
    {                                        // is a Lua function?
        L->ci->flags |= LUA_CALLINFO_RETURN; // luau_execute will stop after returning from the stack frame

        bool oldactive = L->isactive;
        L->isactive = true;
        luaC_threadbarrier(L);

        if (preparereentry)
            L->status = SCHEDULED_REENTRY;
        else
            luau_execute(L);

        if (!oldactive)
            L->isactive = false;
    }
}

// Used to perform yieldable calls from non-call opcodes like FORGLOOP
bool luaD_performcally(lua_State* L, StkId func, int nresults)
{
    if (++L->nCcalls >= LUAI_MAXCCALLS)
        luaD_checkCstack(L);

    L->baseCcalls++; // Allow yielding across this C call

    ptrdiff_t cioffset = saveci(L, L->ci);

    performcall(L, func, nresults, /* preparereentry */ false);

    // the instruction doesn't continue after an error
    if (L->status == SCHEDULED_RAISE)
        return true;

    if (L->status != LUA_OK)
    {
        CallInfo* caller = restoreci(L, cioffset);

        caller->flags |= LUA_CALLINFO_OPYIELD;
        return true;
    }

    L->baseCcalls--;
    L->nCcalls--;
    luaC_checkGC(L);
    return false;
}

/*
** Call a function (C or Lua). The function to be called is at *func.
** The arguments are on the stack, right after the function.
** When returns, all the results are on the stack, starting at the original
** function position.
*/
void luaD_callint(lua_State* L, StkId func, int nresults, bool preparereentry)
{
    if (++L->nCcalls >= LUAI_MAXCCALLS)
        luaD_checkCstack(L);

    // when called from a yieldable C function, maintain yieldable invariant (baseCcalls <= nCcalls)
    bool fromyieldableccall = false;

    if (L->ci != L->base_ci)
    {
        Closure* ccl = clvalue(L->ci->func);

        if (ccl->isC && ccl->c.cont)
        {
            fromyieldableccall = true;
            L->baseCcalls++;
        }
    }

    ptrdiff_t funcoffset = savestack(L, func);
    ptrdiff_t cioffset = saveci(L, L->ci);

    performcall(L, func, nresults, preparereentry);

    // luaD_pcall and lua_resume restore the counters and the stack, as after a throw
    if (LUAU_UNLIKELY(L->status == SCHEDULED_RAISE))
        return;

    bool yielded = isyielded(L);

    if (fromyieldableccall)
    {
        // restore original yieldable invariant
        // in case of an error, this would either be restored by luaD_pcall or the thread would no longer be resumable
        L->baseCcalls--;

        // on yield, we have to set the CallInfo top of the C function including slots for expected results, to restore later
        if (yielded)
        {
            CallInfo* callerci = restoreci(L, cioffset);
            callerci->top = restorestack(L, funcoffset) + (nresults != LUA_MULTRET ? nresults : 0);
        }
    }

    if (nresults != LUA_MULTRET && !yielded)
        L->top = restorestack(L, funcoffset) + nresults;

    L->nCcalls--;
    luaC_checkGC(L);
}

void luaD_call(lua_State* L, StkId func, int nresults)
{
    luaD_callint(L, func, nresults, /* preparereentry */ false);
    throwraised(L);
}

// Non-yieldable version of luaD_call, used primarily to call an error handler which cannot yield
void luaD_callny(lua_State* L, StkId func, int nresults)
{
    if (++L->nCcalls >= LUAI_MAXCCALLS)
        luaD_checkCstack(L);

    LUAU_ASSERT(L->nCcalls > L->baseCcalls);

    ptrdiff_t funcoffset = savestack(L, func);

    performcall(L, func, nresults, /* preparereentry */ false);
    throwraised(L);

    LUAU_ASSERT(!isyielded(L));

    if (nresults != LUA_MULTRET)
        L->top = restorestack(L, funcoffset) + nresults;

    L->nCcalls--;
    luaC_checkGC(L);
}

// Calls the host's interrupt from a C function. The interrupt can raise an error but can't yield or break.
void luaD_interruptny(lua_State* L)
{
    // the host can clear the callback from another thread
    void (*interrupt)(lua_State*, int) = L->global->cb.interrupt;

    if (LUAU_UNLIKELY(!!interrupt))
    {
        L->nCcalls++;
        interrupt(L, -1);
        L->nCcalls--;
    }
}

// Whether the interrupt ran on the way to the C function at `ci`. The CALL instruction and generic loops run it before each
// call. Metamethods don't, and neither do C functions that call other functions. A call that can yield came from an
// instruction or is the first function of its coroutine. For the first function, look at the call that resumed it.
static bool interruptedbeforecall(lua_State* L, CallInfo* ci, bool yieldable)
{
    while (yieldable)
    {
        while (ci > L->base_ci && !isLua(ci))
            ci--;

        // the host resumed the coroutine when there is no resumer
        if (ci > L->base_ci || !L->resumer)
            return true;

        L = L->resumer;
        ci = L->ci;
        yieldable = lua_isyieldable(L) != 0;
    }

    return false;
}

// pcall, xpcall, and coroutine.resume call this after they catch an error. A host stops a script by raising from its
// interrupt until one raise lands outside every protected call. A script can reach a protected call without running the
// interrupt, and this runs it for those calls.
void luaD_interruptaftercatch(lua_State* L)
{
    if (LUAU_UNLIKELY(!!L->global->cb.interrupt) && !interruptedbeforecall(L, L->ci, lua_isyieldable(L) != 0))
        luaD_interruptny(L);
}

void luaD_seterrorobj(lua_State* L, int errcode, StkId oldtop)
{
    switch (errcode)
    {
    case LUA_ERRMEM:
    {
        setsvalue(L, oldtop, luaS_newliteral(L, LUA_MEMERRMSG)); // can not fail because string is pinned in luaopen
        break;
    }
    case LUA_ERRERR:
    {
        setsvalue(L, oldtop, luaS_newliteral(L, LUA_ERRERRMSG)); // can not fail because string is pinned in luaopen
        break;
    }
    case LUA_ERRSYNTAX:
    case LUA_ERRRUN:
    {
        setobj2s(L, oldtop, L->top - 1); // error message on current top
        break;
    }
    }
    L->top = oldtop + 1;
}

void luaD_seterrorobj_multi(lua_State* L, int errcode, StkId oldtop, int num_err_results)
{
    LUAU_ASSERT(FFlag::LuwuPcallMulti);
    switch (errcode)
    {
    case LUA_ERRMEM:
    {
        setsvalue(L, oldtop, luaS_newliteral(L, LUA_MEMERRMSG)); // can not fail because string is pinned in luaopen
        L->top = oldtop + 1;
        break;
    }
    case LUA_ERRERR:
    {
        setsvalue(L, oldtop, luaS_newliteral(L, LUA_ERRERRMSG)); // can not fail because string is pinned in luaopen
        L->top = oldtop + 1;
        break;
    }
    case LUA_ERRSYNTAX:
    case LUA_ERRRUN:
    {
        if (num_err_results < 0)
            num_err_results = 0;
        StkId err_start = L->top - num_err_results;
        for (int i = 0; i < num_err_results; i++)
        {
            setobj2s(L, oldtop + i, err_start + i);
        }
        L->top = oldtop + num_err_results;
        break;
    }
    }
}

/*
** Calls a function in protected mode from a C function that has a continuation.
** Returns C_CALL_YIELD when the call yielded (the continuation runs once it finishes) or the status of the finished call.
*/
int luaD_pcallyieldable(lua_State* L, int nargs, int nresults, int errfunc)
{
    L->ci->errfunc = errfunc; // 0 means no error function
    L->ci->flags |= LUA_CALLINFO_HANDLE;

    struct CallContext
    {
        StkId func;
        int nresults;

        static void run(lua_State* L, void* ud)
        {
            CallContext* ctx = (CallContext*)ud;

            luaD_callint(L, ctx->func, ctx->nresults, lua_isyieldable(L) != 0);
        }
    } ctx = {L->top - (nargs + 1), nresults};

    ptrdiff_t savedfunc = savestack(L, ctx.func);
    ptrdiff_t savederrfunc = errfunc != 0 ? savestack(L, L->base + (errfunc - 1)) : 0;

    int status = luaD_pcall(L, &CallContext::run, &ctx, savedfunc, savederrfunc);

    // necessary to accommodate functions that return lots of values
    expandstacklimit(L, L->top);

    if (status == LUA_OK && isyielded(L))
        return C_CALL_YIELD;

    // the called function has completed synchronously, the caller can use non-protected calls again
    L->ci->flags &= ~LUA_CALLINFO_HANDLE;

    return status;
}

// Pushes what luaD_runfinalizers reads: the list of callbacks, how many are left to call and how `co` ended
void luaD_preparefinalizestate(lua_State* L, lua_State* co, FinallyResult finresult)
{
    LUAU_ASSERT(co->finalizers);

    luaC_threadbarrier(L);

    sethvalue(L, L->top, co->finalizers);
    L->top++;
    setnvalue(L->top, double(luaH_getn(co->finalizers)));
    L->top++;
    setnvalue(L->top, double(finresult));
    L->top++;

    co->finalizers = NULL; // we have taken the list for processing
}

// Does the same for a coroutine that finished or failed, whose results or error the callbacks receive
void luaD_preparefinalize(lua_State* L, lua_State* co, FinallyResult finresult)
{
    int nres = finresult == FinallyResult::Finished ? cast_int(co->top - co->base) : 1;

    // more results than coroutine.resume can return: the callbacks are told the resume failed
    if (finresult == FinallyResult::Finished && nres > LUAI_MAXCSTACK - 2)
    {
        lua_settop(co, 0);
        lua_pushstring(co, "too many results to resume");
        finresult = FinallyResult::Error;
        nres = 1;
    }

    // the results and the callbacks' copy of them can pass the LUAI_MAXCSTACK limit of lua_checkstack
    lua_rawcheckstack(L, nres + 3);

    luaD_preparefinalizestate(L, co, finresult);
    lua_xmove(co, L, nres);
}

// Returns false and the callback error on top of the stack, as coroutine.resume and coroutine.close do
int luaD_finalizererror(lua_State* L)
{
    // the coroutine's results are still on the stack, and can fill it past the LUAI_MAXCSTACK limit of lua_pushboolean
    lua_rawcheckstack(L, 1);

    lua_pushboolean(L, 0);
    lua_insert(L, -2);
    return 2;
}

/*
** Calls the callbacks of a coroutine that ended, last registered first, from a C function with a continuation.
** The continuation calls this again after a callback that yielded.
** The stack holds the thread, the values luaD_preparefinalizestate pushed, and the coroutine's results.
**
** Upstream starts each callback from the continuation of the one before it. Callbacks that finish without yielding then
** nest on the C stack. The loop here returns to the same depth before each callback.
*/
int luaD_runfinalizers(lua_State* L, bool returnstatus)
{
    int results = lua_gettop(L) - 4;
    int position = lua_tointeger(L, 3);
    int finresult = lua_tointeger(L, 4);

    for (; position != 0; position--)
    {
        lua_rawcheckstack(L, results + 2);

        // a callback that yields continues from the next position
        lua_pushinteger(L, position - 1);
        lua_replace(L, 3);

        lua_rawgeti(L, 2, position);
        lua_pushstring(L, finresult == FinallyResult::Cancelled ? "cancelled" : (finresult == FinallyResult::Finished ? "finished" : "error"));

        for (int i = 0; i < results; i++)
            lua_pushvalue(L, 5 + i);

        int status = luaD_pcallyieldable(L, results + 1, 0, 0);

        if (status == C_CALL_YIELD)
            return C_CALL_YIELD;

        // an error in a callback replaces the coroutine's result and skips the callbacks that are left
        if (status != LUA_OK)
        {
            if (!returnstatus)
                luaD_throw(L, status);

            return luaD_finalizererror(L);
        }
    }

    if (returnstatus)
    {
        setbvalue(L->base + (4 - 1), finresult != FinallyResult::Error); // replace the numerical status with a boolean
        return results + 1;
    }

    if (finresult == FinallyResult::Error)
        lua_error(L);

    return results;
}

static void resume_continue(lua_State* L)
{
    // unroll Luau/C combined stack, processing continuations
    while ((L->status == LUA_OK || L->status == SCHEDULED_REENTRY) && L->ci > L->base_ci)
    {
        LUAU_ASSERT(L->baseCcalls == L->nCcalls);

        L->status = LUA_OK;

        Closure* cl = curr_func(L);

        if (cl->isC)
        {
            LUAU_ASSERT(cl->c.cont);

            // continuation can use non-protected calls again
            L->ci->flags &= ~LUA_CALLINFO_HANDLE;

            // C continuation; we expect this to be followed by Lua continuations
            int n = cl->c.cont(L, 0);
            luaD_checkraised(L, n);

            // continuation can break or yield again
            if (L->status == LUA_BREAK || L->status == LUA_YIELD || L->status == SCHEDULED_RAISE)
                break;

            if (L->status == SCHEDULED_REENTRY)
                continue;

            luau_poscall(L, L->top - n);
        }
        else
        {
            if (L->ci->flags & LUA_CALLINFO_OPYIELD)
                luau_finishop(L);

            // Luau continuation; it terminates at the end of the stack or at another C continuation
            luau_execute(L);
        }
    }
}

static void resume(lua_State* L, void* ud)
{
    StkId firstArg = cast_to(StkId, ud);

    if (L->status == LUA_OK)
    {
        // start coroutine
        LUAU_ASSERT(L->ci == L->base_ci && firstArg >= L->base);
        if (firstArg == L->base)
            luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, NULL, luaG_errortext(L, "cannot resume dead coroutine"));

        int precallresult = luau_precall(L, firstArg - 1, LUA_MULTRET);

        // on scheduled reentry, we will continue into the yield-continue block below
        if (L->status == SCHEDULED_REENTRY)
        {
            firstArg = L->base;
        }
        else
        {
            // C function is either completed or yielded, exit
            if (precallresult != PCRLUA)
                return;

            // mark to not return past the current Luau function frame
            L->ci->flags |= LUA_CALLINFO_RETURN;
        }
    }

    // restore from yield or reentry
    if (L->status != LUA_OK)
    {
        // resume from previous yield or break
        LUAU_ASSERT(firstArg >= L->base);
        LUAU_ASSERT(isyielded(L));
        L->status = LUA_OK;

        Closure* cl = curr_func(L);

        if (cl->isC)
        {
            // if the top stack frame is a C call continuation, resume_continue will handle that case
            if (!cl->c.cont)
            {
                // finish interrupted execution of `OP_CALL'
                luau_poscall(L, firstArg);
            }
            else
            {
                // restore arguments we have protected for C continuation
                L->base = L->ci->base;
            }
        }
        else
        {
            // yielded inside a hook: just continue its execution
            L->base = L->ci->base;
        }
    }

    // run continuations from the stack; typically resumes Luau code and pcalls
    resume_continue(L);
}

// Luwu try expressions: replaces the error on top of the stack with an `Err` for debug.rescue or rawpcall, whose frame is
// `ud`. It's made while the frames that raised the error are still there.
static void makerescued(lua_State* L, void* ud)
{
    CallInfo* ci = static_cast<CallInfo*>(ud);
    bool recorded = replacerecord(L);

    TValue error;
    setobj(L, &error, L->top - 1);

    TValue notes[LUWU_MAXTRYNOTES];
    int numnotes = luaG_savepassedtries(L, L->ci, ci, NULL, &error, notes);
    Object* err = luaR_newcaughterr(L, &error, luaG_levelsdownto(L, ci, -1), notes, numnotes, luaE_catcher(ci));
    LUAU_ASSERT(err); // both functions need the result library
    setobjectvalue(L, L->top - 1, err);

    // the `Err` keeps what the error's object doesn't have
    if (recorded)
        luaG_clearerrorrecord(L->global);
}

// Luwu try expressions: makes the `Error` on top of the stack remember the `Err` for the protected call `ud`, or for the
// end of the coroutine with NULL. It's made while the frames that raised the error are still there.
static void remembercaught(lua_State* L, void* ud)
{
    CallInfo* ci = static_cast<CallInfo*>(ud);
    TValue error;
    setobj(L, &error, L->top - 1);
    if (!luaR_rememberserr(L, &error))
        return;

    bool raisedagain = luaR_firsterr(L, L->ci, &error) != NULL;
    TValue notes[LUWU_MAXTRYNOTES];
    int numnotes = luaG_savepassedtries(L, L->ci, ci, NULL, &error, notes);
    int levels = ci ? luaG_levelsdownto(L, ci, -1) : lua_stackdepth(L);
    luaR_newcaughterr(L, &error, levels, notes, numnotes, ci ? luaE_catcher(ci) : LUWU_CATCHER_RESUME);
    if (!ci)
        L->deathtrace = raisedagain ? LUWU_DEATHTRACE_AGAIN : LUWU_DEATHTRACE_FIRST;
}

static void savecaught(lua_State* L, CallInfo* ci)
{
    if (!ttisobject(L->top - 1))
        return;

    // without memory for it, the error goes on without the traceback
    ptrdiff_t top = savestack(L, L->top);
    luaD_rawrunprotected(L, remembercaught, ci);
    L->top = restorestack(L, top);
}

void luaD_savedeath(lua_State* co)
{
    if (co->status == LUA_ERRRUN && co->top > co->base && co->ci > co->base_ci)
        savecaught(co, NULL);
}

// luaD_finisherror for the protected call at `ci`. For debug.rescue and rawpcall the error becomes an `Err` with the
// status LUA_ERRRUN. Another status means that there was no room to make one. This can reallocate the CallInfo array.
static int finishcaught(lua_State* L, int status, CallInfo* ci)
{
    LuwuCatcher catcher = luaE_catcher(ci);
    if (catcher != LUWU_CATCHER_RESCUE && catcher != LUWU_CATCHER_RAWPCALL)
    {
        ptrdiff_t handler = saveci(L, ci);
        status = luaD_finisherror(L, status);
        if (status == LUA_ERRRUN && catcher != LUWU_CATCHER_NONE)
            savecaught(L, restoreci(L, handler));
        return status;
    }

    if (status != LUA_ERRRUN)
    {
        luaG_clearerrorrecord(L->global);
        luaD_seterrorobj(L, status, L->top);
    }

    int err = luaD_rawrunprotected(L, makerescued, ci);
    if (err == LUA_OK)
        return LUA_ERRRUN;
    return err == LUA_ERRMEM ? LUA_ERRMEM : LUA_ERRERR;
}

static CallInfo* resume_findhandler(lua_State* L)
{
    CallInfo* ci = L->ci;

    while (ci > L->base_ci)
    {
        if (ci->flags & LUA_CALLINFO_HANDLE)
            return ci;

        ci--;
    }

    return NULL;
}

static void restore_stack_limit(lua_State* L)
{
    LUAU_ASSERT(L->stack_last - L->stack == L->stacksize - EXTRA_STACK);
    if (L->size_ci > LUAI_MAXCALLS)
    { // there was an overflow?
        int inuse = cast_int(L->ci - L->base_ci);
        if (inuse + 1 < LUAI_MAXCALLS) // can `undo' overflow?
            luaD_reallocCI(L, LUAI_MAXCALLS);
    }
    else
    {
        condhardstacktests(luaD_reallocCI(L, L->size_ci));
    }
}

static void callerrfunc(lua_State* L, void* ud)
{
    StkId errfunc = cast_to(StkId, ud);

    setobj2s(L, L->top, L->top - 1);
    setobj2s(L, L->top - 1, errfunc);
    incr_top(L);

    luaD_callny(L, L->top - 2, 1);
}

// callerrfunc for an xpcall that the script reached without running the interrupt. The handler can make protected calls
// too, and the interrupt has to run before those calls.
static void callerrfunc_interrupt(lua_State* L, void* ud)
{
    ptrdiff_t errfunc = savestack(L, cast_to(StkId, ud));

    luaD_interruptny(L);
    callerrfunc(L, restorestack(L, errfunc));
}

static Pfunc selecterrfunc(lua_State* L, CallInfo* ci, bool yieldable)
{
    // a host's lua_pcall doesn't set the flag, and a raise here would replace the error its handler gets
    if (LUAU_UNLIKELY(!!L->global->cb.interrupt) && (ci->flags & LUA_CALLINFO_HANDLE) && !interruptedbeforecall(L, ci, yieldable))
        return callerrfunc_interrupt;

    return callerrfunc;
}

static void callerrfunc_multi(lua_State* L, void* ud)
{
    LUAU_ASSERT(FFlag::LuwuPcallMulti);
    StkId errfunc = cast_to(StkId, ud);

    setobj2s(L, L->top, L->top - 1);
    setobj2s(L, L->top - 1, errfunc);
    incr_top(L);

    luaD_callny(L, L->top - 2, LUA_MULTRET);
}

static void calldebugprotectederror(lua_State* L, void*)
{
    L->global->cb.debugprotectederror(L);
}

static void resume_handle(lua_State* L, void* ud)
{
    CallInfo* ci = (CallInfo*)ud;
    Closure* cl = ci_func(ci);

    LUAU_ASSERT(ci->flags & LUA_CALLINFO_HANDLE);
    LUAU_ASSERT(cl->isC && cl->c.cont);
    LUAU_ASSERT(L->status != 0);

    Pfunc errfunc = selecterrfunc(L, ci, /* yieldable */ true);

    // make sure we don't run the handler the second time
    ci->flags &= ~LUA_CALLINFO_HANDLE;

    // restore thread status to LUA_OK since we're handling the error
    int status = L->status;

    L->status = LUA_OK;

    // call user-defined error function
    if (ci->errfunc != 0)
    {
        // save ci pointer - it will be invalidated by callerrfunc call
        ptrdiff_t old_ci = saveci(L, ci);

        // if errfunc fails, we fail with "error in error handling" or "not enough memory"
        int err = luaD_rawrunprotected(L, errfunc, ci->base + (ci->errfunc - 1));

        // in general we preserve the status, except for cases when the error handler fails
        // out of memory is treated specially because it's common for it to be cascading, in which case we preserve the code
        if (err == 0)
            status = LUA_ERRRUN;
        else if (status == LUA_ERRMEM && err == LUA_ERRMEM)
            status = LUA_ERRMEM;
        else
            status = LUA_ERRERR;

        luaD_seterrorobj(L, status, L->top - 1);

        ci = restoreci(L, old_ci);
        ci->errfunc = 0;
    }

    // restore nCcalls to base for the continuation
    L->nCcalls = L->baseCcalls;

    // restore the stack frame to the frame with continuation
    L->ci = ci;

    // close eventual pending closures; this means it's now safe to restore stack
    luaF_close(L, L->ci->base);

    // adjust the stack frame for ci to prepare for cont call
    L->base = ci->base;
    ci->top = L->top;

    restore_stack_limit(L);

    int n = cl->c.cont(L, status);
    luaD_checkraised(L, n);

    // the continuation started a yieldable protected call (upstream 0.742, LuauPcallErrorContinuationReentry)
    if (L->status == SCHEDULED_REENTRY)
    {
        resume_continue(L);
        return;
    }

    if (L->status != LUA_OK)
        return;

    // finish cont call and restore stack to previous ci top
    luau_poscall(L, L->top - n);

    // run remaining continuations from the stack; typically resumes pcalls
    resume_continue(L);
}

static int resume_error(lua_State* L, const char* msg, int narg)
{
    L->top -= narg;
    setsvalue(L, L->top, luaS_new(L, msg));
    incr_top(L);
    return LUA_ERRRUN;
}

// Marks a coroutine as failed when a host's exception, such as a Rust panic, unwinds out of its resume. Luau only catches
// lua_exception and std::exception.
struct ResumeUnwindGuard
{
    lua_State* L;
    int oldnCcalls;
    bool returned = false;

    explicit ResumeUnwindGuard(lua_State* L)
        : L(L)
        , oldnCcalls(L->nCcalls)
    {
    }

    int finish(int status)
    {
        returned = true;
        return status;
    }

    ~ResumeUnwindGuard()
    {
        if (returned)
            return;

        L->nCcalls = oldnCcalls - 1;
        L->baseCcalls = L->nCcalls;
        L->isactive = false;
        L->resumer = NULL;

        // a failed coroutine has its error on top: nil stands for the host's exception
        L->status = LUA_ERRRUN;
        setnilvalue(L->top);
        L->top++;
        L->ci->top = L->top;
    }
};

static int resume_start(lua_State* L, lua_State* from, int nargs)
{
    api_check(L, nargs >= 0);
    api_check(L, L->top - L->base >= nargs);

    if (L->status != LUA_YIELD && L->status != LUA_BREAK && (L->status != 0 || L->ci != L->base_ci))
        return resume_error(L, "cannot resume non-suspended coroutine", nargs);

    L->nCcalls = from ? from->nCcalls : 0;
    if (L->nCcalls >= LUAI_MAXCCALLS)
        return resume_error(L, "C stack overflow", nargs);

    L->baseCcalls = ++L->nCcalls;
    L->isactive = true;
    L->resumer = from;

    luaC_threadbarrier(L);

    return LUA_OK;
}

// Luwu try expressions: defined with the rest of the catch below
static bool catchinsuspendedtry(lua_State* L, int status, CallInfo* handler, int nCcalls);

// Continues a coroutine from the handler catchinsuspendedtry resumed a frame at
static void resume_aftertry(lua_State* L, void* ud)
{
    resume_continue(L);
}

// Finishes a resume. With `keeprecord`, an error that leaves the coroutine stays recorded (coroutine.wrap raises it
// again); otherwise it's formatted, like every error a pcall in the coroutine catches.
static int resume_finish(lua_State* L, int status, int oldnCcalls, bool keeprecord)
{
    while (status != LUA_OK)
    {
        CallInfo* ch = resume_findhandler(L);

        // Luwu try expressions: a protected range in a suspended frame above the handler catches the error first
        if (catchinsuspendedtry(L, status, ch, oldnCcalls))
        {
            status = runprotectedrecorded(L, resume_aftertry, NULL);
            continue;
        }

        if (!ch)
            break;

        // Luwu structured runtime errors: formatting the error can reallocate the CallInfo array. The handler is found
        // again by its offset.
        ptrdiff_t handler = saveci(L, ch);
        status = finishcaught(L, status, ch);
        ch = restoreci(L, handler);

        // push error object to stack top if it's not already there
        if (status != LUA_ERRRUN)
            luaD_seterrorobj(L, status, L->top);

        if (lua_isyieldable(L) != 0 && L->global->cb.debugprotectederror)
        {
            // a function called by the hook can reallocate the CallInfo array
            ptrdiff_t handler_ci = saveci(L, ch);
            int err = luaD_rawrunprotected(L, calldebugprotectederror, NULL);
            ch = restoreci(L, handler_ci);

            if (err != LUA_OK) // an error in the debug hook is an error in error handling
            {
                status = LUA_ERRERR;
                ch->errfunc = 0;
                luaD_seterrorobj(L, status, L->top);
            }
            else if (L->status == LUA_BREAK) // debug hook is only allowed to break
            {
                status = LUA_OK;
                break;
            }
        }

        // restore the baseline we established in resume_start
        L->baseCcalls = oldnCcalls;

        L->status = cast_byte(status);
        status = runprotectedrecorded(L, resume_handle, ch);
    }

    // C call count base was set to an incremented value of C call count in resume, so we decrement here
    L->nCcalls = oldnCcalls - 1;

    // make execution context non-yieldable as we are leaving the resume
    L->baseCcalls = L->nCcalls;

    L->isactive = false;
    L->resumer = NULL;

    if (status != LUA_OK)
    {
        if (keeprecord && status == LUA_ERRRUN)
            luaR_recordagain(L);
        if (!keeprecord || !luaG_iserrorrecord(L, L->top - 1))
            status = luaD_finisherror(L, status);

        L->status = cast_byte(status);
        luaD_seterrorobj(L, status, L->top);
        L->ci->top = L->top;
    }
    else if (L->status == LUA_OK)
    {
        expandstacklimit(L, L->top);
    }

    if (L->statechangecb)
        L->statechangecb(L, L->status);

    return L->status;
}

static int resumewith(lua_State* L, lua_State* from, int nargs, bool keeprecord)
{
    if (int starterror = resume_start(L, from, nargs))
        return starterror;

    int oldnCcalls = L->nCcalls;
    ResumeUnwindGuard guard(L);

    int status = runprotectedrecorded(L, resume, L->top - nargs);

    return guard.finish(resume_finish(L, status, oldnCcalls, keeprecord));
}

int lua_resume(lua_State* L, lua_State* from, int nargs)
{
    return resumewith(L, from, nargs, false);
}

int luaD_resumerecorded(lua_State* L, lua_State* from, int nargs)
{
    return resumewith(L, from, nargs, true);
}

int lua_resumeerror(lua_State* L, lua_State* from)
{
    if (int starterror = resume_start(L, from, 1))
        return starterror;

    int oldnCcalls = L->nCcalls;
    ResumeUnwindGuard guard(L);

    int status = LUA_ERRRUN;

    CallInfo* ci = resume_findhandler(L);

    // Luwu try expressions: a protected range around the yield catches the error before a handler below it
    if (catchinsuspendedtry(L, status, ci, oldnCcalls))
    {
        status = runprotectedrecorded(L, resume_aftertry, NULL);
    }
    else if (ci)
    {
        ptrdiff_t handler = saveci(L, ci);
        status = finishcaught(L, status, ci);
        ci = restoreci(L, handler);
        if (status != LUA_ERRRUN)
            luaD_seterrorobj(L, status, L->top);

        L->status = cast_byte(status);
        status = runprotectedrecorded(L, resume_handle, ci);
    }

    return guard.finish(resume_finish(L, status, oldnCcalls, false));
}

int lua_yield(lua_State* L, int nresults)
{
    api_check(L, nresults >= 0);
    api_check(L, nresults <= L->top - L->base);

    if (L->nCcalls > L->baseCcalls)
        luaG_notyieldableerror(L);
    L->base = L->top - nresults; // protect stack slots below
    L->status = LUA_YIELD;
    return -1;
}

int lua_break(lua_State* L)
{
    if (L->nCcalls > L->baseCcalls)
        luaG_raisewithvalues(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_NOTYIELDABLE, 0, NULL, 0, luaG_errortext(L, "attempt to break across metamethod/C-call boundary"));
    L->status = LUA_BREAK;
    return -1;
}

int lua_isyieldable(lua_State* L)
{
    return (L->nCcalls <= L->baseCcalls);
}

/*
** Luwu try expressions: an error raised in a function's protected range resumes the function at the range's handler.
** Errors unwind the C stack to a catch, so the catch has to be where execution can continue: each luau_execute run.
** A `pcall` deeper on the C stack catches its callee's errors first, and a run with no range around the error rethrows
** to the catch below it.
*/

// What a run restores when it resumes at a handler
struct TryRun
{
    unsigned short nCcalls;
    unsigned short baseCcalls;
    bool isactive;
};

// The first frame of the run that owns the Lua frame ci: the frame a C caller entered (flagged LUA_CALLINFO_RETURN), or
// the lowest Lua frame above a C one
static CallInfo* runstart(lua_State* L, CallInfo* ci)
{
    while (!(ci->flags & LUA_CALLINFO_RETURN) && ci - 1 > L->base_ci && isLua(ci - 1))
        ci--;
    return ci;
}

// The frames the catching run owns: the topmost Lua frames whose first frame is flagged LUA_CALLINFO_TRYRUN. A run
// flags its first frame when it starts and clears the flag when it rethrows. Frames above the catching run's belong to
// runs that rethrew or to a run that hasn't started yet. A run resuming a coroutine starts at the coroutine's top frame,
// and searching down to its first frame on every resume would cost time linear in the stack depth. The search happens
// here instead, when an error reaches the catch.
static bool findrunframes(lua_State* L, CallInfo** start, CallInfo** last)
{
    CallInfo* ci = L->ci;
    while (ci > L->base_ci)
    {
        if (!isLua(ci))
        {
            ci--;
            continue;
        }

        CallInfo* first = runstart(L, ci);
        if (first->flags & LUA_CALLINFO_TRYRUN)
        {
            *start = first;
            *last = ci;
            return true;
        }

        ci = first - 1;
    }

    return false;
}

// The innermost protected range around the instruction `ci` is at that catches the error on top of the stack
static const LuauTryRange* findtryrange(lua_State* L, CallInfo* ci)
{
    const Proto* p = clvalue(ci->func)->l.p;
    if (!p->tryranges)
        return NULL;

    uint32_t pc = uint32_t(pcRel(ci->savedpc, p));
    for (int i = 0; i < p->sizetryranges; i++)
    {
        const LuauTryRange& range = p->tryranges[i];
        bool catches = pc >= range.startpc && pc < range.endpc && (!(range.flags & LBC_TRYRANGE_FAILURESONLY) || luaR_raisedfailure(L, L->top - 1));
        if (catches)
            return &range;
    }
    return NULL;
}

// Puts the error and the `Err` for it in the handler's registers and resumes ci at the range's handler. A frame running
// native code keeps running native code because the run's next luau_execute enters it at the handler.
static void resumeintry(lua_State* L, CallInfo* ci, const LuauTryRange& range, const TryRun& run)
{
    bool recorded = replacerecord(L);

    TValue error;
    setobj(L, &error, L->top - 1);

    // made while the frames that raised the error are still there
    Object* err = NULL;
    if (range.flags & LBC_TRYRANGE_NEEDSERR)
    {
        TValue notes[LUWU_MAXTRYNOTES];
        int numnotes = luaG_savepassedtries(L, L->ci, ci, &range, &error, notes);
        err = luaR_newcaughterr(L, &error, luaG_levelsdownto(L, ci, int(range.handlerpc)), notes, numnotes, LUWU_CATCHER_NONE);
    }

    // the `Err` keeps what the error's object doesn't have
    if (recorded)
        luaG_clearerrorrecord(L->global);

    StkId target = ci->base + range.target;
    luaF_close(L, target);
    L->ci = ci;
    L->base = ci->base;

    // recording an error can raise the limit of the frame that catches it
    StkId framelimit = ci->base + clvalue(ci->func)->stacksize;
    if (ci->top > framelimit)
    {
        ci->top = framelimit;
    }
    L->top = ci->top;

    // the rest of the range's registers can be half written, and the GC is about to traverse them
    for (StkId reg = target + 1; reg < L->top; reg++)
        setnilvalue(reg);

    setobj2s(L, target, &error);
    if (err)
        setobjectvalue(L, target + 1, err);

    ci->savedpc = clvalue(ci->func)->l.p->code + range.handlerpc;

    // a frame that yielded in a generic `for` continues at the handler instead of finishing the loop instruction
    ci->flags &= ~LUA_CALLINFO_OPYIELD;

    L->nCcalls = run.nCcalls;
    L->baseCcalls = run.baseCcalls;
    L->isactive = run.isactive;
    restore_stack_limit(L);
}

// Resumes at the handler of the innermost range around the error, when one of the run's frames has one
static bool catchintry(lua_State* L, const TryRun& run, int status)
{
    // runtime errors only: running out of memory, or an error while handling one, isn't something to recover from here
    if (status != LUA_ERRRUN)
        return false;

    CallInfo* start = NULL;
    CallInfo* last = NULL;
    if (!findrunframes(L, &start, &last))
        return false;

    for (CallInfo* ci = last; ci >= start; ci--)
    {
        const LuauTryRange* range = findtryrange(L, ci);
        if (range)
        {
            resumeintry(L, ci, *range, run);
            return true;
        }
    }

    // the catch below this run skips its frames once the flag is gone
    start->flags &= ~LUA_CALLINFO_TRYRUN;
    return false;
}

// Resumes a suspended coroutine frame at the handler of the innermost range around the error, when that frame is above
// the handler resume_findhandler found. After a resume, only the coroutine's top run is on the C stack. The frames below
// it continue from resume_continue, where no catch in luaD_executetry can see their errors. The frames of runs whose
// catch rethrew have no range that catches the error. Searching them again finds nothing.
static bool catchinsuspendedtry(lua_State* L, int status, CallInfo* handler, int nCcalls)
{
    if (status != LUA_ERRRUN)
        return false;

    CallInfo* floor = handler ? handler : L->base_ci;
    for (CallInfo* ci = L->ci; ci > floor; ci--)
    {
        if (!isLua(ci))
            continue;

        const LuauTryRange* range = findtryrange(L, ci);
        if (range)
        {
            // resume_start made the coroutine yieldable at nCcalls
            TryRun run = {(unsigned short)nCcalls, (unsigned short)nCcalls, true};
            resumeintry(L, ci, *range, run);

            // lua_resumeerror raises into a coroutine that's still marked as yielded
            L->status = LUA_OK;
            return true;
        }
    }

    return false;
}

#if LUA_USE_LONGJMP
struct TryExecute
{
    void (*execute)(lua_State* L);
};

static void runexecute(lua_State* L, void* ud)
{
    static_cast<TryExecute*>(ud)->execute(L);
}
#endif

void luaD_executetry(lua_State* L, void (*execute)(lua_State* L))
{
    // A run a C caller entered starts at its first frame. A run resuming a coroutine finds the flag its first run set.
    if (L->ci->flags & LUA_CALLINFO_RETURN)
        L->ci->flags |= LUA_CALLINFO_TRYRUN;

    TryRun run = {L->nCcalls, L->baseCcalls, L->isactive};

    for (;;)
    {
        int raised = LUA_OK;

#if LUA_USE_LONGJMP
        TryExecute ud = {execute};
        int status = luaD_rawrunprotectedrecorded(L, runexecute, &ud);
        if (status == 0)
            raised = L->status;
        else if (!catchintry(L, run, status))
            luaD_throw(L, status);
        else
            continue;
#else
        try
        {
            execute(L);
            raised = L->status;
        }
        catch (lua_exception& e)
        {
            if (e.getThread() != L || !catchintry(L, run, e.getStatus()))
                throw;
            continue;
        }
#endif

        if (LUAU_LIKELY(raised != SCHEDULED_RAISE))
            return;

        // an error from lua_raise reaches the handler without a C++ exception, or leaves this run as it came
        L->status = LUA_OK;
        if (!catchintry(L, run, LUA_ERRRUN))
        {
            L->status = SCHEDULED_RAISE;
            return;
        }
    }
}

// Restores the frame of a protected call when a host's exception, such as a Rust panic, unwinds through it. The host can
// catch the exception and keep using the state. Shrinking the CallInfo array after a stack overflow can throw. It's left
// to the next error that luaD_pcall catches.
struct PcallUnwindGuard
{
    lua_State* L;
    ptrdiff_t oldtop;
    ptrdiff_t oldci;
    unsigned short oldnCcalls;
    unsigned short oldbaseCcalls;
    int oldsandboxboundary;
    bool oldactive;
    bool returned = false;

    PcallUnwindGuard(lua_State* L, ptrdiff_t oldtop)
        : L(L)
        , oldtop(oldtop)
        , oldci(saveci(L, L->ci))
        , oldnCcalls(L->nCcalls)
        , oldbaseCcalls(L->baseCcalls)
        , oldsandboxboundary(L->sandboxboundary)
        , oldactive(L->isactive)
    {
    }

    int finish(int status)
    {
        returned = true;
        return status;
    }

    ~PcallUnwindGuard()
    {
        if (returned)
            return;

        L->isactive = oldactive;
        L->nCcalls = oldnCcalls;
        L->baseCcalls = oldbaseCcalls;
        L->sandboxboundary = oldsandboxboundary;

        StkId top = restorestack(L, oldtop);
        luaF_close(L, top);
        L->top = top;
        L->ci = restoreci(L, oldci);
        L->base = L->ci->base;
    }
};

static int runpcall(lua_State* L, Pfunc func, void* u, ptrdiff_t old_top, ptrdiff_t ef)
{
    unsigned short oldnCcalls = L->nCcalls;
    unsigned short oldbaseCcalls = L->baseCcalls;
    int oldsandboxboundary = L->sandboxboundary;
    ptrdiff_t old_ci = saveci(L, L->ci);
    bool oldactive = L->isactive;
    int status = runprotectedrecorded(L, func, u);
    if (status != 0)
    {
        status = finishcaught(L, status, restoreci(L, old_ci));
        int errstatus = status;

        // push error object to stack top if it's not already there
        if (status != LUA_ERRRUN)
            luaD_seterrorobj(L, status, L->top);

        // an error occurred, check if we have a protected error callback
        if (lua_isyieldable(L) != 0 && L->global->cb.debugprotectederror)
        {
            // restore nCcalls and baseCcalls before calling the callback which may rely on the proper value to have been restored
            L->nCcalls = oldnCcalls;
            L->baseCcalls = oldbaseCcalls;

            int err = luaD_rawrunprotected(L, calldebugprotectederror, NULL);

            if (err != LUA_OK) // an error in the debug hook is an error in error handling
            {
                status = errstatus = LUA_ERRERR;
                ef = 0;
            }
            else if (L->status == LUA_BREAK) // debug hook is only allowed to break
            {
                if (!oldactive)
                    L->isactive = false;
                return 0;
            }
        }

        // call user-defined error function (used in xpcall)
        if (ef)
        {

            // if errfunc fails, we fail with "error in error handling" or "not enough memory"
            Pfunc errfunc = selecterrfunc(L, restoreci(L, old_ci), oldnCcalls <= oldbaseCcalls);
            int err = luaD_rawrunprotected(L, errfunc, restorestack(L, ef));

            // in general we preserve the status, except for cases when the error handler fails
            // out of memory is treated specially because it's common for it to be cascading, in which case we preserve the code
            if (err == 0)
                errstatus = LUA_ERRRUN;
            else if (status == LUA_ERRMEM && err == LUA_ERRMEM)
                errstatus = LUA_ERRMEM;
            else
                errstatus = status = LUA_ERRERR;
        }

        // since the call failed with an error, we might have to reset the 'active' thread state
        if (!oldactive)
            L->isactive = false;

        L->nCcalls = oldnCcalls;
        L->baseCcalls = oldbaseCcalls;
        L->sandboxboundary = oldsandboxboundary;

        StkId oldtop = restorestack(L, old_top);
        luaF_close(L, oldtop); // close eventual pending closures
        luaD_seterrorobj(L, errstatus, oldtop);
        L->ci = restoreci(L, old_ci);
        L->base = L->ci->base;
        restore_stack_limit(L);
    }
    return status;
}

int luaD_pcall(lua_State* L, Pfunc func, void* u, ptrdiff_t old_top, ptrdiff_t ef)
{
    PcallUnwindGuard guard(L, old_top);
    return guard.finish(runpcall(L, func, u, old_top, ef));
}

static int runpcallmulti(lua_State* L, Pfunc func, void* u, ptrdiff_t old_top, ptrdiff_t ef)
{
    LUAU_ASSERT(FFlag::LuwuPcallMulti);
    unsigned short oldnCcalls = L->nCcalls;
    unsigned short oldbaseCcalls = L->baseCcalls;
    int oldsandboxboundary = L->sandboxboundary;
    ptrdiff_t old_ci = saveci(L, L->ci);
    bool oldactive = L->isactive;
    int status = runprotected(L, func, u);
    if (status != 0)
    {
        int errstatus = status;
        int num_err_results = 1;

        if (status == LUA_ERRRUN && luaE_catcher(restoreci(L, old_ci)) != LUWU_CATCHER_NONE)
            savecaught(L, restoreci(L, old_ci));

        // push error object to stack top if it's not already there
        if (status != LUA_ERRRUN)
            luaD_seterrorobj(L, status, L->top);

        // an error occurred, check if we have a protected error callback
        if (lua_isyieldable(L) != 0 && L->global->cb.debugprotectederror)
        {
            // restore nCcalls and baseCcalls before calling the callback which may rely on the proper value to have been restored
            L->nCcalls = oldnCcalls;
            L->baseCcalls = oldbaseCcalls;

            int err = luaD_rawrunprotected(L, calldebugprotectederror, NULL);

            if (err != LUA_OK) // an error in the debug hook is an error in error handling
            {
                status = errstatus = LUA_ERRERR;
                ef = 0;
            }
            else if (L->status == LUA_BREAK) // debug hook is only allowed to break
            {
                if (!oldactive)
                    L->isactive = false;
                return 0;
            }
        }

        // call user-defined error function (used in xpcall)
        if (ef)
        {

            ptrdiff_t err_func_start = savestack(L, L->top - 1);

            // if errfunc fails, we fail with "error in error handling" or "not enough memory"
            int err = luaD_rawrunprotected(L, callerrfunc_multi, restorestack(L, ef));

            if (err == 0)
                num_err_results = cast_int(L->top - restorestack(L, err_func_start));
            else
                num_err_results = 1;

            // in general we preserve the status, except for cases when the error handler fails
            // out of memory is treated specially because it's common for it to be cascading, in which case we preserve the code
            if (err == 0)
                errstatus = LUA_ERRRUN;
            else if (status == LUA_ERRMEM && err == LUA_ERRMEM)
                errstatus = LUA_ERRMEM;
            else
                errstatus = status = LUA_ERRERR;
        }

        // since the call failed with an error, we might have to reset the 'active' thread state
        if (!oldactive)
            L->isactive = false;

        L->nCcalls = oldnCcalls;
        L->baseCcalls = oldbaseCcalls;
        L->sandboxboundary = oldsandboxboundary;

        StkId oldtop = restorestack(L, old_top);
        luaF_close(L, oldtop); // close eventual pending closures
        luaD_seterrorobj_multi(L, errstatus, oldtop, num_err_results);
        L->ci = restoreci(L, old_ci);
        L->base = L->ci->base;
        restore_stack_limit(L);
    }
    return status;
}

int luaD_pcall_multi(lua_State* L, Pfunc func, void* u, ptrdiff_t old_top, ptrdiff_t ef)
{
    PcallUnwindGuard guard(L, old_top);
    return guard.finish(runpcallmulti(L, func, u, old_top, ef));
}
