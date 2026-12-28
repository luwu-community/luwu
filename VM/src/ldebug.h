// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lstate.h"

#define pcRel(pc, p) ((pc) && (pc) != (p)->code ? cast_to(int, (pc) - (p)->code) - 1 : 0)

#define luaG_typeerror(L, o, opname) luaG_typeerrorL(L, o, opname)
#define luaG_forerror(L, o, what) luaG_forerrorL(L, o, what)
#define luaG_runerror(L, fmt, ...) luaG_runerrorL(L, fmt, ##__VA_ARGS__)

#define LUA_MEMERRMSG "not enough memory"
#define LUA_ERRERRMSG "error in error handling"

LUAI_FUNC l_noret luaG_typeerrorL(lua_State* L, const TValue* o, const char* opname);
LUAI_FUNC l_noret luaG_forerrorL(lua_State* L, const TValue* o, const char* what);
LUAI_FUNC l_noret luaG_concaterror(lua_State* L, StkId p1, StkId p2);
LUAI_FUNC l_noret luaG_aritherror(lua_State* L, const TValue* p1, const TValue* p2, TMS op);
LUAI_FUNC l_noret luaG_noreflectederror(lua_State* L, const TValue* p1, const TValue* p2, TMS op);
LUAI_FUNC l_noret luaG_ordererror(lua_State* L, const TValue* p1, const TValue* p2, TMS op);
LUAI_FUNC l_noret luaG_indexerror(lua_State* L, const TValue* p1, const TValue* p2);
LUAI_FUNC l_noret luaG_indexerroratlua(lua_State* L, const TValue* p1, const TValue* p2);
// Luwu Classes (rfcs/classes): raises `msg` at the nearest Lua frame, for an error a C function raises on behalf of the
// Lua code that called it
LUAI_FUNC l_noret luaG_runerroratlua(lua_State* L, const char* msg);
LUAI_FUNC l_noret luaG_methoderror(lua_State* L, const TValue* p1, const TString* p2);
LUAI_FUNC l_noret luaG_missingmembererror(lua_State* L, const TValue* p1, const TValue* p2);
// Luwu Classes (rfcs/classes): luaG_missingmembererror for a missing `key` of `classdef`, read on one of its objects
// when `onobject` is set and on the class otherwise
LUAI_FUNC l_noret luaG_classmembererror(lua_State* L, const LuauClass* classdef, bool onobject, const TString* key);
LUAI_FUNC l_noret luaG_instancefieldonclasserror(lua_State* L, const TValue* p1, const TValue* p2);
LUAI_FUNC l_noret luaG_positionalerror(lua_State* L, const LuauClass* classdef, int position);
// Luwu Destructuring (rfcs/destructuring.md): LOP_GLOBDESTRUCTURE's error. `source` is an encoded GlobSource.
LUAI_FUNC l_noret luaG_globdestructureerror(lua_State* L, const TValue* value, const TString* source);
LUAI_FUNC l_noret luaG_readonlyerror(lua_State* L);
LUAI_FUNC l_noret luaG_privateaccesserror(lua_State* L, const TValue* p2, const TString* className);
LUAI_FUNC l_noret luaG_constassignerror(lua_State* L, const TValue* p2, const TString* className);
LUAI_FUNC l_noret luaG_blockedinitaccesserror(lua_State* L, const TString* className);
LUAI_FUNC l_noret luaG_constassignnotselferror(lua_State* L, const TValue* p2, const TString* className);
LUAI_FUNC l_noret luaG_privateconstructorerror(lua_State* L, const TString* className);
// Luwu Traits (rfcs/classes/traits.md): a class method (`function f(Self)`) called with something other than its class as `Self`
LUAI_FUNC l_noret luaG_classmethoderror(lua_State* L, const TValue* self, const LuauClass* expected, const TString* methodName);
LUAI_FUNC l_noret luaG_selfclasserror(lua_State* L, const TValue* self, const LuauClass* expected, const TString* methodName, bool selfCall);

LUAI_FUNC LUA_PRINTF_ATTR(2, 3) l_noret luaG_runerrorL(lua_State* L, const char* fmt, ...);
LUAI_FUNC void luaG_pusherror(lua_State* L, const char* error);

LUAI_FUNC void luaG_breakpoint(lua_State* L, Proto* p, int line, bool enable);
LUAI_FUNC bool luaG_onbreak(lua_State* L);

LUAI_FUNC int luaG_getline(Proto* p, int pc);

// Luwu shadow frames: one level of the call stack as Lua code sees it. A function that was inlined into its caller or replaced by a
// tail call has a level but no CallInfo.
typedef struct StackFrame
{
    CallInfo* ci;
    int site;       // index in the proto's inlinesites, or -1 when the function wasn't inlined
    int calleesite; // the site of the inlined call this frame is waiting on, or -1
    bool elided;    // the function that a tail call replaced with the one ci runs (ci->tailp)
} StackFrame;

LUAI_FUNC bool luaG_getframe(lua_State* L, int level, StackFrame* frame);
// Moves to the caller of `frame`. Returns false at the end of the stack.
LUAI_FUNC bool luaG_callerframe(lua_State* L, StackFrame* frame);
// lua_getinfo for a frame
LUAI_FUNC void luaG_getframeinfo(lua_State* L, const StackFrame* frame, const char* what, lua_Debug* ar);

LUAI_FUNC int luaG_isnative(lua_State* L, int level);
LUAI_FUNC int luaG_hasnative(lua_State* L, int level);
