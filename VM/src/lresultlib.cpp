// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lualib.h"

#include "lapi.h"
#include "lclass.h"
#include "ldebug.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "linteger.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltag.h"
#include "ltm.h"
#include "ltable.h"
#include "lnumutils.h"
#include "lvm.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

LUAU_FASTFLAG(DebugLuwuTags)

// Luwu try expressions: options, results, and the globals that make them (`Some`, `None`, `Ok`, and `Err`). `Some`, `Ok`,
// and `Err` are builtin classes made with luaR_newbuiltinclass.
//
// An option is a tag made by `Some`, or `none` when it's empty. The global `None` holds the `none` primitive, and an
// empty option allocates nothing. Without DebugLuwuTags, `Some` and `Ok` make objects instead of tags.
//
// The metatable of the `none` type provides `get` and `expect`. Its `__index` runs only when code indexes `none`. No
// other operation on `none` is slower because of it.
//
// A result is a tag made by `Ok` or an object made by `Err`. Tags and `Err` objects hold their value in their first
// field. An `Err` object also has fields for the place its error was raised. A `try` expression fills them in.

static Class* builtinclass(lua_State* L, LuwuBuiltinClass kind)
{
    return L->global->builtinclasses[kind];
}

// The value of a `Some`, `Ok` or `Err`, readable as `value` (`error` for `Err`). Luwu Destructuring
// (rfcs/destructuring.md): `.(a, b)` reads it, and the rest of an `Err`'s fields, by position.
static const uint32_t kPayloadField = LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_POSITIONAL;

// The first field of a `Some`, `Ok` or `Err`
static const int kPayload = 0;
// The flags of an `Err`'s module and traceback. They make every read call luaR_checkobjectread.
static const uint32_t kWrittenOnReadField = kPayloadField | LBC_CLASSMEMBER_UNREADABLE;

// `Err`'s position fields, after its error
static const int kErrModule = 1;
static const int kErrLine = 2;
static const int kErrTraceback = 3;
// The fields of an `Err`. One that `try` made has the members below after them, then its saved frames (luaR_newcaughterr).
static const int kErrFields = 4;

// How the error was raised, as a number: the flags below, and the error record's `subkind`
static const int kErrRaise = 4;
// The record's `source` and `prefix`. Both can be nil. The value of `source` has the record's `line` in `extra`.
static const int kErrSource = 5;
static const int kErrPrefix = 6;
// A table with the record's `opaquetypes` by index, or nil without any
static const int kErrOpaqueTypes = 7;
// The arm that matched the error and skipped it because of its blame, as source text for the traceback, or nil
static const int kErrArm = 8;
// The saved frames and notes. With a finished traceback only the last frame is left, or nil when it isn't known.
static const int kErrFrames = 9;

// `pcall` gets the error's message: the language raised it, and nothing but a `try` raised it again since
static const int kRaiseAsMessage = 1 << 8;
// A `try` whose arms didn't take the error raises it again with this `Err`. Code never gets such an `Err`.
static const int kRaiseByTry = 1 << 9;
// Where the LuwuCatcher that caught the error is
static const int kRaiseCatcherShift = 10;
static const int kRaiseCatcherMask = 7;
// Code raised the error again from a frame that the traceback already has. The frames after it aren't added a second time:
// a loop that raises one error would make the traceback longer each time.
static const int kRaiseRepeated = 1 << 13;

template<LuwuBuiltinClass Kind>
static Object* checkpayload(lua_State* L, const char* method)
{
    return luaR_checknativeself(L, builtinclass(L, Kind), method);
}

// `__init` for `Some` and `Ok`, which hold any value, nil and `none` included. Without an argument they hold nil. The
// slot after the object isn't an argument then: it's stale stack the collector doesn't mark.
static int payloadinit(lua_State* L)
{
    Object* holder = objectvalue(L->base);
    if (lua_gettop(L) < 2)
    {
        setnilvalue(&luaR_members(holder)[kPayload]);
        return 0;
    }

    setobj(L, &luaR_members(holder)[kPayload], L->base + 1);
    luaC_barrier(L, holder, L->base + 1);
    return 0;
}

void luaR_setpayload(lua_State* L, TValue* out, LuwuBuiltinClass kind, const TValue* value)
{
    Class* classdef = builtinclass(L, kind);
    if (!classdef)
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, NULL,
            luaG_errortext(L, "open the result library (luaopen_result) before building an Ok, Err or Some")
        );

    // Luwu Tags (rfcs/tags.md): a `Some` or `Ok` is a tag, which allocates nothing. `value` may be `out`.
    TValue payload = *value;
    int id = luaY_builtinid(L->global, kind);
    if (id >= 0)
    {
        luaY_settag(L, out, id, &payload);
        return;
    }

    // A new object is white, so storing into it needs no barrier
    Object* object = luaR_newobjectuninit(L, classdef);
    TValue* members = luaR_members(object);
    setobj(L, &members[kPayload], &payload);
    for (int i = kPayload + 1; i < int(object->numberofmembers); i++)
        setnilvalue(&members[i]);
    setobjectvalue(L, out, object);
}

struct ErrorVariant;
static const ErrorVariant& variantinfo(LuwuBuiltinClass kind);
// The blame of any value that was raised. One that isn't an `Error` has no blame and is a failure.
static LuwuErrorBlame blameoferror(lua_State* L, const TValue* error);
// The variant that `value` is an object of, or NULL when it isn't one
static const ErrorVariant* variantof(lua_State* L, const TValue* value);
static int blameoffsetof(lua_State* L, const TValue* value);

// The slot of trait `Error`'s scoped field `name` in `value`, or NULL when `value` isn't an `Error`
static TValue* errorfield(lua_State* L, const TValue* value, const char* name)
{
    Class* error = L->global->errortrait;
    if (!error || !ttisobject(value))
        return NULL;
    return luaR_scopedobjectfield(L, objectvalue(value), error, luaS_new(L, name));
}

// Writes where the error `value` was first raised, unless that's written already. `module` can be NULL and `line` 0.
static void setfirstraise(lua_State* L, const TValue* value, TString* module, int line)
{
    TValue* modulefield = errorfield(L, value, "module");
    if (!modulefield || !ttisnil(modulefield))
        return;

    if (module)
    {
        setsvalue(L, modulefield, module);
        luaC_barrier(L, objectvalue(value), modulefield);
    }
    if (line > 0)
        setnvalue(errorfield(L, value, "line"), line);
}

void luaR_writefirstraise(lua_State* L, const TValue* value)
{
    const TValue* module = errorfield(L, value, "module");
    if (!module || !ttisnil(module))
        return;

    TValue frame;
    int line = luaG_saveraisingframe(L, &frame);
    setfirstraise(L, value, luaG_savedmodule(L, &frame), line);
}

// An `Err` with room for `nummembers` members. The caller has to fill every member before anything runs the collector.
static Object* newerr(lua_State* L, uint32_t nummembers, uint8_t storagekind)
{
    Class* classdef = builtinclass(L, LUWU_BUILTIN_ERR);
    LUAU_ASSERT(classdef->fieldcount == uint32_t(kErrFields) && nummembers >= uint32_t(kErrFields));
    Object* object = luaM_newgco(L, Object, luaR_objectsize(nummembers), L->activememcat);
    luaC_init(L, object, LUA_TOBJECT);
    object->storagekind = storagekind;
    object->lclass = classdef;
    object->numberofmembers = nummembers;
    return object;
}

// The `Err` whose `raise` runs in the frame `ci`, or NULL. It's the C function's first argument (raiseerr).
static Object* raisederr(CallInfo* ci)
{
    return (ci->flags & LUA_CALLINFO_RAISEERR) ? objectvalue(ci->base) : NULL;
}

// The flags and subkind in an `Err`, 0 for one that code made
static int raiseflags(const Object* err)
{
    return int(err->numberofmembers) >= kErrFrames ? int(nvalue(&luaR_members(err)[kErrRaise])) : 0;
}

LuwuCatcher luaR_catcher(const Object* err)
{
    return LuwuCatcher((raiseflags(err) >> kRaiseCatcherShift) & kRaiseCatcherMask);
}

bool luaR_raisedbytry(CallInfo* ci)
{
    const Object* raised = raisederr(ci);
    return raised && (raiseflags(raised) & kRaiseByTry);
}

// Whether an `Err` says where its error was raised. One that code made with only an error doesn't.
static bool hasorigin(const Object* err)
{
    const TValue* members = luaR_members(err);
    return !ttisnil(&members[kErrModule]) || !ttisnil(&members[kErrLine]) || !ttisnil(&members[kErrTraceback]);
}

Object* luaR_firsterr(lua_State* L, CallInfo* ci, const TValue* error)
{
    Object* raised = raisederr(ci);
    if (raised && hasorigin(raised))
        return raised;
    if (!error)
        return NULL;

    const TValue* caught = errorfield(L, error, "caught");
    return caught && ttisobject(caught) ? objectvalue(caught) : NULL;
}

// Makes the `Err` that raising `error` again finds. Does nothing for a value that isn't an `Error`.
static void setcaught(lua_State* L, const TValue* error, Object* err)
{
    TValue* caught = errorfield(L, error, "caught");
    if (!caught)
        return;

    setobjectvalue(L, caught, err);
    luaC_barrier(L, objectvalue(error), caught);
}

// Where the notes of an `Err` with saved frames start. The count is nil for one that's finished.
static int firstnote(const Object* err)
{
    return kErrFrames + luaG_savedframecount(int(nvalue(&luaR_members(err)[kErrTraceback])));
}

// A traceback this long gets no more notes. It keeps a loop that raises one error again and again from making it grow.
static const size_t kTracebackLimit = 4096;

// A copy of `first` that holds `error`. Its traceback also has the `callers` frames from the level `start` down, unless it
// ends with them already, and the `numlive` notes for the frames on the stack. Doesn't run the collector.
static Object* copyerr(
    lua_State* L,
    const Object* first,
    const TValue* error,
    int start,
    int callers,
    const TValue* live,
    int numlive
)
{
    const TValue* old = luaR_members(first);
    bool saved = first->storagekind == LUAR_STORAGE_SAVEDFRAMES;

    TValue notes[LUWU_MAXTRYNOTES];
    int numnotes = 0;
    int levels = 0;
    int added = 0;
    TValue frames[LUWU_MAXSAVEDFRAMES];
    TValue traceback;
    setobj(L, &traceback, &old[kErrTraceback]);
    if (saved)
    {
        for (int i = firstnote(first); i < int(first->numberofmembers); i++)
            notes[numnotes++] = old[i];

        levels = int(nvalue(&traceback));
        added = luaG_endswithframes(L, &old[kErrFrames], levels, start, callers) ? 0 : callers;
        numnotes = luaG_mergenotes(notes, numnotes, live, numlive, start, levels + added - callers);
        setnvalue(&traceback, levels + added);
    }
    else
    {
        TString* text = ttisstring(&traceback) ? tsvalue(&traceback) : NULL;
        const TValue* last = luaR_firsttrace(first).last;
        if (last)
        {
            setobj(L, &frames[0], last);
        }
        else
        {
            setnilvalue(&frames[0]);
        }

        if (!text || text->len < kTracebackLimit)
        {
            TValue onlast[LUWU_MAXTRYNOTES];
            int numlast = 0;
            for (int i = 0; i < numlive; i++)
            {
                bool abovestart = luaG_notelevel(&live[i]) < start;
                if (abovestart)
                    numlast = luaG_mergenotes(onlast, numlast, &live[i], 1, start, 0);
                else
                    numnotes = luaG_mergenotes(notes, numnotes, &live[i], 1, start, 0);
            }

            TValue callerframes[LUWU_MAXSAVEDFRAMES];
            luaG_saveframes(L, start, callers, callerframes);
            text = luaG_addtotraceback(L, text, onlast, numlast, callerframes, callers, notes, numnotes);
            if (text->len > 0)
                setsvalue(L, &traceback, text);
            if (callers > 0)
                setobj(L, &frames[0], &callerframes[luaG_savedframecount(callers) - 1]);
        }
        // the text has the notes
        numnotes = 0;
    }

    int numframes = saved ? luaG_savedframecount(levels + added) : 1;
    Object* object = newerr(L, uint32_t(kErrFrames + numframes + numnotes), first->storagekind);
    TValue* members = luaR_members(object);
    // Storing into a new object needs no barrier because it's white
    int existing = int(first->numberofmembers);
    for (int i = 0; i < kErrFrames; i++)
    {
        if (i < existing)
        {
            setobj(L, &members[i], &old[i]);
        }
        else
        {
            setnilvalue(&members[i]);
        }
    }
    setnvalue(&members[kErrRaise], raiseflags(first) & (kRaiseByTry - 1));
    setnilvalue(&members[kErrArm]);
    if (saved)
    {
        luaG_addsavedframes(L, &old[kErrFrames], levels, start, added, &members[kErrFrames]);
    }
    else
    {
        setobj(L, &members[kErrFrames], &frames[0]);
    }
    for (int i = 0; i < numnotes; i++)
        setobj(L, &members[kErrFrames + numframes + i], &notes[i]);
    setobj(L, &members[kPayload], error);
    setobj(L, &members[kErrTraceback], &traceback);
    return object;
}

// Writes what the current error record has and the variant made from it doesn't to `members`, the members of a new `Err`
static void saverecord(lua_State* L, TValue* members)
{
    for (int i = kErrSource; i < kErrFrames; i++)
        setnilvalue(&members[i]);
    setnvalue(&members[kErrRaise], 0);

    const LuwuErrorRecord& record = L->global->errorrecord;
    if (!record.active || record.onpurpose)
        return;

    setnvalue(&members[kErrRaise], record.subkind | kRaiseAsMessage);
    if (record.source)
    {
        setsvalue(L, &members[kErrSource], record.source);
        members[kErrSource].extra[0] = record.line;
    }
    if (record.prefix)
        setsvalue(L, &members[kErrPrefix], record.prefix);

    for (int i = 0; i < LUWU_ERROR_MAXFIELDS; i++)
    {
        if (!record.opaquetypes[i])
            continue;
        if (ttisnil(&members[kErrOpaqueTypes]))
            sethvalue(L, &members[kErrOpaqueTypes], luaH_new(L, LUWU_ERROR_MAXFIELDS, 0));
        LuaTable* types = hvalue(&members[kErrOpaqueTypes]);
        TValue* type = luaH_setnum(L, types, i + 1);
        setsvalue(L, type, record.opaquetypes[i]);
        luaC_barriert(L, types, type);
    }
}

Object* luaR_newcaughterr(
    lua_State* L,
    const TValue* error,
    int levels,
    const TValue* notes,
    int numnotes,
    LuwuCatcher catcher
)
{
    if (!builtinclass(L, LUWU_BUILTIN_ERR))
        return NULL;

    if (const Object* first = luaR_firsterr(L, L->ci, error))
    {
        bool raisedbytry = luaR_raisedbytry(L->ci);
        TValue live[LUWU_MAXTRYNOTES];
        for (int i = 0; i < numnotes; i++)
            live[i] = notes[i];
        numnotes = luaG_addraisednote(L, first, 1, live, numnotes);

        int start = luaG_firstaddedlevel(L, 0, first);
        int callers = levels > start ? levels - start : 0;
        // at level 1 the running function raises an error that another one caught
        bool repeated = raisedbytry ? (raiseflags(first) & kRaiseRepeated) != 0 : start == 1 && luaG_hassavedframe(L, first, start);
        if (repeated)
        {
            callers = 0;
            numnotes = 0;
        }
        Object* object = copyerr(L, first, error, start, callers, live, numnotes);
        // `pcall` gets the object when code raises an error that it caught
        int flags = raisedbytry ? raiseflags(object) : 0;
        if (repeated)
            flags |= kRaiseRepeated;
        setnvalue(&luaR_members(object)[kErrRaise], flags | (catcher << kRaiseCatcherShift));
        setcaught(L, error, object);
        return object;
    }

    int numframes = luaG_savedframecount(levels);
    Object* object = newerr(L, uint32_t(kErrFrames + numframes + numnotes), LUAR_STORAGE_SAVEDFRAMES);

    // Until luaR_writeerrorigin runs, `traceback` holds the number of frames. `module` holds the raising frame unless the
    // error already stores the module of its first raise.
    TValue* members = luaR_members(object);
    setobj(L, &members[kPayload], error);
    const TValue* module = errorfield(L, error, "module");
    if (module && ttisstring(module))
    {
        setobj(L, &members[kErrModule], module);
        setobj(L, &members[kErrLine], errorfield(L, error, "line"));
    }
    else
    {
        int line = luaG_saveraisingframe(L, &members[kErrModule]);
        setnilvalue(&members[kErrLine]);
        if (line > 0)
            setnvalue(&members[kErrLine], line);
    }
    setnvalue(&members[kErrTraceback], levels);

    luaG_saveframes(L, 0, levels, &members[kErrFrames]);
    for (int i = 0; i < numnotes; i++)
        setobj(L, &members[kErrFrames + numframes + i], &notes[i]);
    saverecord(L, members);
    setnvalue(&members[kErrRaise], int(nvalue(&members[kErrRaise])) | (catcher << kRaiseCatcherShift));

    // luaR_firsterr finds the `Err` here when the `Error` is raised again
    setcaught(L, error, object);
    return object;
}

