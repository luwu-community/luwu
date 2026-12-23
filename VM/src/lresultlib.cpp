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
// and `Err` are builtin classes made with luaR_newnativeclass.
//
// An option is a tag made by `Some`, or `none` when it's empty. The global `None` holds the `none` primitive, and an
// empty option allocates nothing. Without DebugLuwuTags, `Some` and `Ok` make objects instead of tags.
//
// The metatable of the `none` type provides `get` and `expect`. Its `__index` runs only when code indexes `none`. No
// other operation on `none` is slower because of it.
//
// A result is a tag made by `Ok` or an object made by `Err`. Tags and `Err` objects hold their value in their first
// field. An `Err` object also has fields for the place its error was raised. A `try` expression fills them in.

static LuauClass* builtinclass(lua_State* L, LuwuBuiltinClass kind)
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
// The fields of an `Err`. One that `try` made has its saved frames after them (luaR_newcaughterr).
static const int kErrFields = 4;

template<LuwuBuiltinClass Kind>
static LuauObject* checkpayload(lua_State* L, const char* method)
{
    return luaR_checknativeself(L, builtinclass(L, Kind), method);
}

// `__init` for `Some` and `Ok`, which hold any value, nil and `none` included. Without an argument they hold nil. The
// slot after the object isn't an argument then: it's stale stack the collector doesn't mark.
static int payloadinit(lua_State* L)
{
    LuauObject* holder = objectvalue(L->base);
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
    LuauClass* classdef = builtinclass(L, kind);
    if (!classdef)
        luaG_runerror(L, "open the result library (luaopen_result) before building an Ok, Err or Some");

    // Luwu Tags (rfcs/tags.md): a `Some` or `Ok` is a tag, which allocates nothing. `value` may be `out`.
    TValue payload = *value;
    if (classdef->tagid >= 0)
    {
        luaY_settag(L, out, classdef->tagid, &payload);
        return;
    }

    // A new object is white, so storing into it needs no barrier
    LuauObject* object = luaR_newobjectuninit(L, classdef);
    TValue* members = luaR_members(object);
    setobj(L, &members[kPayload], &payload);
    for (int i = kPayload + 1; i < int(object->numberofmembers); i++)
        setnilvalue(&members[i]);
    setobjectvalue(L, out, object);
}

LuauObject* luaR_newcaughterr(lua_State* L, const TValue* error, int levels)
{
    LuauClass* classdef = builtinclass(L, LUWU_BUILTIN_ERR);
    if (!classdef)
        return NULL;

    LUAU_ASSERT(classdef->numberofinstancemembers == uint32_t(kErrFields));
    uint32_t nummembers = uint32_t(kErrFields + luaG_savedframecount(levels));
    LuauObject* object = luaM_newgco(L, LuauObject, luaR_objectsize(nummembers), L->activememcat);
    luaC_init(L, object, LUA_TOBJECT);
    object->storagekind = LUAR_STORAGE_NONE;
    object->lclass = classdef;
    object->numberofmembers = nummembers;

    // Until luaR_writeerrorigin runs, `module` holds the frame that raised the error and `traceback` the number of frames
    TValue* members = luaR_members(object);
    setobj(L, &members[kPayload], error);
    int line = luaG_saveraisingframe(L, &members[kErrModule]);
    setnilvalue(&members[kErrLine]);
    if (line > 0)
        setnvalue(&members[kErrLine], line);
    setnvalue(&members[kErrTraceback], levels);
    luaG_saveframes(L, levels, &members[kErrFields]);
    return object;
}

void luaR_writeerrorigin(lua_State* L, LuauObject* object)
{
    TValue* members = luaR_members(object);
    bool isErr = object->lclass == builtinclass(L, LUWU_BUILTIN_ERR);
    bool unwritten = isErr && object->numberofmembers > uint32_t(kErrFields) && ttisnumber(&members[kErrTraceback]);
    if (!unwritten)
        return;

    TString* traceback = luaG_savedtraceback(L, &members[kErrFields], int(nvalue(&members[kErrTraceback])));
    TString* module = luaG_savedmodule(L, &members[kErrModule]);

    setsvalue(L, &members[kErrTraceback], traceback);
    luaC_barrier(L, object, &members[kErrTraceback]);
    setnilvalue(&members[kErrModule]);
    if (module)
    {
        setsvalue(L, &members[kErrModule], module);
        luaC_barrier(L, object, &members[kErrModule]);
    }
}

void luaR_wrapresult(lua_State* L, StkId ra, bool caught)
{
    if (caught && !ttisnil(ra + 1))
    {
        LUAU_ASSERT(ttisobject(ra + 1) && objectvalue(ra + 1)->lclass == builtinclass(L, LUWU_BUILTIN_ERR));
        setobj2s(L, ra, ra + 1);
        return;
    }

    luaR_setpayload(L, ra, caught ? LUWU_BUILTIN_ERR : LUWU_BUILTIN_OK, ra);
}

