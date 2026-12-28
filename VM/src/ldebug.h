// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lstate.h"

#define pcRel(pc, p) ((pc) && (pc) != (p)->code ? cast_to(int, (pc) - (p)->code) - 1 : 0)

#define luaG_typeerror(L, o, opname) luaG_typeerrorL(L, o, opname)
#define luaG_forerror(L, o, what) luaG_forerrorL(L, o, what)
#define luaG_runerror(L, fmt, ...) luaG_runerrorL(L, fmt, ##__VA_ARGS__)

#define LUA_MEMERRMSG "not enough memory"

// Luwu structured runtime errors: which code a raised error's position names
enum LuwuErrorAt
{
    // the running function, when it's Luwu code, as luaG_runerror does
    LUWU_ERRORAT_RUNNING,
    // the nearest Luwu code, for a C function that raises on behalf of the code that called it
    LUWU_ERRORAT_NEARESTLUA,
    // the caller, when it's Luwu code, as luaL_error does (luaL_where(L, 1))
    LUWU_ERRORAT_CALLER,
};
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
LUAI_FUNC l_noret luaG_runerroratlua(lua_State* L, LuwuRuntimeKind kind, const char* msg);
LUAI_FUNC l_noret luaG_methoderror(lua_State* L, const TValue* p1, const TString* p2);
LUAI_FUNC l_noret luaG_missingmembererror(lua_State* L, const TValue* p1, const TValue* p2);
// Luwu Classes (rfcs/classes): luaG_missingmembererror for a missing `key` of `classdef`, read on one of its objects
// when `onobject` is set and on the class otherwise
LUAI_FUNC l_noret luaG_classmembererror(lua_State* L, const LuauClass* classdef, bool onobject, const TString* key);
LUAI_FUNC l_noret luaG_instancefieldonclasserror(lua_State* L, const TValue* p1, const TValue* p2);
LUAI_FUNC l_noret luaG_positionalerror(lua_State* L, const LuauClass* classdef, int position, bool onvalue);
// Luwu Destructuring (rfcs/destructuring.md): LOP_GLOBDESTRUCTURE's error. `source` is an encoded GlobSource.
LUAI_FUNC l_noret luaG_globdestructureerror(lua_State* L, const TValue* value, const TString* source);
// Luwu structured runtime errors: `target` is the readonly table, when the raise site has it
LUAI_FUNC l_noret luaG_readonlyerror(lua_State* L, const TValue* target = NULL);
LUAI_FUNC l_noret luaG_privateaccesserror(lua_State* L, const TValue* p2, const TString* className);
LUAI_FUNC l_noret luaG_constassignerror(lua_State* L, const TValue* object, const TValue* key);
LUAI_FUNC l_noret luaG_blockedinitaccesserror(lua_State* L, const LuauClass* classdef);
LUAI_FUNC l_noret luaG_constassignnotselferror(lua_State* L, const TValue* object, const TValue* key);
// Luwu structured runtime errors: the errors the VM and the base libraries raise as variants of `Error`
LUAI_FUNC l_noret luaG_invalidkeyerror(lua_State* L, const TValue* indexed, const TValue* key);
LUAI_FUNC l_noret luaG_stackoverflowerror(lua_State* L, bool cstack);
LUAI_FUNC l_noret luaG_notyieldableerror(lua_State* L);
LUAI_FUNC l_noret luaG_argumenterror(lua_State* L, int narg, const char* fname, const char* extramsg);
LUAI_FUNC l_noret luaG_invalidtypeerror(lua_State* L, int narg, const char* fname, const char* tname);
LUAI_FUNC l_noret luaG_assertionerror(lua_State* L, const TValue* message);
LUAI_FUNC l_noret luaG_privateconstructorerror(lua_State* L, const TString* className);
// Luwu Traits (rfcs/classes/traits.md): a class method (`function f(Self)`) called with something other than its class as `Self`
LUAI_FUNC l_noret luaG_classmethoderror(lua_State* L, const TValue* self, const LuauClass* expected, const TString* methodName);
LUAI_FUNC l_noret luaG_selfclasserror(lua_State* L, const TValue* self, const LuauClass* expected, const TString* methodName, bool selfCall);

LUAI_FUNC LUA_PRINTF_ATTR(2, 3) l_noret luaG_runerrorL(lua_State* L, const char* fmt, ...);