LuwuFirstTrace luaR_firsttrace(const Object* err)
{
    const TValue* members = luaR_members(err);
    LuwuFirstTrace trace = {NULL, NULL, 0, NULL, 0, NULL, &members[kPayload]};
    if (err->storagekind != LUAR_STORAGE_SAVEDFRAMES)
    {
        trace.text = ttisstring(&members[kErrTraceback]) ? tsvalue(&members[kErrTraceback]) : NULL;
        trace.last = int(err->numberofmembers) > kErrFrames ? &members[kErrFrames] : NULL;
        return trace;
    }

    int start = firstnote(err);
    trace.frames = &members[kErrFrames];
    trace.levels = int(nvalue(&members[kErrTraceback]));
    trace.notes = &members[start];
    trace.numnotes = int(err->numberofmembers) - start;
    trace.last = start > kErrFrames ? &members[start - 1] : NULL;
    return trace;
}

void luaR_writeerrorigin(lua_State* L, Object* object)
{
    TValue* members = luaR_members(object);
    if (object->storagekind != LUAR_STORAGE_SAVEDFRAMES)
        return;

    int start = firstnote(object);
    int numnotes = int(object->numberofmembers) - start;
    TString* traceback = luaG_savedtraceback(L, &members[kErrFrames], int(nvalue(&members[kErrTraceback])), &members[start], numnotes);
    if (!ttisstring(&members[kErrModule]))
    {
        TString* module = luaG_savedmodule(L, &members[kErrModule]);
        setnilvalue(&members[kErrModule]);
        if (module)
        {
            setsvalue(L, &members[kErrModule], module);
            luaC_barrier(L, object, &members[kErrModule]);
        }
    }

    setsvalue(L, &members[kErrTraceback], traceback);
    luaC_barrier(L, object, &members[kErrTraceback]);

    // no barrier: the object already references the frame
    if (start > kErrFrames)
        setobj(L, &members[kErrFrames], &members[start - 1]);

    // Last: an allocation above can raise, and the next read then writes the fields
    object->storagekind = LUAR_STORAGE_NONE;
}

// The blame that the value `blame` is, or LUWU_BLAME__COUNT for any other value
static int blameindex(lua_State* L, const TValue* blame)
{
    for (int i = 0; i < LUWU_BLAME__COUNT; i++)
    {
        if (luaO_rawequalObj(blame, &L->global->errorblames[i]))
            return i;
    }
    return LUWU_BLAME__COUNT;
}

static bool isuncatchable(lua_State* L, const TValue* error)
{
    const Class* trait = L->global->uncatchabletrait;
    return trait && ttisobject(error) && luaR_implements(objectvalue(error)->lclass, trait);
}

static bool isfailure(lua_State* L, const TValue* error)
{
    return !isuncatchable(L, error) && blameoferror(L, error) == LUWU_BLAME_FAILURE;
}

bool luaR_raisedfailure(lua_State* L, const TValue* error)
{
    if (luaG_iserrorrecord(L, error))
        return L->global->errorrecord.blame == LUWU_BLAME_FAILURE;

    return isfailure(L, error);
}

bool luaR_rememberserr(lua_State* L, const TValue* error)
{
    return errorfield(L, error, "caught") != NULL;
}

LuwuTryNote luaR_passednote(lua_State* L, const TValue* error, LuwuErrorBlame stringblame)
{
    if (ttisobject(error) && objectvalue(error)->lclass == builtinclass(L, LUWU_BUILTIN_ERR_UNREACHABLE))
        return LUWU_TRYNOTE_UNREACHABLE;

    switch (ttisstring(error) ? stringblame : blameoferror(L, error))
    {
    case LUWU_BLAME_MISUSE:
        return LUWU_TRYNOTE_MISUSE;
    case LUWU_BLAME_DEFECT:
        return LUWU_TRYNOTE_DEFECT;
    case LUWU_BLAME_INTERRUPT:
        return LUWU_TRYNOTE_INTERRUPT;
    default:
        return LUWU_TRYNOTE_FAILURE;
    }
}

LuwuTryNote luaR_raisednote(lua_State* L, const TValue* error)
{
    switch (blameoferror(L, error))
    {
    case LUWU_BLAME_MISUSE:
        return LUWU_TRYNOTE_RAISEDMISUSE;
    case LUWU_BLAME_DEFECT:
        return LUWU_TRYNOTE_RAISEDDEFECT;
    case LUWU_BLAME_INTERRUPT:
        return LUWU_TRYNOTE_RAISEDINTERRUPT;
    default:
        return LUWU_TRYNOTE_RAISEDFAILURE;
    }
}

// The `Err` that the `try` of the running instruction raises the error of `err` again with: a copy with a note for that
// `try`. `arm` is the note's value.
static Object* noteerr(lua_State* L, const Object* err, LuwuTryNote kind, const TValue* arm)
{
    TValue note;
    luaG_setnote(&note, 0, kind);
    if (arm)
        setsvalue(L, &note, tsvalue(arm));

    // The trace of a caught error ends with the running function. This is the first trace of an `Err` that code made.
    int start = hasorigin(err) ? 1 : 0;
    const TValue* error = &luaR_members(err)[kPayload];
    int repeated = raiseflags(err) & kRaiseRepeated;
    Object* noted = copyerr(L, err, error, start, 1 - start, &note, repeated ? 0 : 1);
    TValue* flags = &luaR_members(noted)[kErrRaise];
    setnvalue(flags, int(nvalue(flags)) | kRaiseByTry | repeated);
    setcaught(L, error, noted);
    return noted;
}

// Writes a call of `Err.raise` to `func` and `func + 1`. It raises the error of `err` again with a note of the `kind`.
static void writeraise(
    lua_State* L,
    StkId func,
    const Object* err,
    LuwuTryNote kind,
    const TValue* arm
)
{
    Object* noted = noteerr(L, err, kind, arm);
    const Class* classdef = noted->lclass;
    const TValue* raise = luaH_getstr(classdef->offsetsbyname, luaS_newliteral(L, "raise"));
    LUAU_ASSERT(ttisnumber(raise));
    setobj2s(L, func, &classdef->slots[int(nvalue(raise)) - int(classdef->fieldcount)]);
    setobjectvalue(L, func + 1, noted);
}

// Raises the uncatchable error in `err` again because an arm tried to catch it
static l_noret raiseuncatchable(lua_State* L, const Object* err)
{
    Object* error = objectvalue(&luaR_members(err)[kPayload]);
    TValue* attempted = luaR_scopedobjectfield(L, error, L->global->uncatchabletrait, luaS_newliteral(L, "attempted"));
    LUAU_ASSERT(attempted);
    setbvalue(attempted, 1);

    luaD_checkstack(L, 2);
    writeraise(L, L->top, err, LUWU_TRYNOTE_UNCATCHABLE, NULL);
    L->top += 2;
    luaD_call(L, L->top - 2, 0);
    LUAU_UNREACHABLE();
}

// Whether an arm that matches the error of `err` takes it. Only an arm that names the error's class (`named`) takes an
// interrupt. The first arm that skips the error stays in the `Err` for the traceback.
static bool armtakes(lua_State* L, Object* err, const TValue* arm, bool named)
{
    const TValue* error = &luaR_members(err)[kPayload];
    if (isfailure(L, error) || (named && blameoferror(L, error) == LUWU_BLAME_INTERRUPT))
        return true;

    LUAU_ASSERT(ttisstring(arm));
    TValue* skipped = &luaR_members(err)[kErrArm];
    if (int(err->numberofmembers) >= kErrFrames && ttisnil(skipped))
    {
        setsvalue(L, skipped, tsvalue(arm));
        luaC_barrier(L, err, skipped);
    }
    return false;
}

// Lays out the call that raises the error of `err` again because no arm took it
static void raiseuntaken(lua_State* L, StkId func, const Object* err)
{
    LuwuTryNote kind = luaR_passednote(L, &luaR_members(err)[kPayload], LUWU_BLAME_FAILURE);
    bool skipped = int(err->numberofmembers) >= kErrFrames && ttisstring(&luaR_members(err)[kErrArm]);
    if (skipped && kind == LUWU_TRYNOTE_MISUSE)
        writeraise(L, func, err, LUWU_TRYNOTE_ARMMISUSE, &luaR_members(err)[kErrArm]);
    else if (skipped && kind == LUWU_TRYNOTE_DEFECT)
        writeraise(L, func, err, LUWU_TRYNOTE_ARMDEFECT, &luaR_members(err)[kErrArm]);
    else if (skipped && kind == LUWU_TRYNOTE_INTERRUPT)
        writeraise(L, func, err, LUWU_TRYNOTE_ARMINTERRUPT, &luaR_members(err)[kErrArm]);
    else
        writeraise(L, func, err, kind, NULL);
}

void luaR_wrapresult(lua_State* L, StkId ra, int form)
{
    if (form == LBC_WRAPRESULT_OK || (form == LBC_WRAPRESULT_ERR && ttisnil(ra + 1)))
    {
        luaR_setpayload(L, ra, form == LBC_WRAPRESULT_ERR ? LUWU_BUILTIN_ERR : LUWU_BUILTIN_OK, ra);
        return;
    }

    const TValue* caught = form == LBC_WRAPRESULT_ERR ? ra + 1 : ra;
    if (!ttisobject(caught) || objectvalue(caught)->lclass != builtinclass(L, LUWU_BUILTIN_ERR))
    {
        LUAU_ASSERT(form != LBC_WRAPRESULT_ERR);
        setbvalue(ra, form != LBC_WRAPRESULT_RERAISE);
        return;
    }

    Object* err = objectvalue(caught);
    const TValue* error = &luaR_members(err)[kPayload];

    switch (form)
    {
    case LBC_WRAPRESULT_ERR:
        setobjectvalue(L, ra, err);
        break;
    case LBC_WRAPRESULT_TAKEFAILURE:
        setbvalue(ra, armtakes(L, err, ra + 1, /* named= */ false));
        break;
    case LBC_WRAPRESULT_TAKETESTED:
    case LBC_WRAPRESULT_TAKENAMED:
        if (isuncatchable(L, error))
            raiseuncatchable(L, err);

        setbvalue(ra, armtakes(L, err, ra + 1, form == LBC_WRAPRESULT_TAKENAMED));
        break;
    case LBC_WRAPRESULT_RERAISE:
        raiseuntaken(L, ra, err);
        break;
    default:
        LUAU_ASSERT(!"unknown WRAPRESULT form");
    }
}

bool luaR_wascatchattempted(lua_State* L, const TValue* value)
{
    if (LUAU_LIKELY(!isuncatchable(L, value)))
        return false;

    const TValue* attempted = luaR_scopedobjectfield(L, objectvalue(value), L->global->uncatchabletrait, luaS_newliteral(L, "attempted"));
    return attempted && ttisboolean(attempted) && bvalue(attempted);
}

void luaR_adduncatchable(lua_State* L, int idx)
{
    const Object* object = objectvalue(luaA_toobject(L, idx));
    const TValue* why = luaR_scopedobjectfield(L, objectvalue(luaA_toobject(L, idx)), L->global->uncatchabletrait, luaS_newliteral(L, "why"));

    luaL_checkstack(L, LUA_MINSTACK, "error message");
    // the text starts a new line after a list, such as the invariants of an `Unreachable`
    const char* message = lua_tostring(L, -1);
    lua_pushstring(L, message && strchr(message, '\n') ? "\n" : ". ");
    if (object->lclass == builtinclass(L, LUWU_BUILTIN_ERR_UNREACHABLE))
        lua_pushliteral(L, "This is a bug in the code that raised it and shouldn't be caught. Report it to the maintainer, or use 'pcall' if the program has to keep running");
    else if (why && ttisstring(why))
        luaA_pushvalue(L, why);
    else
        lua_pushfstring(L, "Errors of class %s should not be caught", getstr(object->lclass->name));
    lua_concat(L, 3);
}

// `Error.Uncatchable`'s `__traitinit`: `why` is the text that the class writes after the trait in its `implements` list
static int uncatchableinit(lua_State* L)
{
    luaL_checkany(L, 1);
    lua_settop(L, 2);
    LUAU_ASSERT(isuncatchable(L, L->base));
    Object* object = objectvalue(L->base);
    TValue* why = luaR_scopedobjectfield(L, object, L->global->uncatchabletrait, luaS_newliteral(L, "why"));
    setobj(L, why, L->base + 1);
    luaC_barrier(L, object, why);
    return 0;
}

static const luaR_NativeMember kUncatchableMembers[] = {
    {"why", NULL, LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_PRIVATE},
    // whether an arm of a `try` has tried to catch the error
    {"attempted", NULL, LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_PRIVATE},
    {"__traitinit", uncatchableinit, LBC_CLASSMEMBER_OWN},
};

bool luaR_getpayload(lua_State* L, const TValue* value, TValue* out)
{
    const global_State* g = L->global;
    bool holdsPayload = luaY_isbuiltin(g, value, LUWU_BUILTIN_SOME) || luaY_isbuiltin(g, value, LUWU_BUILTIN_OK) ||
                        luaY_isbuiltin(g, value, LUWU_BUILTIN_ERR);
    if (!holdsPayload)
        return false;

    if (ttistag(value))
        return luaY_getpayload(value, out) != 0;

    *out = luaR_members(objectvalue(value))[kPayload];
    return true;
}

// The payload of `self` for a method of `Kind`: a `Some` or `Ok` may be a tag (Luwu Tags, rfcs/tags.md)
template<LuwuBuiltinClass Kind>
static TValue selfpayload(lua_State* L, const char* method)
{
    TValue payload;
    if (L->base < L->top && ttistag(L->base) && luaY_isbuiltin(L->global, L->base, Kind))
    {
        luaY_getpayload(L->base, &payload);
        return payload;
    }

    return luaR_members(checkpayload<Kind>(L, method))[kPayload];
}

// `get` of a `Some` and `ok` of an `Ok`: the value
template<LuwuBuiltinClass Kind>
static int payloadget(lua_State* L)
{
    const char* method = Kind == LUWU_BUILTIN_SOME ? "get" : "ok";
    TValue payload = selfpayload<Kind>(L, method);
    luaA_pushvalue(L, &payload);
    return 1;
}

template<LuwuBuiltinClass Kind>
static int payloadexpect(lua_State* L)
{
    TValue payload = selfpayload<Kind>(L, "expect");
    luaL_optstring(L, 2, NULL);
    luaA_pushvalue(L, &payload);
    return 1;
}

template<LuwuBuiltinClass Kind>
static int payloadeq(lua_State* L)
{
    Object* holder = checkpayload<Kind>(L, "__eq");
    luaL_checkany(L, 2);
    const TValue* other = L->base + 1;
    bool equal = ttisobject(other) && objectvalue(other)->lclass == holder->lclass &&
                 equalobj(L, &luaR_members(holder)[kPayload], &luaR_members(objectvalue(other))[kPayload]);
    lua_pushboolean(L, equal);
    return 1;
}

// `__tostring`: the constructor call, `Some(1)`. An `Err` adds where its error was raised when it knows, and the
// traceback on the lines after.
template<LuwuBuiltinClass Kind>
static int payloadtostring(lua_State* L)
{
    TValue payload = selfpayload<Kind>(L, "__tostring");
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    luaL_addstring(&b, getstr(builtinclass(L, Kind)->name));
    luaL_addchar(&b, '(');
    luaA_pushvalue(L, &payload);
    luaR_addshowntop(&b);
    luaL_addchar(&b, ')');

    // an `Err` is always an object
    if (Kind == LUWU_BUILTIN_ERR)
    {
        Object* holder = objectvalue(L->base);
        luaR_writeerrorigin(L, holder);
        const TValue* members = luaR_members(holder);
        if (ttisstring(&members[kErrModule]))
        {
            luaL_addstring(&b, " at ");
            luaL_addstring(&b, svalue(&members[kErrModule]));
            if (ttisnumber(&members[kErrLine]))
            {
                char line[32];
                snprintf(line, sizeof(line), ":%.14g", nvalue(&members[kErrLine]));
                luaL_addstring(&b, line);
            }
        }
        if (ttisstring(&members[kErrTraceback]))
        {
            luaL_addchar(&b, '\n');
            luaL_addstring(&b, svalue(&members[kErrTraceback]));
        }
    }

    luaL_pushresult(&b);
    return 1;
}

// `err` of an `Ok`: there's no error
static int okerr(lua_State* L)
{
    selfpayload<LUWU_BUILTIN_OK>(L, "err");
    lua_pushsymnone(L);
    return 1;
}

// `ok` of an `Err`: there's no value
static int errok(lua_State* L)
{
    checkpayload<LUWU_BUILTIN_ERR>(L, "ok");
    lua_pushsymnone(L);
    return 1;
}

static int errerr(lua_State* L)
{
    luaA_pushvalue(L, &luaR_members(checkpayload<LUWU_BUILTIN_ERR>(L, "err"))[kPayload]);
    return 1;
}

// Raises the error in `failed` again with the module, line, and traceback stored in `failed`. `failed` has to be the first
// argument of the running C function. This is the first raise when no `try` made the `Err`.
static int raiseerr(lua_State* L, const Object* failed)
{
    LUAU_ASSERT(ttisobject(L->base) && objectvalue(L->base) == failed);
    L->ci->flags |= LUA_CALLINFO_RAISEERR;
    luaA_pushvalue(L, &luaR_members(failed)[kPayload]);
    return lua_raise(L);
}


// `failed:raise()` of an `Err`: raises the error again. The error can be any value.
static int errraise(lua_State* L)
{
    return raiseerr(L, checkpayload<LUWU_BUILTIN_ERR>(L, "raise"));
}

