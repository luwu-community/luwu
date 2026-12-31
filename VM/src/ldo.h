// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lobject.h"
#include "lstate.h"
#include "luaconf.h"
#include "ldebug.h"
#include "lfunc.h"

// returns target stack for 'n' extra elements to reallocate
// if possible, stack size growth factor is 2x
#define getgrownstacksize(L, n) ((n) <= L->stacksize ? 2 * L->stacksize : L->stacksize + (n))
#define stacklimitreached(L, n) ((char*)L->stack_last - (char*)L->top <= (n) * (int)sizeof(TValue))

#define luaD_checkstackfornewci(L, n) \
    if (stacklimitreached(L, (n))) \
        luaD_reallocstack(L, getgrownstacksize(L, (n)), 1); \
    else \
        condhardstacktests(luaD_reallocstack(L, L->stacksize - EXTRA_STACK, 1));

#define luaD_checkstack(L, n) \
    if (stacklimitreached(L, (n))) \
        luaD_growstack(L, n); \
    else \
        condhardstacktests(luaD_reallocstack(L, L->stacksize - EXTRA_STACK, 0));

#define incr_top(L) \
    { \
        luaD_checkstack(L, 1); \
        L->top++; \
    }

#define savestack(L, p) check_exp((p) >= L->stack && (p) <= L->stack + L->stacksize, (char*)(p) - (char*)L->stack)
#define restorestack(L, n) check_exp((n) >= 0 && (size_t)(n) <= sizeof(TValue) * L->stacksize, (TValue*)((char*)L->stack + (n)))

#define expandstacklimit(L, p) \
    { \
        LUAU_ASSERT((p) <= (L)->stack_last); \
        if ((L)->ci->top < (p)) \
            (L)->ci->top = (p); \
    }

#define incr_ci(L) ((L->ci == L->end_ci) ? luaD_growCI(L) : (condhardstacktests(luaD_reallocCI(L, L->size_ci)), ++L->ci))

#define saveci(L, p) check_exp((p) >= L->base_ci && (p) <= L->base_ci + L->size_ci, (char*)(p) - (char*)L->base_ci)
#define restoreci(L, n) check_exp((n) >= 0 && (size_t)(n) <= sizeof(CallInfo) * L->size_ci, (CallInfo*)((char*)L->base_ci + (n)))

#define isyielded(L) ((L)->status == LUA_YIELD || (L)->status == LUA_BREAK || (L)->status == SCHEDULED_REENTRY)

// results from luaD_precall
#define PCRLUA 0   // initiated a call to a Lua function
#define PCRC 1     // did a call to a C function
#define PCRYIELD 2 // C function yielded

// return value for a yielded C call
#define C_CALL_YIELD -1

// return value for a C call that raises the value on top of the stack (lua_raise)
#define C_CALL_RAISE -2

// luaD_call can 'yield' into an immediate reentry
// reentry will remove extra call frames from C call stack and continue execution
// this lua_State::status code is internal and should not be used by users
#define SCHEDULED_REENTRY 0x7f

// the lua_State::status from when a C function has returned C_CALL_RAISE to when the error on top of the stack is handled
// the frames in between return as they do for a yield. No user code runs while this is the status
#define SCHEDULED_RAISE 0x7e

// how a coroutine ended, as told to the callbacks that coroutine.finally registered on it
enum FinallyResult
{
    Finished = 0,
    Error = 1,
    Cancelled = 2,
};

// type of protected functions, to be ran by `runprotected'
typedef void (*Pfunc)(lua_State* L, void* ud);

LUAI_FUNC CallInfo* luaD_growCI(lua_State* L);