// Luwu structured runtime errors: raises an `Error.Runtime` of `kind` from a C function, positioned like luaL_error
// (luaL_where(L, 1)). `fmt` takes lua_pushvfstring's specifiers.
LUAI_FUNC l_noret luaG_runerrorcallerv(lua_State* L, LuwuRuntimeKind kind, const char* fmt, va_list args);
// Luwu structured runtime errors: raises error variant `variant` with `subkind` (LuwuErrorRecord), at the position `at`
// picks. `context` points to the fields of its context, or is NULL when it has none. The `count` values at `own` are
// the ones the variant holds besides them.
LUAI_FUNC l_noret luaG_raiseerror(
    lua_State* L,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    LuwuErrorAt at,
    const TValue* context,
    const TValue* own,
    int count
);
// Luwu structured runtime errors: luaG_raiseerror for an error that Luau raises too, which `pcall` returns as a string
LUAI_FUNC l_noret luaG_raiseluauerror(
    lua_State* L,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    LuwuErrorAt at,
    const TValue* context,
    const TValue* own,
    int count
);
// Luwu structured runtime errors: pushes the name of the Luwu function at call level `level` (lua_getinfo's levels), or
// nil when it has none. A class's function has the class in front: `Account:withdraw` for a method, `Account.open` for a
// static function, and `Account` for `__init`.
LUAI_FUNC void luaG_pushlevelname(lua_State* L, int level);
// Luwu structured runtime errors: whether `value` is the sentinel thrown for the recorded error
// Raises the value on top of the stack for call level `level`: an `Err` made from it has the line of that level's
// function. Level 1 is the function that called the running C function. Return its result from the C function.
LUAI_FUNC int luaG_raiseatlevel(lua_State* L, int level);
LUAI_FUNC bool luaG_iserrorrecord(lua_State* L, const TValue* value);
// Luwu structured runtime errors: replaces the recorded error's sentinel at `slot`, the top of the stack, with its
// variant, or with its message when the record is `stringified`, and clears the record. Returns LUA_ERRRUN, or the
// status of an error raised while making either one (LUA_ERRMEM or LUA_ERRERR), whose message then takes the slot.
LUAI_FUNC int luaG_replaceerrorrecord(lua_State* L, StkId slot);
LUAI_FUNC void luaG_clearerrorrecord(global_State* g);
// Luwu structured runtime errors: adds the calling Luwu code's position (luaL_where(L, 1)) in front of the recorded
// error's message, for coroutine.wrap raising a coroutine's error again
LUAI_FUNC void luaG_prefixerrorrecord(lua_State* L);
LUAI_FUNC void luaG_pusherror(lua_State* L, const char* error);

LUAI_FUNC void luaG_breakpoint(lua_State* L, Proto* p, int line, bool enable);
LUAI_FUNC bool luaG_onbreak(lua_State* L);

LUAI_FUNC int luaG_getline(Proto* p, int pc);
// Luwu try expressions: a saved frame is a value holding the frame's function (a C closure or a Luau function's
// Proto). The value's `extra` holds the frame's current line, or `~line` for a frame that a tail call put in place of its
// caller's. Only the collector and the functions below read one.

// How many levels of the stack a traceback shows from the error down to the function whose code is at `pc` in the proto that
// `ci` runs. An inlined function and a function that a tail call replaced each have a level and no CallInfo.
LUAI_FUNC int luaG_levelsdownto(lua_State* L, CallInfo* ci, int pc);
// How many frames of a stack `levels` deep are saved: all of them, or the LUWU_MAXSAVEDFRAMES that lua_debugtrace shows
// of a deeper stack
#define LUWU_MAXSAVEDFRAMES 20
LUAI_FUNC int luaG_savedframecount(int levels);
// Saves luaG_savedframecount(levels) of the `levels` frames from call level `first` down to `frames`
LUAI_FUNC void luaG_saveframes(lua_State* L, int first, int levels, TValue* frames);
// Saves what luaG_saveframes would for a stack that has the `callers` frames from call level `first` down below the
// `levels` frames that `saved` was saved from
LUAI_FUNC void luaG_addsavedframes(
    lua_State* L,
    const TValue* saved,
    int levels,
    int first,
    int callers,
    TValue* frames
);
// Saves the innermost frame that isn't a C function's to `frame`, or nil without one. Gives its line, or 0.
LUAI_FUNC int luaG_saveraisingframe(lua_State* L, TValue* frame);
// A traceback has a line for each `try` that the error passed, after the lines of the frames. A note is what is saved for
// one: a saved frame of the function with the `try` that also has a LuwuTryNote.
enum LuwuTryNote
{
    // the error is a failure, but no arm takes it
    LUWU_TRYNOTE_FAILURE,
    // the error is a misuse or a defect
    LUWU_TRYNOTE_BUG,
    // an arm takes the error, but the error implements `Error.Uncatchable`
    LUWU_TRYNOTE_UNCATCHABLE,
    LUWU_TRYNOTE__COUNT,
};