bool luaR_getpayload(lua_State* L, const TValue* value, TValue* out)
{
    // Luwu Tags (rfcs/tags.md): a `Some` or `Ok` that's a tag
    LuauClass* classdef = luaY_instanceclass(L->global, value);
    bool holdsPayload = classdef && (classdef == builtinclass(L, LUWU_BUILTIN_SOME) || classdef == builtinclass(L, LUWU_BUILTIN_OK) ||
                                     classdef == builtinclass(L, LUWU_BUILTIN_ERR));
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
    if (L->base < L->top && ttistag(L->base) && luaY_classof(L->global, L->base) == builtinclass(L, Kind))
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
    LuauObject* holder = checkpayload<Kind>(L, "__eq");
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
        LuauObject* holder = objectvalue(L->base);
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

// `expect` of an `Err` raises: the message and the error, or without a message the error itself, which keeps an error
// that isn't a string intact
static int errexpect(lua_State* L)
{
    LuauObject* failed = checkpayload<LUWU_BUILTIN_ERR>(L, "expect");
    const char* message = luaL_optstring(L, 2, NULL);
    luaA_pushvalue(L, &luaR_members(failed)[kPayload]);
    if (!message)
        return lua_raise(L);

    luaL_error(L, "%s: %s", message, luaL_tolstring(L, -1, NULL));
}

// The fast methods of `Some`, `Ok` and `Err` (luaR_FastMethod): each gives the one field or `none`

static int payloadgetfast(lua_State* L, LuauObject* holder, StkId res, StkId args, int nargs)
{
    setobj2s(L, res, &luaR_members(holder)[kPayload]);
    return 1;
}

// `expect` of a `Some` or an `Ok`. A message that isn't a string is left to the C method, which converts or refuses it.
static int payloadexpectfast(lua_State* L, LuauObject* holder, StkId res, StkId args, int nargs)
{
    if (nargs >= 1 && !ttisnil(args) && !ttisstring(args))
        return -1;
    return payloadgetfast(L, holder, res, args, nargs);
}

static int nonefast(lua_State* L, LuauObject* holder, StkId res, StkId args, int nargs)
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
        luaL_error(L, "%s", message);
    luaL_error(L, "expected a value, but got none");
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
// `Error` is a frozen table until enums and nested classes exist. Each variant's fields are its positions, so
// `Error.Overflow(value, info)` matches `is Error.Overflow(got, mode)`. The VM and the libraries raise them through the
// error record (luaG_raiseerror), which `try` turns into an object of the variant and `pcall` into the variant's
// message. `__tostring` gives that message without the position.

// The `kind` of an `Error.Runtime`, by LuwuRuntimeKind
static const char* const kRuntimeKindNames[] = {
    "Other",
    "Type",
    "Member",
    "Library",
};

static_assert(sizeof(kRuntimeKindNames) / sizeof(kRuntimeKindNames[0]) == LUWU_RUNTIME__COUNT, "a name for every runtime kind");

// The `kind` of an `Error.NotIndexable` or an `Error.NotCallable`, by LuwuNameKind; LUWU_NAME_NONE has none
static const char* const kNameKindNames[] = {
    NULL,
    "Local",
    "Global",
    "Field",
    "Upvalue",
    "Method",
};

// The position `index` of the `count` values at `fields`, or nil past them
static const TValue* variantfield(const TValue* fields, int count, int index)
{
    return index < count ? &fields[index] : luaO_nilobject;
}

// Adds `value` to `b` the way a constructor call in `__tostring` shows it
static void addvariantvalue(luaL_Strbuf* b, const TValue* value)
{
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

// The positions of an error variant and what the error record knows about them besides their values
struct VariantFields
{
    const TValue* values;
    int count;
    // the record's subkind, 0 for an object of the variant
    uint8_t subkind;
    // the type names of positions that hold an opaque value's placeholder, or NULL
    TString* const* opaquetypes;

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

    // Position `index` of a variant that takes a context, counted after the context
    const TValue* own(int index) const
    {
        return at(LUWU_CONTEXT__COUNT + index);
    }
};

// Adds " (local 'foo')" when position `nameindex` holds a name and the next one how it was reached, `Local`, which the
// message gives in lowercase
static void addvariantname(luaL_Strbuf* b, const VariantFields& fields, int nameindex)
{
    const TValue* name = fields.at(nameindex);
    const TValue* kind = fields.at(nameindex + 1);
    if (!ttisstring(name) || !ttisstring(kind) || tsvalue(kind)->len == 0)
        return;

    luaL_addstring(b, " (");
    luaL_addchar(b, char(tolower(svalue(kind)[0])));
    luaL_addstring(b, svalue(kind) + 1);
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
    if (!ttisstring(fields.at(0)))
    {
        luaL_addstring(b, "invalid operation");
        return;
    }

    const char* op = svalue(fields.at(0));
    const char* left = fields.type(L, 1);
    const char* right = fields.type(L, 2);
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

// The message of a missing member (MissingMember). A record's subkind 1 says the class in `object` stands for one of
// its objects, which is how an opaque class's private field reads as missing.
static void addmissingmembermessage(luaL_Strbuf* b, lua_State* L, const VariantFields& fields)
{
    // a variant built without the member's name
    if (!ttisstring(fields.at(1)))
    {
        luaL_addstring(b, "missing member");
        return;
    }

    const TValue* object = fields.at(0);
    const char* name = svalue(fields.at(1));
    char text[LUA_BUFFERSIZE];

    const LuauClass* classdef = NULL;
    bool onobject = false;
    if (ttisclass(object))
    {
        classdef = classvalue(object);
        onobject = fields.subkind == 1;
    }
    // Luwu Tags (rfcs/tags.md): a tag class's value misses a member like an object
    else if (const LuauClass* instanceclass = luaY_instanceclass(L->global, object))
    {
        classdef = instanceclass;
        onobject = true;
    }

    // Luwu Traits (rfcs/classes/traits.md): the class has the member, but only for reads through the class value
    const char* statickind = onobject ? luaR_staticmemberkind(classdef, tsvalue(fields.at(1))) : NULL;

    if (!classdef)
        snprintf(text, sizeof(text), "this %s does not have a field named '%s'", fields.type(L, 0), name);
    else if (onobject && statickind)
        snprintf(
            text,
            sizeof(text),
            "%ss of class '%s' can't reach its static %s '%s'; use it through the class, or declare it 'shared'",
            luaR_madenoun(classdef),
            getstr(classdef->name),
            statickind,
            name
        );
    else if (onobject)
        snprintf(text, sizeof(text), "%ss of class '%s' do not have a field or function named '%s'", luaR_madenoun(classdef), getstr(classdef->name), name);
    // Luwu Traits (rfcs/classes/traits.md): a trait has no objects of its own to point at
    else if (classdef->istrait)
        snprintf(text, sizeof(text), "trait '%s' does not have a member named '%s'", getstr(classdef->name), name);
    else
        snprintf(
            text,
            sizeof(text),
            "class '%s' does not have a member named '%s'; did you mean to access a field of %s of this class instead?",
            getstr(classdef->name),
            name,
            classdef->tagid >= 0 ? "a tag" : "an object"
        );

    luaL_addstring(b, text);
}

// The message of a write to something read-only (ReadOnly). A record's subkind says which: 0 a readonly table, 1 a const
// field written outside its class's `__init`, 2 one written by `__init` on another object.
static void addreadonlymessage(luaL_Strbuf* b, const VariantFields& fields)
{
    const TValue* target = fields.at(0);
    const TValue* name = fields.at(1);
    // Luwu Tags (rfcs/tags.md): a tag class's value names its class like an object
    const LuauClass* classdef = ttisclass(target) ? classvalue(target) : luaY_instanceclass(b->L->global, target);
    if (!classdef || !ttisstring(name))
    {
        luaL_addstring(b, "attempt to modify a readonly table");
        return;
    }

    const char* member = svalue(name);
    const char* owner = getstr(classdef->name);
    char text[LUA_BUFFERSIZE];
    if (fields.subkind == 2)
        snprintf(
            text,
            sizeof(text),
            "'%s' is a const member of '%s'; %s's '__init' can only assign it on the object it is constructing",
            member,
            owner,
            owner
        );
    else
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

// Luwu structured runtime errors: whether variant `kind` takes an `Error.Context` as its first position. Its members in
// kErrorVariants start with `context` exactly when it does.
static bool takescontext(LuwuBuiltinClass kind)
{
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_DIVISIONBYZERO:
    case LUWU_BUILTIN_ERR_INVALIDARGUMENT:
    case LUWU_BUILTIN_ERR_INVALIDTYPE:
    case LUWU_BUILTIN_ERR_OVERFLOW:
    case LUWU_BUILTIN_ERR_UNDERFLOW:
    case LUWU_BUILTIN_ERR_CANNOTBEPARSED:
    case LUWU_BUILTIN_ERR_UNEXPECTEDFLOAT:
    case LUWU_BUILTIN_ERR_NAN:
    case LUWU_BUILTIN_ERR_INFINITE:
    case LUWU_BUILTIN_ERR_NEGATIVE:
    case LUWU_BUILTIN_ERR_POSITIVE:
    case LUWU_BUILTIN_ERR_UNIMPLEMENTED:
    case LUWU_BUILTIN_ERR_UNSUPPORTED:
    case LUWU_BUILTIN_ERR_NOTFOUND:
    case LUWU_BUILTIN_ERR_ALREADYEXISTS:
    case LUWU_BUILTIN_ERR_PERMISSIONDENIED:
    case LUWU_BUILTIN_ERR_OUTOFRANGE:
    case LUWU_BUILTIN_ERR_INVALIDSTATE:
    case LUWU_BUILTIN_ERR_TIMEDOUT:
        return true;
    default:
        return false;
    }
}

// Whether `text` is a string that starts with the `length` characters at `prefix`
static bool startswith(const TValue* text, const char* prefix, size_t length)
{
    return ttisstring(text) && tsvalue(text)->len >= length && memcmp(svalue(text), prefix, length) == 0;
}

// Whether `message` starts with the function's name, like "fs.size: expected ..."; such a message is used as it is
static bool namesfunction(const TValue* message, const TValue* functionname)
{
    if (!ttisstring(functionname))
        return false;

    size_t length = tsvalue(functionname)->len;
    return length > 0 && startswith(message, svalue(functionname), length);
}

// The words between an argument and what's expected of it. An expected phrase that brings its own verb ("to contain
// something about cats", "be positive") replaces the "to be" or the "be" it would repeat.
static const char* expectedjoin(const TValue* expected)
{
    if (startswith(expected, "to ", 3))
        return " ";
    if (startswith(expected, "be ", 3))
        return " to ";
    return " to be ";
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

// Adds "fs.size: " when the context names its function, unless `message` already starts with it
static void addfunctionprefix(luaL_Strbuf* b, const VariantFields& fields, const TValue* message)
{
    const TValue* functionname = fields.at(LUWU_CONTEXT_FUNCTIONNAME);
    if (!ttisstring(functionname) || namesfunction(message, functionname))
        return;

    luaL_addlstring(b, svalue(functionname), tsvalue(functionname)->len);
    luaL_addstring(b, ": ");
}

// Adds the argument a context names: 'count', argument #2, or 'count' (argument #2) for `.("count", 2)`. A context
// that names none is about "the value".
static void addcontextargument(luaL_Strbuf* b, const TValue* argument)
{
    const TValue* name = argument;
    const TValue* position = argument;
    if (luaR_bundlesize(argument) == 2)
    {
        const TValue* positions = luaR_members(objectvalue(argument));
        name = &positions[0];
        position = &positions[1];
    }

    bool named = ttisstring(name);
    bool positioned = ttisnumber(position);
    if (named)
    {
        luaL_addchar(b, '\'');
        luaL_addlstring(b, svalue(name), tsvalue(name)->len);
        luaL_addchar(b, '\'');
    }
    if (positioned)
    {
        char text[64];
        snprintf(text, sizeof(text), named ? " (argument #%.14g)" : "argument #%.14g", nvalue(position));
        luaL_addstring(b, text);
    }
    if (!named && !positioned)
        luaL_addstring(b, "the value");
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

// Adds what a variant about an argument expects it to be, like "zero or positive". Its `expected` position, when the
// variant has one, says it instead.
static void addexpected(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* first = fields.own(0);
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_INVALIDTYPE:
        LUAU_ASSERT(ttisstring(first));
        luaR_addarticle(b, svalue(first));
        return;
    case LUWU_BUILTIN_ERR_OUTOFRANGE:
        addrange(b, first, fields.own(1));
        return;
    default:
        break;
    }

    if (!ttisnil(first))
    {
        addvariantstring(b, first);
        return;
    }

    switch (kind)
    {
    case LUWU_BUILTIN_ERR_INVALIDARGUMENT:
        luaL_addstring(b, "valid");
        break;
    case LUWU_BUILTIN_ERR_UNEXPECTEDFLOAT:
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
        LUAU_ASSERT(!"not a variant about an argument");
    }
}

// What a variant about an argument says it got instead, like "a negative number", or NULL to show the value alone.
// An InvalidArgument's reason says it instead.
static const char* gotphrase(LuwuBuiltinClass kind)
{
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_UNEXPECTEDFLOAT:
        return "a non-whole number";
    case LUWU_BUILTIN_ERR_INFINITE:
        return "an infinite number";
    case LUWU_BUILTIN_ERR_NEGATIVE:
        return "a negative number";
    case LUWU_BUILTIN_ERR_POSITIVE:
        return "a positive number";
    default:
        return NULL;
    }
}

// Luwu Tags (rfcs/tags.md): whether `value` is a tag whose declaration has the name `expected` gives, as in
// "'Tmp' tag". Two declarations can share a name, and an InvalidType between them would read as one.
static bool isnamesaketag(lua_State* L, const TValue* value, const TValue* expected)
{
    if (!ttistag(value) || !ttisstring(expected))
        return false;

    char name[128];
    snprintf(name, sizeof(name), "'%s' tag", getstr(luaY_info(L->global, tagid(value))->name));
    return strcmp(name, svalue(expected)) == 0;
}

// Adds ", but got a negative number: -3" for the context's value. An InvalidType gives the value's type, and a NaN
// says "NaN".
static void addgot(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* value = fields.at(LUWU_CONTEXT_VALUE);
    if (kind == LUWU_BUILTIN_ERR_INVALIDTYPE)
    {
        luaL_addstring(b, ", but got ");
        // an opaque value's placeholder is named by its type; anything else as luaR_addvaluetype names it: "nothing"
        // for a missing argument, "a Vec of tables", "an 'Account' object"
        if (fields.isopaque(LUWU_CONTEXT_VALUE))
        {
            luaR_addarticle(b, fields.type(b->L, LUWU_CONTEXT_VALUE));
            return;
        }

        luaR_addvaluetype(b, value);
        if (isnamesaketag(b->L, value, fields.own(0)))
            luaL_addstring(b, " from a different declaration");
        return;
    }
    if (kind == LUWU_BUILTIN_ERR_NAN)
    {
        luaL_addstring(b, ", but got NaN");
        return;
    }

    const TValue* reason = kind == LUWU_BUILTIN_ERR_INVALIDARGUMENT ? fields.own(1) : luaO_nilobject;
    const char* phrase = gotphrase(kind);
    bool hasreason = !ttisnil(reason) || phrase;
    if (!hasreason && ttisnil(value))
        return;

    // a reason that brings its own "got" doesn't get a second one
    luaL_addstring(b, startswith(reason, "got ", 4) ? ", but " : ", but got ");
    if (!ttisnil(reason))
        addvariantstring(b, reason);
    else if (phrase)
        luaL_addstring(b, phrase);

    if (ttisnil(value))
        return;
    if (hasreason)
        luaL_addstring(b, ": ");
    addcontextvalue(b, fields);
}

// Adds Luau's message for an argument that only its position names, which luaL_argerror and luaL_typeerror raise:
// "invalid argument #2 to 'rep' (number expected, got table)"
static void addluauargumentmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* first = fields.own(0);
    const TValue* value = fields.at(LUWU_CONTEXT_VALUE);
    bool typed = kind == LUWU_BUILTIN_ERR_INVALIDTYPE;
    // a missing argument is `none`
    bool missing = typed && ttissymnone(value);
    addargumentposition(b, fields.at(LUWU_CONTEXT_ARGUMENT), fields.at(LUWU_CONTEXT_FUNCTIONNAME), missing);
    if (ttisnil(first))
        return;

    luaL_addstring(b, " (");
    addvariantstring(b, first);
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

// Adds the message of a variant about an argument: "fs.size: expected 'count' to be zero or positive, but got -3"
static void addargumentmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    const TValue* functionname = fields.at(LUWU_CONTEXT_FUNCTIONNAME);
    const TValue* argument = fields.at(LUWU_CONTEXT_ARGUMENT);
    // an `expected` that starts with the function's name is a whole message
    const TValue* expected = fields.own(0);
    bool phrased = kind != LUWU_BUILTIN_ERR_INVALIDTYPE && kind != LUWU_BUILTIN_ERR_OUTOFRANGE;
    if (phrased && namesfunction(expected, functionname))
    {
        addvariantstring(b, expected);
        return;
    }

    // an InvalidType built without the type it expected
    if (kind == LUWU_BUILTIN_ERR_INVALIDTYPE && !ttisstring(expected))
    {
        addfunctionprefix(b, fields, luaO_nilobject);
        luaL_addstring(b, "invalid type");
        return;
    }

    bool positiononly = ttisnumber(argument);
    bool luaukind = kind == LUWU_BUILTIN_ERR_INVALIDARGUMENT || kind == LUWU_BUILTIN_ERR_INVALIDTYPE;
    if (positiononly && luaukind)
    {
        addluauargumentmessage(b, kind, fields);
        return;
    }

    addfunctionprefix(b, fields, luaO_nilobject);
    luaL_addstring(b, "expected ");
    addcontextargument(b, argument);
    luaL_addstring(b, expectedjoin(phrased ? expected : luaO_nilobject));
    addexpected(b, kind, fields);
    addgot(b, kind, fields);
}

// Adds "what was not found"-style messages: `subject` names what the variant is about when it's there, then the
// message after a colon
static void addsubjectmessage(luaL_Strbuf* b, const VariantFields& fields, const char* alone, const char* after)
{
    const TValue* subject = fields.at(LUWU_CONTEXT_VALUE);
    if (ttisnil(subject))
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

// Whether variant `kind` is about an argument, so its message says what was expected of it and what it got
static bool aboutargument(LuwuBuiltinClass kind)
{
    switch (kind)
    {
    case LUWU_BUILTIN_ERR_INVALIDARGUMENT:
    case LUWU_BUILTIN_ERR_INVALIDTYPE:
    case LUWU_BUILTIN_ERR_UNEXPECTEDFLOAT:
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

// Adds the message of a variant that takes a context: the function's name, then what the variant says about the
// context's value
static void addcontextmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    if (aboutargument(kind))
    {
        addargumentmessage(b, kind, fields);
        return;
    }

    const TValue* value = fields.at(LUWU_CONTEXT_VALUE);
    const TValue* first = fields.own(0);
    addfunctionprefix(b, fields, first);

    switch (kind)
    {
    case LUWU_BUILTIN_ERR_DIVISIONBYZERO:
        if (ttisnil(value))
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
        // a raiser that can't build the value, like a power too large to compute, leaves it nil
        if (ttisnil(value))
            luaL_addstring(b, "the result");
        else
            addcontextvalue(b, fields);
        if (ttisnil(first))
        {
            luaL_addstring(b, overflow ? " overflowed" : " underflowed");
            break;
        }
        luaL_addstring(b, overflow ? " is too large for " : " is too small for ");
        addmodename(b, first);
        break;
    }
    case LUWU_BUILTIN_ERR_CANNOTBEPARSED:
        luaL_addstring(b, "couldn't parse");
        if (!ttisnil(value))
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
        if (!ttisnil(value))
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
    default:
        LUAU_ASSERT(!"not a variant that takes a context");
    }
}

// Adds the message of error variant `kind` to `b`
static void addvariantmessage(luaL_Strbuf* b, LuwuBuiltinClass kind, const VariantFields& fields)
{
    if (takescontext(kind))
    {
        addcontextmessage(b, kind, fields);
        return;
    }

    lua_State* L = b->L;
    const TValue* first = fields.at(0);
    const TValue* second = fields.at(1);

    switch (kind)
    {
    case LUWU_BUILTIN_ERR_RUNTIME:
        if (ttisnil(second))
            luaL_addstring(b, "runtime error");
        else
            addvariantstring(b, second);
        break;
    case LUWU_BUILTIN_ERR_NOTINDEXABLE:
    {
        const TValue* index = fields.at(3);
        luaL_addstring(b, "attempt to index ");
        luaL_addstring(b, fields.type(L, 2));
        addvariantname(b, fields, 0);
        luaL_addstring(b, " with ");
        if (ttisstring(index) && tsvalue(index)->len <= kQuotedKeyLimit && !fields.isopaque(3))
        {
            luaL_addchar(b, '\'');
            luaL_addstring(b, svalue(index));
            luaL_addchar(b, '\'');
        }
        else
        {
            luaL_addstring(b, fields.type(L, 3));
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
        luaL_addstring(b, fields.type(L, 2));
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

// Writes the positions of `variant` to `flat` the way the error record holds them, and returns how many there are. A
// variant that takes a context has the context's fields in place of the context, nil when it has none.
static int flattenvariant(lua_State* L, LuwuBuiltinClass kind, const LuauObject* variant, TValue* flat)
{
    const TValue* members = luaR_members(variant);
    int count = int(variant->numberofmembers);
    if (!takescontext(kind))
    {
        LUAU_ASSERT(count <= LUWU_ERROR_MAXFIELDS);
        for (int i = 0; i < count; i++)
            setobj(L, &flat[i], &members[i]);
        return count;
    }

    LUAU_ASSERT(count >= 1 && LUWU_CONTEXT__COUNT + count - 1 <= LUWU_ERROR_MAXFIELDS);
    const TValue* context = &members[0];
    bool hascontext = ttisobject(context) && objectvalue(context)->lclass == builtinclass(L, LUWU_BUILTIN_ERRORCONTEXT);
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
    {
        if (hascontext)
        {
            setobj(L, &flat[i], &luaR_members(objectvalue(context))[i]);
        }
        else
        {
            setnilvalue(&flat[i]);
        }
    }
    for (int i = 1; i < count; i++)
        setobj(L, &flat[LUWU_CONTEXT__COUNT + i - 1], &members[i]);
    return LUWU_CONTEXT__COUNT + count - 1;
}

template<LuwuBuiltinClass Kind>
static int varianttostring(lua_State* L)
{
    LuauObject* variant = luaR_checknativeself(L, builtinclass(L, Kind), "__tostring");
    TValue flat[LUWU_ERROR_MAXFIELDS];
    VariantFields fields = {flat, flattenvariant(L, Kind, variant, flat), 0, NULL};
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    addvariantmessage(&b, Kind, fields);
    luaL_pushresult(&b);
    return 1;
}

void luaR_fillerrorsubkind(lua_State* L, LuwuErrorRecord& record)
{
    switch (record.variant)
    {
    case LUWU_BUILTIN_ERR_RUNTIME:
        LUAU_ASSERT(record.subkind < LUWU_RUNTIME__COUNT);
        setsvalue(L, &record.fields[0], luaS_new(L, kRuntimeKindNames[record.subkind]));
        break;
    case LUWU_BUILTIN_ERR_NOTINDEXABLE:
    case LUWU_BUILTIN_ERR_NOTCALLABLE:
        if (record.subkind != LUWU_NAME_NONE)
            setsvalue(L, &record.fields[1], luaS_new(L, kNameKindNames[record.subkind]));
        break;
    case LUWU_BUILTIN_ERR_INVALIDOPERATION:
        LUAU_ASSERT(record.subkind < TM_N);
        // the metamethod's name without its `__`, as the message has it
        setsvalue(L, &record.fields[0], luaS_new(L, luaT_eventname[record.subkind] + 2));
        break;
    default:
        break;
    }
}

void luaR_adderrorrecord(luaL_Strbuf* b, const LuwuErrorRecord& record)
{
    VariantFields fields = {record.fields, record.count, record.subkind, record.opaquetypes};
    addvariantmessage(b, LuwuBuiltinClass(record.variant), fields);
}

LuauObject* luaR_newerrorvariant(lua_State* L)
{
    LuwuErrorRecord& record = L->global->errorrecord;
    LUAU_ASSERT(record.active);
    LuauClass* classdef = builtinclass(L, LuwuBuiltinClass(record.variant));
    if (!classdef)
        return NULL;

    luaR_fillerrorsubkind(L, record);

    // A new object is white, so storing into it needs no barrier
    if (!takescontext(LuwuBuiltinClass(record.variant)))
    {
        LuauObject* variant = luaR_newobjectuninit(L, classdef);
        TValue* members = luaR_members(variant);
        for (int i = 0; i < int(variant->numberofmembers); i++)
            setobj(L, &members[i], variantfield(record.fields, record.count, i));
        return variant;
    }

    // the context's fields come first in the record, and the variant gets a context only when one of them is set
    bool hascontext = false;
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
        hascontext = hascontext || !ttisnil(variantfield(record.fields, record.count, i));

    luaD_checkstack(L, 1);
    setnilvalue(L->top);
    if (hascontext)
    {
        LuauObject* context = luaR_newobjectuninit(L, builtinclass(L, LUWU_BUILTIN_ERRORCONTEXT));
        for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
            setobj(L, &luaR_members(context)[i], variantfield(record.fields, record.count, i));
        setobjectvalue(L, L->top, context);
    }
    // the stack anchors the context while the variant is allocated
    L->top++;

    LuauObject* variant = luaR_newobjectuninit(L, classdef);
    TValue* members = luaR_members(variant);
    setobj(L, &members[0], L->top - 1);
    for (int i = 1; i < int(variant->numberofmembers); i++)
        setobj(L, &members[i], variantfield(record.fields, record.count, LUWU_CONTEXT__COUNT + i - 1));
    L->top--;
    return variant;
}

// a variant's objects print through `varianttostring` and aren't ok, and the variant itself prints like every builtin
// class
#define LUWU_VARIANT_MEMBERS(kind) \
    {"__tostring", varianttostring<kind>, 0}, {"__ok", luaR_falsemember, LBC_CLASSMEMBER_PRIVATE}, {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE}

static const luaR_NativeMember kRuntimeMembers[] = {
    {"kind", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_RUNTIME),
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
    {"context", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_DIVISIONBYZERO),
};

static const luaR_NativeMember kNotYieldableMembers[] = {
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NOTYIELDABLE),
};

static const luaR_NativeMember kStackOverflowMembers[] = {
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_STACKOVERFLOW),
};

static const luaR_NativeMember kInvalidArgumentMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    {"reason", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDARGUMENT),
};

static const luaR_NativeMember kInvalidTypeMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDTYPE),
};

static const luaR_NativeMember kAssertionFailedMembers[] = {
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_ASSERTIONFAILED),
};

static const luaR_NativeMember kOverflowMembers[] = {
    {"context", NULL, kPayloadField},
    {"info", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_OVERFLOW),
};

static const luaR_NativeMember kUnderflowMembers[] = {
    {"context", NULL, kPayloadField},
    {"info", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNDERFLOW),
};

static const luaR_NativeMember kCannotBeParsedMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_CANNOTBEPARSED),
};