// Raises the AssertionFailed of `expect(message)`. `reason` is the text of the error in an `Err`, or NULL for `none`.
static l_noret raiseunexpected(lua_State* L, const TValue* message, const TValue* reason)
{
    TValue own[2];
    setobj(L, &own[0], message);
    setobj(L, &own[1], reason ? reason : luaO_nilobject);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_ASSERTIONFAILED, 0, LUWU_ERRORAT_CALLER, NULL, own, 2);
}

// `expect` of an `Err` raises: the message and the error, or without a message the error itself, which keeps an error
// that isn't a string intact
static int errexpect(lua_State* L)
{
    Object* failed = checkpayload<LUWU_BUILTIN_ERR>(L, "expect");
    const char* message = luaL_optstring(L, 2, NULL);
    if (!message)
        return raiseerr(L, failed);

    luaA_pushvalue(L, &luaR_members(failed)[kPayload]);
    luaL_tolstring(L, -1, NULL);
    raiseunexpected(L, L->base + 1, L->top - 1);
}

// The fast methods of `Some`, `Ok` and `Err` (luaR_FastMethod): each gives the one field or `none`

static int payloadgetfast(lua_State* L, Object* holder, StkId res, StkId args, int nargs)
{
    setobj2s(L, res, &luaR_members(holder)[kPayload]);
    return 1;
}

// `expect` of a `Some` or an `Ok`. A message that isn't a string is left to the C method, which converts or refuses it.
static int payloadexpectfast(lua_State* L, Object* holder, StkId res, StkId args, int nargs)
{
    if (nargs >= 1 && !ttisnil(args) && !ttisstring(args))
        return -1;
    return payloadgetfast(L, holder, res, args, nargs);
}

static int nonefast(lua_State* L, Object* holder, StkId res, StkId args, int nargs)
{
    setsymnonevalue(res);
    return 1;
}