// How many notes a traceback gets
#define LUWU_MAXTRYNOTES 10

// Saves a note for the `try` in the Luau frame `ci`. Its line is that of the instruction at `pc`.
LUAI_FUNC void luaG_savetrynote(lua_State* L, CallInfo* ci, int pc, LuwuTryNote kind, TValue* note);
// Saves a note for each `try` that the error raised in the frame `raising` passes on its way to `range` in the frame
// `catcher`, or to the bottom of the stack with neither. They're innermost first. Gives how many there are, up to
// LUWU_MAXTRYNOTES.
LUAI_FUNC int luaG_savepassedtries(
    lua_State* L,
    CallInfo* raising,
    CallInfo* catcher,
    const LuauTryRange* range,
    TValue* notes
);
// The `Err` with the first raise of the error that the frame `ci` raises again, or NULL when `ci` does no such thing
LUAI_FUNC const LuauObject* luaG_errraisedagain(lua_State* L, CallInfo* ci);
// The functions below write to `buf` after the `offset` characters in it, and give the new number of characters.
// The frames of the first raise of `err`, an `Err` from luaG_errraisedagain
LUAI_FUNC size_t luaG_firstraisetrace(const LuauObject* err, char* buf, size_t bufsize, size_t offset);
// A line for each `try` that an error passed: the ones `err` has notes for, then the ones around the frame `raising`. With
// both NULL it's the error that the coroutine `L` died from, and nothing for any other coroutine.
LUAI_FUNC size_t luaG_passedtriestrace(
    lua_State* L,
    const LuauObject* err,
    CallInfo* raising,
    char* buf,
    size_t bufsize,
    size_t offset
);
// Whether two notes write the same line
LUAI_FUNC bool luaG_equaltrynotes(const TValue* a, const TValue* b);
// The trace lua_debugtrace writes, for the frames luaG_saveframes saved with the same `levels`, then the notes
LUAI_FUNC TString* luaG_savedtraceback(lua_State* L, const TValue* frames, int levels, const TValue* notes, int numnotes);
// `traceback` with the frames from luaG_saveframes and the notes after it. `traceback` can be NULL.
LUAI_FUNC TString* luaG_addtotraceback(
    lua_State* L,
    const TString* traceback,
    const TValue* frames,
    int levels,
    const TValue* notes,
    int numnotes
);
// The name of the module a frame luaG_saveraisingframe saved is in, or NULL
LUAI_FUNC TString* luaG_savedmodule(lua_State* L, const TValue* frame);
// The module name that errors show for the chunk named `source`
LUAI_FUNC TString* luaG_chunkmodule(lua_State* L, const TString* source);

// The number of stack levels that level walks can see: the frames above the sandbox boundary
inline int luaG_visiblelevels(lua_State* L)
{
    int visible = int(L->ci - L->base_ci) - L->sandboxboundary;
    return visible > 0 ? visible : 0;
}

// The frame at `level`, or NULL past the sandbox boundary. Every API that takes a stack level finds its frame here.
inline CallInfo* luaG_levelci(lua_State* L, int level)
{
    if (unsigned(level) >= unsigned(luaG_visiblelevels(L)))
        return NULL;

    return L->ci - level;
}

// One level of the call stack as Lua code sees it. A function inlined at runtime has a level but shares its caller's CallInfo.
typedef struct StackFrame
{
    CallInfo* ci;
    int site;       // index in the proto's inlinesites, or -1 when the frame is the function that ci called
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