static const luaR_NativeMember kUnexpectedFloatMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNEXPECTEDFLOAT),
};

static const luaR_NativeMember kNaNMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NAN),
};

static const luaR_NativeMember kInfiniteMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INFINITE),
};

static const luaR_NativeMember kNegativeMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NEGATIVE),
};

static const luaR_NativeMember kPositiveMembers[] = {
    {"context", NULL, kPayloadField},
    {"expected", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_POSITIVE),
};

static const luaR_NativeMember kUnreachableMembers[] = {
    {"message", NULL, kPayloadField},
    {"invariants", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNREACHABLE),
};

static const luaR_NativeMember kUnimplementedMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNIMPLEMENTED),
};

static const luaR_NativeMember kUnsupportedMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_UNSUPPORTED),
};

static const luaR_NativeMember kNotFoundMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_NOTFOUND),
};

static const luaR_NativeMember kAlreadyExistsMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_ALREADYEXISTS),
};

static const luaR_NativeMember kPermissionDeniedMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_PERMISSIONDENIED),
};

static const luaR_NativeMember kOutOfRangeMembers[] = {
    {"context", NULL, kPayloadField},
    {"min", NULL, kPayloadField},
    {"max", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_OUTOFRANGE),
};

static const luaR_NativeMember kInvalidStateMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_INVALIDSTATE),
};