static const luaR_NativeMember kSomeMembers[] = {
    {"value", NULL, kPayloadField},
    {"get", payloadget<LUWU_BUILTIN_SOME>, 0, payloadgetfast},
    {"expect", payloadexpect<LUWU_BUILTIN_SOME>, 0, payloadexpectfast},
    {"__eq", payloadeq<LUWU_BUILTIN_SOME>, 0},
    {"__tostring", payloadtostring<LUWU_BUILTIN_SOME>, 0},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

static const luaR_NativeMember kOkMembers[] = {
    {"value", NULL, kPayloadField},
    {"ok", payloadget<LUWU_BUILTIN_OK>, 0, payloadgetfast},
    {"expect", payloadexpect<LUWU_BUILTIN_OK>, 0, payloadexpectfast},
    {"err", okerr, 0, nonefast},
    {"__eq", payloadeq<LUWU_BUILTIN_OK>, 0},
    {"__tostring", payloadtostring<LUWU_BUILTIN_OK>, 0},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

static const luaR_NativeMember kErrMembers[] = {
    {"error", NULL, kPayloadField},
    {"module", NULL, kWrittenOnReadField},
    {"line", NULL, kPayloadField},
    {"traceback", NULL, kWrittenOnReadField},
    {"ok", errok, 0, nonefast},
    {"expect", errexpect, 0},
    {"raise", errraise, 0},
    {"err", errerr, 0, payloadgetfast},
    {"__ok", luaR_falsemember, LBC_CLASSMEMBER_PRIVATE},
    {"__eq", payloadeq<LUWU_BUILTIN_ERR>, 0},
    {"__tostring", payloadtostring<LUWU_BUILTIN_ERR>, 0},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

// `none:get()`: an empty option has no value, so `none`
static int noneget(lua_State* L)
{
    lua_pushsymnone(L);
    return 1;
}

// `none:expect(message?)` raises: an empty option has no value
static int noneexpect(lua_State* L)
{
    const char* message = luaL_optstring(L, 2, NULL);
    if (message)
        raiseunexpected(L, L->base + 1, NULL);
    luaG_raiseabout(L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDSTATE, NULL, luaG_errortext(L, "expected a value, but got None"));
}

// `none`'s `__index`: `get` and `expect`, kept as its upvalues, and the usual index error for anything else
static int noneindex(lua_State* L)
{
    lua_settop(L, 2);
    const char* key = lua_isstring(L, 2) ? lua_tostring(L, 2) : NULL;
    if (key && strcmp(key, "get") == 0)
    {
        lua_pushvalue(L, lua_upvalueindex(1));
        return 1;
    }
    if (key && strcmp(key, "expect") == 0)
    {
        lua_pushvalue(L, lua_upvalueindex(2));
        return 1;
    }
    luaG_indexerroratlua(L, L->base, L->base + 1);
}

static void setnonemetatable(lua_State* L)
{
    lua_createtable(L, 0, 1);
    lua_pushcfunction(L, noneget, "get");
    lua_pushcfunction(L, noneexpect, "expect");
    lua_pushcclosure(L, noneindex, "__index", 2);
    lua_setfield(L, -2, "__index");
    lua_setreadonly(L, -1, true);

    lua_pushsymnone(L);
    lua_insert(L, -2);
    lua_setmetatable(L, -2);
    lua_pop(L, 1);
}

// Luwu structured runtime errors: the builtin error classes in the global `Error`, such as `Error.NotIndexable`.
// `Error` is a frozen table until enums and nested classes exist. Each variant's fields are its positions:
// `Error.Overflow(value, info)` matches `is Error.Overflow(got, mode)`. The VM and the libraries raise them through the
// error record (luaG_raiseerror). `try` turns it into an object of the variant and `pcall` into the variant's message with its
// position. `__tostring` gives that message without the position. `pcall` gives the object of an error that code raised on
// purpose (luaG_raiseonpurpose).

// The `kind` of an `Error.NotIndexable` or an `Error.NotCallable`, by LuwuNameKind; LUWU_NAME_NONE has none
static const char* const kNameKindNames[] = {
    NULL,
    "local",
    "global",
    "field",
    "upvalue",
    "method",
    "result",
};

// The position `index` of the `count` values at `fields`, or nil past them
static const TValue* variantfield(const TValue* fields, int count, int index)
{
    return index < count ? &fields[index] : luaO_nilobject;
}

// Adds `value` to `b` the way a constructor call in `__tostring` shows it. A class or a trait is added by name, like
// `class 'Sloop'`, because `tostring` gives an address.
static void addvariantvalue(luaL_Strbuf* b, const TValue* value)
{
    if (ttisclass(value))
    {
        const Class* cls = classvalue(value);
        luaL_addstring(b, luaR_kindname(cls));
        luaL_addstring(b, " '");
        luaL_addlstring(b, getstr(cls->name), cls->name->len);
        luaL_addchar(b, '\'');
        return;
    }

    luaA_pushvalue(b->L, value);
    luaR_addshowntop(b);
}

// Adds `value` to `b` as `tostring` gives it
static void addvariantstring(luaL_Strbuf* b, const TValue* value)
{
    luaA_pushvalue(b->L, value);
    luaL_tolstring(b->L, -1, NULL);
    lua_remove(b->L, -2);
    luaL_addvalue(b);
}

// Adds the name of the `integer.Mode` object `value` (`u8`), or `value` as `tostring` gives it when it isn't one
static void addmodename(luaL_Strbuf* b, const TValue* value)
{
    luaA_pushvalue(b->L, value);
    int mode = luaZ_tomode(b->L, -1);
    lua_pop(b->L, 1);
    if (mode >= 0)
        luaL_addstring(b, luaZ_modename(IntegerMode(mode)));
    else
        addvariantstring(b, value);
}

// Adds ": " and `value` as `tostring` gives it, unless it's nil
static void addvariantdetail(luaL_Strbuf* b, const TValue* value)
{
    if (ttisnil(value))
        return;
    luaL_addstring(b, ": ");
    addvariantstring(b, value);
}

// The index of a variant's own value `index` in an error record, after the context's fields
static int ownindex(int index)
{
    return LUWU_CONTEXT__COUNT + index;
}

// An error variant's values in the order of an error record, and what the record knows about them besides their values
struct VariantFields
{
    const TValue* values;
    int count;
    // the record's subkind, 0 for an object of the variant
    uint8_t subkind;
    // the type names of positions that hold an opaque value's placeholder, or NULL
    TString* const* opaquetypes;
    // whose fault the error is: the message reads differently for each blame
    LuwuErrorBlame blame;

    // Whether the context has a value. nil and `none` are values too.
    bool hasvalue() const
    {
        return !luaR_isnovalue(at(LUWU_CONTEXT_VALUE));
    }

    const TValue* at(int index) const
    {
        return variantfield(values, count, index);
    }

    // The type name a message gives position `index`: the name an opaque value had, or the value's
    const char* type(lua_State* L, int index) const
    {
        if (opaquetypes && index < count && opaquetypes[index])
            return getstr(opaquetypes[index]);
        return luaT_objtypename(L, at(index));
    }

    bool isopaque(int index) const
    {
        return opaquetypes && index < count && opaquetypes[index];
    }

    // The variant's own value `index`, one that isn't in its context
    const TValue* own(int index) const
    {
        return at(ownindex(index));
    }
};

// Adds " (local 'foo')" or " (returned by 'foo')" when position `nameindex` holds a name and the next one how it was reached
static void addvariantname(luaL_Strbuf* b, const VariantFields& fields, int nameindex)
{
    const TValue* name = fields.own(nameindex);
    const TValue* kind = fields.own(nameindex + 1);
    if (!ttisstring(name) || !ttisstring(kind) || tsvalue(kind)->len == 0)
        return;

    bool isresult = strcmp(svalue(kind), kNameKindNames[LUWU_NAME_RESULT]) == 0;
    luaL_addstring(b, " (");
    luaL_addstring(b, isresult ? "returned by" : svalue(kind));
    luaL_addstring(b, " '");
    luaL_addstring(b, svalue(name));
    luaL_addstring(b, "')");
}

// The longest string key an index error quotes; a longer one is named by its type
static const size_t kQuotedKeyLimit = 64;

// Adds "invalid argument #2 to 'rep'" or "missing argument #2" for the argument at `position`, followed by the
// function's name. Returns false when the variant has no argument position, as when user code made it.
static bool addargumentposition(
    luaL_Strbuf* b,
    const TValue* position,
    const TValue* functionname,
    bool missing
)
{
    if (!ttisnumber(position))
        return false;

    char text[64];
    snprintf(text, sizeof(text), "%s argument #%.14g", missing ? "missing" : "invalid", nvalue(position));
    luaL_addstring(b, text);
    if (ttisstring(functionname))
    {
        luaL_addstring(b, " to '");
        luaL_addstring(b, svalue(functionname));
        luaL_addchar(b, '\'');
    }
    return true;
}

// The message of an arithmetic, comparison, concatenation or length error (InvalidOperation), by the operator's name
static void addoperationmessage(luaL_Strbuf* b, lua_State* L, const VariantFields& fields)
{
    // a variant built without its operator
    if (!ttisstring(fields.own(0)))
    {
        luaL_addstring(b, "invalid operation");
        return;
    }

    const char* op = svalue(fields.own(0));
    const char* left = fields.type(L, ownindex(1));
    const char* right = fields.type(L, ownindex(2));
    char text[LUA_BUFFERSIZE];

    if (strcmp(op, "concat") == 0)
        snprintf(text, sizeof(text), "attempt to concatenate %s with %s", left, right);
    else if (strcmp(op, "len") == 0)
        snprintf(text, sizeof(text), "attempt to get length of a %s value", left);
    else if (strcmp(op, "lt") == 0 || strcmp(op, "le") == 0 || strcmp(op, "eq") == 0)
        snprintf(text, sizeof(text), "attempt to compare %s %s %s", left, op[1] == 't' ? "<" : op[1] == 'e' ? "<=" : "==", right);
    else if (strcmp(left, right) == 0)
        snprintf(text, sizeof(text), "attempt to perform arithmetic (%s) on %s", op, left);
    else
        snprintf(text, sizeof(text), "attempt to perform arithmetic (%s) on %s and %s", op, left, right);

    luaL_addstring(b, text);
}

// The message of a member that a tag doesn't have (MissingMember)
static void addmissingtagmembermessage(luaL_Strbuf* b, const TValue* tag, const TString* name)
{
    const char* tagname = getstr(luaY_name(b->L->global, tagid(tag)));
    char text[LUA_BUFFERSIZE];

    if (ttistagconstructor(tag) && name == luaY_field(b->L->global, tagid(tag)))
        snprintf(text, sizeof(text), "Can't read '%s' of '%s' itself: call '%s(...)' to make a tag that holds one", getstr(name), tagname, tagname);
    else
        snprintf(text, sizeof(text), "Tag '%s' has no field '%s'", tagname, getstr(name));
    luaL_addstring(b, text);
}

// The message of a missing member (MissingMember). A record's subkind 1 says the class in `object` stands for one of
// its objects, which is how an opaque class's private field reads as missing.
static void addmissingmembermessage(luaL_Strbuf* b, lua_State* L, const VariantFields& fields)
{
    // a variant built without the member's name
    if (!ttisstring(fields.own(1)))
    {
        luaL_addstring(b, "missing member");
        return;
    }

    const TValue* object = fields.own(0);
    const char* name = svalue(fields.own(1));
    char text[LUA_BUFFERSIZE];

    const Class* classdef = NULL;
    bool onobject = false;
    if (ttisclass(object))
    {
        classdef = classvalue(object);
        onobject = fields.subkind == 1;
    }
    else if (ttisobject(object))
    {
        classdef = objectvalue(object)->lclass;
        onobject = true;
    }
    else if (ttistag(object))
    {
        addmissingtagmembermessage(b, object, tsvalue(fields.own(1)));
        return;
    }

    // Luwu Traits (rfcs/classes/traits.md): the class has the member, but only for reads through the class value
    const char* statickind = onobject ? luaR_staticmemberkind(classdef, tsvalue(fields.own(1))) : NULL;

    if (!classdef)
        snprintf(text, sizeof(text), "this %s does not have a field named '%s'", fields.type(L, ownindex(0)), name);
    else if (onobject && statickind)
        snprintf(
            text,
            sizeof(text),
            "objects of class '%s' can't reach its static %s '%s'; use it through the class, or declare it 'shared'",
            getstr(classdef->name),
            statickind,
            name
        );
    else if (onobject)
        snprintf(text, sizeof(text), "objects of class '%s' do not have a field or function named '%s'", getstr(classdef->name), name);
    // Luwu Traits (rfcs/classes/traits.md): a trait has no objects of its own to point at
    else if (classdef->istrait)
        snprintf(text, sizeof(text), "trait '%s' does not have a member named '%s'", getstr(classdef->name), name);
    else
        snprintf(
            text,
            sizeof(text),
            // prose: checked
            "class '%s' does not have a member named '%s'; did you mean to access a field of an object of this class instead?",
            getstr(classdef->name),
            name
        );

    luaL_addstring(b, text);
}

// The message of a write to a readonly table, or to a const field from outside its class's `__init` (ReadOnly)
static void addreadonlymessage(luaL_Strbuf* b, const VariantFields& fields)
{
    const TValue* target = fields.own(0);
    const TValue* name = fields.own(1);
    const Class* classdef = ttisclass(target) ? classvalue(target) : ttisobject(target) ? objectvalue(target)->lclass : NULL;
    if (ttistag(target))
    {
        luaL_addstring(b, "Can't assign to tag '");
        luaL_addstring(b, getstr(luaY_name(b->L->global, tagid(target))));
        luaL_addstring(b, "': tags can't be changed");
        return;
    }

    if (!classdef || !ttisstring(name))
    {
        luaL_addstring(b, "attempt to modify a readonly table");
        return;
    }

    const char* member = svalue(name);
    const char* owner = getstr(classdef->name);
    char text[LUA_BUFFERSIZE];
    snprintf(text, sizeof(text), "'%s' is a const member of '%s' and cannot be assigned outside %s's '__init' constructor", member, owner, owner);
    luaL_addstring(b, text);
}

// Adds one of an `Error.Unreachable`'s invariants on a line of its own. Showing the key can run a `__tostring` that
// removes the value from the table, so both stay on the stack until the line is built. The line gets a separate buffer
// because `b` needs its storage right under the value it adds.
static void addinvariant(luaL_Strbuf* b, const TValue* key, const TValue* value)
{
    lua_State* L = b->L;
    luaL_checkstack(L, 4, "invariants");
    luaA_pushvalue(L, key);
    luaA_pushvalue(L, value);
    int keyidx = lua_gettop(L) - 1;

    luaL_Strbuf line;
    luaL_buffinit(L, &line);
    luaL_addstring(&line, "\n    ");
    lua_pushvalue(L, keyidx);
    luaR_addshowntop(&line);
    luaL_addstring(&line, " = ");
    lua_pushvalue(L, keyidx + 1);
    luaR_addshowntop(&line);
    luaL_pushresult(&line);

    lua_replace(L, keyidx);
    lua_pop(L, 1);
    luaL_addvalue(b);
}

// Adds an `Error.Unreachable`'s invariants, a table of what held when it was raised. Showing a value can run its
// `__tostring`, which can change the table, so every step reads the table's parts again.
static void addinvariants(luaL_Strbuf* b, const TValue* invariants)
{
    if (ttisnil(invariants))
        return;

    luaL_addstring(b, "\ninvariants:");
    if (!ttistable(invariants))
    {
        luaL_addchar(b, ' ');
        addvariantvalue(b, invariants);
        return;
    }

    LuaTable* h = hvalue(invariants);
    for (int i = 0; i < h->sizearray; i++)
    {
        if (ttisnil(&h->array[i]))
            continue;
        TValue key;
        setnvalue(&key, i + 1);
        TValue value = h->array[i];
        addinvariant(b, &key, &value);
    }
    for (int i = 0; i < sizenode(h); i++)
    {
        LuaNode* node = gnode(h, i);
        if (ttisnil(gval(node)))
            continue;
        TValue key;
        getnodekey(b->L, &key, node);
        TValue value = *gval(node);
        addinvariant(b, &key, &value);
    }
}

// Whether `text` is a string that starts with the `length` characters at `prefix`
static bool startswith(const TValue* text, const char* prefix, size_t length)
{
    return ttisstring(text) && tsvalue(text)->len >= length && memcmp(svalue(text), prefix, length) == 0;
}

// Whether `text` is a string that ends with the `length` characters at `suffix`
static bool endswith(const TValue* text, const char* suffix, size_t length)
{
    return ttisstring(text) && tsvalue(text)->len >= length && memcmp(svalue(text) + tsvalue(text)->len - length, suffix, length) == 0;
}

// Adds the context's value the way a constructor call shows it, followed by its label: `-3 bytes`
static void addcontextvalue(luaL_Strbuf* b, const VariantFields& fields)
{
    addvariantvalue(b, fields.at(LUWU_CONTEXT_VALUE));
    const TValue* label = fields.at(LUWU_CONTEXT_LABEL);
    if (!ttisstring(label))
        return;

    luaL_addchar(b, ' ');
    luaL_addlstring(b, svalue(label), tsvalue(label)->len);
}

// Adds the context's operation and then `after`, or nothing when it has no operation: `fs.size: ` or `'fs.size' `
static void addoperation(luaL_Strbuf* b, const VariantFields& fields, bool quoted, const char* after)
{
    const TValue* operation = fields.at(LUWU_CONTEXT_OPERATION);
    if (!ttisstring(operation))
        return;

    const char* quote = quoted ? "'" : "";
    luaL_addstring(b, quote);
    luaL_addlstring(b, svalue(operation), tsvalue(operation)->len);
    luaL_addstring(b, quote);
    luaL_addstring(b, after);
}

// Whether the first `length` characters of `text` are identifiers with dots between them, like `count` or `config.port`.
// `dotted` says whether there's a dot. Bytes past ASCII count as letters: a Unicode identifier is one too.
static bool isidentifierpath(const char* text, size_t length, bool& dotted)
{
    dotted = false;
    bool start = true;
    for (size_t i = 0; i < length; i++)
    {
        unsigned char ch = (unsigned char)text[i];
        if (ch == '.' && !start)
        {
            dotted = true;
            start = true;
            continue;
        }
        bool letter = isalpha(ch) || ch == '_' || ch >= 0x80;
        if (!letter && (start || !isdigit(ch)))
            return false;
        start = false;
    }
    return !start;
}

// Adds the subject of an error's context to the message: a name in quotes ('count'), any other phrase as it is (the
// config's port), a position (argument #2), or both for `.("count", 2)`. Adds "the value" for a context without a subject.
//
// The context's `kind` goes in front (field 'port'). With `implied`, a context without one gets the likely kind: a
// position or a single name is an argument, and a name with dots is a field.
static void addcontextsubject(luaL_Strbuf* b, const VariantFields& fields, bool implied)
{
    const TValue* subject = fields.at(LUWU_CONTEXT_SUBJECT);
    const TValue* name = subject;
    const TValue* position = subject;
    if (luaR_bundlesize(subject) == 2)
    {
        const TValue* positions = luaR_members(objectvalue(subject));
        name = &positions[0];
        position = &positions[1];
    }

    bool named = ttisstring(name);
    bool positioned = ttisnumber(position);
    // "the port to be" is about the port: the message adds the verb
    size_t length = !named ? 0 : tsvalue(name)->len - (endswith(name, " to be", 6) ? 6 : endswith(name, " to", 3) ? 3 : 0);
    bool dotted = false;
    bool quoted = named && isidentifierpath(svalue(name), length, dotted);

    const TValue* given = fields.at(LUWU_CONTEXT_KIND);
    const char* kind = NULL;
    if (ttisstring(given))
        kind = svalue(given);
    else if (implied && (positioned || quoted))
        kind = dotted ? "field" : "argument";

    if (!named && !positioned)
    {
        luaL_addstring(b, "the ");
        luaL_addstring(b, kind ? kind : "value");
        return;
    }
    // a phrase already says that it's a value
    if (kind && (quoted || !named || strcmp(kind, "value") != 0))
    {
        luaL_addstring(b, kind);
        luaL_addchar(b, ' ');
    }
    if (named)
    {
        const char* quote = quoted ? "'" : "";
        luaL_addstring(b, quote);
        luaL_addlstring(b, svalue(name), length);
        luaL_addstring(b, quote);
    }
    if (positioned)
    {
        const char* format = named ? (kind ? " (#%.14g)" : " (argument #%.14g)") : (kind ? "#%.14g" : "argument #%.14g");
        char text[64];
        snprintf(text, sizeof(text), format, nvalue(position));
        luaL_addstring(b, text);
    }
}

// Adds what an error like NotFound is about: the context's value, or its subject when it has no value
static void addcontextthing(luaL_Strbuf* b, const VariantFields& fields)
{
    if (fields.hasvalue())
        addcontextvalue(b, fields);
    else
        addcontextsubject(b, fields, false);
}

// Adds what an OutOfRange expects of its value: "between 1 and 3", "at least 1", "at most 3" or "in range"
static void addrange(luaL_Strbuf* b, const TValue* low, const TValue* high)
{
    if (!ttisnil(low) && !ttisnil(high))
    {
        luaL_addstring(b, "between ");
        addvariantvalue(b, low);
        luaL_addstring(b, " and ");
        addvariantvalue(b, high);
    }
    else if (!ttisnil(low))
    {
        luaL_addstring(b, "at least ");
        addvariantvalue(b, low);
    }
    else if (!ttisnil(high))
    {
        luaL_addstring(b, "at most ");
        addvariantvalue(b, high);
    }
    else
    {
        luaL_addstring(b, "in range");
    }
}

// Adds the type an InvalidType expected with an article in front ("a number"), unless its first word doesn't take one
static void addexpectedtype(luaL_Strbuf* b, const TValue* expected)
{
    static const char* const kNoArticle[] = {"a ", "an ", "the ", "to ", "be ", "not ", "any ", "one of ", "either "};

    bool article = strcmp(svalue(expected), "nil") != 0 && strcmp(svalue(expected), "none") != 0;
    for (const char* start : kNoArticle)
        article = article && !startswith(expected, start, strlen(start));

    if (article)
        luaR_addarticle(b, svalue(expected));
    else
        luaL_addstring(b, svalue(expected));
}

// Adds what a variant that expected something of its value expected, like "zero or positive"
static void addexpected(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* first = fields.own(0);
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_INVALIDVALUE:
        if (ttisnil(first))
            luaL_addstring(b, "valid");
        else
            addvariantstring(b, first);
        break;
    case LUWU_BUILTIN_ERR_INVALIDTYPE:
        addexpectedtype(b, first);
        break;
    case LUWU_BUILTIN_ERR_OUTOFRANGE:
        addrange(b, first, fields.own(1));
        break;
    case LUWU_BUILTIN_ERR_FRACTIONAL:
        luaL_addstring(b, "a whole number");
        break;
    case LUWU_BUILTIN_ERR_NAN:
        luaL_addstring(b, "a number");
        break;
    case LUWU_BUILTIN_ERR_INFINITE:
        luaL_addstring(b, "finite");
        break;
    case LUWU_BUILTIN_ERR_NEGATIVE:
        luaL_addstring(b, "zero or positive");
        break;
    case LUWU_BUILTIN_ERR_POSITIVE:
        luaL_addstring(b, "zero or negative");
        break;
    default:
        LUAU_ASSERT(!"not a variant that expected something of its value");
    }
}

// Whether an InvalidType shows `value` itself: a class or a trait, or a value with a `__tostring` of its own. A
// container or a bundle is described by what it holds, which is the part of its type that can be wrong.
static bool showsvalue(lua_State* L, const TValue* value)
{
    if (ttisclass(value))
        return true;
    if (luaR_bundlesize(value) >= 0 || (ttisobject(value) && (objectvalue(value)->storagekind & LUAR_STORAGE_CONTAINER) != 0))
        return false;
    bool mayhavetostring = ttistable(value) || ttisuserdata(value) || ttisobject(value) || ttistag(value);
    if (!mayhavetostring || luaR_hidesprivatetostring(L, value))
        return false;

    luaA_pushvalue(L, value);
    bool found = luaL_getmetafield(L, -1, "__tostring") != 0;
    lua_pop(L, found ? 2 : 1);
    return found;
}

// Luwu Tags (rfcs/tags.md): whether `value` is a tag whose declaration has the name `expected` gives, as in
// "'Tmp' tag". Two declarations can share a name, and an InvalidType between them would read as one.
static bool isnamesaketag(lua_State* L, const TValue* value, const TValue* expected)
{
    if (!ttistag(value) || !ttisstring(expected))
        return false;

    char name[128];
    snprintf(name, sizeof(name), "'%s' tag", getstr(luaY_name(L->global, tagid(value))));
    return strcmp(name, svalue(expected)) == 0;
}

// The verb in front of what a variant expected, by the blame of the error
enum ExpectedVerb
{
    // "expected 'count'" + " to be positive"
    EXPECTED_TO,
    // "argument 'count'" + " must be positive"
    EXPECTED_MUST,
    // "'count'" + " isn't positive"
    EXPECTED_ISNT,
};

// Adds what the variant expected of its value after a verb. An expectation can start with a verb ("to contain a cat")
// or with "not". The added verb changes to fit it: "must contain a cat", "must not be nil".
static void addexpectation(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields, ExpectedVerb form)
{
    static const char* const kVerbs[3][2][2] = {
        {{" to be ", " to "}, {" not to be ", " not to "}},
        {{" must be ", " must "}, {" must not be ", " must not "}},
        {{" isn't ", " doesn't "}, {" is ", " does "}},
    };

    const TValue* expected = fields.own(0);
    bool phrase = (kind == LUWU_BUILTIN_ERR_INVALIDVALUE || kind == LUWU_BUILTIN_ERR_INVALIDTYPE) && ttisstring(expected);
    const char* text = phrase ? svalue(expected) : "";
    const char* rest = text;
    bool negated = strncmp(rest, "not ", 4) == 0;
    if (negated)
        rest += 4;

    bool ownverb = false;
    if (strncmp(rest, "to be ", 6) == 0)
        rest += 6;
    else if (strncmp(rest, "be ", 3) == 0)
        rest += 3;
    else if (strncmp(rest, "to ", 3) == 0)
    {
        ownverb = true;
        rest += 3;
    }

    luaL_addstring(b, kVerbs[form][negated][ownverb]);
    if (rest != text)
        luaL_addlstring(b, rest, tsvalue(expected)->len - size_t(rest - text));
    else
        addexpected(b, kind, fields);
}

// Whether a variant that expected something can show the value it got. A NaN shows "NaN" even without one.
static bool showsgot(LuwuBuiltinClass kind, const VariantFields& fields)
{
    return fields.hasvalue() || kind == LUWU_BUILTIN_ERR_NAN;
}

// Adds the value a variant got: `-3 bytes`. An InvalidType gives the value's type ("a string"), and a NaN says "NaN".
static void addgot(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* value = fields.at(LUWU_CONTEXT_VALUE);
    if (kind == LUWU_BUILTIN_ERR_NAN)
        luaL_addstring(b, "NaN");
    else if (!fields.hasvalue())
        luaL_addstring(b, "nothing");
    else if (kind != LUWU_BUILTIN_ERR_INVALIDTYPE)
        addcontextvalue(b, fields);
    // the placeholder of an opaque value is named by the value's type
    else if (fields.isopaque(LUWU_CONTEXT_VALUE))
        luaR_addarticle(b, fields.type(b->L, LUWU_CONTEXT_VALUE));
    // two tags that share a name would print the same, so they're described by their declarations
    else if (isnamesaketag(b->L, value, fields.own(0)))
    {
        luaR_addvaluetype(b, value);
        luaL_addstring(b, " from a different declaration");
    }
    else if (ttissymnone(value) || showsvalue(b->L, value))
        addvariantstring(b, value);
    else if (ttisobject(value) || ttistag(value) || ttisinteger(value) || ttisnil(value))
        luaR_addvaluetype(b, value);
    else
        luaR_addarticle(b, luaT_objtypename(b->L, value));
}

// Adds Luau's message for an argument that only its position names, which luaL_argerror and luaL_typeerror raise:
// "invalid argument #2 to 'rep' (number expected, got table)"
static void addluauargumentmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* expected = fields.own(0);
    bool typed = kind == LUWU_BUILTIN_ERR_INVALIDTYPE;
    bool missing = typed && !fields.hasvalue();
    addargumentposition(b, fields.at(LUWU_CONTEXT_SUBJECT), fields.at(LUWU_CONTEXT_OPERATION), missing);
    if (ttisnil(expected))
        return;

    luaL_addstring(b, " (");
    addvariantstring(b, expected);
    if (typed)
    {
        luaL_addstring(b, " expected");
        if (!missing)
        {
            luaL_addstring(b, ", got ");
            luaL_addstring(b, fields.type(b->L, LUWU_CONTEXT_VALUE));
        }
    }
    luaL_addchar(b, ')');
}

// How the message of a Defect ends, for the variants whose name doesn't already say that there's a bug
static const char* const kDefectEnding = "; this is most likely a bug";

// Adds the message of a variant that expected something of its value, by the error's blame:
// - Failure: "resize: 'count' isn't zero or positive: -3"
// - Misuse: "'resize': argument 'count' must be zero or positive, got -3"
// - Defect: "'resize' expected 'count' to be zero or positive but it's unexpectedly -3; this is most likely a bug"
static void addexpectationmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    bool luaukind = kind == LUWU_BUILTIN_ERR_INVALIDVALUE || kind == LUWU_BUILTIN_ERR_INVALIDTYPE;
    bool luauargument = luaukind && ttisnumber(fields.at(LUWU_CONTEXT_SUBJECT)) && ttisnil(fields.at(LUWU_CONTEXT_KIND));
    bool typed = kind == LUWU_BUILTIN_ERR_INVALIDTYPE;
    const char* ending = "";
    if (typed && !ttisstring(fields.own(0)))
    {
        // built without the type it expected
        addoperation(b, fields, false, ": ");
        luaL_addstring(b, "invalid type");
    }
    else if (fields.blame == LUWU_BLAME_DEFECT)
    {
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextsubject(b, fields, false);
        addexpectation(b, kind, fields, EXPECTED_TO);
        if (showsgot(kind, fields))
        {
            luaL_addstring(b, " but it's unexpectedly ");
            addgot(b, kind, fields);
        }
        ending = kDefectEnding;
    }
    else if (fields.blame == LUWU_BLAME_MISUSE && luauargument)
    {
        addluauargumentmessage(b, kind, fields);
    }
    else if (fields.blame == LUWU_BLAME_MISUSE)
    {
        addoperation(b, fields, true, ": ");
        addcontextsubject(b, fields, true);
        addexpectation(b, kind, fields, EXPECTED_MUST);
        // an InvalidType without a value is about a missing argument: it "got nothing"
        if (typed || showsgot(kind, fields))
        {
            luaL_addstring(b, ", got ");
            addgot(b, kind, fields);
        }
    }
    else
    {
        addoperation(b, fields, false, ": ");
        addcontextsubject(b, fields, false);
        addexpectation(b, kind, fields, EXPECTED_ISNT);
        if (showsgot(kind, fields))
        {
            luaL_addstring(b, typed ? ", it's " : ": ");
            addgot(b, kind, fields);
        }
    }

    const TValue* reason = fields.own(kind == LUWU_BUILTIN_ERR_OUTOFRANGE ? 2 : luaukind ? 1 : 0);
    if (!ttisnil(reason))
    {
        luaL_addstring(b, " (");
        addvariantstring(b, reason);
        luaL_addchar(b, ')');
    }
    luaL_addstring(b, ending);
}

