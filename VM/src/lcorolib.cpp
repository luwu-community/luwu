// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lualib.h"

#include "ldebug.h"
#include "ldo.h"
#include "lstate.h"
#include "lvm.h"

#define CO_STATUS_ERROR -1
#define CO_STATUS_BREAK -2
#define CO_STATUS_FINALIZE -3

static const char* const statnames[] = {"running", "suspended", "normal", "dead", "dead"}; // dead appears twice for LUA_COERR and LUA_COFIN

static int costatus(lua_State* L)
{
    lua_State* co = lua_tothread(L, 1);
    luaL_argexpected(L, co, 1, "thread");
    lua_pushstring(L, statnames[lua_costatus(L, co)]);
    return 1;
}

// A finished coroutine whose results don't fit drops them: resuming it again would call the last one
static l_noret resultserror(lua_State* L, lua_State* co, int nres)
{
    if (co->status == LUA_OK)
        lua_settop(co, 0);
    luaG_raisetoolarge(L, LUWU_ERRORAT_CALLER, nres, luaG_errortext(L, "too many results to resume"));
}

// Resumes `co` with `narg` arguments. With `keeprecord` (coroutine.wrap), an error recorded in the coroutine stays
// recorded for the caller to raise again (luaD_resumerecorded).
static int auxresume(lua_State* L, lua_State* co, int narg, bool keeprecord)
{
    // error handling for edge cases
    if (co->status != LUA_YIELD)
    {
        int status = lua_costatus(L, co);
        if (status != LUA_COSUS)
        {
            lua_pushfstring(L, "cannot resume %s coroutine", statnames[status]);
            return CO_STATUS_ERROR;
        }
    }

    if (narg)
    {
        if (!lua_checkstack(co, narg))
            luaG_raisetoolarge(L, LUWU_ERRORAT_CALLER, narg, luaG_errortext(L, "too many arguments to resume"));
        lua_xmove(L, co, narg);
    }
    else
    {
        // coroutine might be completely full already
        if ((co->top - co->base) > LUAI_MAXCSTACK)
            luaG_raisetoolarge(L, LUWU_ERRORAT_CALLER, double(co->top - co->base), luaG_errortext(L, "too many arguments to resume"));
    }

    co->singlestep = L->singlestep;

    int status = keeprecord ? luaD_resumerecorded(co, L, narg) : lua_resume(co, L, narg);
    if (!keeprecord)
        luaD_savedeath(co);

    // the statuses differ when the resume failed before the coroutine ran: the callbacks wait until it ends
    if (status != LUA_YIELD && status != LUA_BREAK && status == co->status && co->finalizers)
    {
        // Luwu structured runtime errors: coroutine.wrap raises a new error instead of running the callbacks. The old
        // error's sentinel is removed here to keep coroutine.close from returning it.
        if (lua_gettop(co) && luaG_iserrorrecord(co, co->top - 1))
            setnilvalue(co->top - 1);
        return CO_STATUS_FINALIZE;
    }

    if (status == 0 || status == LUA_YIELD)
    {
        int nres = cast_int(co->top - co->base);
        if (nres)
        {
            // +1 accounts for true/false status in resumefinish. Luwu: from upstream's LuauCoroResumeSpace (0.750), a host
            // can leave the resuming thread with fewer than LUA_MINSTACK free slots, so a few results are checked too.
            int count = nres + 1;
            if ((count > LUA_MINSTACK || stacklimitreached(L, count)) && !lua_checkstack(L, count))
                resultserror(L, co, nres);
            lua_xmove(co, L, nres); // move yielded values
        }
        return nres;
    }
    else if (status == LUA_BREAK)
    {
        return CO_STATUS_BREAK;
    }
    else
    {
        lua_xmove(co, L, 1); // move error message

        // Luwu structured runtime errors: the coroutine keeps a copy of its error for coroutine.close, which only a
        // coroutine the wrapped function shared could reach. The sentinel mustn't escape, so that copy goes.
        if (lua_gettop(co) && luaG_iserrorrecord(co, co->top - 1))
            setnilvalue(co->top - 1);
        return CO_STATUS_ERROR;
    }
}