static const luaR_NativeMember kTimedOutMembers[] = {
    {"context", NULL, kPayloadField},
    {"message", NULL, kPayloadField},
    LUWU_VARIANT_MEMBERS(LUWU_BUILTIN_ERR_TIMEDOUT),
};

#undef LUWU_VARIANT_MEMBERS

// `Error.Context`, in LuwuContextField order. It has no `__init`, so code builds it with the POD constructor:
// `Error.Context { functionname = "fs.size", argument = "count", value = count, label = "bytes" }`.
static const luaR_NativeMember kErrorContextMembers[] = {
    {"functionname", NULL, kPayloadField},
    {"argument", NULL, kPayloadField},
    {"value", NULL, kPayloadField},
    {"label", NULL, kPayloadField},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

struct ErrorVariant
{
    LuwuBuiltinClass kind;
    // The class's name, which is also its member of `Error`
    const char* name;
    // What `typeof` gives its objects
    const char* typeofname;
    const luaR_NativeMember* members;
    int count;
};

#define LUWU_ERROR_VARIANT(kind, name, members) {kind, name, "Error." name, members, int(sizeof(members) / sizeof(members[0]))}

static const ErrorVariant kErrorVariants[] = {
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_RUNTIME, "Runtime", kRuntimeMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTINDEXABLE, "NotIndexable", kNotIndexableMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDKEY, "InvalidKey", kInvalidKeyMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTCALLABLE, "NotCallable", kNotCallableMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDOPERATION, "InvalidOperation", kInvalidOperationMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_MISSINGMEMBER, "MissingMember", kMissingMemberMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_READONLY, "ReadOnly", kReadOnlyMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_DIVISIONBYZERO, "DivisionByZero", kDivisionByZeroMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTYIELDABLE, "NotYieldable", kNotYieldableMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_STACKOVERFLOW, "StackOverflow", kStackOverflowMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDARGUMENT, "InvalidArgument", kInvalidArgumentMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDTYPE, "InvalidType", kInvalidTypeMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_ASSERTIONFAILED, "AssertionFailed", kAssertionFailedMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_OVERFLOW, "Overflow", kOverflowMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNDERFLOW, "Underflow", kUnderflowMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_CANNOTBEPARSED, "CannotBeParsed", kCannotBeParsedMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNEXPECTEDFLOAT, "UnexpectedFloat", kUnexpectedFloatMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NAN, "NaN", kNaNMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INFINITE, "Infinite", kInfiniteMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NEGATIVE, "Negative", kNegativeMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_POSITIVE, "Positive", kPositiveMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNREACHABLE, "Unreachable", kUnreachableMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNIMPLEMENTED, "Unimplemented", kUnimplementedMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_UNSUPPORTED, "Unsupported", kUnsupportedMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_NOTFOUND, "NotFound", kNotFoundMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_ALREADYEXISTS, "AlreadyExists", kAlreadyExistsMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_PERMISSIONDENIED, "PermissionDenied", kPermissionDeniedMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_OUTOFRANGE, "OutOfRange", kOutOfRangeMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_INVALIDSTATE, "InvalidState", kInvalidStateMembers),
    LUWU_ERROR_VARIANT(LUWU_BUILTIN_ERR_TIMEDOUT, "TimedOut", kTimedOutMembers),
};