// Adds the message of variant `kind` for a Misuse: what the caller has to do differently. Returns false when the variant
// has one message for every blame.
static bool addmisusemessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* reason = fields.own(0);
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_NOTFOUND:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must exist, but it was not found");
        break;
    case LUWU_BUILTIN_ERR_ALREADYEXISTS:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must not exist yet, but it already does");
        break;
    case LUWU_BUILTIN_ERR_PERMISSIONDENIED:
        addoperation(b, fields, true, ": ");
        luaL_addstring(b, "the caller must have permission for ");
        addcontextthing(b, fields);
        luaL_addstring(b, ", but it was denied");
        break;
    case LUWU_BUILTIN_ERR_OVERFLOW:
    case LUWU_BUILTIN_ERR_UNDERFLOW:
    {
        bool overflow = kind == LUWU_BUILTIN_ERR_OVERFLOW;
        addoperation(b, fields, true, ": ");
        if (fields.hasvalue())
            addcontextvalue(b, fields);
        else
            luaL_addstring(b, "the result");
        if (ttisnil(fields.own(0)))
        {
            luaL_addstring(b, overflow ? " must not overflow" : " must not underflow");
        }
        else
        {
            luaL_addstring(b, " must fit in ");
            addvariantstring(b, fields.own(0));
            luaL_addstring(b, overflow ? ", but it's too large" : ", but it's too small");
        }
        reason = fields.own(1);
        break;
    }
    case LUWU_BUILTIN_ERR_CANNOTBEPARSED:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must be in a format that can be parsed");
        break;
    case LUWU_BUILTIN_ERR_UNSUPPORTED:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "can't be used here because it isn't supported");
        break;
    case LUWU_BUILTIN_ERR_INVALIDSTATE:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "can't be used in this state");
        break;
    case LUWU_BUILTIN_ERR_TIMEDOUT:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "wasn't given enough time to finish");
        break;
    case LUWU_BUILTIN_ERR_CONTRACTBROKEN:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must meet its requirements, but it doesn't");
        break;
    case LUWU_BUILTIN_ERR_DISCONNECTED:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must stay connected, but it disconnected");
        break;
    case LUWU_BUILTIN_ERR_FULL:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must have room, but it's full");
        break;
    case LUWU_BUILTIN_ERR_EMPTY:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must not be empty, but it is");
        break;
    case LUWU_BUILTIN_ERR_UNAVAILABLE:
        addoperation(b, fields, true, ": ");
        addcontextthing(b, fields);
        luaL_addstring(b, " must be available, but it's temporarily unavailable");
        break;
    default:
        return false;
    }
    addvariantdetail(b, reason);
    return true;
}

// Adds the message of variant `kind` for a Defect: what the raising code relied on. Returns false when the variant has
// one message for every blame.
static bool adddefectmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* reason = fields.own(0);
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_NOTFOUND:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " to exist but it unexpectedly wasn't found");
        break;
    case LUWU_BUILTIN_ERR_ALREADYEXISTS:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " not to exist yet but it unexpectedly does");
        break;
    case LUWU_BUILTIN_ERR_PERMISSIONDENIED:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected to have permission for ");
        addcontextthing(b, fields);
        luaL_addstring(b, " but it was unexpectedly denied");
        break;
    case LUWU_BUILTIN_ERR_OVERFLOW:
    case LUWU_BUILTIN_ERR_UNDERFLOW:
    {
        bool overflow = kind == LUWU_BUILTIN_ERR_OVERFLOW;
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        if (fields.hasvalue())
            addcontextvalue(b, fields);
        else
            luaL_addstring(b, "the result");
        if (ttisnil(fields.own(0)))
        {
            luaL_addstring(b, overflow ? " not to overflow" : " not to underflow");
            luaL_addstring(b, " but it unexpectedly did");
        }
        else
        {
            luaL_addstring(b, " to fit in ");
            addvariantstring(b, fields.own(0));
            luaL_addstring(b, overflow ? " but it's unexpectedly too large" : " but it's unexpectedly too small");
        }
        reason = fields.own(1);
        break;
    }
    case LUWU_BUILTIN_ERR_CANNOTBEPARSED:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " to parse but it unexpectedly didn't");
        break;
    case LUWU_BUILTIN_ERR_UNSUPPORTED:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "unexpectedly needed something that isn't supported");
        break;
    case LUWU_BUILTIN_ERR_INVALIDSTATE:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "unexpectedly reached an invalid state");
        break;
    case LUWU_BUILTIN_ERR_TIMEDOUT:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "unexpectedly timed out");
        break;
    case LUWU_BUILTIN_ERR_CONTRACTBROKEN:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " to meet its requirements but it unexpectedly doesn't");
        break;
    case LUWU_BUILTIN_ERR_DISCONNECTED:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " to stay connected but it unexpectedly disconnected");
        break;
    case LUWU_BUILTIN_ERR_FULL:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " to have room but it's unexpectedly full");
        break;
    case LUWU_BUILTIN_ERR_EMPTY:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " not to be empty but it unexpectedly is");
        break;
    case LUWU_BUILTIN_ERR_UNAVAILABLE:
        addoperation(b, fields, true, " ");
        luaL_addstring(b, "expected ");
        addcontextthing(b, fields);
        luaL_addstring(b, " to be available but it's unexpectedly unavailable");
        break;
    default:
        return false;
    }
    addvariantdetail(b, reason);
    luaL_addstring(b, kDefectEnding);
    return true;
}

// Adds "what was not found"-style messages: the context's value and `after` when there's a value and `alone` when there
// isn't, then the variant's reason after a colon
static void addsubjectmessage(luaL_Strbuf* b, const VariantFields& fields, const char* alone, const char* after)
{
    if (!fields.hasvalue())
    {
        luaL_addstring(b, alone);
    }
    else
    {
        addcontextvalue(b, fields);
        luaL_addstring(b, after);
    }
    addvariantdetail(b, fields.own(0));
}

// Whether variant `kind` expected something of its value, so its message says what that was and what it got
static bool isexpectation(LuwuBuiltinClass kind)
{
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_INVALIDVALUE:
    case LUWU_BUILTIN_ERR_INVALIDTYPE:
    case LUWU_BUILTIN_ERR_FRACTIONAL:
    case LUWU_BUILTIN_ERR_NAN:
    case LUWU_BUILTIN_ERR_INFINITE:
    case LUWU_BUILTIN_ERR_NEGATIVE:
    case LUWU_BUILTIN_ERR_POSITIVE:
    case LUWU_BUILTIN_ERR_OUTOFRANGE:
        return true;
    default:
        return false;
    }
}

// Adds the message of error variant `kind` to `b`. The variants a program raises read differently for each blame. The
// ones only the VM raises have one message, like `AssertionFailed`, `Unreachable`, `Unimplemented`, and `Interrupt`.
static void addvariantmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    if (isexpectation(kind))
    {
        addexpectationmessage(b, kind, fields);
        return;
    }
    if (fields.blame == LUWU_BLAME_MISUSE && addmisusemessage(b, kind, fields))
        return;
    if (fields.blame == LUWU_BLAME_DEFECT && adddefectmessage(b, kind, fields))
        return;

    lua_State* L = b->L;
    const TValue* first = fields.own(0);
    const TValue* second = fields.own(1);
    addoperation(b, fields, false, ": ");

    switch (kind)
    {
    case LUWU_BUILTIN_ERR_DIVISIONBYZERO:
        if (!fields.hasvalue())
        {
            luaL_addstring(b, "attempt to divide by zero");
            break;
        }
        luaL_addstring(b, "attempt to divide ");
        addcontextvalue(b, fields);
        luaL_addstring(b, " by zero");
        break;
    case LUWU_BUILTIN_ERR_OVERFLOW:
    case LUWU_BUILTIN_ERR_UNDERFLOW:
    {
        bool overflow = kind == LUWU_BUILTIN_ERR_OVERFLOW;
        // a raiser that can't build the value, like a power too large to compute, leaves it out
        if (!fields.hasvalue())
            luaL_addstring(b, "the result");
        else
            addcontextvalue(b, fields);
        if (ttisnil(first))
        {
            luaL_addstring(b, overflow ? " overflowed" : " underflowed");
        }
        else
        {
            luaL_addstring(b, overflow ? " is too large for " : " is too small for ");
            addmodename(b, first);
        }
        addvariantdetail(b, second);
        break;
    }
    case LUWU_BUILTIN_ERR_CANNOTBEPARSED:
        luaL_addstring(b, "couldn't parse");
        if (fields.hasvalue())
        {
            luaL_addchar(b, ' ');
            addcontextvalue(b, fields);
        }
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_UNIMPLEMENTED:
        luaL_addstring(b, "not implemented yet");
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_UNSUPPORTED:
        luaL_addstring(b, "not supported");
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_NOTFOUND:
        addsubjectmessage(b, fields, "not found", " was not found");
        break;
    case LUWU_BUILTIN_ERR_ALREADYEXISTS:
        addsubjectmessage(b, fields, "already exists", " already exists");
        break;
    case LUWU_BUILTIN_ERR_PERMISSIONDENIED:
        luaL_addstring(b, "permission denied");
        if (fields.hasvalue())
        {
            luaL_addstring(b, " for ");
            addcontextvalue(b, fields);
        }
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_INVALIDSTATE:
        luaL_addstring(b, "invalid state");
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_TIMEDOUT:
        luaL_addstring(b, "timed out");
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_CONTRACTBROKEN:
        addsubjectmessage(b, fields, "requirements not met", " doesn't meet its requirements");
        break;
    case LUWU_BUILTIN_ERR_DISCONNECTED:
        addsubjectmessage(b, fields, "disconnected", " disconnected");
        break;
    case LUWU_BUILTIN_ERR_FULL:
        addsubjectmessage(b, fields, "full", " is full");
        break;
    case LUWU_BUILTIN_ERR_EMPTY:
        addsubjectmessage(b, fields, "empty", " is empty");
        break;
    case LUWU_BUILTIN_ERR_UNAVAILABLE:
        addsubjectmessage(b, fields, "temporarily unavailable", " is temporarily unavailable");
        break;
    case LUWU_BUILTIN_ERR_INTERRUPT:
        luaL_addstring(b, "interrupted");
        addvariantdetail(b, first);
        break;
    case LUWU_BUILTIN_ERR_RUNTIME:
        if (ttisnil(second))
            luaL_addstring(b, "runtime error");
        else
            addvariantstring(b, second);
        break;
    case LUWU_BUILTIN_ERR_NOTINDEXABLE:
    {
        const TValue* index = fields.own(3);
        luaL_addstring(b, "attempt to index ");
        luaL_addstring(b, fields.type(L, ownindex(2)));
        addvariantname(b, fields, 0);
        luaL_addstring(b, " with ");
        if (ttisstring(index) && tsvalue(index)->len <= kQuotedKeyLimit && !fields.isopaque(ownindex(3)))
        {
            luaL_addchar(b, '\'');
            luaL_addstring(b, svalue(index));
            luaL_addchar(b, '\'');
        }
        else
        {
            luaL_addstring(b, fields.type(L, ownindex(3)));
        }
        break;
    }
    case LUWU_BUILTIN_ERR_INVALIDKEY:
        if (ttisnil(second))
            luaL_addstring(b, "table index is nil");
        else if (ttisnumber(second) && luai_numisnan(nvalue(second)))
            luaL_addstring(b, "table index is NaN");
        else if (ttisvector(second) && luai_vecisnan(vvalue(second)))
            luaL_addstring(b, "table index contains NaN");
        else if (ttistag(second) && luaY_hasnan(second))
            luaL_addstring(b, "table index is a tag whose payload is NaN");
        else
            luaL_addstring(b, "invalid table index");
        break;
    case LUWU_BUILTIN_ERR_NOTCALLABLE:
        luaL_addstring(b, "attempt to call a ");
        luaL_addstring(b, fields.type(L, ownindex(2)));
        luaL_addstring(b, " value");
        addvariantname(b, fields, 0);
        break;
    case LUWU_BUILTIN_ERR_INVALIDOPERATION:
        addoperationmessage(b, L, fields);
        break;
    case LUWU_BUILTIN_ERR_MISSINGMEMBER:
        addmissingmembermessage(b, L, fields);
        break;
    case LUWU_BUILTIN_ERR_READONLY:
        addreadonlymessage(b, fields);
        break;
    case LUWU_BUILTIN_ERR_NOTYIELDABLE:
        luaL_addstring(b, "attempt to yield across metamethod/C-call boundary");
        break;
    case LUWU_BUILTIN_ERR_STACKOVERFLOW:
        luaL_addstring(b, fields.subkind == 1 ? "C stack overflow" : "stack overflow");
        break;
    case LUWU_BUILTIN_ERR_ASSERTIONFAILED:
        if (ttisnil(first))
            luaL_addstring(b, "assertion failed!");
        else
            addvariantstring(b, first);
        addvariantdetail(b, second);
        break;
    case LUWU_BUILTIN_ERR_UNREACHABLE:
        luaL_addstring(b, "reached code that should be unreachable");
        addvariantdetail(b, first);
        addinvariants(b, second);
        break;
    default:
        LUAU_ASSERT(!"not an error variant");
    }
}

// An error variant's class. Its members are its positions, which are its constructor's parameters, then `context` and,
// for every variant but Runtime, the message that `message` replaces its own with.
struct ErrorVariant
{
    LuwuBuiltinClass kind;
    // Its lua_ErrorVariant, or kNotPublic
    int publicvariant;
    // The class's name, which is also its member of `Error`
    const char* name;
    // What `typeof` gives its objects
    const char* typeofname;
    const luaR_NativeMember* members;
    int count;
    lua_CFunction init;
    // The number of positions, and the offset of `context` with it
    int positions;
    // The positions that are also the `subject` and the `value` of the error's context, -1 for none
    int subject;
    int value;
    // The blame its objects start with
    LuwuErrorBlame blame;

    // The offsets of the members every variant has after its positions
    int contextoffset() const
    {
        return positions;
    }
    int blameoffset() const
    {
        return positions + 1;
    }
    // The offset of the message that `message` sets, or -1 for a Runtime. Its message is a position.
    int replacementoffset() const
    {
        return kind == LUWU_BUILTIN_ERR_RUNTIME ? -1 : positions + 2;
    }
};

// The `publicvariant` of a variant that C code can't build
static const int kNotPublic = -1;

// Where an error record holds position `position` of `variant`: in the context's fields or after them
static int recordindex(const ErrorVariant& variant, int position)
{
    if (position == variant.subject)
        return LUWU_CONTEXT_SUBJECT;
    if (position == variant.value)
        return LUWU_CONTEXT_VALUE;

    int incontext = (variant.subject >= 0 && variant.subject < position) + (variant.value >= 0 && variant.value < position);
    return ownindex(position - incontext);
}

// The members of the `Error.Context` that `value` is, or NULL when it isn't one
static const TValue* contextmembers(lua_State* L, const TValue* value)
{
    bool iscontext = ttisobject(value) && objectvalue(value)->lclass == builtinclass(L, LUWU_BUILTIN_ERRORCONTEXT);
    return iscontext ? luaR_members(objectvalue(value)) : NULL;
}

// Whether variant `kind` always has a value. A nil one is then what the program passed. For the other variants nil means
// that no value was given.
static bool takesnil(LuwuBuiltinClass kind)
{
    return kind == LUWU_BUILTIN_ERR_INVALIDVALUE || kind == LUWU_BUILTIN_ERR_INVALIDTYPE;
}

// Writes `value` to `out` as an error record's value. `value` is what a program gives as the value of a variant `kind`.
static void setgivenvalue(
    lua_State* L,
    LuwuBuiltinClass kind,
    TValue* out,
    const TValue* value
)
{
    if (ttisnil(value) && !takesnil(kind))
    {
        luaR_setnovalue(out);
    }
    else
    {
        setobj(L, out, value);
    }
}

// Reads the `Option` in a context's `value` to `out` as an error record's value. Code can write any value to the
// field: one that isn't an option stands for itself.
static void readcontextvalue(lua_State* L, const TValue* option, TValue* out)
{
    if (ttisnil(option) || ttissymnone(option))
    {
        luaR_setnovalue(out);
    }
    else if (luaY_isbuiltin(L->global, option, LUWU_BUILTIN_SOME))
    {
        luaR_getpayload(L, option, out);
    }
    else
    {
        setobj(L, out, option);
    }
}

// Writes an error record's `value` to the `value` of `context` as an `Option`. Storing into the context needs no barrier
// because it's a new object.
static void writecontextvalue(lua_State* L, Object* context, const TValue* value)
{
    TValue* field = &luaR_members(context)[LUWU_CONTEXT_VALUE];
    if (luaR_isnovalue(value))
    {
        setsymnonevalue(field);
    }
    else
    {
        luaR_setpayload(L, field, LUWU_BUILTIN_SOME, value);
    }
}

// Writes an error record's `value` to `out` as the position of `kind` that has the context's value. Without a value the
// position is nil, or `none` for the variants where nil is a value.
static void setvalueposition(lua_State* L, LuwuBuiltinClass kind, TValue* out, const TValue* value)
{
    if (!luaR_isnovalue(value))
    {
        setobj(L, out, value);
    }
    else if (takesnil(kind))
    {
        setsymnonevalue(out);
    }
    else
    {
        setnilvalue(out);
    }
}

static void setvariantmember(lua_State* L, Object* object, int member, const TValue* value)
{
    setobj(L, &luaR_members(object)[member], value);
    luaC_barrier(L, object, value);
}

// `Error.NotFound(subject, reason)`: takes the variant's positions and builds a context that holds the same values. The context
// doesn't name a function until `error` raises the variant (luaR_nameerror).
template<LuwuBuiltinClass Kind>
static int variantinit(lua_State* L)
{
    const ErrorVariant& variant = variantinfo(Kind);
    Object* object = objectvalue(L->base);
    lua_settop(L, 1 + variant.positions);

    // A new object is white, so storing into it needs no barrier
    Object* context = luaR_newobjectuninit(L, builtinclass(L, LUWU_BUILTIN_ERRORCONTEXT));
    TValue* contextfields = luaR_members(context);
    const TValue* positions = L->base + 1;
    setnilvalue(&contextfields[LUWU_CONTEXT_OPERATION]);
    setobj(L, &contextfields[LUWU_CONTEXT_SUBJECT], variant.subject >= 0 ? &positions[variant.subject] : luaO_nilobject);
    setnilvalue(&contextfields[LUWU_CONTEXT_KIND]);
    TValue given;
    if (variant.value >= 0)
    {
        setgivenvalue(L, Kind, &given, &positions[variant.value]);
    }
    else
    {
        luaR_setnovalue(&given);
    }
    writecontextvalue(L, context, &given);
    setnilvalue(&contextfields[LUWU_CONTEXT_LABEL]);

    for (int i = 0; i < variant.positions; i++)
        setvariantmember(L, object, i, &positions[i]);
    TValue contextvalue;
    setobjectvalue(L, &contextvalue, context);
    setvariantmember(L, object, variant.contextoffset(), &contextvalue);
    setvariantmember(L, object, variant.blameoffset(), &L->global->errorblames[variant.blame]);
    return 0;
}