static int interruptThread(lua_State* L, lua_State* co)
{
    // notify the debugger that the thread was suspended
    if (L->global->cb.debuginterrupt)
        luau_callhook(L, L->global->cb.debuginterrupt, co);

    return lua_break(L);
}

static int auxresumecont(lua_State* L, lua_State* co)
{
    if (co->status != LUA_YIELD && co->finalizers)
        return CO_STATUS_FINALIZE;

    if (co->status == 0 || co->status == LUA_YIELD)
    {
        int nres = cast_int(co->top - co->base);
        if (!lua_checkstack(L, nres + 1))
            resultserror(L, co, nres);
        lua_xmove(co, L, nres); // move yielded values
        return nres;
    }
    else
    {
        lua_rawcheckstack(L, 2);
        lua_xmove(co, L, 1); // move error message
        return CO_STATUS_ERROR;
    }
}

static int coresumefinish(lua_State* L, lua_State* co, int r)
{
    if (r == CO_STATUS_FINALIZE)
    {
        luaD_preparefinalize(L, co, co->status == LUA_OK ? FinallyResult::Finished : FinallyResult::Error);
        return luaD_runfinalizers(L, /* returnstatus */ true);
    }

    if (r < 0)
    {
        lua_pushboolean(L, 0);
        lua_insert(L, -2);
        return 2; // return false + error message
    }
    else
    {
        lua_pushboolean(L, 1);
        lua_insert(L, -(r + 1));
        return r + 1; // return true + `resume' returns
    }
}

static int coresumey(lua_State* L)
{
    lua_State* co = lua_tothread(L, 1);
    luaL_argexpected(L, co, 1, "thread");
    int narg = cast_int(L->top - L->base) - 1;
    int r = auxresume(L, co, narg, false);

    if (r == CO_STATUS_BREAK)
        return interruptThread(L, co);

    if (r == CO_STATUS_ERROR)
        luaD_interruptaftercatch(L);

    return coresumefinish(L, co, r);
}

// Continues coroutine.resume and coroutine.close after a coroutine.finally callback that yielded
static int finalizecont(lua_State* L, int status)
{
    if (status != LUA_OK)
        return luaD_finalizererror(L);

    return luaD_runfinalizers(L, /* returnstatus */ true);
}

static int coresumecont(lua_State* L, int status)
{
    // only the thread is on the stack until the callbacks start
    if (status != LUA_OK || lua_gettop(L) != 1)
        return finalizecont(L, status);

    lua_State* co = lua_tothread(L, 1);
    luaL_argexpected(L, co, 1, "thread");

    // if coroutine still hasn't yielded after the break, break current thread again
    if (co->status == LUA_BREAK)
        return interruptThread(L, co);

    luaD_savedeath(co);
    int r = auxresumecont(L, co);

    return coresumefinish(L, co, r);
}

static int auxwrapfinish(lua_State* L, lua_State* co, int r)
{
    if (r == CO_STATUS_FINALIZE)
    {
        co->finalizers = NULL;
        // drop the results of a finished coroutine: resuming it again would call the last one
        if (co->status == LUA_OK)
            lua_settop(co, 0);
        // TODO: replace with Error.InvalidOperation in try-expressions
        luaL_error(L, "cannot run finalizers from a wrapped coroutine");
    }

    if (r < 0)
    {
        if (lua_isstring(L, -1))
        {                     // error object is a string?
            luaL_where(L, 1); // add extra info
            lua_insert(L, -2);
            lua_concat(L, 2);
        }
        else if (luaG_iserrorrecord(L, L->top - 1))
        {
            // Luwu structured runtime errors: the error stays recorded, and its message gets the same position
            luaG_prefixerrorrecord(L);
        }
        return lua_raise(L); // propagate error
    }
    return r;
}