#undef LUWU_ERROR_VARIANT

static_assert(
    sizeof(kErrorVariants) / sizeof(kErrorVariants[0]) == LUWU_BUILTIN_ERR_LAST - LUWU_BUILTIN_ERR_FIRST + 1,
    "a class for every error variant"
);

l_noret luaR_raisevariant(
    lua_State* L,
    LuwuBuiltinClass kind,
    int argument,
    int value,
    int nargs
)
{
    LUAU_ASSERT(takescontext(kind) && LUWU_CONTEXT__COUNT + nargs <= LUWU_ERROR_MAXFIELDS);
    TValue fields[LUWU_ERROR_MAXFIELDS];
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
        setnilvalue(&fields[i]);
    if (argument != 0)
    {
        setnvalue(&fields[LUWU_CONTEXT_ARGUMENT], argument);
    }
    // a value index past the top is a missing argument, which is `none`
    if (value != 0)
    {
        const TValue* given = luaA_toobject(L, value);
        if (given)
        {
            setobj(L, &fields[LUWU_CONTEXT_VALUE], given);
        }
        else
        {
            setsymnonevalue(&fields[LUWU_CONTEXT_VALUE]);
        }
    }
    for (int i = 0; i < nargs; i++)
        setobj(L, &fields[LUWU_CONTEXT__COUNT + i], L->top - nargs + i);
    luaG_raiseerror(L, kind, 0, LUWU_ERRORAT_NEARESTLUA, fields, LUWU_CONTEXT__COUNT + nargs);
}

