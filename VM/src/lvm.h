// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lobject.h"
#include "ltm.h"

#define tostring(L, o) ((ttype(o) == LUA_TSTRING) || (luaV_tostring(L, o)))

#define tonumber(o, n) (ttype(o) == LUA_TNUMBER || (((o) = luaV_tonumber(o, n)) != NULL))

#define equalobj(L, o1, o2) (ttype(o1) == ttype(o2) && luaV_equalval(L, o1, o2))

LUAI_FUNC int luaV_strcmp(const TString* ls, const TString* rs);
LUAI_FUNC int luaV_lessthan(lua_State* L, const TValue* l, const TValue* r);
LUAI_FUNC int luaV_lessequal(lua_State* L, const TValue* l, const TValue* r);
LUAI_FUNC int luaV_equalval(lua_State* L, const TValue* t1, const TValue* t2);

template<TMS op>
void luaV_doarithimpl(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);

LUAI_FUNC void luaV_dolen(lua_State* L, StkId ra, const TValue* rb);
LUAI_FUNC const TValue* luaV_tonumber(const TValue* obj, TValue* n);
LUAI_FUNC const LUA_VECTOR_TYPE* luaV_tovector(const TValue* obj);
LUAI_FUNC int luaV_tostring(lua_State* L, StkId obj);
LUAI_FUNC void luaV_gettable(lua_State* L, const TValue* t, TValue* key, StkId val);
// Luwu Classes (rfcs/classes): luaV_gettable with private members read on behalf of `accessor`
// (NULL: native code) instead of the running frame's closure.
LUAI_FUNC void luaV_gettablefor(lua_State* L, const TValue* t, TValue* key, StkId val, const Closure* accessor);
// Luwu Destructuring (rfcs/destructuring.md): LOP_GETPOSITIONAL's work, element `position` (from 0) of a positional pattern
LUAI_FUNC void luaV_getpositional(lua_State* L, const TValue* t, int position, StkId val);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): LOP_SETPOSITIONAL's work,
// writing position `position` (from 0) of the object `t`
LUAI_FUNC void luaV_setpositional(lua_State* L, const TValue* t, int position, StkId val);
LUAI_FUNC void luaV_settable(lua_State* L, const TValue* t, TValue* key, StkId val);
// Luwu bundles: `t[key]` and `t[key] = val` for the bundle key holding the `n` values at `values`, building the bundle
// only for a metamethod, a table that isn't plain, or a new key
LUAI_FUNC void luaV_gettablebundle(lua_State* L, StkId t, StkId values, int n, StkId val);
LUAI_FUNC void luaV_settablebundle(lua_State* L, StkId t, StkId values, int n, StkId val);
LUAI_FUNC void luaV_concat(lua_State* L, int total, int last);
LUAI_FUNC void luaV_getimport(lua_State* L, LuaTable* env, TValue* k, StkId res, uint32_t id, bool propagatenil);
LUAI_FUNC void luaV_prepareFORN(lua_State* L, StkId plimit, StkId pstep, StkId pinit);
LUAI_FUNC void luaV_callTM(lua_State* L, int nparams, int res);
// Prepares a call on a value that isn't a function: its `__call` metamethod, or a class's constructor. Returns how many
// slots the arguments moved up.
LUAI_FUNC int luaV_tryfuncTM(lua_State* L, StkId func, StkId argtop);
// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): LOP_PRESIZETABLE's work, for the interpreter and native code
LUAI_FUNC void luaV_presizetable(lua_State* L, LuaTable* t, const TValue* rb, int form);
// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): LOP_PUSH's and LOP_POP's work, for the interpreter and native
// code. luaV_push reads `count` values from `values`, all at or below L->top.
LUAI_FUNC void luaV_push(lua_State* L, StkId container, StkId values, int count);
LUAI_FUNC void luaV_pop(lua_State* L, StkId ra, StkId container);

// Luwu ok operators: whether `v` is ok, which may call its `__ok`
LUAI_FUNC int luaV_isok(lua_State* L, const TValue* v);
LUAI_FUNC void luau_execute(lua_State* L);
LUAI_FUNC void luau_finishop(lua_State* L);
LUAI_FUNC int luau_precall(lua_State* L, struct lua_TValue* func, int nresults);
LUAI_FUNC void luau_poscall(lua_State* L, StkId first);
LUAI_FUNC void luau_callhook(lua_State* L, lua_Hook hook, void* userdata);