static int auxwrapy(lua_State* L)
{
    lua_State* co = lua_tothread(L, lua_upvalueindex(1));
    int narg = cast_int(L->top - L->base);
    int r = auxresume(L, co, narg, true);

    if (r == CO_STATUS_BREAK)
        return interruptThread(L, co);

    return auxwrapfinish(L, co, r);
}

static int auxwrapcont(lua_State* L, int status)
{
    lua_State* co = lua_tothread(L, lua_upvalueindex(1));

    // if coroutine still hasn't yielded after the break, break current thread again
    if (co->status == LUA_BREAK)
        return interruptThread(L, co);

    int r = auxresumecont(L, co);

    return auxwrapfinish(L, co, r);
}

static int cocreate(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_State* NL = lua_newthread(L);
    lua_xpush(L, NL, 1); // push function on top of NL
    return 1;
}

static int cowrap(lua_State* L)
{
    cocreate(L);

    lua_pushcclosurek(L, auxwrapy, NULL, 1, auxwrapcont);
    return 1;
}

static int coyield(lua_State* L)
{
    int nres = cast_int(L->top - L->base);
    return lua_yield(L, nres);
}

static int corunning(lua_State* L)
{
    if (lua_pushthread(L))
        lua_pushnil(L); // main thread is not a coroutine
    return 1;
}

static int coyieldable(lua_State* L)
{
    lua_pushboolean(L, lua_isyieldable(L));
    return 1;
}

static int coclose(lua_State* L)
{
    lua_State* co = lua_tothread(L, 1);
    luaL_argexpected(L, co, 1, "thread");

    int status = lua_costatus(L, co);
    if (status != LUA_COFIN && status != LUA_COERR && status != LUA_COSUS)
        luaG_raiseabout(
            L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDSTATE, L->base,
            luaG_errortext(L, "cannot close %s coroutine", statnames[status])
        );

    if (co->status == LUA_OK || co->status == LUA_YIELD)
    {
        if (co->finalizers)
        {
            lua_settop(L, 1);
            luaD_preparefinalizestate(L, co, FinallyResult::Cancelled);
            lua_resetthread(co); // can be reused immediately
            return luaD_runfinalizers(L, /* returnstatus */ true);
        }

        lua_pushboolean(L, true);
        lua_resetthread(co);
        return 1;
    }
    else
    {
        lua_pushboolean(L, false);

        if (co->status == LUA_ERRMEM)
            lua_pushstring(L, LUA_MEMERRMSG);
        else if (co->status == LUA_ERRERR)
            lua_pushstring(L, LUA_ERRERRMSG);
        else if (lua_gettop(co))
            lua_xmove(co, L, 1); // move error message

        lua_resetthread(co);
        return 2;
    }
}

// coroutine.finally(co, callback)
static int cofinally(lua_State* L)
{
    lua_State* co = lua_tothread(L, 1);
    luaL_argexpected(L, co, 1, "thread");

    // callback can be any callable object
    if (lua_isnoneornil(L, 2))
    {
        // TODO: replace with Error.InvalidValue in try-expressions
        luaL_error(L, "missing argument #%d", 2);
    }

    lua_addfinalizer(L, co, 2);
    return 0;
}

static const luaL_Reg co_funcs[] = {
    {"create", cocreate},
    {"running", corunning},
    {"status", costatus},
    {"wrap", cowrap},
    {"yield", coyield},
    {"isyieldable", coyieldable},
    {"finally", cofinally},
    {NULL, NULL},
};

int luaopen_coroutine(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    luaL_register(L, LUA_COLIBNAME, co_funcs);

    lua_pushcclosurek(L, coresumey, "resume", 0, coresumecont);
    lua_setfield(L, -2, "resume");

    lua_pushcclosurek(L, coclose, "close", 0, finalizecont);
    lua_setfield(L, -2, "close");

    return 1;
}