// `unreachable(message, invariants?)` raises `Error.Unreachable(message, invariants)` at the caller
static int luaR_unreachable(lua_State* L)
{
    luaL_checkstring(L, 1);
    lua_settop(L, 2);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_UNREACHABLE, 0, LUWU_ERRORAT_CALLER, L->base, 2);
}

// `todo(message?)` raises `Error.Unimplemented(message)` at the caller
static int luaR_todo(lua_State* L)
{
    TValue fields[LUWU_CONTEXT__COUNT + 1];
    for (int i = 0; i < LUWU_CONTEXT__COUNT; i++)
        setnilvalue(&fields[i]);
    setobj(L, &fields[LUWU_CONTEXT__COUNT], lua_gettop(L) >= 1 ? L->base : luaO_nilobject);
    luaG_raiseerror(L, LUWU_BUILTIN_ERR_UNIMPLEMENTED, 0, LUWU_ERRORAT_CALLER, fields, LUWU_CONTEXT__COUNT + 1);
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
    LuauClass* classdef = luaR_newnativeclass(L, name, members, int(N), init);
    classdef->typeofname = luaS_new(L, typeofname);
    L->global->builtinclasses[kind] = classdef;
    lua_setglobal(L, name);
}

// Luwu Tags (rfcs/tags.md): a call on `Some` or `Ok` that's a tag class. The value is the first argument, nil
// without one.
template<LuwuBuiltinClass Kind>
static int buildtag(lua_State* L)
{
    TValue value;
    setnilvalue(&value);
    if (L->base < L->top)
        value = *L->base;

    luaD_checkstack(L, 1);
    luaR_setpayload(L, L->top, Kind, &value);
    L->top++;
    return 1;
}