// Sets the members of a new `object` from `first` on to the class's defaults, like luaR_newobject does. A member without a
// default is nil.
static void filldefaults(lua_State* L, Object* object, int first)
{
    // `Error` gives every variant a default for `__ok`
    const TValue* defaults = object->lclass->fielddefaults;
    LUAU_ASSERT(defaults);
    for (int i = first; i < int(object->numberofmembers); i++)
        setobj(L, &luaR_members(object)[i], &defaults[i]);
}

// `Error.NotFound.with(context, reason)`: builds an object of the variant around a context. The positions that `subject`
// and `value` name are read from the context, and the call passes only the others.
template<LuwuBuiltinClass Kind>
static int variantwith(lua_State* L)
{
    const ErrorVariant& variant = variantinfo(Kind);
    luaL_checkany(L, 1);
    const TValue* context = contextmembers(L, L->base);
    if (!context)
        luaL_typeerror(L, 1, "Error.Context");
    int fromcontext = (variant.subject >= 0) + (variant.value >= 0);
    lua_settop(L, 1 + variant.positions - fromcontext);
    luaC_checkGC(L);

    // A new object is white, so storing into it needs no barrier
    Object* object = luaR_newobjectuninit(L, builtinclass(L, Kind));
    TValue* members = luaR_members(object);
    const TValue* given = L->base + 1;
    for (int i = 0; i < variant.positions; i++)
    {
        int index = recordindex(variant, i);
        if (index == LUWU_CONTEXT_VALUE)
        {
            TValue value;
            readcontextvalue(L, &context[index], &value);
            setvalueposition(L, Kind, &members[i], &value);
        }
        else
        {
            setobj(L, &members[i], index < LUWU_CONTEXT__COUNT ? &context[index] : given++);
        }
    }
    setobj(L, &members[variant.contextoffset()], L->base);
    setobj(L, &members[variant.blameoffset()], &L->global->errorblames[variant.blame]);
    filldefaults(L, object, variant.blameoffset() + 1);

    luaD_checkstack(L, 1);
    setobjectvalue(L, L->top, object);
    L->top++;
    return 1;
}

// `err:message(text)`: replaces the whole message of the error and returns the error
template<LuwuBuiltinClass Kind>
static int variantmessage(lua_State* L)
{
    Object* object = luaR_checknativeself(L, builtinclass(L, Kind), "message");
    luaL_checkany(L, 2);
    setvariantmember(L, object, variantinfo(Kind).replacementoffset(), L->base + 1);
    lua_settop(L, 1);
    return 1;
}

// Writes the values of `object`, an object of `variant`, to `flat` the way an error record holds them
static void flattenvariant(lua_State* L, const ErrorVariant& variant, const Object* object, TValue* flat)
{
    const TValue* members = luaR_members(object);
    const TValue* context = contextmembers(L, &members[variant.positions]);
    for (int i = 0; i < LUWU_ERROR_MAXFIELDS; i++)
        setobj(L, &flat[i], context && i < LUWU_CONTEXT__COUNT ? &context[i] : luaO_nilobject);
    if (context)
        readcontextvalue(L, &context[LUWU_CONTEXT_VALUE], &flat[LUWU_CONTEXT_VALUE]);
    else
        luaR_setnovalue(&flat[LUWU_CONTEXT_VALUE]);
    for (int i = 0; i < variant.positions; i++)
    {
        // The context says whether there was a value. Without a context the position does: setvalueposition writes nil or
        // `none` to it when there's no value.
        const TValue* position = &members[i];
        if (i == variant.value && (context || (takesnil(variant.kind) ? ttissymnone(position) : ttisnil(position))))
            continue;
        setobj(L, &flat[recordindex(variant, i)], &members[i]);
    }
}

// The blame of `object`, an object of `variant`
static LuwuErrorBlame blameof(lua_State* L, const ErrorVariant& variant, const Object* object)
{
    int blame = blameindex(L, &luaR_members(object)[variant.blameoffset()]);
    return blame == LUWU_BLAME__COUNT ? variant.blame : LuwuErrorBlame(blame);
}

template<LuwuBuiltinClass Kind>
static int varianttostring(lua_State* L)
{
    Object* object = luaR_checknativeself(L, builtinclass(L, Kind), "__tostring");
    const ErrorVariant& variant = variantinfo(Kind);
    int replacement = variant.replacementoffset();
    if (replacement >= 0 && !ttisnil(&luaR_members(object)[replacement]))
    {
        luaA_pushvalue(L, &luaR_members(object)[replacement]);
        luaL_tolstring(L, -1, NULL);
        return 1;
    }

    TValue flat[LUWU_ERROR_MAXFIELDS];
    flattenvariant(L, variant, object, flat);

    // A value's `__tostring` can clear the context and collect what `flat` still points to
    luaL_checkstack(L, LUWU_ERROR_MAXFIELDS + LUA_MINSTACK, "error message");
    for (int i = 0; i < LUWU_ERROR_MAXFIELDS; i++)
        luaA_pushvalue(L, &flat[i]);

    VariantFields fields = {flat, LUWU_ERROR_MAXFIELDS, 0, NULL, blameof(L, variant, object)};
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    addvariantmessage(&b, Kind, fields);
    luaL_pushresult(&b);
    return 1;
}

void luaR_fillerrorsubkind(lua_State* L, LuwuErrorRecord& record)
{
    TValue* own = &record.fields[LUWU_CONTEXT__COUNT];
    switch (record.variant)
    {
    case LUWU_BUILTIN_ERR_RUNTIME:
        // luaL_error raises every Runtime
        setsvalue(L, &own[0], luaS_newliteral(L, "library"));
        break;
    case LUWU_BUILTIN_ERR_NOTINDEXABLE:
    case LUWU_BUILTIN_ERR_NOTCALLABLE:
        if (record.subkind != LUWU_NAME_NONE)
            setsvalue(L, &own[1], luaS_new(L, kNameKindNames[record.subkind]));
        break;
    case LUWU_BUILTIN_ERR_INVALIDOPERATION:
        LUAU_ASSERT(record.subkind < TM_N);
        // the metamethod's name without its `__`, as the message has it
        setsvalue(L, &own[0], luaS_new(L, luaT_eventname[record.subkind] + 2));
        break;
    default:
        break;
    }
}

void luaR_adderrorrecord(luaL_Strbuf* b, const LuwuErrorRecord& record)
{
    if (record.message)
    {
        luaL_addlstring(b, getstr(record.message), record.message->len);
        return;
    }

    LuwuBuiltinClass kind = LuwuBuiltinClass(record.variant);
    VariantFields fields = {record.fields, record.count, record.subkind, record.opaquetypes, LuwuErrorBlame(record.blame)};
    addvariantmessage(b, kind, fields);
}

LuwuErrorBlame luaR_variantblame(LuwuBuiltinClass variant)
{
    return variantinfo(variant).blame;
}

void luaR_recordagain(lua_State* L)
{
    const Object* err = raisederr(L->ci);
    const int flags = err ? raiseflags(err) : 0;
    if (!(flags & kRaiseByTry) || !(flags & kRaiseAsMessage))
        return;

    // raising the error can end in another one, like running out of memory
    const TValue* members = luaR_members(err);
    if (L->top <= L->base || !luaO_rawequalObj(L->top - 1, &members[kPayload]))
        return;

    const ErrorVariant* variant = variantof(L, &members[kPayload]);
    LUAU_ASSERT(variant);

    luaG_clearerrorrecord(L->global);
    LuwuErrorRecord& record = L->global->errorrecord;
    record.variant = uint8_t(variant->kind);
    record.subkind = uint8_t(flags);
    record.blame = uint8_t(blameof(L, *variant, objectvalue(&members[kPayload])));
    record.count = LUWU_ERROR_MAXFIELDS;
    flattenvariant(L, *variant, objectvalue(&members[kPayload]), record.fields);
    int replacement = variant->replacementoffset();
    const TValue* message = replacement >= 0 ? &luaR_members(objectvalue(&members[kPayload]))[replacement] : luaO_nilobject;
    if (ttisstring(message))
        record.message = tsvalue(message);
    if (ttisstring(&members[kErrSource]))
    {
        record.source = tsvalue(&members[kErrSource]);
        record.line = members[kErrSource].extra[0];
    }
    if (ttisstring(&members[kErrPrefix]))
        record.prefix = tsvalue(&members[kErrPrefix]);
    if (ttistable(&members[kErrOpaqueTypes]))
    {
        for (int i = 0; i < LUWU_ERROR_MAXFIELDS; i++)
        {
            const TValue* type = luaH_getnum(hvalue(&members[kErrOpaqueTypes]), i + 1);
            record.opaquetypes[i] = ttisstring(type) ? tsvalue(type) : NULL;
        }
    }

    record.active = true;
    setpvalue(L->top - 1, &record, 0);
}

// Writes a message from the raise to `members`, the members of a new object of `variant`. The message is the reason too when
// the error has no other.
static void setmessage(lua_State* L, const ErrorVariant& variant, TValue* members, TString* message)
{
    LUAU_ASSERT(variant.replacementoffset() >= 0);
    setsvalue(L, &members[variant.replacementoffset()], message);

    int last = variant.positions - 1;
    bool hasreason = last >= 0 && strcmp(variant.members[last].name, "reason") == 0;
    if (hasreason && ttisnil(&members[last]))
        setsvalue(L, &members[last], message);
}

Object* luaR_newerrorvariant(lua_State* L)
{
    LuwuErrorRecord& record = L->global->errorrecord;
    LUAU_ASSERT(record.active);
    Class* classdef = builtinclass(L, LuwuBuiltinClass(record.variant));
    if (!classdef)
        return NULL;

    luaR_fillerrorsubkind(L, record);

    // the variant gets a context only when one of the context's fields is set
    bool hascontext = false;
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
    {
        const TValue* field = variantfield(record.fields, record.count, i);
        hascontext = hascontext || !(i == LUWU_CONTEXT_VALUE ? luaR_isnovalue(field) : ttisnil(field));
    }

    luaD_checkstack(L, 1);
    setnilvalue(L->top);
    // A new object is white, so storing into it needs no barrier
    if (hascontext)
    {
        Object* context = luaR_newobjectuninit(L, builtinclass(L, LUWU_BUILTIN_ERRORCONTEXT));
        for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
            setobj(L, &luaR_members(context)[i], variantfield(record.fields, record.count, i));
        writecontextvalue(L, context, variantfield(record.fields, record.count, LUWU_CONTEXT_VALUE));
        setobjectvalue(L, L->top, context);
    }
    // the stack anchors the context while the variant is allocated
    L->top++;

    const ErrorVariant& variant = variantinfo(LuwuBuiltinClass(record.variant));
    Object* object = luaR_newobjectuninit(L, classdef);
    TValue* members = luaR_members(object);
    for (int i = 0; i < variant.positions; i++)
    {
        const TValue* field = variantfield(record.fields, record.count, recordindex(variant, i));
        if (i == variant.value)
        {
            setvalueposition(L, variant.kind, &members[i], field);
        }
        else
        {
            setobj(L, &members[i], field);
        }
    }
    setobj(L, &members[variant.contextoffset()], L->top - 1);
    setobj(L, &members[variant.blameoffset()], &L->global->errorblames[record.blame]);
    filldefaults(L, object, variant.blameoffset() + 1);
    if (record.message)
        setmessage(L, variant, members, record.message);
    L->top--;

    TValue error;
    setobjectvalue(L, &error, object);
    setfirstraise(L, &error, record.source ? luaG_chunkmodule(L, record.source) : NULL, record.line);
    return object;
}

// The offset of `blame` in `value`, or -1 when its class doesn't implement `Error`
static int blameoffsetof(lua_State* L, const TValue* value)
{
    Class* error = L->global->errortrait;
    if (!error || !ttisobject(value) || !luaR_implements(objectvalue(value)->lclass, error))
        return -1;

    const TValue* offset = luaH_getstr(objectvalue(value)->lclass->offsetsbyname, luaS_newliteral(L, "blame"));
    LUAU_ASSERT(ttisnumber(offset));
    return int(nvalue(offset));
}

bool luaR_seterrorblame(lua_State* L, const TValue* error, LuwuErrorBlame blame)
{
    int offset = blameoffsetof(L, error);
    if (offset < 0)
        return false;

    setvariantmember(L, objectvalue(error), offset, &L->global->errorblames[blame]);
    return true;
}

// `err:failure()`, `err:misuse()`, `err:defect()`, and `err:interrupt()`: changes the error's blame and returns the error
template<LuwuErrorBlame Blame>
static int errorblame(lua_State* L)
{
    luaL_checkany(L, 1);
    if (!luaR_seterrorblame(L, L->base, Blame))
        luaL_typeerror(L, 1, "Error");
    lua_settop(L, 1);
    return 1;
}

// `err:raise(level?)`: raises the error like `error(err, level)`
static int errorraise(lua_State* L)
{
    luaL_checkany(L, 1);
    if (blameoffsetof(L, L->base) < 0)
        luaL_typeerror(L, 1, "Error");
    int level = lua_isnoneornil(L, 2) ? luaR_errorlevel(L, 1) : luaL_checkinteger(L, 2);
    lua_settop(L, 1);
    if (level > 0)
        luaR_nameerror(L, 1, level);
    return luaG_raiseatlevel(L, level);
}

// A variant's context, which isn't one of its positions
static const uint32_t kContextField = LBC_CLASSMEMBER_CONST;

// A variant overrides the `blame` of `Error`. An override needs a value, and `ErrorVariant::blame` is that value.
static const uint32_t kBlameField = LBC_CLASSMEMBER_HASDEFAULT;

// The members after a variant's positions. `Error` provides `__ok` and the methods that change its blame and raise it. Its
// objects print through `varianttostring`, and the variant itself prints like every builtin class.
#define LUWU_VARIANT_MEMBERS(kind) \
    {"context", NULL, kContextField}, \
    {"blame", NULL, kBlameField}, \
    {"replacement", NULL, LBC_CLASSMEMBER_PRIVATE}, \
    {"message", variantmessage<kind>, 0}, \
    {"__tostring", varianttostring<kind>, 0}, \
    {"with", variantwith<kind>, LBC_CLASSMEMBER_ONVALUE}, \
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE}

// `message` is one of a Runtime's positions, so it has no method to replace it
static const luaR_NativeMember kRuntimeMembers[] = {
    {"kind", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    {"context", NULL, kContextField},
    {"blame", NULL, kBlameField},
    {"__tostring", varianttostring<LUWU_BUILTIN_ERR_RUNTIME>, 0},
    {"with", variantwith<LUWU_BUILTIN_ERR_RUNTIME>, LBC_CLASSMEMBER_ONVALUE},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

static const luaR_NativeMember kNotIndexableMembers[] = {
    {"name", NULL, kPayloadField},
    {"kind", NULL, kPayloadField},
    {"indexed", NULL, kPayloadField},
    {"index", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NOTINDEXABLE),
};

static const luaR_NativeMember kInvalidKeyMembers[] = {
    {"indexed", NULL, kPayloadField},
    {"key", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDKEY),
};

static const luaR_NativeMember kNotCallableMembers[] = {
    {"name", NULL, kPayloadField},
    {"kind", NULL, kPayloadField},
    {"called", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NOTCALLABLE),
};

static const luaR_NativeMember kInvalidOperationMembers[] = {
    {"operator", NULL, kPayloadField},
    {"left", NULL, kPayloadField},
    {"right", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDOPERATION),
};

static const luaR_NativeMember kMissingMemberMembers[] = {
    {"object", NULL, kPayloadField},
    {"name", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_MISSINGMEMBER),
};

static const luaR_NativeMember kReadOnlyMembers[] = {
    {"target", NULL, kPayloadField},
    {"name", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_READONLY),
};

static const luaR_NativeMember kDivisionByZeroMembers[] = {
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_DIVISIONBYZERO),
};

static const luaR_NativeMember kNotYieldableMembers[] = {
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NOTYIELDABLE),
};

static const luaR_NativeMember kStackOverflowMembers[] = {
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_STACKOVERFLOW),
};

static const luaR_NativeMember kInvalidValueMembers[] = {
    {"subject", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDVALUE),
};

static const luaR_NativeMember kInvalidTypeMembers[] = {
    {"subject", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDTYPE),
};

static const luaR_NativeMember kAssertionFailedMembers[] = {
    {"err", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_ASSERTIONFAILED),
};

static const luaR_NativeMember kOverflowMembers[] = {
    {"value", NULL, kPayloadField},
    {"info", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_OVERFLOW),
};

static const luaR_NativeMember kUnderflowMembers[] = {
    {"value", NULL, kPayloadField},
    {"info", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNDERFLOW),
};

static const luaR_NativeMember kCannotBeParsedMembers[] = {
    {"text", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_CANNOTBEPARSED),
};

