// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lstate.h"

#define pcRel(pc, p) ((pc) && (pc) != (p)->code ? cast_to(int, (pc) - (p)->code) - 1 : 0)

#define luaG_typeerror(L, o, opname) luaG_typeerrorL(L, o, opname)
#define luaG_forerror(L, o, what) luaG_forerrorL(L, o, what)

#define LUA_MEMERRMSG "not enough memory"

// Luwu structured runtime errors: which code a raised error's position names
enum LuwuErrorAt
{
    // the running function, when it's Luwu code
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
LUAI_FUNC l_noret luaG_methoderror(lua_State* L, const TValue* p1, const TString* p2);
LUAI_FUNC l_noret luaG_missingmembererror(lua_State* L, const TValue* p1, const TValue* p2);
// Luwu Classes (rfcs/classes): luaG_missingmembererror for a missing `key` of `classdef`, read on one of its objects
// when `onobject` is set and on the class otherwise
LUAI_FUNC l_noret luaG_classmembererror(lua_State* L, const Class* classdef, bool onobject, const TString* key);
LUAI_FUNC l_noret luaG_instancefieldonclasserror(lua_State* L, const TValue* p1, const TValue* p2);
LUAI_FUNC l_noret luaG_positionalerror(lua_State* L, const Class* classdef, int position, bool onvalue);
// Luwu Destructuring (rfcs/destructuring.md): LOP_GLOBDESTRUCTURE's error. `source` is an encoded GlobSource.
LUAI_FUNC l_noret luaG_globdestructureerror(lua_State* L, const TValue* value, const TString* source);
// Luwu structured runtime errors: `target` is the readonly table, when the raise site has it
LUAI_FUNC l_noret luaG_readonlyerror(lua_State* L, const TValue* target = NULL);
LUAI_FUNC l_noret luaG_privateaccesserror(lua_State* L, const TValue* p2, const Class* classdef, const Class* accessor);
// Luwu Tags (rfcs/tags.md): luaG_privateaccesserror for a member of the tag `tag`
// `accessor` is the function that tried to read `p2`
LUAI_FUNC l_noret luaG_privatetagaccesserror(
    lua_State* L,
    const TValue* p2,
    const TValue* tag,
    const Closure* accessor
);
LUAI_FUNC l_noret luaG_constassignerror(lua_State* L, const TValue* object, const TValue* key);
LUAI_FUNC l_noret luaG_blockedinitaccesserror(lua_State* L, const Class* classdef);
// Luwu Classes (rfcs/classes): what `class.isinstance` raises for a second argument that isn't a class
LUAI_FUNC l_noret luaG_isinstanceerror(lua_State* L, const TValue* classvalue);
LUAI_FUNC l_noret luaG_constassignnotselferror(lua_State* L, const TValue* object, const TValue* key);
// Luwu structured runtime errors: the errors the VM and the base libraries raise as variants of `Error`
LUAI_FUNC l_noret luaG_invalidkeyerror(lua_State* L, const TValue* indexed, const TValue* key);
LUAI_FUNC l_noret luaG_stackoverflowerror(lua_State* L, bool cstack);
LUAI_FUNC l_noret luaG_notyieldableerror(lua_State* L);
LUAI_FUNC l_noret luaG_argumenterror(lua_State* L, int narg, const char* fname, const char* extramsg);
LUAI_FUNC l_noret luaG_invalidtypeerror(lua_State* L, int narg, const char* fname, const char* tname);
// Luwu structured runtime errors: the C function `fname` was called without its argument `narg`. Any value would do.
LUAI_FUNC l_noret luaG_missingargumenterror(lua_State* L, int narg, const char* fname);
// Luwu structured runtime errors: `width` bits from bit `field` on aren't all in a number that has `bits` bits
LUAI_FUNC l_noret luaG_bitfielderror(lua_State* L, double field, double width, int bits);
LUAI_FUNC l_noret luaG_assertionerror(lua_State* L, const TValue* message);
// `owner` is the class or tag whose constructor is private, and `name` is its name. `accessor` is the class whose code calls it, or NULL.
LUAI_FUNC l_noret luaG_privateconstructorerror(
    lua_State* L,
    const TValue* owner,
    const TString* name,
    const Class* accessor
);
// Luwu Traits (rfcs/classes/traits.md): a class method (`function f(Self)`) called with something other than its class as `Self`
LUAI_FUNC l_noret luaG_classmethoderror(lua_State* L, const TValue* self, const Class* expected, const TString* methodName);
LUAI_FUNC l_noret luaG_selfclasserror(lua_State* L, const TValue* self, const Class* expected, const TString* methodName, bool selfCall);

// Luwu structured runtime errors: raises an `Error.Runtime` from a C function, positioned like luaL_error
// (luaL_where(L, 1)). `fmt` takes lua_pushvfstring's specifiers.
LUAI_FUNC l_noret luaG_runerrorcallerv(lua_State* L, const char* fmt, va_list args);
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
// Raises `variant` without a message as a failure, whatever blame the variant starts with
LUAI_FUNC l_noret luaG_raisefailure(
    lua_State* L,
    LuwuBuiltinClass variant,
    LuwuErrorAt at,
    const TValue* context
);
// Sets `context` to a context that has only `value`. NULL is no value.
LUAI_FUNC void luaG_setvaluecontext(
    lua_State* L,
    TValue* context,
    const TValue* value
);
// Luwu structured runtime errors: raises `variant` at the caller, from a C function that code calls to raise an error, like
// `unreachable`. `pcall` gets the variant instead of the message.
LUAI_FUNC l_noret luaG_raiseonpurpose(
    lua_State* L,
    LuwuBuiltinClass variant,
    const TValue* context,
    const TValue* own,
    int count
);

// Luwu structured runtime errors: a function or a class doesn't take `count` arguments. `expected` describes the numbers it
// takes.
LUAI_FUNC l_noret luaG_wrongargumentcounterror(
    lua_State* L,
    LuwuErrorAt at,
    int count,
    const char* expected,
    TString* message
);

// Luwu structured runtime errors: the message of an error. `fmt` has printf's specifiers. The function takes no stack slot
// because the stack can be full.
LUAI_FUNC LUA_PRINTF_ATTR(2, 3) TString* luaG_errortext(lua_State* L, const char* fmt, ...);
// Luwu structured runtime errors: the functions below raise an error variant with `message`. The message is also
// the variant's `reason` when it has one. A variant whose blame is a failure is raised as a defect.

// Raises `variant` about `value`. NULL is no value.
LUAI_FUNC l_noret luaG_raiseabout(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const TValue* value,
    TString* message
);
// Raises `variant` about a class or trait
LUAI_FUNC l_noret luaG_raiseaboutclass(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const Class* classdef,
    TString* message
);
// Raises a ContractBroken at the running code: the class or trait `classdef` doesn't meet its requirements
LUAI_FUNC l_noret luaG_contracterror(
    lua_State* L,
    const Class* classdef,
    TString* message
);
// Raises an InvalidValue or an InvalidType: `subject` had to be `expected` and is `value`. NULL is no value.
LUAI_FUNC l_noret luaG_raiseexpected(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const char* subject,
    const char* expected,
    const TValue* value,
    TString* message
);
// Raises an OutOfRange: `value` isn't from `min` to `max`
LUAI_FUNC l_noret luaG_raiseoutofrange(
    lua_State* L,
    LuwuErrorAt at,
    double value,
    double min,
    double max,
    TString* message
);
// Raises an Overflow: `size` is over a limit
LUAI_FUNC l_noret luaG_raisetoolarge(
    lua_State* L,
    LuwuErrorAt at,
    double size,
    TString* message
);
// Raises a MissingMember or a ReadOnly about the member `name` of `target`. A NULL `name` is no name.
LUAI_FUNC l_noret luaG_raisemember(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const TValue* target,
    TString* name,
    TString* message
);
// Raises a MissingMember or a ReadOnly about the member `name` of a class or trait. A NULL `name` is no name.
LUAI_FUNC l_noret luaG_raiseclassmember(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    const Class* classdef,
    TString* name,
    TString* message
);
// Raises a MissingMember at the caller: a lookup of the member `name` in `target` found nothing. `try` catches the error
// because its blame is a failure.
LUAI_FUNC l_noret luaG_raisenotfoundmember(
    lua_State* L,
    const TValue* target,
    TString* name,
    TString* message
);
// Raises a PermissionDenied about `value` at the caller. `try` catches the error because its blame is a failure.
LUAI_FUNC l_noret luaG_raisedenied(
    lua_State* L,
    const TValue* value,
    TString* message
);
// luaG_raisedenied about a class or trait
LUAI_FUNC l_noret luaG_raiseclassdenied(
    lua_State* L,
    const Class* classdef,
    TString* message
);
// Raises a variant that has no value in its context. `own` has the `count` values that the variant's constructor takes.
// `subkind` is the one in LuwuErrorRecord.
LUAI_FUNC l_noret luaG_raisewithvalues(
    lua_State* L,
    LuwuErrorAt at,
    LuwuBuiltinClass variant,
    uint8_t subkind,
    const TValue* own,
    int count,
    TString* message
);
// Raises an InvalidOperation: `left op right` doesn't work. A unary operator has a NULL `right`.
LUAI_FUNC l_noret luaG_raiseoperation(
    lua_State* L,
    LuwuErrorAt at,
    TMS op,
    const TValue* left,
    const TValue* right,
    TString* message
);
// Luwu structured runtime errors: pushes the name of the Luwu function at call level `level` (lua_getinfo's levels), or
// nil when it has none. A class's function has the class in front: `Account:withdraw` for a method, `Account.open` for a
// static function, and `Account` for `__init`.
LUAI_FUNC void luaG_pushlevelname(lua_State* L, int level);
// Raises the value on top of the stack for call level `level`: an `Err` made from it has the line of that level's
// function. Level 1 is the function that called the running C function. Return its result from the C function.
LUAI_FUNC int luaG_raiseatlevel(lua_State* L, int level);
// Luwu structured runtime errors: whether `value` is the sentinel thrown for the recorded error
LUAI_FUNC bool luaG_iserrorrecord(lua_State* L, const TValue* value);
// Luwu structured runtime errors: replaces the recorded error's sentinel at `slot` and clears the record. The slot is the
// top of the stack. It gets the variant of an error that code raised `onpurpose` and the message of any other error.
// Returns LUA_ERRRUN, or the status of an error raised while making either one (LUA_ERRMEM or LUA_ERRERR), whose message
// then takes the slot.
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
// A traceback says in parentheses after a frame's line what the error did there: which `try` it passed, or that the frame
// raised it again. A note is what is saved for one. Its `extra` has the frame's level and a LuwuTryNote. Its value is the
// text of an arm, a LuwuCatcher as a number, or nil.
enum LuwuTryNote : uint8_t
{
    // the error is a failure, but no arm takes it
    LUWU_TRYNOTE_FAILURE,
    // a `try` where no arm tests for the error or takes every failure
    LUWU_TRYNOTE_MISUSE,
    LUWU_TRYNOTE_DEFECT,
    LUWU_TRYNOTE_INTERRUPT,
    // the arm in the note's value matches the error, but doesn't take errors with this blame
    LUWU_TRYNOTE_ARMMISUSE,
    LUWU_TRYNOTE_ARMDEFECT,
    LUWU_TRYNOTE_ARMINTERRUPT,
    LUWU_TRYNOTE_UNREACHABLE,
    // an arm takes the error, but the error implements `Error.Uncatchable`
    LUWU_TRYNOTE_UNCATCHABLE,
    // the frame raises an error again that the LuwuCatcher in the note's value caught
    LUWU_TRYNOTE_RAISEDFAILURE,
    LUWU_TRYNOTE_RAISEDMISUSE,
    LUWU_TRYNOTE_RAISEDDEFECT,
    LUWU_TRYNOTE_RAISEDINTERRUPT,
    LUWU_TRYNOTE__COUNT,
};

// How many notes a traceback gets
#define LUWU_MAXTRYNOTES 10

// Writes a note without a value for the frame at `level`
LUAI_FUNC void luaG_setnote(TValue* note, int level, LuwuTryNote kind);
// Saves a note for each `try` that `error`, raised in the frame `raising`, passes on its way to `range` in the frame
// `catcher`, or to the bottom of the stack with neither. They're innermost first. Gives how many there are, up to
// LUWU_MAXTRYNOTES.
LUAI_FUNC int luaG_savepassedtries(
    lua_State* L,
    CallInfo* raising,
    CallInfo* catcher,
    const LuauTryRange* range,
    const TValue* error,
    TValue* notes
);
// Adds a note at the front of the `numnotes` notes when `pcall` or another function caught the error of `err` and the frame
// at `level` raises it again. Gives the new number of notes.
LUAI_FUNC int luaG_addraisednote(lua_State* L, const Object* err, int level, TValue* notes, int numnotes);
// Adds `added` to the `numnotes` notes of a trace, except the ones it already has. The frame at the level `start` on the stack is at
// `base` in the trace. The notes of the frames above it go to the frame before `base`. Gives the new number of notes, up to
// LUWU_MAXTRYNOTES.
LUAI_FUNC int luaG_mergenotes(
    TValue* notes,
    int numnotes,
    const TValue* added,
    int numadded,
    int start,
    int base
);
// The level of a note
LUAI_FUNC int luaG_notelevel(const TValue* note);
// The `Err` with the first raise of the error that the frame `ci` raises again, or NULL when `ci` does no such thing
LUAI_FUNC const Object* luaG_errraisedagain(lua_State* L, CallInfo* ci);
// Saves the notes for the frames on the stack when the frame `ci` at `level` raises the error of `err` again, and gives how
// many there are
LUAI_FUNC int luaG_savelivenotes(lua_State* L, CallInfo* ci, int level, const Object* err, TValue* notes);
// The level of the first frame that a trace shows after the saved frames of `err`, whose error the frame at `level` raises
// again. It's past the end of the stack when the saved frames have the whole stack.
LUAI_FUNC int luaG_firstaddedlevel(lua_State* L, int level, const Object* err);
// Whether the `levels` saved frames end with the `callers` frames from the level `start` down
LUAI_FUNC bool luaG_endswithframes(lua_State* L, const TValue* saved, int levels, int start, int callers);
// Whether the saved frames of `err` have the frame at `level`
LUAI_FUNC bool luaG_hassavedframe(lua_State* L, const Object* err, int level);
// The functions below write to `buf` after the `offset` characters in it, and give the new number of characters.
// The notes of the frame at `level`
LUAI_FUNC size_t luaG_appendnotes(char* buf, size_t bufsize, size_t offset, const TValue* notes, int numnotes, int level);
// The frames of the first raise of `err`, an `Err` from luaG_errraisedagain. `live` has the notes for the frames on the
// stack. The ones above the level `start` go to the last saved frame.
LUAI_FUNC size_t luaG_firstraisetrace(
    const Object* err,
    const TValue* live,
    int numlive,
    int start,
    char* buf,
    size_t bufsize,
    size_t offset
);
// The trace lua_debugtrace writes, for the frames luaG_saveframes saved with the same `levels`
LUAI_FUNC TString* luaG_savedtraceback(lua_State* L, const TValue* frames, int levels, const TValue* notes, int numnotes);
// `traceback` with the notes in `last` on its last line, then the frames from luaG_saveframes and their notes. It's
// `traceback` itself when it already ends with those. `traceback` can be NULL.
LUAI_FUNC TString* luaG_addtotraceback(
    lua_State* L,
    TString* traceback,
    const TValue* last,
    int numlast,
    const TValue* frames,
    int levels,
    const TValue* notes,
    int numnotes
);
// The name of the module a frame luaG_saveraisingframe saved is in, or NULL
LUAI_FUNC TString* luaG_savedmodule(lua_State* L, const TValue* frame);
// The module name that errors show for the chunk named `source`
LUAI_FUNC TString* luaG_chunkmodule(lua_State* L, const TString* source);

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

LUAI_FUNC int luaG_isnative(lua_State* L, int level);
LUAI_FUNC int luaG_hasnative(lua_State* L, int level);