// Luwu Tags (rfcs/tags.md): makes the builtin class `kind` a tag class whose field is `value`, built by
// `construct`
static void maketagclass(lua_State* L, LuwuBuiltinClass kind, lua_CFunction construct)
{
    LuauClass* classdef = builtinclass(L, kind);
    classdef->tagid = luaY_register(L, classdef->name, luaS_newliteral(L, "value"), classdef, /* pinned= */ true);

    Closure* constructor = luaF_newCclosure(L, 0, L->gt);
    constructor->c.f = construct;
    constructor->c.debugname = getstr(classdef->name);
    classdef->constructor = constructor;
    luaC_objbarrier(L, classdef, constructor);
}

int luaopen_result(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    addclass(L, LUWU_BUILTIN_SOME, "Some", "some", kSomeMembers, payloadinit);
    addclass(L, LUWU_BUILTIN_OK, "Ok", "ok", kOkMembers, payloadinit);

    // Luwu Tags (rfcs/tags.md): `Some` and `Ok` hold one value and nothing else, so they're tags and allocate
    // nothing. `Err` has its position fields too and stays an object.
    if (FFlag::DebugLuwuTags)
    {
        maketagclass(L, LUWU_BUILTIN_SOME, buildtag<LUWU_BUILTIN_SOME>);
        maketagclass(L, LUWU_BUILTIN_OK, buildtag<LUWU_BUILTIN_OK>);
    }
    addclass(L, LUWU_BUILTIN_ERR, "Err", "err", kErrMembers, luaR_fieldsinit);

    // `Error` is a trait whose `own const` members are its variants and `Context`
    constexpr int variantcount = int(sizeof(kErrorVariants) / sizeof(kErrorVariants[0]));
    const uint32_t nestedflags = LBC_CLASSMEMBER_OWN | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_NESTED;
    luaR_NativeMember errormembers[variantcount + 1];
    for (int i = 0; i < variantcount; i++)
        errormembers[i] = {kErrorVariants[i].name, NULL, nestedflags, NULL};
    errormembers[variantcount] = {"Context", NULL, nestedflags, NULL};
    LuauClass* error = luaR_newnativetrait(L, "Error", errormembers, variantcount + 1);

    for (const ErrorVariant& variant : kErrorVariants)
    {
        LUAU_ASSERT(takescontext(variant.kind) == (variant.count > 0 && strcmp(variant.members[0].name, "context") == 0));
        LuauClass* classdef = luaR_newnativeclass(L, variant.name, variant.members, variant.count, luaR_fieldsinit);
        classdef->typeofname = luaS_new(L, variant.typeofname);
        L->global->builtinclasses[variant.kind] = classdef;
        luaR_addclassfield(L, error, luaS_new(L, variant.name), L->top - 1, LUAR_NEWMEMBER_CLASSVALUE);
        L->top--;
    }

    const int contextcount = int(sizeof(kErrorContextMembers) / sizeof(kErrorContextMembers[0]));
    LuauClass* context = luaR_newnativeclass(L, "Context", kErrorContextMembers, contextcount, NULL);
    context->typeofname = luaS_newliteral(L, "Error.Context");
    L->global->builtinclasses[LUWU_BUILTIN_ERRORCONTEXT] = context;
    luaR_addclassfield(L, error, luaS_newliteral(L, "Context"), L->top - 1, LUAR_NEWMEMBER_CLASSVALUE);
    L->top--;
    lua_setglobal(L, "Error");

    lua_pushcfunction(L, luaR_unreachable, "unreachable");
    lua_setglobal(L, "unreachable");
    lua_pushcfunction(L, luaR_todo, "todo");
    lua_setglobal(L, "todo");

    lua_pushsymnone(L);
    lua_setglobal(L, "None");

    setnonemetatable(L);
    return 0;
}