static const luaR_NativeMember kFractionalMembers[] = {
    {"subject", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_FRACTIONAL),
};

static const luaR_NativeMember kNaNMembers[] = {
    {"subject", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NAN),
};

static const luaR_NativeMember kInfiniteMembers[] = {
    {"subject", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INFINITE),
};

static const luaR_NativeMember kNegativeMembers[] = {
    {"subject", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NEGATIVE),
};

static const luaR_NativeMember kPositiveMembers[] = {
    {"subject", NULL, kPayloadField},
    {"got", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_POSITIVE),
};

static const luaR_NativeMember kUnreachableMembers[] = {
    {"reason", NULL, kPayloadField},
    {"invariants", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNREACHABLE),
};

static const luaR_NativeMember kUnimplementedMembers[] = {
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNIMPLEMENTED),
};

static const luaR_NativeMember kUnsupportedMembers[] = {
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNSUPPORTED),
};

static const luaR_NativeMember kNotFoundMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NOTFOUND),
};

static const luaR_NativeMember kAlreadyExistsMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_ALREADYEXISTS),
};

static const luaR_NativeMember kPermissionDeniedMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_PERMISSIONDENIED),
};

static const luaR_NativeMember kOutOfRangeMembers[] = {
    {"value", NULL, kPayloadField},
    {"min", NULL, kPayloadField},
    {"max", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_OUTOFRANGE),
};

static const luaR_NativeMember kInvalidStateMembers[] = {
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDSTATE),
};

static const luaR_NativeMember kTimedOutMembers[] = {
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_TIMEDOUT),
};

static const luaR_NativeMember kInterruptMembers[] = {
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INTERRUPT),
};

static const luaR_NativeMember kContractBrokenMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_CONTRACTBROKEN),
};

static const luaR_NativeMember kDisconnectedMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_DISCONNECTED),
};

static const luaR_NativeMember kFullMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_FULL),
};

static const luaR_NativeMember kEmptyMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_EMPTY),
};

static const luaR_NativeMember kUnavailableMembers[] = {
    {"subject", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNAVAILABLE),
};

#undef LUWU_VARIANT_MEMBERS

// The members of `Error.Context`, in LuwuContextField order. Code builds a context by passing the fields in a table:
// `Error.Context { operation = "fs.size", subject = "count", value = count, label = "bytes" }`.
// Code can also write its fields, to change a context before building an error from it.
static const luaR_NativeMember kErrorContextMembers[] = {
    {"operation", NULL, 0},
    {"subject", NULL, 0},
    {"kind", NULL, 0},
    {"value", NULL, 0},
    {"label", NULL, 0},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

// `Error.Context { value = "meow" }`: takes the fields from a table and wraps `value` in `Some`. An option is wrapped like any
// other value: it can be the value that caused the error. Without a value the field is `None`.
static int contextinit(lua_State* L)
{
    Object* object = objectvalue(L->base);
    lua_settop(L, 2);
    TValue novalue;
    setsymnonevalue(&novalue);
    setvariantmember(L, object, LUWU_CONTEXT_VALUE, &novalue);
    if (ttisnil(L->base + 1))
        return 0;

    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
    {
        lua_getfield(L, 2, kErrorContextMembers[i].name);
        if (i == LUWU_CONTEXT_VALUE && !ttisnil(L->top - 1))
        {
            luaR_setpayload(L, L->top - 1, LUWU_BUILTIN_SOME, L->top - 1);
        }
        if (!ttisnil(L->top - 1))
            setvariantmember(L, object, i, L->top - 1);
        lua_pop(L, 1);
    }
    return 0;
}

// `positions`, `subject`, `value`, and `blame` are ErrorVariant's fields of the same names
#define LUWU_ERROR_VARIANT(kind, publicvariant, name, members, positions, subject, value, blame) \
    {kind, publicvariant, name, "Error." name, members, int(sizeof(members) / sizeof(members[0])), variantinit<kind>, positions, subject, value, blame}

static constexpr ErrorVariant kErrorVariants[] = {
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_RUNTIME, kNotPublic, "Runtime", kRuntimeMembers, 2, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTINDEXABLE, LUA_ERROR_NOTINDEXABLE, "NotIndexable", kNotIndexableMembers, 4, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDKEY, LUA_ERROR_INVALIDKEY, "InvalidKey", kInvalidKeyMembers, 2, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTCALLABLE, LUA_ERROR_NOTCALLABLE, "NotCallable", kNotCallableMembers, 3, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDOPERATION, LUA_ERROR_INVALIDOPERATION, "InvalidOperation", kInvalidOperationMembers, 3, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_MISSINGMEMBER, LUA_ERROR_MISSINGMEMBER, "MissingMember", kMissingMemberMembers, 2, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_READONLY, LUA_ERROR_READONLY, "ReadOnly", kReadOnlyMembers, 2, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_DIVISIONBYZERO, LUA_ERROR_DIVISIONBYZERO, "DivisionByZero", kDivisionByZeroMembers, 0, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTYIELDABLE, LUA_ERROR_NOTYIELDABLE, "NotYieldable", kNotYieldableMembers, 0, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_STACKOVERFLOW, LUA_ERROR_STACKOVERFLOW, "StackOverflow", kStackOverflowMembers, 0, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDVALUE, LUA_ERROR_INVALIDVALUE, "InvalidValue", kInvalidValueMembers, 4, 0, 2, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDTYPE, LUA_ERROR_INVALIDTYPE, "InvalidType", kInvalidTypeMembers, 4, 0, 2, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_ASSERTIONFAILED, LUA_ERROR_ASSERTIONFAILED, "AssertionFailed", kAssertionFailedMembers, 2, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_OVERFLOW, LUA_ERROR_OVERFLOW, "Overflow", kOverflowMembers, 3, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNDERFLOW, LUA_ERROR_UNDERFLOW, "Underflow", kUnderflowMembers, 3, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_CANNOTBEPARSED, LUA_ERROR_CANNOTBEPARSED, "CannotBeParsed", kCannotBeParsedMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_FRACTIONAL, LUA_ERROR_FRACTIONAL, "Fractional", kFractionalMembers, 3, 0, 1, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NAN, LUA_ERROR_NAN, "NaN", kNaNMembers, 3, 0, 1, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INFINITE, LUA_ERROR_INFINITE, "Infinite", kInfiniteMembers, 3, 0, 1, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NEGATIVE, LUA_ERROR_NEGATIVE, "Negative", kNegativeMembers, 3, 0, 1, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_POSITIVE, LUA_ERROR_POSITIVE, "Positive", kPositiveMembers, 3, 0, 1, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNREACHABLE, LUA_ERROR_UNREACHABLE, "Unreachable", kUnreachableMembers, 2, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNIMPLEMENTED, LUA_ERROR_UNIMPLEMENTED, "Unimplemented", kUnimplementedMembers, 1, -1, -1, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNSUPPORTED, LUA_ERROR_UNSUPPORTED, "Unsupported", kUnsupportedMembers, 1, -1, -1, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTFOUND, LUA_ERROR_NOTFOUND, "NotFound", kNotFoundMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_ALREADYEXISTS, LUA_ERROR_ALREADYEXISTS, "AlreadyExists", kAlreadyExistsMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_PERMISSIONDENIED, LUA_ERROR_PERMISSIONDENIED, "PermissionDenied", kPermissionDeniedMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_OUTOFRANGE, LUA_ERROR_OUTOFRANGE, "OutOfRange", kOutOfRangeMembers, 4, -1, 0, LUWU_BLAME_DEFECT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDSTATE, LUA_ERROR_INVALIDSTATE, "InvalidState", kInvalidStateMembers, 1, -1, -1, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INTERRUPT, LUA_ERROR_INTERRUPT, "Interrupt", kInterruptMembers, 1, -1, -1, LUWU_BLAME_INTERRUPT),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_TIMEDOUT, LUA_ERROR_TIMEDOUT, "TimedOut", kTimedOutMembers, 1, -1, -1, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_CONTRACTBROKEN, LUA_ERROR_CONTRACTBROKEN, "ContractBroken", kContractBrokenMembers, 2, -1, 0, LUWU_BLAME_MISUSE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_DISCONNECTED, LUA_ERROR_DISCONNECTED, "Disconnected", kDisconnectedMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_FULL, LUA_ERROR_FULL, "Full", kFullMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_EMPTY, LUA_ERROR_EMPTY, "Empty", kEmptyMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNAVAILABLE, LUA_ERROR_UNAVAILABLE, "Unavailable", kUnavailableMembers, 2, -1, 0, LUWU_BLAME_FAILURE),
};

#undef LUWU_ERROR_VARIANT

static_assert(
    sizeof(kErrorVariants) / sizeof(kErrorVariants[0]) == LUWU_BUILTIN_ERR_LAST - LUWU_BUILTIN_ERR_FIRST + 1,
    "a class for every error variant"
);

// The lua_ErrorVariants that the first `count` rows have, one bit each
// allow(script-recursion): only the static_assert below calls it, at compile time
static constexpr uint64_t publicvariants(size_t count)
{
    return count == 0 ? 0
                      : publicvariants(count - 1) |
                            (kErrorVariants[count - 1].publicvariant == kNotPublic ? 0 : uint64_t(1) << kErrorVariants[count - 1].publicvariant);
}

static_assert(LUA_ERROR_COUNT < 64, "publicvariants has a bit for every lua_ErrorVariant");
static_assert(
    publicvariants(sizeof(kErrorVariants) / sizeof(kErrorVariants[0])) == (uint64_t(1) << LUA_ERROR_COUNT) - 1,
    "every lua_ErrorVariant needs a row in kErrorVariants"
);
// Error.Runtime is the only variant that isn't public
static_assert(
    sizeof(kErrorVariants) / sizeof(kErrorVariants[0]) == LUA_ERROR_COUNT + 1,
    "every error variant needs a lua_ErrorVariant of its own"
);

static const ErrorVariant& variantinfo(LuwuBuiltinClass kind)
{
    LUAU_ASSERT(kind >= LUWU_BUILTIN_ERR_FIRST && kind <= LUWU_BUILTIN_ERR_LAST);
    return kErrorVariants[kind - LUWU_BUILTIN_ERR_FIRST];
}

static LuwuErrorBlame blameoferror(lua_State* L, const TValue* error)
{
    int offset = blameoffsetof(L, error);
    if (offset < 0)
        return LUWU_BLAME_FAILURE;

    int blame = blameindex(L, &luaR_members(objectvalue(error))[offset]);
    if (blame != LUWU_BLAME__COUNT)
        return LuwuErrorBlame(blame);

    // a variant whose `blame` isn't an `Error.Blame` any more counts as what it started with
    const ErrorVariant* variant = variantof(L, error);
    return variant ? variant->blame : LUWU_BLAME_FAILURE;
}

static const ErrorVariant* variantof(lua_State* L, const TValue* value)
{
    if (!ttisobject(value))
        return NULL;

    for (const ErrorVariant& variant : kErrorVariants)
    {
        if (objectvalue(value)->lclass == builtinclass(L, variant.kind))
            return &variant;
    }
    return NULL;
}

int luaR_errorlevel(lua_State* L, int idx)
{
    const TValue* value = luaA_toobject(L, idx);
    int offset = value ? blameoffsetof(L, value) : -1;
    if (offset < 0)
        return 1;

    const TValue* blame = &luaR_members(objectvalue(value))[offset];
    return luaO_rawequalObj(blame, &L->global->errorblames[LUWU_BLAME_MISUSE]) ? 2 : 1;
}

// Sets `field` in the context of `object`, an object of `variant`. `value` is an error record's value for
// LUWU_CONTEXT_VALUE. An error without a context gets one.
static void setcontextfield(
    lua_State* L,
    const ErrorVariant& variant,
    Object* object,
    LuwuContextField field,
    const TValue* value
)
{
    // The field is set in a copy because `with` can put one context in several errors
    Object* copy = luaR_newobjectuninit(L, builtinclass(L, LUWU_BUILTIN_ERRORCONTEXT));
    TValue* fields = luaR_members(copy);
    if (const TValue* context = contextmembers(L, &luaR_members(object)[variant.contextoffset()]))
    {
        for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
            setobj(L, &fields[i], &context[i]);
    }
    else
    {
        for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
            setnilvalue(&fields[i]);
        setsymnonevalue(&fields[LUWU_CONTEXT_VALUE]);
    }

    if (field == LUWU_CONTEXT_VALUE)
    {
        writecontextvalue(L, copy, value);
    }
    else
    {
        setobj(L, &fields[field], value);
    }

    TValue contextvalue;
    setobjectvalue(L, &contextvalue, copy);
    setvariantmember(L, object, variant.contextoffset(), &contextvalue);
}

// Raises for a `value` that the type of a context's `field` doesn't allow. Every field can be nil.
static void checkcontextfield(
    lua_State* L,
    const char* functionname,
    LuwuContextField field,
    const TValue* value
)
{
    if (field == LUWU_CONTEXT_VALUE || ttisnil(value))
        return;

    char name[32];
    snprintf(name, sizeof(name), "context.%s", kErrorContextMembers[field].name);

    if (field == LUWU_CONTEXT_SUBJECT)
    {
        const TValue* parts = luaR_bundlesize(value) == 2 ? luaR_members(objectvalue(value)) : NULL;
        bool both = parts && ttisstring(&parts[0]) && ttisnumber(&parts[1]);
        if (!ttisstring(value) && !ttisnumber(value) && !both)
            luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDTYPE, functionname, name, value, "a string, a number, or a bundle of both");
        return;
    }

    if (!ttisstring(value))
        luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDTYPE, functionname, name, value, "string");

    const char* text = svalue(value);
    bool validkind = strcmp(text, "argument") == 0 || strcmp(text, "field") == 0 || strcmp(text, "value") == 0;
    if (field == LUWU_CONTEXT_KIND && !validkind)
        luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDVALUE, functionname, name, value, "\"argument\", \"field\", or \"value\"");
}

void luaR_seterrorcontext(
    lua_State* L,
    const char* functionname,
    const TValue* error,
    LuwuContextField field,
    const TValue* value
)
{
    const ErrorVariant* variant = variantof(L, error);
    if (!variant)
        luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDTYPE, functionname, "idx", error, "builtin Error variant");
    checkcontextfield(L, functionname, field, value);

    Object* object = objectvalue(error);
    if (field != LUWU_CONTEXT_VALUE)
    {
        setcontextfield(L, *variant, object, field, value);
        // the position holds what the context does
        if (field == LUWU_CONTEXT_SUBJECT && variant->subject >= 0)
            setvariantmember(L, object, variant->subject, value);
        return;
    }

    TValue given;
    setgivenvalue(L, variant->kind, &given, value);
    setcontextfield(L, *variant, object, field, &given);
    if (variant->value >= 0)
    {
        TValue position;
        setvalueposition(L, variant->kind, &position, &given);
        setvariantmember(L, object, variant->value, &position);
    }
}

Class* luaR_errorvariantclass(
    lua_State* L,
    const char* functionname,
    lua_ErrorVariant variant,
    int nargs
)
{
    const ErrorVariant* found = NULL;
    for (const ErrorVariant& candidate : kErrorVariants)
    {
        if (candidate.publicvariant == int(variant))
            found = &candidate;
    }
    LUAU_ASSERT(found);

    Class* classdef = builtinclass(L, found->kind);
    if (!classdef)
        luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDSTATE, functionname, NULL, NULL, "open the result library (luaopen_result) first");

    if (nargs > found->positions)
    {
        TValue given;
        setnvalue(&given, nargs);
        char expected[64];
        snprintf(expected, sizeof(expected), "at most %d for %s", found->positions, found->typeofname);
        luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDVALUE, functionname, "nargs", &given, expected);
    }
    return classdef;
}

void luaR_nameerror(lua_State* L, int idx, int level)
{
    const TValue* value = luaA_toobject(L, idx);
    const ErrorVariant* variant = value ? variantof(L, value) : NULL;
    if (!variant)
        return;

    Object* object = objectvalue(value);
    const TValue* context = contextmembers(L, &luaR_members(object)[variant->contextoffset()]);
    if (!context || !ttisnil(&context[LUWU_CONTEXT_OPERATION]))
        return;

    luaG_pushlevelname(L, level > 1 ? level - 1 : level);
    if (!ttisnil(L->top - 1))
    {
        setcontextfield(L, *variant, object, LUWU_CONTEXT_OPERATION, L->top - 1);
    }
    L->top--;
}

// Fills the context of a variant raised by a library function
static void setvariantcontext(
    lua_State* L,
    TValue* context,
    int argument,
    int value
)
{
    // a value index past the top is a missing argument: the value stays unset
    luaG_setvaluecontext(L, context, value != 0 ? luaA_toobject(L, value) : NULL);
    if (argument != 0)
    {
        setnvalue(&context[LUWU_CONTEXT_SUBJECT], argument);
    }
}

l_noret luaR_raisevariant(
    lua_State* L,
    LuwuBuiltinClass kind,
    int argument,
    int value,
    int nargs
)
{
    TValue context[LUWU_CONTEXT__COUNT];
    setvariantcontext(L, context, argument, value);
    luaG_raiseerror(L, kind, 0, LUWU_ERRORAT_NEARESTLUA, context, L->top - nargs, nargs);
}

l_noret luaR_raisefailure(
    lua_State* L,
    LuwuBuiltinClass kind,
    int argument,
    int value
)
{
    TValue context[LUWU_CONTEXT__COUNT];
    setvariantcontext(L, context, argument, value);
    luaG_raisefailure(L, kind, LUWU_ERRORAT_NEARESTLUA, context);
}