LUAI_FUNC bool luaD_performcally(lua_State* L, StkId func, int nresults);
// luaD_callint leaves an error from lua_raise for its caller, a function that luaD_pcall runs. The others throw it.
LUAI_FUNC void luaD_callint(lua_State* L, StkId func, int nresults, bool forreentry);
LUAI_FUNC void luaD_call(lua_State* L, StkId func, int nresults);
LUAI_FUNC void luaD_callny(lua_State* L, StkId func, int nresults);
LUAI_FUNC void luaD_interruptny(lua_State* L);
LUAI_FUNC void luaD_interruptaftercatch(lua_State* L);
LUAI_FUNC int luaD_pcall(lua_State* L, Pfunc func, void* u, ptrdiff_t oldtop, ptrdiff_t ef);
// Luwu try expressions: runs the interpreter, resuming at a protected range's handler when an error is raised in one
LUAI_FUNC void luaD_executetry(lua_State* L, void (*execute)(lua_State* L));
LUAI_FUNC int luaD_pcall_multi(lua_State* L, Pfunc func, void* u, ptrdiff_t oldtop, ptrdiff_t ef);
LUAI_FUNC void luaD_reallocCI(lua_State* L, int newsize);
LUAI_FUNC void luaD_reallocstack(lua_State* L, int newsize, int fornewci);
LUAI_FUNC void luaD_growstack(lua_State* L, int n);
LUAI_FUNC void luaD_checkCstack(lua_State* L);
// calls the interrupt callback, if one is set, and keeps the running frame's size
LUAI_FUNC void luaD_callinterrupt(lua_State* L);
LUAI_FUNC void luaD_seterrorobj(lua_State* L, int errcode, StkId oldtop);
LUAI_FUNC void luaD_seterrorobj_multi(lua_State* L, int errcode, StkId oldtop, int num_err_results);

LUAI_FUNC int luaD_pcallyieldable(lua_State* L, int nargs, int nresults, int errfunc);

LUAI_FUNC void luaD_preparefinalizestate(lua_State* L, lua_State* co, FinallyResult finresult);
LUAI_FUNC void luaD_preparefinalize(lua_State* L, lua_State* co, FinallyResult finresult);
LUAI_FUNC int luaD_runfinalizers(lua_State* L, bool returnstatus);
LUAI_FUNC int luaD_finalizererror(lua_State* L);

LUAI_FUNC l_noret luaD_throw(lua_State* L, int errcode);
LUAI_FUNC int luaD_rawrunprotected(lua_State* L, Pfunc f, void* ud);
// Luwu structured runtime errors: luaD_rawrunprotected, except that a recorded error stays recorded, its sentinel on top
// of the stack, for a catch that decides what it becomes (`try`, coroutine.wrap). Callers that discard the error, like
// the GC's resizes and lua_checkstack, use it too. They can run while coroutine.wrap holds a record, and their error
// mustn't end it.
LUAI_FUNC int luaD_rawrunprotectedrecorded(lua_State* L, Pfunc f, void* ud);
// Luwu structured runtime errors: what a catch that gives errors to Luwu code as values does with the error on top of
// the stack after a protected call failed with `status`: a recorded error becomes its message. Returns the status to
// report.
LUAI_FUNC int luaD_finisherror(lua_State* L, int status);
// Luwu try expressions: makes the error that ended the coroutine remember its traceback, for when it's raised again after
// coroutine.resume gave it to Luwu code
LUAI_FUNC void luaD_savedeath(lua_State* co);
// Luwu structured runtime errors: lua_resume for coroutine.wrap, which raises a coroutine's error again; a recorded error
// stays recorded
LUAI_FUNC int luaD_resumerecorded(lua_State* L, lua_State* from, int nargs);

// Luwu: calls the C function of `ccl` on the arguments from L->base to L->top. A data function gets its closure's data
// and argument count without the call through luaF_calldatacfunction.
LUAU_FORCEINLINE int luaD_callcfunction(lua_State* L, Closure* ccl)
{
    if (ccl->c.f == luaF_calldatacfunction)
        return ccl->fatc.df(L, ccl->fatc.data, int(L->top - L->base));
    return ccl->c.f(L);
}

// Records an error that a C function or a continuation returned. `n` is its result.
LUAU_FORCEINLINE void luaD_checkraised(lua_State* L, int n)
{
    if (n == C_CALL_RAISE)
        L->status = SCHEDULED_RAISE;
}