// `unreachable(reason, invariants?)` raises `Error.Unreachable(reason, invariants)` at the caller. Its context has the
// caller's name, as `error` would give it. `reason` can be an error, and its blame doesn't change:
// `unreachable(Error.NotFound(path))` raises a defect that holds a failure.
static int luaR_unreachable(lua_State* L)
{
    luaL_checkany(L, 1);
    if (!lua_isstring(L, 1) && blameoffsetof(L, L->base) < 0)
        luaL_typeerror(L, 1, "string or Error");
    lua_settop(L, 2);

    TValue context[LUWU_CONTEXT__COUNT];
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
        setnilvalue(&context[i]);
    luaR_setnovalue(&context[LUWU_CONTEXT_VALUE]);
    // the stack keeps the name alive
    luaG_pushlevelname(L, 1);
    setobj(L, &context[LUWU_CONTEXT_OPERATION], L->top - 1);
    luaG_raiseonpurpose(L, LUWU_BUILTIN_ERR_UNREACHABLE, context, L->base, 2);
}

// `todo(reason?)` raises `Error.Unimplemented(reason)` at the caller, without a context like `unreachable`
static int luaR_todo(lua_State* L)
{
    lua_settop(L, 1);
    luaG_raiseonpurpose(L, LUWU_BUILTIN_ERR_UNIMPLEMENTED, NULL, L->base, 1);
}

// Builds a class, records it as builtin `kind` and makes it the global `name`. `typeofname` is what `typeof` gives its
// objects.
template<size_t N>
static void addclass(
    lua_State* L,
    LuwuBuiltinClass kind,
    const char* name,
    const char* typeofname,
    const luaR_NativeMember (&members)[N],
    lua_CFunction init
)
{
    Class* classdef = luaR_newbuiltinclass(L, name, members, int(N), init);
    classdef->typeofname = luaS_new(L, typeofname);
    L->global->builtinclasses[kind] = classdef;
    lua_setglobal(L, name);
}

// Makes the class, trait, or tag on top of the stack the member `name` of `outer`, then pops it
static void addnested(lua_State* L, Class* outer, const char* name)
{
    luaR_addclassfield(L, outer, luaS_new(L, name), L->top - 1, LUAR_NEWMEMBER_CLASSVALUE);
    L->top--;
}

// Makes `classdef`, a class built from C, implement `trait` and then `second` when it isn't NULL. Neither gets arguments.
static void implementtraits(lua_State* L, Class* classdef, Class* trait, Class* second)
{
    Class* traits[] = {trait, second};
    int count = second ? 2 : 1;

    luaD_checkstack(L, 2 * count);
    for (int i = 0; i < count; i++)
    {
        setclassvalue(L, L->top + i, traits[i]);
        // the number of arguments passed to the trait
        setnvalue(L->top + count + i, 0);
    }
    L->top += 2 * count;
    classdef->stage = ClassStage::AwaitingTraits;
    luaR_implementtraits(L, classdef, L->top - 2 * count, uint32_t(count));
    L->top -= 2 * count;
}

static void implementtrait(lua_State* L, Class* classdef, Class* trait)
{
    implementtraits(L, classdef, trait, NULL);
}

static const char* const kBlameNames[] = {"Failure", "Misuse", "Defect", "Interrupt"};
static_assert(sizeof(kBlameNames) / sizeof(kBlameNames[0]) == LUWU_BLAME__COUNT, "a name for every blame");

// Prints a blame as code writes it: "Error.Blame.Misuse"
static int blametostring(lua_State* L)
{
    luaL_checkany(L, 1);
    // a blame is a tag, or an object without DebugLuwuTags (addblame)
    const TString* name = NULL;
    if (ttistag(L->base))
        name = luaY_name(L->global, tagid(L->base));
    else if (ttisobject(L->base))
        name = objectvalue(L->base)->lclass->name;
    else
        luaL_typeerror(L, 1, "Error.Blame");
    lua_pushfstring(L, "Error.Blame.%s", getstr(name));
    return 1;
}

static const luaR_NativeMember kBlameMembers[] = {
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

// Builds `Error.Blame`, an enum with a tag for each blame. Without tags, each blame is a class and every error shares one
// object of it.
static void addblame(lua_State* L, Class* error, uint32_t nestedflags)
{
    // a tag prints only its name by default. This `__tostring` gives every blame its full path.
    luaR_NativeMember members[1 + LUWU_BLAME__COUNT];
    members[0] = {"__tostring", blametostring, 0};
    for (int i = 0; i < LUWU_BLAME__COUNT; i++)
        members[1 + i] = {kBlameNames[i], NULL, nestedflags, NULL};
    Trait* blame = luaR_newbuiltintrait(L, "Blame", members, 1 + LUWU_BLAME__COUNT);

    for (int i = 0; i < LUWU_BLAME__COUNT; i++)
    {
        // Luwu Tags (rfcs/tags.md)
        if (FFlag::DebugLuwuTags)
        {
            lua_newtag(L, kBlameNames[i]);
            luaD_checkstack(L, 1);
            setclassvalue(L, L->top, blame);
            L->top++;
            lua_implementtraits(L, -2, 1);
            luaY_setouterclass(L, tagid(L->top - 1), blame);
            setobj(L, &L->global->errorblames[i], L->top - 1);
            addnested(L, blame, kBlameNames[i]);
            continue;
        }

        const int count = int(sizeof(kBlameMembers) / sizeof(kBlameMembers[0]));
        Class* classdef = luaR_newbuiltinclass(L, kBlameNames[i], kBlameMembers, count, NULL);
        lua_pushfstring(L, "Error.Blame.%s", kBlameNames[i]);
        classdef->typeofname = tsvalue(L->top - 1);
        luaC_objbarrier(L, classdef, classdef->typeofname);
        L->top--;
        classdef->isvariant = true;
        implementtrait(L, classdef, blame);

        Object* value = luaR_newobjectuninit(L, classdef);
        setobjectvalue(L, &L->global->errorblames[i], value);
        addnested(L, blame, kBlameNames[i]);
    }
    // only the variants above can implement it
    blame->isenum = true;
    addnested(L, error, "Blame");
}

// Builds `Error.Uncatchable`, a trait that needs `Error`
static void adduncatchable(lua_State* L, Class* error)
{
    Trait* trait = luaR_newbuiltintrait(L, "Uncatchable", kUncatchableMembers, int(sizeof(kUncatchableMembers) / sizeof(kUncatchableMembers[0])));
    L->global->uncatchabletrait = trait;

    luaD_checkstack(L, 1);
    setclassvalue(L, L->top, error);
    L->top++;
    luaR_setneeds(L, trait, 1);
    addnested(L, error, "Uncatchable");
}

static const uint32_t kNestedFlags = LBC_CLASSMEMBER_OWN | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_NESTED;

// The methods an option and a result have whichever variant they are, then the variants. `None` is a
// plain constant of `Option` because it's a primitive.
static const luaR_NativeMember kOptionMembers[] = {
    {"get", NULL, LBC_CLASSMEMBER_EXPECTED, NULL, true},
    {"expect", NULL, LBC_CLASSMEMBER_EXPECTED, NULL, true},
    {"Some", NULL, kNestedFlags},
    {"None", NULL, kNestedFlags},
};

static const luaR_NativeMember kResultMembers[] = {
    {"ok", NULL, LBC_CLASSMEMBER_EXPECTED, NULL, true},
    {"err", NULL, LBC_CLASSMEMBER_EXPECTED, NULL, true},
    {"expect", NULL, LBC_CLASSMEMBER_EXPECTED, NULL, true},
    {"Ok", NULL, kNestedFlags},
    {"Err", NULL, kNestedFlags},
};

// Builds the builtin enum `kind` and makes it the global `name`
template<size_t N>
static Trait* addenum(lua_State* L, LuwuBuiltinClass kind, const char* name, const luaR_NativeMember (&members)[N])
{
    Trait* enumdef = luaR_newbuiltintrait(L, name, members, int(N));
    enumdef->isenum = true;
    L->global->builtinclasses[kind] = enumdef;
    lua_setglobal(L, name);
    return enumdef;
}

// Makes the builtin class `kind` the variant `name` of `enumdef`. The class is also a global.
static void addvariant(lua_State* L, Class* enumdef, LuwuBuiltinClass kind, const char* name)
{
    Class* classdef = builtinclass(L, kind);
    classdef->isvariant = true;
    implementtrait(L, classdef, enumdef);

    luaD_checkstack(L, 1);
    setclassvalue(L, L->top, classdef);
    L->top++;
    addnested(L, enumdef, name);
}

// Luwu Tags (rfcs/tags.md): builds the tag `name` with the field `value` as a global and a variant of `enumdef`. Returns the
// tag's id. The methods in `members` go in a trait like the one of a `with` body. builtinclasses holds that trait as `kind`.
// The other `members` only fit a class.
template<size_t N>
static int addtagvariant(
    lua_State* L,
    Class* enumdef,
    LuwuBuiltinClass kind,
    const char* name,
    const char* typeofname,
    const luaR_NativeMember (&members)[N]
)
{
    luaR_NativeMember methods[N];
    int count = 0;
    for (const luaR_NativeMember& member : members)
    {
        // the VM compares tags itself, and prints the tag `Some` by its name
        bool provided = member.method && strcmp(member.name, "__eq") != 0 && !(member.flags & LBC_CLASSMEMBER_ONVALUE);
        if (provided)
            methods[count++] = {member.name, member.method, member.flags};
    }

    Trait* body = luaR_newbuiltintrait(L, name, methods, count);
    L->global->builtinclasses[kind] = body;
    // lets it need the enum, as the body of a variant can
    body->isvariant = true;
    body->typeofname = luaS_new(L, typeofname);
    luaC_objbarrier(L, body, body->typeofname);

    luaD_checkstack(L, 1);
    setclassvalue(L, L->top, enumdef);
    L->top++;
    luaR_setneeds(L, body, 1);

    int id = lua_newtagtype(L, name, "value");
    TValue tag = *(L->top - 1);

    // an `implements` list: the traits, then how many arguments each takes
    luaD_checkstack(L, 4);
    setclassvalue(L, L->top, enumdef);
    setclassvalue(L, L->top + 1, body);
    setnvalue(L->top + 2, 0);
    setnvalue(L->top + 3, 0);
    L->top += 4;
    luaR_implementlisted(L, &tag, L->top - 4, 2, LBC_IMPLEMENTS_TAGVARIANT | LBC_IMPLEMENTS_TAGBODY);
    L->top -= 4;
    luaY_setouterclass(L, id, enumdef);

    lua_pushvalue(L, -1);
    lua_setglobal(L, name);
    addnested(L, enumdef, name);
    return id;
}

// Luwu try expressions: `rawpcall(f, ...)` catches what debug.rescue does. It returns `true` and the results, or `false`,
// the error and its traceback.
static int rawpcally(lua_State* L)
{
    luaL_checkany(L, 1);

    luaE_setcatcher(L->ci, LUWU_CATCHER_RAWPCALL);
    return luaL_pcallyieldable(L, lua_gettop(L) - 1, LUA_MULTRET, 0);
}

static int rawpcallcont(lua_State* L, int status)
{
    lua_rawcheckstack(L, 2);
    if (status == LUA_OK)
    {
        lua_pushboolean(L, true);
        lua_insert(L, 1);
        return lua_gettop(L);
    }

    luaD_interruptaftercatch(L);

    // the protected call made an `Err`, unless there was no room for one
    if (status == LUA_ERRRUN)
    {
        Object* err = objectvalue(L->top - 1);
        luaR_writeerrorigin(L, err);
        const TValue* members = luaR_members(err);
        setobj2s(L, L->top - 1, &members[kPayload]);
        luaA_pushvalue(L, &members[kErrTraceback]);
    }
    else
    {
        lua_pushliteral(L, "");
    }

    lua_pushboolean(L, false);
    lua_insert(L, -3);
    return 3;
}

int luaopen_result(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    // Luwu Tags (rfcs/tags.md): `Some` and `Ok` hold one value and nothing else, so they're tags and allocate
    // nothing. `Err` has its position fields too and stays an object.
    const bool tags = FFlag::DebugLuwuTags;
    if (!tags)
    {
        addclass(L, LUWU_BUILTIN_SOME, "Some", "some", kSomeMembers, payloadinit);
        addclass(L, LUWU_BUILTIN_OK, "Ok", "ok", kOkMembers, payloadinit);
    }
    addclass(L, LUWU_BUILTIN_ERR, "Err", "err", kErrMembers, luaR_fieldsinit);

    Class* option = addenum(L, LUWU_BUILTIN_OPTION, "Option", kOptionMembers);
    if (tags)
        L->global->tags.some = addtagvariant(L, option, LUWU_BUILTIN_SOME, "Some", "some", kSomeMembers);
    else
        addvariant(L, option, LUWU_BUILTIN_SOME, "Some");
    TValue none;
    setsymnonevalue(&none);
    luaR_addclassfield(L, option, luaS_newliteral(L, "None"), &none, LUAR_NEWMEMBER_CLASSVALUE);

    Class* result = addenum(L, LUWU_BUILTIN_RESULT, "Result", kResultMembers);
    if (tags)
        L->global->tags.ok = addtagvariant(L, result, LUWU_BUILTIN_OK, "Ok", "ok", kOkMembers);
    else
        addvariant(L, result, LUWU_BUILTIN_OK, "Ok");
    addvariant(L, result, LUWU_BUILTIN_ERR, "Err");

    // `Error` is a trait whose `own const` members are its variants and `Context`
    constexpr int variantcount = int(sizeof(kErrorVariants) / sizeof(kErrorVariants[0]));
    // `Error` provides `blame`, `__ok`, and the methods. Its nested declarations come last.
    const luaR_NativeMember provided[] = {
        {"blame", NULL, 0},
        // Luwu ok operators: `private final __ok = false` on each object. The class itself is ok.
        {"__ok", NULL, LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_FINAL},
        {"failure", errorblame<LUWU_BLAME_FAILURE>, 0},
        {"misuse", errorblame<LUWU_BLAME_MISUSE>, 0},
        {"defect", errorblame<LUWU_BLAME_DEFECT>, 0},
        {"interrupt", errorblame<LUWU_BLAME_INTERRUPT>, 0},
        {"raise", errorraise, 0},
        // `module` and `line` say where the error was first raised. `caught` is the first `Err` that a `try` made for it.
        // All three are scoped to let a class that implements `Error` declare a `line` too.
        {"module", NULL, LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_CONST},
        {"line", NULL, LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_CONST},
        {"caught", NULL, LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_PRIVATE},
    };
    const int providedcount = int(sizeof(provided) / sizeof(provided[0]));
    luaR_NativeMember errormembers[providedcount + variantcount + 3];
    for (int i = 0; i < providedcount; i++)
        errormembers[i] = provided[i];

    for (int i = 0; i < variantcount; i++)
        errormembers[providedcount + i] = {kErrorVariants[i].name, NULL, kNestedFlags, NULL};
    errormembers[providedcount + variantcount] = {"Context", NULL, kNestedFlags, NULL};
    errormembers[providedcount + variantcount + 1] = {"Blame", NULL, kNestedFlags, NULL};
    errormembers[providedcount + variantcount + 2] = {"Uncatchable", NULL, kNestedFlags, NULL};
    Class* error = luaR_newbuiltintrait(L, "Error", errormembers, providedcount + variantcount + 3);
    L->global->errortrait = error;
    TValue notok;
    setbvalue(&notok, false);
    luaR_setnativedefault(L, error, "__ok", &notok);
    addblame(L, error, kNestedFlags);
    // An error is a failure unless its class gives `blame` another value
    luaR_setnativedefault(L, error, "blame", &L->global->errorblames[LUWU_BLAME_FAILURE]);
    adduncatchable(L, error);

    for (const ErrorVariant& variant : kErrorVariants)
    {
        LUAU_ASSERT(&variantinfo(variant.kind) == &variant && strcmp(variant.members[variant.positions].name, "context") == 0);
        Class* classdef = luaR_newbuiltinclass(L, variant.name, variant.members, variant.count, variant.init);
        classdef->typeofname = luaS_new(L, variant.typeofname);
        L->global->builtinclasses[variant.kind] = classdef;
        classdef->isvariant = true;
        implementtraits(L, classdef, error, variant.kind == LUWU_BUILTIN_ERR_UNREACHABLE ? L->global->uncatchabletrait : NULL);
        addnested(L, error, variant.name);
    }

    const int contextcount = int(sizeof(kErrorContextMembers) / sizeof(kErrorContextMembers[0]));
    Class* context = luaR_newbuiltinclass(L, "Context", kErrorContextMembers, contextcount, contextinit);
    context->typeofname = luaS_newliteral(L, "Error.Context");
    L->global->builtinclasses[LUWU_BUILTIN_ERRORCONTEXT] = context;
    addnested(L, error, "Context");
    lua_setglobal(L, "Error");

    lua_pushcfunction(L, luaR_unreachable, "unreachable");
    lua_setglobal(L, "unreachable");
    lua_pushcfunction(L, luaR_todo, "todo");
    lua_setglobal(L, "todo");
    lua_pushcclosurek(L, rawpcally, "rawpcall", 0, rawpcallcont);
    lua_setglobal(L, "rawpcall");

    setnonemetatable(L);
    return 0;
}
