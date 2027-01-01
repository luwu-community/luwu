// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lualib.h"

#include "lapi.h"
#include "lbuffer.h"
#include "lclass.h"
#include "ldebug.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "lnumutils.h"
#include "linteger.h"
#include "lobject.h"
#include "lstate.h"
#include "ltag.h"
#include "lstring.h"
#include "ltable.h"
#include "ltm.h"
#include "lunicode.h"
#include "ltypeslib.h"
#include "lvm.h"

#include <algorithm>
#include <vector>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuUnicodeText)

// Luwu collections: the `collections` library, builtin classes written in C++ (luaR_newbuiltinclass). Each method
// checks its receiver against the class in global_State::builtinclasses, then reads the object's fields by offset.

static Class* builtinclass(lua_State* L, LuwuBuiltinClass kind)
{
    return L->global->builtinclasses[kind];
}

static void setfield(lua_State* L, Object* object, int field, const TValue* value)
{
    setobj(L, &luaR_members(object)[field], value);
    luaC_barrier(L, object, value);
}

// How a value reads inside a constructor call or an error: strings quoted, everything else as `tostring` gives it.
// Only for a buffer nothing sits above on the stack: growing one moves its storage to the top.
static void addshown(luaL_Strbuf* b, int idx)
{
    lua_State* L = b->L;
    if (lua_type(L, idx) != LUA_TSTRING)
    {
        luaL_tolstring(L, idx, NULL);
        luaL_addvalue(b);
        return;
    }

    size_t len = 0;
    const char* s = lua_tolstring(L, idx, &len);
    luaL_addchar(b, '"');
    for (size_t i = 0; i < len; i++)
    {
        unsigned char c = s[i];
        if (c == '"' || c == '\\')
        {
            luaL_addchar(b, '\\');
            luaL_addchar(b, c);
        }
        else if (c == '\n')
        {
            luaL_addstring(b, "\\n");
        }
        else if (c < 32 || c == 127)
        {
            char escape[8];
            snprintf(escape, sizeof(escape), "\\%03d", c);
            luaL_addstring(b, escape);
        }
        else
        {
            luaL_addchar(b, c);
        }
    }
    luaL_addchar(b, '"');
}

// Pushes the value at `idx` as addshown writes it
static const char* pushshown(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    addshown(&b, idx);
    luaL_pushresult(&b);
    return lua_tostring(L, -1);
}

// Pops the value on top of the stack and adds it to `b` as addshown writes it. The value is turned into its text
// first, so `b`'s storage is right below what's added.
void luaR_addshowntop(luaL_Strbuf* b)
{
    lua_State* L = b->L;
    pushshown(L, -1);
    lua_remove(L, -2);
    luaL_addvalue(b);
}

// Whether `position` is a whole number from 1 to `last`. The range is checked first: converting a number out of an
// integer's range is undefined.
static bool isposition(double position, uint32_t last)
{
    return position >= 1 && position <= double(last) && position == floor(position);
}

// The collections raise every error through the raise* functions below. Luwu try expressions raise them as error
// variants (`Error.OutOfRange` and the others) with the same messages, which these build as strings.

// The name of the C function that's running, without its class: "push" for `Vec:push`
static const char* runningname(lua_State* L)
{
    Closure* cl = L->ci > L->base_ci ? curr_func(L) : NULL;
    const char* name = cl && cl->isC && cl->c.debugname ? cl->c.debugname : "?";
    if (strcmp(name, "__namecall") == 0 && L->namecall)
        name = getstr(L->namecall);
    return name;
}

// The name an error gives the C function that's running: "Vec:push" for a method of a builtin class, "Vec" for its
// `__init`, "bundle.sub" for a bundle's, and the function's name otherwise
static void runningfunction(lua_State* L, char* out, size_t size)
{
    const char* name = runningname(L);

    bool method = L->top > L->base && ttisobject(L->base);
    bool bundle = method && luaR_isbundle(objectvalue(L->base));
    const char* classname = method ? getstr(objectvalue(L->base)->lclass->name) : NULL;
    if (bundle)
        snprintf(out, size, "bundle.%s", name);
    else if (classname && strcmp(name, "__init") == 0)
        snprintf(out, size, "%s", classname);
    else if (classname)
        snprintf(out, size, "%s:%s", classname, name);
    else
        snprintf(out, size, "%s", name);
}

void luaR_addarticle(luaL_Strbuf* b, const char* name)
{
    const char* word = name[0] == '\'' ? name + 1 : name;
    // Luwu Integers (rfcs/integers.md): "a u8 integer", since "u8" is read "you-eight"
    bool unsignedmode = word[0] == 'u' && isdigit((unsigned char)word[1]);
    bool vowel = word[0] != '\0' && strchr("aeiouAEIOU", word[0]) && !unsignedmode;
    luaL_addstring(b, vowel ? "an " : "a ");
    luaL_addstring(b, name);
}

// Luwu try expressions: raises the error variant `kind` with a context naming the function `functionname` and the argument
// `argument` (either may be NULL) and holding `value` and `label`. The `count` values at `own` are the ones the variant
// holds besides them. Its message is the one the string above describes.
static l_noret raisevariant(
    lua_State* L,
    LuwuBuiltinClass kind,
    const char* functionname,
    const char* argument,
    const TValue* value,
    const char* label,
    const TValue* own,
    int count
)
{
    TValue fields[LUWU_CONTEXT__COUNT];
    setsvalue(L, &fields[LUWU_CONTEXT_OPERATION], luaS_new(L, functionname));
    if (argument)
    {
        setsvalue(L, &fields[LUWU_CONTEXT_SUBJECT], luaS_new(L, argument));
    }
    else
    {
        setnilvalue(&fields[LUWU_CONTEXT_SUBJECT]);
    }
    setnilvalue(&fields[LUWU_CONTEXT_KIND]);
    if (value)
    {
        setobj(L, &fields[LUWU_CONTEXT_VALUE], value);
    }
    else
    {
        luaR_setnovalue(&fields[LUWU_CONTEXT_VALUE]);
    }
    if (label)
    {
        setsvalue(L, &fields[LUWU_CONTEXT_LABEL], luaS_new(L, label));
    }
    else
    {
        setnilvalue(&fields[LUWU_CONTEXT_LABEL]);
    }
    luaG_raiseerror(L, kind, 0, LUWU_ERRORAT_CALLER, fields, own, count);
}

l_noret luaR_raisewithtext(
    lua_State* L,
    LuwuBuiltinClass kind,
    const char* functionname,
    const char* argument,
    const TValue* value,
    const char* text
)
{
    TValue own[1];
    setsvalue(L, &own[0], luaS_new(L, text));
    raisevariant(L, kind, functionname, argument, value, NULL, own, 1);
}

// Raises `Error.OutOfRange`: `argument`'s `value` isn't from `low` to `high`, either of which may be absent (NaN).
// `label`, when there's one, follows the value.
static l_noret raiseoutofrange(
    lua_State* L,
    const char* functionname,
    const char* argument,
    double value,
    double low,
    double high,
    const char* label = NULL
)
{
    TValue own[2];
    if (low == low)
    {
        setnvalue(&own[0], low);
    }
    else
    {
        setnilvalue(&own[0]);
    }
    if (high == high)
    {
        setnvalue(&own[1], high);
    }
    else
    {
        setnilvalue(&own[1]);
    }
    TValue given;
    setnvalue(&given, value);
    raisevariant(L, LUWU_BUILTIN_ERR_OUTOFRANGE, functionname, argument, &given, label, own, 2);
}

// Raises `Error.InvalidType` for passing `value` as `argument` instead of a value of the type `expected` ("string",
// "'Point' object"). The message names a container together with the type of its elements.
static l_noret raiseinvalidtype(lua_State* L, const char* functionname, const char* argument, const TValue* value, const char* expected)
{
    luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDTYPE, functionname, argument, value, expected);
}

// Raises `Error.InvalidValue` for passing `value` as `argument` when the function needs `expected` ("valid UTF-8"). The
// message ends with `reason` ("a nil key") unless it's NULL, and leaves out a NULL `value`.
static l_noret raiseinvalidvalue(
    lua_State* L,
    const char* functionname,
    const char* argument,
    const char* expected,
    const TValue* value,
    const char* reason
)
{
    TValue own[2];
    setsvalue(L, &own[0], luaS_new(L, expected));
    if (reason)
    {
        setsvalue(L, &own[1], luaS_new(L, reason));
    }
    else
    {
        setnilvalue(&own[1]);
    }
    raisevariant(L, LUWU_BUILTIN_ERR_INVALIDVALUE, functionname, argument, value, NULL, own, 2);
}

// Raises `Error.InvalidState` with `detail` saying what's wrong
static l_noret raiseinvalidstate(lua_State* L, const char* functionname, const char* detail)
{
    luaR_raisewithtext(L, LUWU_BUILTIN_ERR_INVALIDSTATE, functionname, NULL, NULL, detail);
}

// Raises `Error.NotFound` for `value`, a key that isn't there, with `detail` after it when there's one
static l_noret raisenotfound(lua_State* L, const char* functionname, const TValue* value, const char* detail = NULL)
{
    TValue own[1];
    if (detail)
    {
        setsvalue(L, &own[0], luaS_new(L, detail));
    }
    else
    {
        setnilvalue(&own[0]);
    }
    raisevariant(L, LUWU_BUILTIN_ERR_NOTFOUND, functionname, NULL, value, NULL, own, 1);
}

// Raises that `position` isn't one of the `last` positions of a container or bundle: `Error.OutOfRange`, or
// `Error.InvalidState` when there are none. `label` follows the position.
static l_noret raiseposition(lua_State* L, const char* argument, double position, uint32_t last, const char* label = NULL)
{
    char functionname[96];
    runningfunction(L, functionname, sizeof(functionname));
    if (last == 0)
        raiseinvalidstate(L, functionname, "it's empty");
    raiseoutofrange(L, functionname, argument, position, 1, double(last), label);
}

// The position at stack `idx`; raises unless it's a whole number from 1 to `last`
static uint32_t checkposition(lua_State* L, int idx, uint32_t last)
{
    double position = luaL_checknumber(L, idx);
    if (!isposition(position, last))
        raiseposition(L, "position", position, last);
    return uint32_t(position);
}

// Vec and VecDeque hold one type of value: the first value one gets fixes it, and a value of any other type raises.
// nil never goes in. A type is a primitive type, an object's class, or a builtin enum.
//
// Luwu try expressions: a builtin enum is a type whose values come from several classes or primitives. An option is a
// tag made by `Some`, or `None`. A result is a tag made by `Ok` or an object made by `Err`. When the first value put in
// a container belongs to an enum, you can add values of the enum's other variants too. The container's type is the enum.

enum BuiltinEnum
{
    NOT_AN_ENUM,
    ENUM_OPTION,
    ENUM_RESULT,
};

// How an error names a value of each enum, by BuiltinEnum
static const char* const kEnumNames[] = {NULL, "option", "result"};

static BuiltinEnum enumof(lua_State* L, const TValue* value)
{
    if (ttissymnone(value))
        return ENUM_OPTION;

    if (luaY_isbuiltin(L->global, value, LUWU_BUILTIN_SOME))
        return ENUM_OPTION;
    if (luaY_isbuiltin(L->global, value, LUWU_BUILTIN_OK) || luaY_isbuiltin(L->global, value, LUWU_BUILTIN_ERR))
        return ENUM_RESULT;
    return NOT_AN_ENUM;
}

// Whether `object` has the element class `elementclass`: it's an object of the class, or of a class implementing the
// trait. A container's element type is a trait only when `Vec.of` or `presized` gave it one.
static bool isofclass(const Object* object, const Class* elementclass)
{
    return object->lclass == elementclass || (elementclass->istrait && luaR_implements(object->lclass, elementclass));
}

// Fixes the element type of `storage` to the type of `value`: its builtin enum, its class, or its type tag. Luwu
// Integers (rfcs/integers.md): an integer's type is its mode, kept in `elementenum`, so an inline integer and a bigint
// are one type. Luwu Tags (rfcs/tags.md): a tag's type is its declaration, whatever its payload.
static void setelementtype(lua_State* L, LuauStorage* storage, const TValue* value)
{
    storage->elementtagid = -1;
    if (ttisinteger(value))
    {
        storage->elementtag = LUAR_STORAGE_INTEGER;
        storage->elementenum = uint8_t(integermode(value));
        storage->elementclass = NULL;
        return;
    }

    BuiltinEnum builtinenum = enumof(L, value);
    if (builtinenum == NOT_AN_ENUM && ttistag(value))
    {
        storage->elementtag = LUAR_STORAGE_TAG;
        storage->elementenum = 0;
        storage->elementclass = NULL;
        storage->elementtagid = tagid(value);
        return;
    }

    storage->elementtag = builtinenum != NOT_AN_ENUM ? LUAR_STORAGE_ENUM : uint8_t(ttype(value));
    storage->elementenum = uint8_t(builtinenum);
    storage->elementclass = builtinenum == NOT_AN_ENUM && ttisobject(value) ? objectvalue(value)->lclass : NULL;
}

// The value the `types` library gives a primitive type, which `v.type` gives for a container of that type
static void setprimitivetype(lua_State* L, TValue* out, lua_Type tag)
{
    luaTY_settype(L, out, luaTY_primitivetype(tag));
}

// The enum `Option` or `Result`, or NULL when the result library (luaopen_result) isn't open
static Class* enumclass(lua_State* L, BuiltinEnum builtinenum)
{
    LUAU_ASSERT(builtinenum != NOT_AN_ENUM);
    return builtinclass(L, builtinenum == ENUM_OPTION ? LUWU_BUILTIN_OPTION : LUWU_BUILTIN_RESULT);
}

// The element type of `storage` as `v.type` gives it: the class of its objects, its builtin enum, or the value in
// `types` of its primitive type
static void elementtypeof(lua_State* L, const LuauStorage* storage, TValue* out)
{
    switch (storage->elementtag)
    {
    case LUA_TOBJECT:
        setclassvalue(L, out, storage->elementclass);
        break;
    case LUAR_STORAGE_ENUM:
        // without the result library, the type of an enum that holds only `None` has no class
        if (Class* enumdef = enumclass(L, BuiltinEnum(storage->elementenum)))
        {
            setclassvalue(L, out, enumdef);
        }
        else
        {
            setnilvalue(out);
        }
        break;
    case LUAR_STORAGE_TAG:
        // Luwu Tags (rfcs/tags.md): the constructor, or the tag itself when it holds nothing
        luaY_settag(L, out, storage->elementtagid, NULL);
        break;
    case LUAR_STORAGE_INTEGER:
        // Luwu Integers (rfcs/integers.md): the element mode's `integer.Mode` object, which needs the library open
        if (Object* mode = L->global->integermodes[storage->elementenum])
        {
            setobjectvalue(L, out, mode);
        }
        else
        {
            setnilvalue(out);
        }
        break;
    default:
        LUAU_ASSERT(storage->elementtag < LUA_T_COUNT);
        setprimitivetype(L, out, lua_Type(storage->elementtag));
        break;
    }
}

// Whether `value` is of the element type of `storage`. It takes one compare unless the type is an object's class or a
// builtin enum. An enum's variants never match a class or a primitive element type, since setelementtype gives their
// values the enum and `none` is an option.
static bool hastype(lua_State* L, const LuauStorage* storage, const TValue* value)
{
    if (storage->elementtag == LUAR_STORAGE_ENUM)
        return enumof(L, value) == BuiltinEnum(storage->elementenum);
    if (storage->elementtag == LUAR_STORAGE_INTEGER)
        return ttisinteger(value) && integermode(value) == storage->elementenum;
    if (storage->elementtag == LUAR_STORAGE_TAG)
        return ttistag(value) && tagid(value) == storage->elementtagid;
    return ttype(value) == storage->elementtag && (storage->elementtag != LUA_TOBJECT || isofclass(objectvalue(value), storage->elementclass));
}

// Whether a fast method can put `value` in a container with `storage`: it has the element type. Everything else goes
// through checkelement in the C method, the first value included.
static bool fitselement(lua_State* L, const LuauStorage* storage, const TValue* value)
{
    return storage && hastype(L, storage, value);
}

// Luwu bundles: the number of values a bundle of class `cls` holds, LUWU_BUNDLE_FIXED_MAX + 1 for `BigBundle`, or -1 when
// `cls` isn't a bundle class
static int bundleclasssize(lua_State* L, const Class* cls)
{
    for (int size = 0; size <= LUWU_BUNDLE_FIXED_MAX + 1; size++)
    {
        if (builtinclass(L, LuwuBuiltinClass(LUWU_BUILTIN_BUNDLE0 + size)) == cls)
            return size;
    }
    return -1;
}

// Writes "<count> value" or "<count> values"
static void addvaluecount(luaL_Strbuf* b, int count)
{
    char text[32];
    snprintf(text, sizeof(text), "%d value%s", count, count == 1 ? "" : "s");
    luaL_addstring(b, text);
}

// Writes how an error names the element type of `storage`: "strings", "'Player' objects", "options", "bundles of 3
// values", or with `plural` false "string", "'Player' object", "option", "bundle of 3 values". Bundles are named by
// size: their classes are an implementation detail.
static void addelementtype(luaL_Strbuf* b, const LuauStorage* storage, bool plural)
{
    const char* s = plural ? "s" : "";
    int bundlesize = storage->elementclass ? bundleclasssize(b->L, storage->elementclass) : -1;
    if (bundlesize >= 0)
    {
        luaL_addstring(b, "bundle");
        luaL_addstring(b, s);
        luaL_addstring(b, bundlesize > LUWU_BUNDLE_FIXED_MAX ? " of more than " : " of ");
        addvaluecount(b, bundlesize > LUWU_BUNDLE_FIXED_MAX ? LUWU_BUNDLE_FIXED_MAX : bundlesize);
        return;
    }

    if (storage->elementclass)
    {
        bool trait = storage->elementclass->istrait;
        luaL_addstring(b, trait ? "object" : "'");
        luaL_addstring(b, trait ? s : "");
        luaL_addstring(b, trait ? " implementing '" : "");
        luaL_addstring(b, getstr(storage->elementclass->name));
        luaL_addstring(b, trait ? "'" : "' object");
        luaL_addstring(b, trait ? "" : s);
        return;
    }

    if (storage->elementtag == LUAR_STORAGE_ENUM)
    {
        luaL_addstring(b, kEnumNames[storage->elementenum]);
        luaL_addstring(b, s);
        return;
    }

    // Luwu Tags (rfcs/tags.md): "'Wins' tag" or "'Wins' tags"
    if (storage->elementtag == LUAR_STORAGE_TAG)
    {
        luaL_addchar(b, '\'');
        luaL_addstring(b, getstr(luaY_name(b->L->global, storage->elementtagid)));
        luaL_addstring(b, "' tag");
        luaL_addstring(b, s);
        return;
    }

    // Luwu Integers (rfcs/integers.md): "u8 integer" or "u8 integers"
    if (storage->elementtag == LUAR_STORAGE_INTEGER)
    {
        luaL_addstring(b, luaZ_modename(IntegerMode(storage->elementenum)));
        luaL_addstring(b, " integer");
        luaL_addstring(b, s);
        return;
    }

    const char* name = getstr(b->L->global->ttname[storage->elementtag]);
    luaL_addstring(b, name);
    if (!plural)
        return;
    if (strcmp(name, "userdata") == 0)
        luaL_addstring(b, " values");
    else if (name[strlen(name) - 1] == 's')
        luaL_addstring(b, "es");
    else
        luaL_addchar(b, 's');
}

static void addtypeplural(luaL_Strbuf* b, const LuauStorage* storage)
{
    addelementtype(b, storage, true);
}

void luaR_addvaluetype(luaL_Strbuf* b, const TValue* value)
{
    int bundlesize = luaR_bundlesize(value);
    bool container = ttisobject(value) && (objectvalue(value)->storagekind & LUAR_STORAGE_CONTAINER) != 0;
    if (ttissymnone(value))
    {
        luaL_addstring(b, "nothing");
    }
    else if (ttisnil(value))
    {
        luaL_addstring(b, "nil");
    }
    else if (bundlesize >= 0)
    {
        luaL_addstring(b, "a bundle of ");
        addvaluecount(b, bundlesize);
    }
    else if (container)
    {
        const Object* object = objectvalue(value);
        luaL_addstring(b, "a ");
        luaL_addstring(b, getstr(object->lclass->name));
        if (const LuauStorage* storage = luaR_storage(object))
        {
            luaL_addstring(b, " of ");
            addtypeplural(b, storage);
        }
    }
    else if (ttisinteger(value))
    {
        // Luwu Integers (rfcs/integers.md): "a u8 integer"
        char name[32];
        snprintf(name, sizeof(name), "%s integer", luaZ_modename(integermode(value)));
        luaR_addarticle(b, name);
    }
    else if (ttisobject(value))
    {
        char name[128];
        snprintf(name, sizeof(name), "'%s' object", getstr(objectvalue(value)->lclass->name));
        luaR_addarticle(b, name);
    }
    // Luwu Tags (rfcs/tags.md): "an 'Ok' tag"
    else if (ttistag(value))
    {
        char name[128];
        snprintf(name, sizeof(name), "'%s' tag", getstr(luaY_name(b->L->global, tagid(value))));
        luaR_addarticle(b, name);
    }
    else
    {
        luaL_addstring(b, luaT_objtypename(b->L, value));
    }
}

// Checks `value` can be the first in `container`: anything but nil
static void checkfirstelement(lua_State* L, Object* container, const TValue* value)
{
    if (!ttisnil(value))
        return;

    char functionname[96];
    runningfunction(L, functionname, sizeof(functionname));
    raiseinvalidvalue(L, functionname, "value", "not nil", NULL, NULL);
}

// Checks `value`, the argument `argument` of the function `functionname`, has the element type of `storage`
static void checkelementnamed(lua_State* L, const LuauStorage* storage, const TValue* value, const char* functionname, const char* argument)
{
    if (hastype(L, storage, value))
        return;

    // `value` can be on the stack, which building the type's name can move
    TValue given;
    setobj(L, &given, value);

    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    addelementtype(&b, storage, false);
    luaL_pushresult(&b);
    raiseinvalidtype(L, functionname, argument, &given, lua_tostring(L, -1));
}

// Checks `value` can go in `container`, whose block is `storage`
static void checkelement(lua_State* L, Object* container, const LuauStorage* storage, const TValue* value)
{
    if (hastype(L, storage, value))
        return;

    char functionname[96];
    runningfunction(L, functionname, sizeof(functionname));
    checkelementnamed(L, storage, value, functionname, "value");
}

// The registry table of the containers whose `__tostring` is running (containertostring)
static const char* const kPrintingContainers = "collections.printing";

// containertostring's text, run protected: 1 is the container, 2 the function reading an entry by position, 3 the count
static int containertostringentries(lua_State* L)
{
    Object* container = objectvalue(luaA_toobject(L, 1));
    uint32_t count = uint32_t(lua_tonumber(L, 3));

    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    luaL_addstring(&b, getstr(container->lclass->name));
    luaL_addchar(&b, '(');
    for (uint32_t i = 1; i <= count; i++)
    {
        if (i > 1)
            luaL_addstring(&b, ", ");
        lua_pushvalue(L, 2);
        lua_pushvalue(L, 1);
        lua_pushnumber(L, i);
        lua_call(L, 2, 1);
        luaR_addshowntop(&b);
    }
    luaL_addchar(&b, ')');
    luaL_pushresult(&b);
    return 1;
}

// `__tostring`: the call that builds an equal container, `Vec(1, 2)`, or `Vec()` when it's empty. `get` reads an
// entry by position. An entry's `__tostring` can remove the entries after it, which then print as nil. A container
// that contains itself, directly or through others, prints as `Vec(...)` where it's already being printed.
static int containertostring(lua_State* L, Object* container, uint32_t count, lua_CFunction get)
{
    lua_settop(L, 1);
    if (lua_rawgetfield(L, LUA_REGISTRYINDEX, kPrintingContainers) == LUA_TNIL)
    {
        lua_pop(L, 1);
        lua_createtable(L, 0, 1);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, LUA_REGISTRYINDEX, kPrintingContainers);
    }

    lua_pushvalue(L, 1);
    bool printing = lua_rawget(L, 2) != LUA_TNIL;
    lua_pop(L, 1);
    if (printing)
    {
        lua_pushfstring(L, "%s(...)", getstr(container->lclass->name));
        return 1;
    }

    lua_pushvalue(L, 1);
    lua_pushboolean(L, true);
    lua_rawset(L, 2);

    lua_pushcfunction(L, containertostringentries, "__tostring");
    lua_pushvalue(L, 1);
    lua_pushcfunction(L, get, "get");
    lua_pushnumber(L, count);
    int status = lua_pcall(L, 3, 1, 0);

    // the mark goes either way, so an entry that raised doesn't leave the container printing as `Vec(...)`
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    lua_rawset(L, 2);

    if (status != LUA_OK)
        lua_error(L);
    return 1;
}

// Luwu bundles: a fixed number of values, each position with its own type, immutable. One class per size up to
// LUWU_BUNDLE_FIXED_MAX (`Bundle0` to `Bundle6`), then `BigBundle` for every larger size. Code reaches them through
// `.(...)` and `bundle.pack` rather than by name. The values are the object's members (luaR_newbundleuninit), read by
// position: a bundle class has methods and no fields.

static const char* const kBundleClassNames[LUWU_BUNDLE_FIXED_MAX + 2] = {
    "Bundle0", "Bundle1", "Bundle2", "Bundle3", "Bundle4", "Bundle5", "Bundle6", "BigBundle",
};

static Class* bundleclass(lua_State* L, int size)
{
    return builtinclass(L, LuwuBuiltinClass(LUWU_BUILTIN_BUNDLE0 + size));
}

// The bundle at stack `idx`; raises unless it's one
static Object* checkbundlearg(lua_State* L, int idx)
{
    // luaA_toobject gives NULL for a missing argument
    const TValue* value = luaA_toobject(L, idx);
    if (!value || luaR_bundlesize(value) < 0)
        luaL_typeerror(L, idx, "bundle");
    return objectvalue(value);
}

// A new bundle of `size` values, pushed on the stack. Its values are unset: the caller fills all of them before anything
// can run the collector, then seals it (luaR_sealbundle).
static Object* pushnewbundle(lua_State* L, int size, const char* what)
{
    luaC_threadbarrier(L);
    luaD_checkstack(L, 1);
    Object* bundle = luaR_newbundleuninit(L, size, what);
    setobjectvalue(L, L->top, bundle);
    L->top++;
    return bundle;
}

// The range of positions `first` to `last` (stack `idx` and `idx + 1`, defaulting to the whole bundle) of a bundle of
// `size` values. It can be empty, from `n + 1` to `n`; raises when it reaches past either end.
static void checkrange(lua_State* L, int idx, int size, int* first, int* last)
{
    double from = luaL_optnumber(L, idx, 1);
    double to = luaL_optnumber(L, idx + 1, size);
    // checked before converting, which is undefined for a number out of an int's range
    bool firstfits = from >= 1 && from <= size + 1 && from == floor(from);
    if (!firstfits)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "first", from, 1, double(size + 1));
    }
    bool lastfits = to >= from - 1 && to <= size && to == floor(to);
    if (!lastfits)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "last", to, from - 1, double(size));
    }
    *first = int(from);
    *last = int(to);
}

// A bundle method's receiver. Any bundle will do: `ClassId` is the class the method was read from, which an error names.
template<int ClassId>
static Object* checkbundle(lua_State* L, const char* method)
{
    if (L->top > L->base && luaR_bundlesize(L->base) >= 0)
        return objectvalue(L->base);
    return luaR_checknativeself(L, builtinclass(L, LuwuBuiltinClass(LUWU_BUILTIN_BUNDLE0 + ClassId)), method);
}

// `__init` is only ever called by construction, with a new object of the class: it can't be read as a member. `Err`
// uses it for its error and position fields.
int luaR_fieldsinit(lua_State* L)
{
    Object* object = objectvalue(L->base);
    int nargs = lua_gettop(L) - 1;
    for (uint32_t i = 0; i < object->numberofmembers && int(i) < nargs; i++)
        setfield(L, object, i, L->base + 1 + i);
    return 0;
}

// `__init` runs when code calls a bundle class it got from `class.of`. Bundles are only built by the library, which
// gives them room for their key.
static int bundleinit(lua_State* L)
{
    luaG_raiseabout(
        L, LUWU_ERRORAT_NEARESTLUA, LUWU_BUILTIN_ERR_UNSUPPORTED, NULL,
        luaG_errortext(L, "a bundle's class can't be called; build a bundle with .(...) or bundle.pack")
    );
}

template<int ClassId>
static int bundleeq(lua_State* L)
{
    Object* bundle = checkbundle<ClassId>(L, "__eq");
    // a script can call the metamethod it read from the class with one argument
    luaL_checkany(L, 2);
    const TValue* other = L->base + 1;

    // the VM calls `__eq` even for the same object, and a bundle can hold the same nested bundle many times over
    if (ttisobject(other) && objectvalue(other) == bundle)
    {
        lua_pushboolean(L, true);
        return 1;
    }

    if (!ttisobject(other) || !luaR_isbundle(objectvalue(other)) || objectvalue(other)->numberofmembers != bundle->numberofmembers)
    {
        lua_pushboolean(L, false);
        return 1;
    }

    // comparing a bundle past the weight limit could take too long: it's only equal to itself
    if (luaR_bundletooheavy(bundle) || luaR_bundletooheavy(objectvalue(other)))
    {
        lua_pushboolean(L, false);
        return 1;
    }

    // `__eq` can grow the stack and free the block `other` points into, but the stack still anchors both bundles
    const TValue* left = luaR_members(bundle);
    const TValue* right = luaR_members(objectvalue(other));
    bool equal = true;
    for (uint32_t i = 0; equal && i < bundle->numberofmembers; i++)
        equal = equalobj(L, &left[i], &right[i]);
    lua_pushboolean(L, equal);
    return 1;
}

// `<` and `<=` compare position by position: the first pair of values that differ decides, by their own `<`. Equal
// bundles are `<=` and not `<`. Bundles of different sizes don't compare, and neither do bundles past the weight limit.
template<int ClassId, bool OrEqual>
static int bundlecompare(lua_State* L)
{
    Object* bundle = checkbundle<ClassId>(L, OrEqual ? "__le" : "__lt");
    luaL_checkany(L, 2);
    const TValue* other = L->base + 1;
    bool comparable = ttisobject(other) && luaR_isbundle(objectvalue(other)) && objectvalue(other)->numberofmembers == bundle->numberofmembers;
    if (!comparable || luaR_bundletooheavy(bundle) || luaR_bundletooheavy(objectvalue(other)))
        luaG_ordererror(L, L->base, other, OrEqual ? TM_LE : TM_LT);

    // a bundle is immutable and the stack anchors both, so pointers to their values stay valid while `<` runs Luau code
    const TValue* left = luaR_members(bundle);
    const TValue* right = luaR_members(objectvalue(other));
    for (uint32_t i = 0; i < bundle->numberofmembers; i++)
    {
        if (!equalobj(L, &left[i], &right[i]))
        {
            lua_pushboolean(L, luaV_lessthan(L, &left[i], &right[i]));
            return 1;
        }
    }

    lua_pushboolean(L, OrEqual);
    return 1;
}

template<int ClassId>
static int bundlelen(lua_State* L)
{
    Object* bundle = checkbundle<ClassId>(L, "__len");
    lua_pushinteger(L, int(bundle->numberofmembers));
    return 1;
}

template<int ClassId>
static int bundletostring(lua_State* L)
{
    // the way `.(1, "x")` writes it
    Object* bundle = checkbundle<ClassId>(L, "__tostring");
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    luaL_addstring(&b, ".(");
    for (uint32_t i = 0; i < bundle->numberofmembers; i++)
    {
        if (i > 0)
            luaL_addstring(&b, ", ");
        luaA_pushvalue(L, &luaR_members(bundle)[i]);
        luaR_addshowntop(&b);
    }
    luaL_addchar(&b, ')');
    luaL_pushresult(&b);
    return 1;
}

// Every slot in order, `nil` included: a bundle's size is fixed. Starting a loop allocates nothing because `__iter` is
// also the iterator it returns. The VM calls `__iter` with the bundle alone, and the iterator with the bundle and the
// previous position.
template<int ClassId>
static int bundleiter(lua_State* L)
{
    Object* bundle = checkbundle<ClassId>(L, "__iter");
    if (lua_gettop(L) == 1)
    {
        luaA_pushvalue(L, L->ci->func);
        lua_pushvalue(L, 1);
        lua_pushnil(L);
        return 3;
    }

    double position = lua_isnil(L, 2) ? 1 : luaL_checknumber(L, 2) + 1;
    if (!isposition(position, bundle->numberofmembers))
        return 0;

    int index = int(position);

    lua_pushnumber(L, position);
    luaA_pushvalue(L, &luaR_members(bundle)[index - 1]);
    return 2;
}

// `b:sub(i, j)` and `bundle.sub(b, i, j)`: a new bundle of positions `i` to `j`
static int subbundle(lua_State* L, const Object* bundle)
{
    int first, last;
    checkrange(L, 2, int(bundle->numberofmembers), &first, &last);

    Object* result = pushnewbundle(L, last - first + 1, "sub");
    for (int i = first; i <= last; i++)
        setobj(L, &luaR_members(result)[i - first], &luaR_members(bundle)[i - 1]);
    luaR_sealbundle(result);
    luaC_checkGC(L);
    return 1;
}

// `b:with(i, v)` and `bundle.with(b, i, v)`: a copy of the bundle with position `i` holding `v`
static int withbundle(lua_State* L, const Object* bundle)
{
    int size = int(bundle->numberofmembers);
    uint32_t position = checkposition(L, 2, size);
    luaL_checkany(L, 3);

    Object* result = pushnewbundle(L, size, "with");
    for (int i = 0; i < size; i++)
        setobj(L, &luaR_members(result)[i], &luaR_members(bundle)[i]);
    setobj(L, &luaR_members(result)[position - 1], L->base + 2);
    luaR_sealbundle(result);
    luaC_checkGC(L);
    return 1;
}

template<int ClassId>
static int bundlesub(lua_State* L)
{
    return subbundle(L, checkbundle<ClassId>(L, "sub"));
}

template<int ClassId>
static int bundlewith(lua_State* L)
{
    return withbundle(L, checkbundle<ClassId>(L, "with"));
}

// The bundle class `ClassId`: `Bundle0` to `Bundle6`, then `BigBundle`. Only methods: the values aren't named fields.
template<int ClassId>
static void addbundleclass(lua_State* L)
{
    const luaR_NativeMember members[] = {
        {"sub", bundlesub<ClassId>, 0, NULL},
        {"with", bundlewith<ClassId>, 0, NULL},
        {"__eq", bundleeq<ClassId>, 0, NULL},
        {"__lt", bundlecompare<ClassId, false>, 0, NULL},
        {"__le", bundlecompare<ClassId, true>, 0, NULL},
        {"__len", bundlelen<ClassId>, 0, NULL},
        {"__iter", bundleiter<ClassId>, 0, NULL},
        {"__tostring", bundletostring<ClassId>, 0, NULL},
        {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE, NULL},
    };

    Class* classdef = luaR_newbuiltinclass(L, kBundleClassNames[ClassId], members, int(sizeof(members) / sizeof(members[0])), bundleinit);
    classdef->typeofname = luaS_new(L, "bundle");
    L->global->builtinclasses[LUWU_BUILTIN_BUNDLE0 + ClassId] = classdef;
    lua_pop(L, 1);
}

static void addbundleclasses(lua_State* L)
{
    static_assert(LUWU_BUNDLE_FIXED_MAX == 6, "add a class for each fixed size");
    static_assert(LUWU_BUILTIN_BIGBUNDLE == LUWU_BUILTIN_BUNDLE0 + 7, "BigBundle follows the fixed sizes");
    addbundleclass<0>(L);
    addbundleclass<1>(L);
    addbundleclass<2>(L);
    addbundleclass<3>(L);
    addbundleclass<4>(L);
    addbundleclass<5>(L);
    addbundleclass<6>(L);
    addbundleclass<7>(L);
}

// `bundle.pack(...)`: a bundle of every argument, nil included
static int bundlepack(lua_State* L)
{
    int size = lua_gettop(L);
    Object* bundle = pushnewbundle(L, size, "bundle.pack");
    for (int i = 0; i < size; i++)
        setobj(L, &luaR_members(bundle)[i], L->base + i);
    luaR_sealbundle(bundle);
    luaC_checkGC(L);
    return 1;
}

// `bundle.unpack(b, i, j)`: the values at positions `i` to `j`, the whole bundle by default
static int bundleunpack(lua_State* L)
{
    Object* bundle = checkbundlearg(L, 1);
    int first, last;
    checkrange(L, 2, int(bundle->numberofmembers), &first, &last);

    int count = last - first + 1;
    luaL_checkstack(L, count, "bundle.unpack");
    for (int i = first; i <= last; i++)
        luaA_pushvalue(L, &luaR_members(bundle)[i - 1]);
    return count;
}

// `bundle.concat(a, b, ...)`: one bundle of every argument's values, in order
static int bundleconcat(lua_State* L)
{
    int nargs = lua_gettop(L);
    int size = 0;
    for (int i = 1; i <= nargs; i++)
    {
        size += int(checkbundlearg(L, i)->numberofmembers);
        // checked as it grows, so the sum can't overflow
        if (size > LUWU_BUNDLE_LIMIT)
            break;
    }

    Object* result = pushnewbundle(L, size, "bundle.concat");
    int position = 0;
    for (int i = 1; i <= nargs; i++)
    {
        const Object* part = objectvalue(luaA_toobject(L, i));
        for (uint32_t j = 0; j < part->numberofmembers; j++)
            setobj(L, &luaR_members(result)[position++], &luaR_members(part)[j]);
    }
    luaR_sealbundle(result);
    luaC_checkGC(L);
    return 1;
}

static int bundlesubfunction(lua_State* L)
{
    return subbundle(L, checkbundlearg(L, 1));
}

static int bundlewithfunction(lua_State* L)
{
    return withbundle(L, checkbundlearg(L, 1));
}

static const luaL_Reg kBundleFunctions[] = {
    {"pack", bundlepack},
    {"unpack", bundleunpack},
    {"concat", bundleconcat},
    {"sub", bundlesubfunction},
    {"with", bundlewithfunction},
    {NULL, NULL},
};

static const uint32_t kPrivateField = LBC_CLASSMEMBER_PRIVATE;

// OrderedMap: a map in an order the user decides. An entry's id is the number of the slot with the entry's key and
// value and stays the same while the entry exists. The map stores the order as an array of ids and also stores where
// each id is in that array. Rearranging the map moves only 4-byte ids. The first change far from the end of a larger
// map cuts the array into chunks (MapChunks), and from then on a change moves ids in one chunk only. `index` and `at`
// take constant time while the array is whole and logarithmic time after it's cut. All of it is in one block
// (LuauMapStorage) that the first entry makes. A small map finds a key by comparing it with every key. A larger one has
// an index.

// The first entry makes a block with this many slots
static const uint32_t kInitialMapSlots = 2;

// A map holds at most this many entries, as many as a table's array part. A slot takes less than 20 bytes besides the entry,
// and the limit is lower where the size of a block that large doesn't fit in a size_t.
static const uint32_t kMaxMapEntries = uint64_t(1u << 26) * (sizeof(LuauMapEntry) + 20) <= SIZE_MAX ? 1u << 26 : 1u << 25;
static_assert(uint64_t(kMaxMapEntries) * (sizeof(LuauMapEntry) + 20) <= SIZE_MAX, "the size of the largest block must fit in a size_t");

// The key and value of entry `id`
static LuauMapEntry* omentry(LuauMapStorage* storage, uint32_t id)
{
    LUAU_ASSERT(id > 0 && id <= storage->used);
    return &storage->entries[id - 1];
}

// The array from slot to entry id. The order starts out as one run in the first `count` slots.
static uint32_t* omorder(LuauMapStorage* storage)
{
    return reinterpret_cast<uint32_t*>(storage->entries + storage->capacity) + luaR_mapindexcells(storage->capacity);
}

// The array from entry id - 1 to the entry's slot in omorder. A freed id has the next freed id there instead, or 0.
static uint32_t* omslots(LuauMapStorage* storage)
{
    return omorder(storage) + luaR_maporderslots(storage->capacity);
}

static uint32_t omcount(const Object* map)
{
    const LuauMapStorage* storage = luaR_mapstorage(map);
    return storage ? storage->count : 0;
}

static Object* checkmap(lua_State* L, const char* method)
{
    return luaR_checknativeself(L, builtinclass(L, LUWU_BUILTIN_ORDEREDMAP), method);
}

// Whether `a` and `b` are the same table key
static bool omsamekey(const TValue* a, const TValue* b)
{
    if (luaO_rawequalObj(a, b))
        return true;
    // Luwu bundles: equal bundles are the same key
    return ttisobject(a) && ttisobject(b) && luaR_keyequal(objectvalue(a), objectvalue(b));
}

// omidof for a block without an index
static uint32_t omscan(const LuauMapStorage* storage, const TValue* key)
{
    const LuauMapEntry* entries = storage->entries;
    uint32_t used = storage->used;
    switch (ttype(key))
    {
    case LUA_TNIL:
        // a freed slot's key is nil
        return 0;
    case LUA_TSTRING:
    {
        // The payload is compared before the tag because one comparison then rules out most other keys
        const GCObject* string = key->value.gc;
        for (uint32_t i = 0; i < used; i++)
        {
            if (entries[i].key.value.gc == string && ttisstring(&entries[i].key))
                return i + 1;
        }
        return 0;
    }
    case LUA_TNUMBER:
    {
        double number = nvalue(key);
        for (uint32_t i = 0; i < used; i++)
        {
            if (entries[i].key.value.n == number && ttisnumber(&entries[i].key))
                return i + 1;
        }
        return 0;
    }
    default:
        for (uint32_t i = 0; i < used; i++)
        {
            if (omsamekey(&entries[i].key, key))
                return i + 1;
        }
        return 0;
    }
}

// The index of a map with more than LUAR_MAP_SCANNED slots finds the id of a key. It's an array with a power of two of
// cells, twice as many as the map has slots, right after the entries. A cell is 0 when it's empty. Otherwise it's an id
// times kIndexTags plus a tag, which is a few bits of the key's hash. A key's search starts at the cell its hash picks and
// goes on to the next cell until it finds the key or an empty cell. The tag rules out most other keys without reading an
// entry.
static const uint32_t kIndexTags = 32;
static_assert(uint64_t(kMaxMapEntries) * kIndexTags + kIndexTags <= uint64_t(UINT32_MAX) + 1, "an id and a tag must fit in a cell");

static uint32_t* omindex(const LuauMapStorage* storage)
{
    return reinterpret_cast<uint32_t*>(const_cast<LuauMapEntry*>(storage->entries) + storage->capacity);
}

// Spreads a key's hash over 32 bits, because some keys' hashes differ only in the low bits. The high bits pick the first
// cell and the low bits are the tag.
static uint32_t ommixhash(uint32_t hash)
{
    return hash * 0x9e3779b1u;
}

static uint32_t omfirstcell(const LuauMapStorage* storage, uint32_t mixed)
{
    return uint32_t((uint64_t(mixed) * luaR_mapindexcells(storage->capacity)) >> 32);
}

// omidof for a block with an index. `same` tells whether an entry's key is the one with the hash.
template<typename Same>
LUAU_FORCEINLINE static uint32_t omsearch(const LuauMapStorage* storage, uint32_t hash, Same same)
{
    const uint32_t* index = omindex(storage);
    uint32_t mask = luaR_mapindexcells(storage->capacity) - 1;
    uint32_t mixed = ommixhash(hash);
    // at least half of the cells are empty, and the loop ends at the first one
    for (uint32_t i = omfirstcell(storage, mixed);; i = (i + 1) & mask)
    {
        uint32_t cell = index[i];
        if (cell == 0)
            return 0;
        if (cell % kIndexTags == mixed % kIndexTags && same(&storage->entries[cell / kIndexTags - 1].key))
            return cell / kIndexTags;
    }
}

// omlookup for a key that isn't a string. It's a separate function because string keys are the common case.
LUAU_NOINLINE static uint32_t omlookupany(const LuauMapStorage* storage, const TValue* key)
{
    if (ttisnil(key))
        return 0;

    return omsearch(
        storage,
        luaH_hashkey(key),
        [key](const TValue* other)
        {
            return omsamekey(other, key);
        }
    );
}

static uint32_t omlookup(const LuauMapStorage* storage, const TValue* key)
{
    if (!ttisstring(key))
        return omlookupany(storage, key);

    const TString* string = tsvalue(key);
    return omsearch(
        storage,
        string->hash,
        [string](const TValue* other)
        {
            return ttisstring(other) && tsvalue(other) == string;
        }
    );
}

// Adds the new entry `id` to the index. The entry already has its key.
static void omindexid(LuauMapStorage* storage, uint32_t id)
{
    uint32_t* index = omindex(storage);
    uint32_t mask = luaR_mapindexcells(storage->capacity) - 1;
    uint32_t mixed = ommixhash(luaH_hashkey(&omentry(storage, id)->key));
    uint32_t i = omfirstcell(storage, mixed);
    while (index[i] != 0)
        i = (i + 1) & mask;
    index[i] = id * kIndexTags + mixed % kIndexTags;
}

// Empties the cell of entry `id` while the entry still has its key. Later cells move back into the gap. A search can then
// stop at the first empty cell, however many entries were removed before.
static void omunindexid(LuauMapStorage* storage, uint32_t id)
{
    uint32_t* index = omindex(storage);
    uint32_t mask = luaR_mapindexcells(storage->capacity) - 1;
    uint32_t gap = omfirstcell(storage, ommixhash(luaH_hashkey(&omentry(storage, id)->key)));
    while (index[gap] / kIndexTags != id)
        gap = (gap + 1) & mask;

    for (uint32_t i = (gap + 1) & mask; index[i] != 0; i = (i + 1) & mask)
    {
        // A cell can move back to the gap unless its key's search starts after the gap
        uint32_t first = omfirstcell(storage, ommixhash(luaH_hashkey(&omentry(storage, index[i] / kIndexTags)->key)));
        if (((i - first) & mask) >= ((i - gap) & mask))
        {
            index[gap] = index[i];
            gap = i;
        }
    }
    index[gap] = 0;
}

// The id of `key`, or 0 when the map doesn't have it
static uint32_t omidof(Object* map, const TValue* key)
{
    LuauMapStorage* storage = luaR_mapstorage(map);
    if (!storage)
        return 0;
    return storage->capacity <= LUAR_MAP_SCANNED ? omscan(storage, key) : omlookup(storage, key);
}

// The id of the key at stack `idx`; raises when the map doesn't have it
static uint32_t omcheckid(lua_State* L, Object* map, int idx)
{
    uint32_t id = omidof(map, L->base + idx - 1);
    if (id == 0)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raisenotfound(L, functionname, L->base + idx - 1);
    }
    return id;
}

// The chunks of an order. A change to an order in one run shifts every later id. The first change with more than
// LUAR_MAP_CHUNK ids after it cuts the run into chunks of LUAR_MAP_CHUNK slots. The free slots of a chunk come after
// the chunk's ids. A chunk's number is its first slot divided by LUAR_MAP_CHUNK. A chunk's place is the number of
// chunks before it. Both count from 0.
struct MapChunks
{
    // How many chunks are in use. They have the lowest numbers.
    uint32_t* used;
    // The number of the chunk at each place
    uint32_t* numbers;
    // The place of each chunk
    uint32_t* places;
    // How many ids each chunk has. A chunk can be empty.
    uint32_t* counts;
    // A Fenwick tree of the counts by place: item i - 1 is the sum for the last (i & -i) of the first i places. It takes
    // a logarithmic number of steps to change a count, to add up the counts before a place and to find a position's chunk.
    uint32_t* tree;
};

static MapChunks omchunks(LuauMapStorage* storage)
{
    LUAU_ASSERT(storage->capacity > LUAR_MAP_CHUNK);
    uint32_t most = luaR_mapchunks(storage->capacity);
    uint32_t* used = omslots(storage) + storage->capacity;
    uint32_t* numbers = used + 1;
    return {used, numbers, numbers + most, numbers + 2 * size_t(most), numbers + 3 * size_t(most)};
}

// The number of ids in the first `places` places
static uint32_t omcountbefore(const MapChunks& chunks, uint32_t places)
{
    uint32_t sum = 0;
    for (uint32_t i = places; i > 0; i &= i - 1)
        sum += chunks.tree[i - 1];
    return sum;
}

// Adds `change` to the count of the chunk at `place`. Only one item of the tree includes the last place.
static void omchangecount(const MapChunks& chunks, uint32_t place, int change)
{
    chunks.counts[chunks.numbers[place]] += uint32_t(change);
    for (uint32_t i = place + 1; i <= *chunks.used; i += i & (0 - i))
        chunks.tree[i - 1] += uint32_t(change);
}

// Makes the tree again from the counts
static void ombuildtree(const MapChunks& chunks)
{
    uint32_t used = *chunks.used;
    for (uint32_t place = 0; place < used; place++)
        chunks.tree[place] = chunks.counts[chunks.numbers[place]];
    for (uint32_t i = 1; i <= used; i++)
    {
        uint32_t parent = i + (i & (0 - i));
        if (parent <= used)
            chunks.tree[parent - 1] += chunks.tree[i - 1];
    }
}

// The slot of the entry at `position`, from 1 to the map's count
static uint32_t omslotat(LuauMapStorage* storage, uint32_t position)
{
    LUAU_ASSERT(position >= 1 && position <= storage->count);
    if (!storage->chunked)
        return position - 1;

    MapChunks chunks = omchunks(storage);
    uint32_t place = 0;
    uint32_t left = position;
    // the highest power of two that is a possible number of chunks
    for (uint32_t step = storage->capacity / LUAR_MAP_CHUNK; step > 0; step /= 2)
    {
        if (place + step <= *chunks.used && chunks.tree[place + step - 1] < left)
        {
            place += step;
            left -= chunks.tree[place - 1];
        }
    }
    return chunks.numbers[place] * LUAR_MAP_CHUNK + left - 1;
}

// The position, from 1, of the entry in `slot`
static uint32_t ompositionof(LuauMapStorage* storage, uint32_t slot)
{
    if (!storage->chunked)
        return slot + 1;

    MapChunks chunks = omchunks(storage);
    return omcountbefore(chunks, chunks.places[slot / LUAR_MAP_CHUNK]) + slot % LUAR_MAP_CHUNK + 1;
}

// Whether `slot` has an entry's id
static bool omslotused(LuauMapStorage* storage, uint32_t slot)
{
    if (!storage->chunked)
        return slot < storage->count;

    MapChunks chunks = omchunks(storage);
    uint32_t number = slot / LUAR_MAP_CHUNK;
    return number < *chunks.used && slot % LUAR_MAP_CHUNK < chunks.counts[number];
}

// What omslotafter returns after the last entry
static const uint32_t kNoSlot = ~0u;

// The slot of the entry after the one in `slot`, or kNoSlot
static uint32_t omslotafter(LuauMapStorage* storage, uint32_t slot)
{
    if (!storage->chunked)
        return slot + 1 < storage->count ? slot + 1 : kNoSlot;

    MapChunks chunks = omchunks(storage);
    uint32_t number = slot / LUAR_MAP_CHUNK;
    if (slot % LUAR_MAP_CHUNK + 1 < chunks.counts[number])
        return slot + 1;

    uint32_t next = chunks.places[number] + 1;
    if (next < *chunks.used && chunks.counts[chunks.numbers[next]] > 0)
        return chunks.numbers[next] * LUAR_MAP_CHUNK;

    // The tree skips a row of empty chunks without visiting each one
    uint32_t position = ompositionof(storage, slot) + 1;
    return position <= storage->count ? omslotat(storage, position) : kNoSlot;
}

// Writes the slots of the ids in slots `first` to `last` - 1
static void omrenumber(LuauMapStorage* storage, uint32_t first, uint32_t last)
{
    uint32_t* order = omorder(storage);
    uint32_t* slots = omslots(storage);
    for (uint32_t slot = first; slot < last; slot++)
        slots[order[slot] - 1] = slot;
}

// Takes the id out of `slot` in a run of ids that ends before slot `end`
static void omclosegap(LuauMapStorage* storage, uint32_t slot, uint32_t end)
{
    uint32_t* order = omorder(storage);
    memmove(order + slot, order + slot + 1, (end - slot - 1) * sizeof(uint32_t));
    omrenumber(storage, slot, end - 1);
}

// Puts `id` in `slot` in a run of ids that ends before slot `end`, which is free
static void omopengap(
    LuauMapStorage* storage,
    uint32_t slot,
    uint32_t end,
    uint32_t id
)
{
    uint32_t* order = omorder(storage);
    memmove(order + slot + 1, order + slot, (end - slot) * sizeof(uint32_t));
    order[slot] = id;
    omrenumber(storage, slot, end + 1);
}

// Cuts an order in one run into chunks. No id moves to another slot.
static void omcutorder(LuauMapStorage* storage)
{
    LUAU_ASSERT(!storage->chunked);
    MapChunks chunks = omchunks(storage);
    uint32_t count = storage->count;
    uint32_t used = (count + LUAR_MAP_CHUNK - 1) / LUAR_MAP_CHUNK;
    *chunks.used = used;
    for (uint32_t number = 0; number < used; number++)
    {
        uint32_t left = count - number * LUAR_MAP_CHUNK;
        chunks.numbers[number] = number;
        chunks.places[number] = number;
        chunks.counts[number] = left < LUAR_MAP_CHUNK ? left : LUAR_MAP_CHUNK;
    }
    ombuildtree(chunks);
    storage->chunked = 1;
}

// Puts an order cut into chunks back in one run. It allocates nothing.
static void omjoinorder(LuauMapStorage* storage)
{
    if (!storage->chunked)
        return;

    MapChunks chunks = omchunks(storage);
    uint32_t* order = omorder(storage);
    uint32_t* slots = omslots(storage);
    uint32_t count = storage->count;
    // the ids of a short order, which are quicker to copy than to look for in every entry
    uint32_t ids[LUAR_MAP_CHUNK];
    bool fits = count <= LUAR_MAP_CHUNK;
    uint32_t joined = 0;
    for (uint32_t place = 0; place < *chunks.used; place++)
    {
        uint32_t number = chunks.numbers[place];
        const uint32_t* chunk = order + size_t(number) * LUAR_MAP_CHUNK;
        for (uint32_t i = 0; i < chunks.counts[number]; i++)
        {
            if (fits)
                ids[joined] = chunk[i];
            slots[chunk[i] - 1] = joined++;
        }
    }
    LUAU_ASSERT(joined == count);

    storage->chunked = 0;
    if (fits)
    {
        memcpy(order, ids, count * sizeof(uint32_t));
        return;
    }

    // `slots` has the whole new order by now, and the old one can be overwritten
    for (uint32_t id = 1; id <= storage->used; id++)
    {
        if (!ttisnil(&omentry(storage, id)->key))
            order[slots[id - 1]] = id;
    }
}

// Whether a change at `slot` cuts the order into chunks: it has too many ids after it to shift them all
static bool omneedschunks(const LuauMapStorage* storage, uint32_t slot)
{
    return !storage->chunked && storage->capacity > LUAR_MAP_CHUNK && storage->count > slot + LUAR_MAP_CHUNK;
}

// Closes the gap that entry `id` leaves when the map loses or moves the entry. It allocates nothing.
static void omtakeid(LuauMapStorage* storage, uint32_t id)
{
    uint32_t slot = omslots(storage)[id - 1];
    if (omneedschunks(storage, slot))
        omcutorder(storage);
    if (!storage->chunked)
    {
        omclosegap(storage, slot, storage->count);
        storage->count--;
        return;
    }

    MapChunks chunks = omchunks(storage);
    uint32_t number = slot / LUAR_MAP_CHUNK;
    omclosegap(storage, slot, number * LUAR_MAP_CHUNK + chunks.counts[number]);
    omchangecount(chunks, chunks.places[number], -1);
    storage->count--;
    if (storage->count <= LUAR_MAP_CHUNK)
        omjoinorder(storage);
}

// Adds an empty chunk after the last place
static void omaddchunk(const MapChunks& chunks)
{
    uint32_t number = (*chunks.used)++;
    uint32_t i = number + 1;
    chunks.numbers[number] = number;
    chunks.places[number] = number;
    chunks.counts[number] = 0;
    chunks.tree[number] = omcountbefore(chunks, number) - omcountbefore(chunks, i & (i - 1));
}

// Moves the second half of the full chunk at `place` to a new chunk after it
static void omsplitchunk(LuauMapStorage* storage, const MapChunks& chunks, uint32_t place)
{
    const uint32_t half = LUAR_MAP_CHUNK / 2;
    uint32_t number = chunks.numbers[place];
    uint32_t added = (*chunks.used)++;
    memmove(chunks.numbers + place + 2, chunks.numbers + place + 1, (added - place - 1) * sizeof(uint32_t));
    chunks.numbers[place + 1] = added;
    for (uint32_t later = place + 1; later <= added; later++)
        chunks.places[chunks.numbers[later]] = later;

    uint32_t* order = omorder(storage);
    uint32_t first = added * LUAR_MAP_CHUNK;
    memcpy(order + first, order + number * LUAR_MAP_CHUNK + half, half * sizeof(uint32_t));
    omrenumber(storage, first, first + half);
    chunks.counts[number] = half;
    chunks.counts[added] = half;
    ombuildtree(chunks);
}

// Whether an id at `position` needs one more chunk than the order can have. A new last position goes in the last chunk.
static bool omoutofchunks(LuauMapStorage* storage, uint32_t position)
{
    if (!storage->chunked)
        return false;

    MapChunks chunks = omchunks(storage);
    if (*chunks.used < luaR_mapchunks(storage->capacity))
        return false;

    bool last = position > storage->count;
    uint32_t number = last ? chunks.numbers[*chunks.used - 1] : omslotat(storage, position) / LUAR_MAP_CHUNK;
    return chunks.counts[number] == LUAR_MAP_CHUNK;
}

// Puts entry `id` at `position` after omtakeid or for a new entry. The entries from there on move back by one.
static void omputid(LuauMapStorage* storage, uint32_t id, uint32_t position)
{
    uint32_t count = storage->count;
    LUAU_ASSERT(count < storage->capacity && position >= 1 && position <= count + 1);
    if (!storage->chunked && position > count)
    {
        // `set` adds most entries here, after every other one
        omorder(storage)[count] = id;
        omslots(storage)[id - 1] = count;
        storage->count = count + 1;
        return;
    }

    if (omoutofchunks(storage, position))
    {
        // After the join at least a third of the chunks are free. Those chunks take many changes before the next join.
        // omjoinorder writes the slot of every entry that has a key. This one gets the free slot after the run.
        omslots(storage)[id - 1] = count;
        omjoinorder(storage);
    }
    if (omneedschunks(storage, position - 1))
        omcutorder(storage);
    if (!storage->chunked)
    {
        omopengap(storage, position - 1, count, id);
        storage->count = count + 1;
        return;
    }

    MapChunks chunks = omchunks(storage);
    bool last = position > count;
    uint32_t place = *chunks.used - 1;
    uint32_t offset = chunks.counts[chunks.numbers[place]];
    if (!last)
    {
        uint32_t slot = omslotat(storage, position);
        place = chunks.places[slot / LUAR_MAP_CHUNK];
        offset = slot % LUAR_MAP_CHUNK;
    }

    if (chunks.counts[chunks.numbers[place]] == LUAR_MAP_CHUNK)
    {
        if (last)
        {
            omaddchunk(chunks);
            place++;
            offset = 0;
        }
        else
        {
            omsplitchunk(storage, chunks, place);
            if (offset > LUAR_MAP_CHUNK / 2)
            {
                place++;
                offset -= LUAR_MAP_CHUNK / 2;
            }
        }
    }

    uint32_t number = chunks.numbers[place];
    uint32_t first = number * LUAR_MAP_CHUNK;
    omopengap(storage, first + offset, first + chunks.counts[number], id);
    omchangecount(chunks, place, 1);
    storage->count = count + 1;
}

// What's wrong with `key` as a map key, or NULL when it can be one. A table refuses the same keys.
static const char* omkeyproblem(const TValue* key)
{
    if (ttisnil(key))
        return "key can't be nil";
    if (ttisnumber(key) && nvalue(key) != nvalue(key))
        return "key can't be NaN";
    if (ttisvector(key) && luai_vecisnan(vvalue(key)))
        return "key can't be a vector with a NaN component";
    if (ttistag(key) && luaY_hasnan(key))
        return "key can't be a tag whose payload is NaN";
    return NULL;
}

// Gives the map a block with room for one more entry. Running out of memory partway leaves the map as it was.
static LuauMapStorage* omgrow(lua_State* L, Object* map)
{
    LuauMapStorage* storage = luaR_mapstorage(map);
    uint32_t old = storage ? storage->capacity : 0;
    uint32_t capacity = storage ? old * 2 : kInitialMapSlots;
    if (capacity > kMaxMapEntries)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "count", double(old) + 1, NAN, double(kMaxMapEntries));
    }

    LuauMapStorage* grown = static_cast<LuauMapStorage*>(luaM_new_(L, luaR_mapstoragesize(capacity), map->memcat));
    grown->count = storage ? storage->count : 0;
    grown->capacity = capacity;
    grown->used = storage ? storage->used : 0;
    grown->free = storage ? storage->free : 0;
    grown->chunked = 0;
    memset(omindex(grown), 0, luaR_mapindexcells(capacity) * sizeof(uint32_t));
    if (storage)
    {
        omjoinorder(storage);
        memcpy(grown->entries, storage->entries, old * sizeof(LuauMapEntry));
        memcpy(omorder(grown), omorder(storage), old * sizeof(uint32_t));
        memcpy(omslots(grown), omslots(storage), old * sizeof(uint32_t));
        luaM_free_(L, storage, luaR_mapstoragesize(old), map->memcat);
    }
    // no slot is free in a map that has to grow
    LUAU_ASSERT(grown->free == 0);
    for (uint32_t id = 1; capacity > LUAR_MAP_SCANNED && id <= grown->used; id++)
        omindexid(grown, id);

    setpvalue(&luaR_members(map)[LUAR_STORAGE_MEMBER], grown, 0);
    return grown;
}

// Adds an entry at `position` for a key that the map doesn't have and omkeyproblem accepts. The entries from there on
// move back by one. The key gets a freed id when there is one. Every allocation happens before the map changes, because
// `remove` would read a missing slot if running out of memory left a key with an id and nothing else.
static void omaddentry(lua_State* L, Object* map, const TValue* key, const TValue* value, uint32_t position)
{
    LuauMapStorage* storage = luaR_mapstorage(map);
    bool full = !storage || (storage->free == 0 && storage->used == storage->capacity);
    if (full)
        storage = omgrow(L, map);

    uint32_t id = storage->free;
    if (id != 0)
        storage->free = omslots(storage)[id - 1];
    else
        id = ++storage->used;

    LuauMapEntry* entry = omentry(storage, id);
    setobj(L, &entry->key, key);
    luaC_barrier(L, map, key);
    setobj(L, &entry->value, value);
    luaC_barrier(L, map, value);
    if (storage->capacity > LUAR_MAP_SCANNED)
        omindexid(storage, id);

    omputid(storage, id, position);
}

// omaddentry for the key at stack `idx` and the value after it; raises when the key can't be one
static void omaddargument(lua_State* L, Object* map, int idx, uint32_t position)
{
    if (const char* problem = omkeyproblem(L->base + idx - 1))
        luaL_argerror(L, idx, problem);
    omaddentry(L, map, L->base + idx - 1, L->base + idx, position);
}

// Moves entry `id` to `position`; the entries in between shift by one
static void ommove(Object* map, uint32_t id, uint32_t position)
{
    LuauMapStorage* storage = luaR_mapstorage(map);
    uint32_t from = omslots(storage)[id - 1];
    uint32_t to = position - 1;
    uint32_t distance = from < to ? to - from : from - to;
    if (storage->chunked || distance > LUAR_MAP_CHUNK)
    {
        if (ompositionof(storage, from) == position)
            return;

        omtakeid(storage, id);
        omputid(storage, id, position);
        return;
    }

    // A short distance in one run shifts only the ids in between
    uint32_t* order = omorder(storage);
    if (from < to)
        memmove(order + from, order + from + 1, distance * sizeof(uint32_t));
    else
        memmove(order + to + 1, order + to, distance * sizeof(uint32_t));
    order[to] = id;
    omrenumber(storage, from < to ? from : to, (from < to ? to : from) + 1);
}

static void omsetvalue(lua_State* L, Object* map, uint32_t id, const TValue* value)
{
    setobj(L, &omentry(luaR_mapstorage(map), id)->value, value);
    luaC_barrier(L, map, value);
}

// Sets the key at stack `idx` to the value after it. A new key goes at the end.
static void omset(lua_State* L, Object* map, int idx)
{
    uint32_t id = omidof(map, L->base + idx - 1);
    if (id == 0)
        omaddargument(L, map, idx, omcount(map) + 1);
    else
        omsetvalue(L, map, id, L->base + idx);
}

// Removes entry `id` and frees the id for a new key. It allocates nothing.
static void omremoveentry(Object* map, uint32_t id)
{
    LuauMapStorage* storage = luaR_mapstorage(map);
    if (storage->capacity > LUAR_MAP_SCANNED)
        omunindexid(storage, id);

    omtakeid(storage, id);
    LuauMapEntry* entry = omentry(storage, id);
    setnilvalue(&entry->key);
    setnilvalue(&entry->value);
    omslots(storage)[id - 1] = storage->free;
    storage->free = id;
}

// Sets the entry the `.(key, value)` bundle `entry` holds, as `set` does. `describe` and `n` name where the bundle came
// from in an error, "argument 1" or "item 1".
static void omsetbundle(lua_State* L, Object* map, const TValue* entry, const char* describe, int n)
{
    char argument[32];
    snprintf(argument, sizeof(argument), "%s %d", describe, n);
    if (!ttisobject(entry) || objectvalue(entry)->lclass != bundleclass(L, 2))
        raiseinvalidtype(L, "OrderedMap", argument, entry, "bundle of 2 values");

    const TValue* fields = luaR_members(objectvalue(entry));
    if (const char* problem = omkeyproblem(&fields[0]))
        raiseinvalidvalue(L, "OrderedMap", argument, "a .(key, value) bundle", entry, problem);

    luaA_pushvalue(L, &fields[0]);
    luaA_pushvalue(L, &fields[1]);
    omset(L, map, lua_gettop(L) - 1);
    lua_pop(L, 2);
}

// `OrderedMap(.(k, v), ...)` and `OrderedMap({ .(k, v), ... })` add the bundles' entries in order
static int orderedmapinit(lua_State* L)
{
    Object* map = objectvalue(L->base);
    setnilvalue(&luaR_members(map)[LUAR_STORAGE_MEMBER]);
    map->storagekind = LUAR_STORAGE_MAP;

    int top = lua_gettop(L);
    if (top == 2 && lua_istable(L, 2))
    {
        int count = lua_objlen(L, 2);
        for (int i = 1; i <= count; i++)
            omsetbundle(L, map, luaH_getnum(hvalue(L->base + 1), i), "item", i);
        return 0;
    }

    for (int idx = 2; idx <= top; idx++)
        omsetbundle(L, map, L->base + idx - 1, "argument", idx - 1);
    return 0;
}

static int orderedmapget(lua_State* L)
{
    Object* map = checkmap(L, "get");
    uint32_t id = omidof(map, L->base + 1);
    if (id == 0)
        lua_pushnil(L);
    else
        luaA_pushvalue(L, &omentry(luaR_mapstorage(map), id)->value);
    return 1;
}

static int orderedmapset(lua_State* L)
{
    Object* map = checkmap(L, "set");
    luaL_checkany(L, 3);
    omset(L, map, 2);
    return 0;
}

static int orderedmaphas(lua_State* L)
{
    Object* map = checkmap(L, "has");
    lua_pushboolean(L, omidof(map, L->base + 1) != 0);
    return 1;
}

static int orderedmapremove(lua_State* L)
{
    Object* map = checkmap(L, "remove");
    uint32_t id = omidof(map, L->base + 1);
    if (id == 0)
    {
        lua_pushnil(L);
        return 1;
    }

    luaA_pushvalue(L, &omentry(luaR_mapstorage(map), id)->value);
    omremoveentry(map, id);
    return 1;
}

static int orderedmapinsert(lua_State* L)
{
    Object* map = checkmap(L, "insert");
    luaL_checkany(L, 4);
    uint32_t id = omidof(map, L->base + 2);
    if (id == 0)
    {
        omaddargument(L, map, 3, checkposition(L, 2, omcount(map) + 1));
        return 0;
    }

    ommove(map, id, checkposition(L, 2, omcount(map)));
    omsetvalue(L, map, id, L->base + 3);
    return 0;
}

static int orderedmapmove(lua_State* L)
{
    Object* map = checkmap(L, "move");
    uint32_t id = omcheckid(L, map, 2);
    ommove(map, id, checkposition(L, 3, omcount(map)));
    return 0;
}

// movebefore and moveafter: the key at stack 2 goes right before or right after the one at stack 3
static int ommovenext(lua_State* L, const char* method, bool after)
{
    Object* map = checkmap(L, method);
    uint32_t id = omcheckid(L, map, 2);
    LuauMapStorage* storage = luaR_mapstorage(map);
    uint32_t from = ompositionof(storage, omslots(storage)[id - 1]);
    uint32_t target = ompositionof(storage, omslots(storage)[omcheckid(L, map, 3) - 1]);

    if (after && from > target)
        target++;
    else if (!after && from < target)
        target--;

    ommove(map, id, target);
    return 0;
}

static int orderedmapmovebefore(lua_State* L)
{
    return ommovenext(L, "movebefore", false);
}

static int orderedmapmoveafter(lua_State* L)
{
    return ommovenext(L, "moveafter", true);
}

static int orderedmapswap(lua_State* L)
{
    Object* map = checkmap(L, "swap");
    uint32_t a = omcheckid(L, map, 2);
    uint32_t b = omcheckid(L, map, 3);
    uint32_t* slots = omslots(luaR_mapstorage(map));
    uint32_t* order = omorder(luaR_mapstorage(map));
    uint32_t aslot = slots[a - 1];
    uint32_t bslot = slots[b - 1];
    order[aslot] = b;
    order[bslot] = a;
    slots[a - 1] = bslot;
    slots[b - 1] = aslot;
    return 0;
}

// Calls the comparator at stack 2 with the keys of entries `a` and `b`
static bool omcomesbefore(lua_State* L, Object* map, uint32_t a, uint32_t b)
{
    LuauMapStorage* storage = luaR_mapstorage(map);
    lua_pushvalue(L, 2);
    luaA_pushvalue(L, &omentry(storage, a)->key);
    luaA_pushvalue(L, &omentry(storage, b)->key);
    lua_call(L, 2, 1);
    bool result = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return result;
}

// A stable bottom-up merge sort of `count` ids through `scratch`, which holds as many. It never reads outside either
// array, whatever the comparator answers.
static void omsortids(lua_State* L, Object* map, uint32_t* ids, uint32_t* scratch, uint32_t count)
{
    for (uint32_t width = 1; width < count; width *= 2)
    {
        for (uint32_t left = 0; left < count; left += 2 * width)
        {
            uint32_t middle = left + width < count ? left + width : count;
            uint32_t right = left + 2 * width < count ? left + 2 * width : count;
            uint32_t i = left;
            uint32_t j = middle;
            uint32_t out = left;
            while (i < middle && j < right)
                scratch[out++] = omcomesbefore(L, map, ids[j], ids[i]) ? ids[j++] : ids[i++];
            while (i < middle)
                scratch[out++] = ids[i++];
            while (j < right)
                scratch[out++] = ids[j++];
        }
        memcpy(ids, scratch, count * sizeof(uint32_t));
    }
}

static int orderedmapsort(lua_State* L)
{
    Object* map = checkmap(L, "sort");
    luaL_checktype(L, 2, LUA_TFUNCTION);
    uint32_t count = omcount(map);
    if (count < 2)
        return 0;

    // The comparator can change the map, so the ids are sorted in a copy the stack keeps alive, next to the order they
    // started in
    Buffer* work = luaB_newbuffer(L, size_t(count) * 3 * sizeof(uint32_t));
    luaC_threadbarrier(L);
    setbufvalue(L, L->top, work);
    incr_top(L);

    uint32_t* ids = reinterpret_cast<uint32_t*>(work->data);
    uint32_t* original = ids + 2 * size_t(count);
    omjoinorder(luaR_mapstorage(map));
    memcpy(ids, omorder(luaR_mapstorage(map)), count * sizeof(uint32_t));
    memcpy(original, ids, count * sizeof(uint32_t));
    omsortids(L, map, ids, ids + count, count);

    // Writing back a permutation of ids the map no longer holds would leave stale positions behind. A comparator that
    // adds one key and removes another keeps the count the same, so the order itself is compared.
    LuauMapStorage* storage = luaR_mapstorage(map);
    omjoinorder(storage);
    bool unchanged = storage->count == count && memcmp(omorder(storage), original, count * sizeof(uint32_t)) == 0;
    if (!unchanged)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidstate(L, functionname, "the comparator changed the container");
    }

    memcpy(omorder(storage), ids, count * sizeof(uint32_t));
    omrenumber(storage, 0, count);
    return 0;
}

static int orderedmapindex(lua_State* L)
{
    Object* map = checkmap(L, "index");
    uint32_t id = omidof(map, L->base + 1);
    if (id == 0)
        lua_pushnil(L);
    else
        lua_pushnumber(L, ompositionof(luaR_mapstorage(map), omslots(luaR_mapstorage(map))[id - 1]));
    return 1;
}

// The id of the entry at `position`, or 0 when there's none
static uint32_t omidat(Object* map, double position)
{
    if (!isposition(position, omcount(map)))
        return 0;

    LuauMapStorage* storage = luaR_mapstorage(map);
    return omorder(storage)[omslotat(storage, uint32_t(position))];
}

// Pushes the key and value at `position`, or two nils when there's no entry there
static int ompushentry(lua_State* L, Object* map, double position)
{
    uint32_t id = omidat(map, position);
    if (id == 0)
    {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }

    const LuauMapEntry* entry = omentry(luaR_mapstorage(map), id);
    luaA_pushvalue(L, &entry->key);
    luaA_pushvalue(L, &entry->value);
    return 2;
}

static int orderedmapat(lua_State* L)
{
    Object* map = checkmap(L, "at");
    return ompushentry(L, map, luaL_checknumber(L, 2));
}

static int orderedmaplen(lua_State* L)
{
    Object* map = checkmap(L, "__len");
    lua_pushnumber(L, omcount(map));
    return 1;
}

// The position after the key at stack `idx`, which a loop gave last; raises when the map no longer has it
static uint32_t omnextposition(lua_State* L, Object* map, int idx)
{
    uint32_t id = omidof(map, L->base + idx - 1);
    if (id == 0)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raisenotfound(L, functionname, L->base + idx - 1, "the loop's last key was removed from the OrderedMap");
    }
    return ompositionof(luaR_mapstorage(map), omslots(luaR_mapstorage(map))[id - 1]) + 1;
}

// The iterator `__iter` returns: given the previous key, the next key and value in order. A generic for loop doesn't
// call it: it runs luaR_collectionnext instead.
static int orderedmapnext(lua_State* L)
{
    Object* map = checkmap(L, "__iter");
    uint32_t position = lua_isnoneornil(L, 2) ? 1 : omnextposition(L, map, 2);
    return ompushentry(L, map, double(position));
}

static int orderedmapiter(lua_State* L)
{
    checkmap(L, "__iter");
    lua_pushcfunction(L, orderedmapnext, "next");
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

// OrderedMap's fast methods (luaR_FastMethod)

static int orderedmapgetfast(lua_State* L, Object* map, StkId res, StkId args, int nargs)
{
    if (nargs < 1)
        return -1;

    uint32_t id = omidof(map, args);
    if (id == 0)
        setnilvalue(res);
    else
        setobj2s(L, res, &omentry(luaR_mapstorage(map), id)->value);
    return 1;
}

static int orderedmaphasfast(lua_State* L, Object* map, StkId res, StkId args, int nargs)
{
    if (nargs < 1)
        return -1;

    setbvalue(res, omidof(map, args) != 0);
    return 1;
}

static int orderedmapindexfast(
    lua_State* L,
    Object* map,
    StkId res,
    StkId args,
    int nargs
)
{
    if (nargs < 1)
        return -1;

    uint32_t id = omidof(map, args);
    if (id == 0)
        setnilvalue(res);
    else
        setnvalue(res, double(ompositionof(luaR_mapstorage(map), omslots(luaR_mapstorage(map))[id - 1])));
    return 1;
}

static int orderedmapatfast(
    lua_State* L,
    Object* map,
    StkId res,
    StkId args,
    int nargs
)
{
    if (nargs < 1 || !ttisnumber(args))
        return -1;

    uint32_t id = omidat(map, nvalue(args));
    if (id == 0)
    {
        setnilvalue(res);
        setnilvalue(res + 1);
        return 2;
    }

    const LuauMapEntry* entry = omentry(luaR_mapstorage(map), id);
    setobj2s(L, res, &entry->key);
    setobj2s(L, res + 1, &entry->value);
    return 2;
}

// Leaves a new key to the C method, which may grow the map
static int orderedmapsetfast(lua_State* L, Object* map, StkId res, StkId args, int nargs)
{
    uint32_t id = nargs >= 2 ? omidof(map, args) : 0;
    if (id == 0)
        return -1;

    omsetvalue(L, map, id, args + 1);
    return 0;
}

static int orderedmapremovefast(
    lua_State* L,
    Object* map,
    StkId res,
    StkId args,
    int nargs
)
{
    if (nargs < 1)
        return -1;

    uint32_t id = omidof(map, args);
    if (id == 0)
    {
        setnilvalue(res);
        return 1;
    }

    TValue value;
    setobj(L, &value, &omentry(luaR_mapstorage(map), id)->value);
    omremoveentry(map, id);
    setobj2s(L, res, &value);
    return 1;
}

// Runs `get`, `set`, or `at` for luaR_collectionfastcall. `set` adds a new key here too because a builtin may allocate.
// An invalid key and a full map go to the C method because its errors name the method.
static int orderedmapfastcall(
    lua_State* L,
    int bfid,
    Object* map,
    StkId res,
    StkId args,
    int nresults,
    int nargs
)
{
    switch (bfid)
    {
    case LBF_COLLECTION_GET:
        return nresults <= 1 ? orderedmapgetfast(L, map, res, args, nargs) : -1;
    case LBF_COLLECTION_AT:
        if (nresults == 1 && nargs >= 1 && ttisnumber(args))
        {
            // the call may not write the register after the only result
            uint32_t id = omidat(map, nvalue(args));
            if (id == 0)
                setnilvalue(res);
            else
                setobj2s(L, res, &omentry(luaR_mapstorage(map), id)->key);
            return 1;
        }
        return nresults == 2 || nresults == LUA_MULTRET ? orderedmapatfast(L, map, res, args, nargs) : -1;
    case LBF_COLLECTION_SET:
    {
        if (nresults > 0 || nargs < 2)
            return -1;
        if (orderedmapsetfast(L, map, res, args, nargs) == 0)
            return 0;
        if (omkeyproblem(args) || omcount(map) == kMaxMapEntries)
            return -1;
        omaddentry(L, map, args, args + 1, omcount(map) + 1);
        return 0;
    }
    default:
        return -1;
    }
}

static const luaR_NativeMember kOrderedMapMembers[] = {
    {"storage", NULL, kPrivateField},
    {"get", orderedmapget, 0, orderedmapgetfast},
    {"set", orderedmapset, 0, orderedmapsetfast},
    {"has", orderedmaphas, 0, orderedmaphasfast},
    {"remove", orderedmapremove, 0, orderedmapremovefast},
    {"insert", orderedmapinsert, 0},
    {"move", orderedmapmove, 0},
    {"movebefore", orderedmapmovebefore, 0},
    {"moveafter", orderedmapmoveafter, 0},
    {"swap", orderedmapswap, 0},
    {"sort", orderedmapsort, 0},
    {"index", orderedmapindex, 0, orderedmapindexfast},
    {"at", orderedmapat, 0, orderedmapatfast},
    {"__len", orderedmaplen, 0},
    {"__iter", orderedmapiter, 0},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

// Vec and VecDeque store their entries in a storage block (LuauStorage) from the first value on. Its capacity is a power
// of two. The entry `i` places from the front (from 0) is in slot (head + i) & (capacity - 1) (luaR_storageslot): a
// VecDeque's entries wrap around the block's end, and a Vec's start at slot 0 with head 0.

// A container holds at most this many entries, as many as a table's array part
static const uint32_t kMaxEntries = 1u << 26;

// A new or cleared block has this many slots
static const uint32_t kInitialSlots = 4;

// luaR_readycontainer for the argument at stack `idx` when it's an object. Callers take pointers to arguments after this
// because building entries can grow the stack.
static void readyargument(lua_State* L, int idx)
{
    const TValue* value = L->base + idx - 1;
    if (ttisobject(value))
        luaR_readycontainer(L, objectvalue(value));
}

static uint32_t countof(const Object* container)
{
    const LuauStorage* storage = luaR_storage(container);
    return storage ? storage->count : 0;
}

// The members of a `Groups`: the container it loops over and how many entries each step gives
static const int kGroupsContainer = 0;
static const int kGroupsSize = 1;
static const int kGroupsFill = 2;

// The member of a `Vec` or `VecDeque` that `v.type` reads: nil until the first value fixes the element type. Luwu try
// expressions: with the result library open, it's an option instead, `none` and then `Some(type)`.
static const int kTypeMember = LUAR_STORAGE_MEMBER + 1;

static void setstorage(Object* container, LuauStorage* storage)
{
    setpvalue(&luaR_members(container)[LUAR_STORAGE_MEMBER], storage, 0);
}

// `__init`'s first step: a container of `kind` without a block
static void initstorage(lua_State* L, Object* container, LuwuStorageKind kind)
{
    setnilvalue(&luaR_members(container)[LUAR_STORAGE_MEMBER]);
    if (builtinclass(L, LUWU_BUILTIN_SOME))
        setsymnonevalue(&luaR_members(container)[kTypeMember]);
    container->storagekind = uint8_t(kind);
}

// The number of slots a new block needs for `size` entries: a power of two
static uint32_t slotsfor(uint32_t size)
{
    uint32_t capacity = kInitialSlots;
    while (capacity < size)
        capacity *= 2;
    return capacity;
}

// The entries `presized` made room for in an empty container without an element type, kept in the storage member as a
// number until the first value makes the block. 0 for any other container.
static uint32_t sizehint(const Object* container)
{
    const TValue* member = &luaR_members(container)[LUAR_STORAGE_MEMBER];
    return ttisnumber(member) ? uint32_t(nvalue(member)) : 0;
}

// An empty block of `container` with room for `size` entries of 1 << `slotshift` bytes, without an element type yet
static LuauStorage* allocstorage(lua_State* L, Object* container, uint8_t slotshift, uint32_t size)
{
    uint32_t capacity = slotsfor(size);
    LuauStorage* storage = static_cast<LuauStorage*>(luaM_new_(L, luaR_storagesize(capacity, slotshift), container->memcat));
    storage->count = 0;
    storage->capacity = capacity;
    storage->head = 0;
    storage->slotshift = slotshift;
    storage->elementenum = 0;
    storage->padding = 0;
    storage->views = 0;
    storage->abandoned = 0;
    storage->memcat = container->memcat;
    storage->elementtagid = -1;
    return storage;
}

// Gives `container` the block `storage`, whose element type is set, and sets `v.type`
static LuauStorage* setstoragetyped(lua_State* L, Object* container, LuauStorage* storage)
{
    setstorage(container, storage);
    if (storage->elementclass)
        luaC_objbarrier(L, container, storage->elementclass);

    TValue type;
    elementtypeof(L, storage, &type);
    if (builtinclass(L, LUWU_BUILTIN_SOME))
    {
        luaR_setpayload(L, &type, LUWU_BUILTIN_SOME, &type);
    }
    setfield(L, container, kTypeMember, &type);
    return storage;
}

// The block of an empty container, made for its first value, which fixes the element type
static LuauStorage* newstorage(lua_State* L, Object* container, const TValue* first)
{
    checkfirstelement(L, container, first);

    LuauStorage* storage = allocstorage(L, container, luaR_slotshiftfor(first), sizehint(container));
    setelementtype(L, storage, first);
    return setstoragetyped(L, container, storage);
}

// The block of an empty container with the element type of `like`, a container's block, and room for `size` entries
static LuauStorage* newstoragelike(lua_State* L, Object* container, const LuauStorage* like, uint32_t size)
{
    LuauStorage* storage = allocstorage(L, container, like->slotshift, size);
    storage->elementtag = like->elementtag;
    storage->elementenum = like->elementenum;
    storage->elementclass = like->elementclass;
    storage->elementtagid = like->elementtagid;
    return setstoragetyped(L, container, storage);
}

// Gives the block `capacity` slots, enough for every entry. The entries don't move: when the block grows,
// the ones that wrapped around its old end move after it.
static LuauStorage* resizestorage(lua_State* L, Object* container, uint32_t capacity)
{
    LuauStorage* storage = luaR_storage(container);
    uint32_t old = storage->capacity;
    LUAU_ASSERT(capacity >= storage->count && (capacity & (capacity - 1)) == 0);
    LUAU_ASSERT(capacity > old || storage->count == 0);

    uint8_t slotshift = storage->slotshift;
    storage = static_cast<LuauStorage*>(
        luaM_realloc_(L, storage, luaR_storagesize(old, slotshift), luaR_storagesize(capacity, slotshift), container->memcat)
    );
    storage->capacity = capacity;
    if (storage->count == 0)
        storage->head = 0;
    else if (storage->head + storage->count > old)
        memcpy(luaR_slotaddress(storage, old), storage->items, size_t(storage->head + storage->count - old) << slotshift);

    setstorage(container, storage);
    return storage;
}

// The block of `container`, copied first when buffers from `buffer` share it, so the views keep the bytes they had
// (copy-on-write). The shared block goes to the views, and the last one frees it.
static LuauStorage* ownstorage(lua_State* L, Object* container)
{
    LuauStorage* storage = luaR_storage(container);
    if (!storage || storage->views == 0)
        return storage;

    size_t size = luaR_storagesize(storage->capacity, storage->slotshift);
    LuauStorage* copy = static_cast<LuauStorage*>(luaM_new_(L, size, container->memcat));
    memcpy(copy, storage, size);
    copy->views = 0;
    storage->abandoned = 1;
    setstorage(container, copy);
    return copy;
}

// The block of `container`, with room for `size` entries
static LuauStorage* reservestorage(lua_State* L, Object* container, uint32_t size)
{
    LuauStorage* storage = ownstorage(L, container);
    if (size <= storage->capacity)
        return storage;
    if (size > kMaxEntries)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "count", double(size), NAN, double(kMaxEntries));
    }

    uint32_t capacity = storage->capacity;
    while (capacity < size)
        capacity *= 2;
    return resizestorage(L, container, capacity);
}

// Checks the value at stack `idx` can go in `container`, and returns its block with room for one more entry
static LuauStorage* storageforone(lua_State* L, Object* container, int idx)
{
    const TValue* value = L->base + idx - 1;
    LuauStorage* storage = luaR_storage(container);
    if (!storage)
        return newstorage(L, container, value);

    checkelement(L, container, storage, value);
    return reservestorage(L, container, storage->count + 1);
}

// Stores `value`, which has the element type, in slot `slot` of the block of `container`
static void storeentry(lua_State* L, Object* container, LuauStorage* storage, uint32_t slot, const TValue* value)
{
    luaR_storagewrite(storage, slot, value);
    luaC_barrier(L, container, value);
}

// Pushes the entry `offset` places from the front
static void pushentry(lua_State* L, LuauStorage* storage, uint32_t offset)
{
    TValue entry;
    luaR_storageread(storage, offset, &entry);
    luaA_pushvalue(L, &entry);
}

static Object* pushcopy(lua_State* L, Object* container, uint32_t offset, uint32_t count);

// Where the values one call adds to a container come from: the arguments from stack index `first` on (`v:push(a, b)`),
// the items of the list at `first` (`v:extend(items)`), or the entries of the container at `first` (`v:extend(other)`)
enum EntrySource
{
    ENTRIES_ARGUMENTS,
    ENTRIES_LIST,
    ENTRIES_CONTAINER,
};

struct NewEntries
{
    int first;
    EntrySource source;
    int count;
};

static NewEntries argumententries(lua_State* L, int first)
{
    return {first, ENTRIES_ARGUMENTS, lua_gettop(L) - first + 1};
}

static NewEntries listentries(lua_State* L, Object* container, const char* method, int idx)
{
    readyargument(L, idx);
    const TValue* items = L->base + idx - 1;
    bool fromcontainer = ttisobject(items) && (objectvalue(items)->storagekind & LUAR_STORAGE_CONTAINER) != 0;
    if (fromcontainer)
    {
        // A container added to itself is read from a copy, since adding moves its entries
        Object* source = objectvalue(items);
        if (source == container)
        {
            pushcopy(L, source, 0, countof(source));
            lua_replace(L, idx);
        }
        return {idx, ENTRIES_CONTAINER, int(countof(objectvalue(L->base + idx - 1)))};
    }

    if (!lua_istable(L, idx))
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidtype(L, functionname, "items", items, "list or container");
    }
    return {idx, ENTRIES_LIST, lua_objlen(L, idx)};
}

// The entries of the container at stack `idx`, for the methods that compare against or splice in a run of entries. It must
// be a container of the same class as `container`: a list or a container of the other class raises.
static NewEntries sameclassentries(lua_State* L, Object* container, int idx)
{
    if (idx <= lua_gettop(L))
        readyargument(L, idx);
    const TValue* value = idx <= lua_gettop(L) ? L->base + idx - 1 : luaO_nilobject;
    bool sameclass = ttisobject(value) && objectvalue(value)->lclass == container->lclass;
    if (!sameclass)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidtype(L, functionname, "items", value, getstr(container->lclass->name));
    }
    return listentries(L, container, runningname(L), idx);
}

// Copies the `i`th value of `entries`, from 0, to `out`
static void newentry(lua_State* L, const NewEntries& entries, int i, TValue* out)
{
    const TValue* first = L->base + entries.first - 1;
    switch (entries.source)
    {
    case ENTRIES_ARGUMENTS:
        setobj(L, out, first + i);
        break;
    case ENTRIES_LIST:
    {
        // a list's items are usually all in its array part, which is read directly
        LuaTable* list = hvalue(first);
        const TValue* item = unsigned(i) < unsigned(list->sizearray) ? &list->array[i] : luaH_getnum(list, i + 1);
        setobj(L, out, item);
        break;
    }
    case ENTRIES_CONTAINER:
        luaR_storageread(luaR_storage(objectvalue(first)), uint32_t(i), out);
        break;
    }
}

// The items `entries` reads when they're all in a list's array part, or NULL
static const TValue* arrayitems(lua_State* L, const NewEntries& entries)
{
    if (entries.source != ENTRIES_LIST)
        return NULL;

    LuaTable* list = hvalue(L->base + entries.first - 1);
    return entries.count <= list->sizearray ? list->array : NULL;
}

// Checks every value of `entries` can go in `container` before any goes in, and returns its block with room for all of
// them
static LuauStorage* storageforall(lua_State* L, Object* container, const NewEntries& entries)
{
    TValue entry;
    LuauStorage* storage = luaR_storage(container);
    if (!storage)
    {
        newentry(L, entries, 0, &entry);
        storage = newstorage(L, container, &entry);
    }

    // A list's array part is checked by tag alone, and only an item with another tag goes through checkelement, which
    // raises unless the element type takes it anyway
    const TValue* items = arrayitems(L, entries);
    if (items && storage->elementtag != LUA_TOBJECT)
    {
        for (int i = 0; i < entries.count; i++)
        {
            if (ttype(&items[i]) != storage->elementtag)
                checkelement(L, container, storage, &items[i]);
        }
    }
    else
    {
        for (int i = 0; i < entries.count; i++)
        {
            newentry(L, entries, i, &entry);
            checkelement(L, container, storage, &entry);
        }
    }
    return reservestorage(L, container, storage->count + uint32_t(entries.count));
}

// Adds the `n` items of a list's array part after the last entry, in one pass: each is checked and written past the
// count, which only goes up once all of them are in, so an item that raises leaves the container as it was
static void addarrayback(lua_State* L, Object* container, const TValue* items, int n)
{
    LuauStorage* storage = luaR_storage(container);
    if (!storage)
        newstorage(L, container, &items[0]);
    storage = reservestorage(L, container, luaR_storage(container)->count + uint32_t(n));

    uint32_t count = storage->count;
    for (int i = 0; i < n; i++)
    {
        if (ttype(&items[i]) != storage->elementtag)
            checkelement(L, container, storage, &items[i]);
        storeentry(L, container, storage, luaR_storageslot(storage, count + uint32_t(i)), &items[i]);
    }
    storage->count = count + uint32_t(n);
}

// Whether every entry of a block of `source`'s element type has `storage`'s, so copying needs no checks
static bool sameelementtype(const LuauStorage* storage, const LuauStorage* source)
{
    bool sametype = storage->elementtag == source->elementtag && storage->elementenum == source->elementenum;
    bool sameclass = storage->elementclass == source->elementclass && storage->elementtagid == source->elementtagid;
    return sametype && sameclass && storage->slotshift == source->slotshift;
}

// Adds the `n` entries of `source`, a block with the element type of `container`'s or of an empty container without one,
// after the last entry
static void addsametypeback(lua_State* L, Object* container, LuauStorage* source, int n)
{
    if (!luaR_storage(container))
        newstoragelike(L, container, source, uint32_t(n));
    LuauStorage* storage = reservestorage(L, container, luaR_storage(container)->count + uint32_t(n));

    uint32_t count = storage->count;
    for (int i = 0; i < n; i++)
    {
        TValue entry;
        luaR_storageread(source, uint32_t(i), &entry);
        storeentry(L, container, storage, luaR_storageslot(storage, count + uint32_t(i)), &entry);
    }
    storage->count = count + uint32_t(n);
}

// Adds `entries` after the last entry, in order
static void addback(lua_State* L, Object* container, const NewEntries& entries)
{
    if (entries.count == 0)
        return;

    LuauStorage* source = entries.source == ENTRIES_CONTAINER ? luaR_storage(objectvalue(L->base + entries.first - 1)) : NULL;
    bool copyable = source && (!luaR_storage(container) || sameelementtype(luaR_storage(container), source));
    if (copyable)
    {
        addsametypeback(L, container, source, entries.count);
        return;
    }

    const TValue* items = arrayitems(L, entries);
    bool primitive = !luaR_storage(container) || luaR_storage(container)->elementtag != LUA_TOBJECT;
    if (items && primitive && ttype(&items[0]) != LUA_TOBJECT)
    {
        addarrayback(L, container, items, entries.count);
        return;
    }

    LuauStorage* storage = storageforall(L, container, entries);

    for (int i = 0; i < entries.count; i++)
    {
        TValue entry;
        newentry(L, entries, i, &entry);
        storeentry(L, container, storage, luaR_storageslot(storage, storage->count), &entry);
        storage->count++;
    }
}

// Adds `entries` before the first entry, in order: the first of them becomes the front
static void addfront(lua_State* L, Object* container, const NewEntries& entries)
{
    if (entries.count == 0)
        return;

    LuauStorage* storage = storageforall(L, container, entries);
    for (int i = entries.count - 1; i >= 0; i--)
    {
        TValue entry;
        newentry(L, entries, i, &entry);
        storage->head = (storage->head - 1) & (storage->capacity - 1);
        storeentry(L, container, storage, luaR_storageslot(storage, 0), &entry);
        storage->count++;
    }
}

// Empties `container` and keeps its element type and its capacity: filling it again doesn't grow the block
static void clearstorage(lua_State* L, Object* container)
{
    LuauStorage* storage = ownstorage(L, container);
    if (!storage)
        return;

    storage->count = 0;
    storage->head = 0;
}

// Gives `container`'s block the fewest slots that hold its entries (slotsfor), moving the entries to slot 0 first
static void shrinkstorage(lua_State* L, Object* container)
{
    LuauStorage* storage = ownstorage(L, container);
    if (!storage)
        return;

    uint32_t capacity = slotsfor(storage->count);
    if (capacity >= storage->capacity)
        return;

    // the entries go to slot 0 in one run, so the smaller block keeps all of them
    if (storage->head + storage->count > storage->capacity)
    {
        char* items = reinterpret_cast<char*>(storage->items);
        std::rotate(items, luaR_slotaddress(storage, storage->head), luaR_slotaddress(storage, storage->capacity));
        storage->head = 0;
    }
    else if (storage->head != 0)
    {
        memmove(storage->items, luaR_slotaddress(storage, storage->head), size_t(storage->count) << storage->slotshift);
        storage->head = 0;
    }

    uint8_t slotshift = storage->slotshift;
    storage = static_cast<LuauStorage*>(luaM_realloc_(
        L, storage, luaR_storagesize(storage->capacity, slotshift), luaR_storagesize(capacity, slotshift), container->memcat
    ));
    storage->capacity = capacity;
    setstorage(container, storage);
}

// Pushes the entry at `position` (from 1 at the front), or nil when there's none
static int pushentryat(lua_State* L, Object* container, double position)
{
    if (isposition(position, countof(container)))
        pushentry(L, luaR_storage(container), uint32_t(position) - 1);
    else
        lua_pushnil(L);
    return 1;
}

// `at` of a Vec or VecDeque: pushes the entry at the position at stack 2, and raises when there's none
static int pushentryorraise(lua_State* L, Object* container)
{
    double position = luaL_checknumber(L, 2);
    uint32_t count = countof(container);
    if (!isposition(position, count))
        raiseposition(L, "position", position, count, "(get gives nil instead of raising)");
    return pushentryat(L, container, position);
}

// `popback` of a Vec or VecDeque: takes the last entry, or nil when there's none
static int popback(lua_State* L, Object* container)
{
    LuauStorage* storage = luaR_storage(container);
    if (!storage || storage->count == 0)
    {
        lua_pushnil(L);
        return 1;
    }

    pushentry(L, storage, storage->count - 1);
    storage->count--;
    return 1;
}

// The iterator `__iter` returns: given the previous position, the next position and its entry. A generic for loop
// doesn't call it: it steps with luaR_storagenext instead.
static int containernext(lua_State* L, Object* container)
{
    double position = lua_isnoneornil(L, 2) ? 1 : luaL_checknumber(L, 2) + 1;
    if (!isposition(position, countof(container)))
        return 0;

    lua_pushnumber(L, position);
    return 1 + pushentryat(L, container, position);
}

// Writes the entry at `position` (from 1 at the front) to `res`, or nil when there's none, for a fast method
static int entryatfast(lua_State* L, Object* container, double position, StkId res)
{
    if (!isposition(position, countof(container)))
    {
        setnilvalue(res);
        return 1;
    }

    luaR_storageread(luaR_storage(container), uint32_t(position) - 1, res);
    return 1;
}

// Whether a fast method can add the one value in `args` to `container`: it has the element type, and there's room without
// growing. Pushing several values goes through the C method.
static bool fitsonemore(lua_State* L, Object* container, StkId args, int nargs)
{
    const LuauStorage* storage = luaR_storage(container);
    return nargs == 1 && fitselement(L, storage, args) && storage->count < storage->capacity && storage->views == 0;
}

// Whether a fast method can store `args + 1` at the position `args`
static bool fitsset(lua_State* L, Object* container, StkId args, int nargs)
{
    return nargs >= 2 && ttisnumber(args) && isposition(nvalue(args), countof(container)) &&
           fitselement(L, luaR_storage(container), args + 1) && luaR_storage(container)->views == 0;
}

// Luwu Integers (rfcs/integers.md): raises that `container` doesn't hold `u8` integers. The message is on top of the stack.
static l_noret raisenotbytes(lua_State* L, Object* container)
{
    TValue given;
    setobjectvalue(L, &given, container);
    luaG_raiseexpected(
        L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDTYPE, "the container", "container of u8 integers", &given, tsvalue(L->top - 1)
    );
}

// Luwu Integers (rfcs/integers.md): `v:tostring()`, the bytes of a container of `u8` integers as a string
static int bytestostring(lua_State* L, Object* container)
{
    LuauStorage* storage = luaR_storage(container);
    uint32_t count = storage ? storage->count : 0;
    bool holdsbytes = !storage || (storage->elementtag == LUAR_STORAGE_INTEGER && storage->elementenum == IntegerMode_U8);
    if (!holdsbytes)
    {
        luaL_Strbuf b;
        luaL_buffinit(L, &b);
        luaL_addstring(&b, "tostring needs a ");
        luaL_addstring(&b, getstr(container->lclass->name));
        luaL_addstring(&b, " of u8 integers, not one of ");
        addtypeplural(&b, storage);
        luaL_pushresult(&b);
        raisenotbytes(L, container);
    }

    // The slots are bytes, in one run or, for a ring that wraps around the block's end, two
    luaL_Strbuf b;
    char* out = luaL_buffinitsize(L, &b, count);
    if (storage)
    {
        LUAU_ASSERT(storage->slotshift == 0);
        uint32_t first = count < storage->capacity - storage->head ? count : storage->capacity - storage->head;
        memcpy(out, luaR_slotaddress(storage, storage->head), first);
        memcpy(out + first, storage->items, count - first);
    }
    luaL_pushresultsize(&b, count);
    return 1;
}

// Raises that `method` needs a container of `wanted` ("strings or numbers") and not of the element type of `storage`
static l_noret needselementtype(
    lua_State* L,
    Object* container,
    const LuauStorage* storage,
    const char* method,
    const char* wanted
)
{
    char functionname[96];
    snprintf(functionname, sizeof(functionname), "%s:%s", getstr(container->lclass->name), method);
    char expected[128];
    snprintf(expected, sizeof(expected), "%s of %s", getstr(container->lclass->name), wanted);
    TValue self;
    setobjectvalue(L, &self, container);
    raiseinvalidtype(L, functionname, "self", &self, expected);
}

// Raises unless `position`, the argument `argument`, is a whole number from 1 to `count`
static void checkconcatposition(lua_State* L, const char* argument, double position, uint32_t count)
{
    if (!isposition(position, count))
        raiseposition(L, argument, position, count);
}

// Calls `visit(slot, n)` with each run of `n` slots from `slot` that holds the entries from position `first` to `last`
// (from 1): one run, or two when the ring wraps around the block's end
template<typename Visit>
static void eachrun(const LuauStorage* storage, uint32_t first, uint32_t last, Visit visit)
{
    uint32_t count = last - first + 1;
    if (count == 0)
        return;

    uint32_t start = luaR_storageslot(storage, first - 1);
    uint32_t run = count < storage->capacity - start ? count : storage->capacity - start;
    visit(start, run);
    if (count > run)
        visit(0u, count - run);
}

// Calls `visit` with each string from position `first` to `last` (from 1) of a block of strings
template<typename Visit>
static void eachstring(LuauStorage* storage, uint32_t first, uint32_t last, Visit visit)
{
    eachrun(
        storage,
        first,
        last,
        [&](uint32_t start, uint32_t n)
        {
            for (uint32_t slot = start; slot < start + n; slot++)
                visit(luaR_slotstring(storage, slot));
        }
    );
}

// The size of the strings from position `first` to `last` of a block of strings joined with `seplen` bytes between them
static size_t joinedsize(LuauStorage* storage, uint32_t first, uint32_t last, size_t seplen)
{
    size_t size = seplen * (last - first);
    eachstring(
        storage,
        first,
        last,
        [&](TString* entry)
        {
            size += entry->len;
        }
    );
    return size;
}

// Writes the strings from position `first` to `last` of a block of strings to `out`, with `sep` between them. `out`
// has joinedsize bytes, and nothing may allocate while this runs, so the strings stay where they are.
static void joinstrings(
    LuauStorage* storage,
    uint32_t first,
    uint32_t last,
    const char* sep,
    size_t seplen,
    char* out
)
{
    bool separate = false;
    eachstring(
        storage,
        first,
        last,
        [&](TString* entry)
        {
            if (separate)
            {
                memcpy(out, sep, seplen);
                out += seplen;
            }
            separate = seplen > 0;
            memcpy(out, getstr(entry), entry->len);
            out += entry->len;
        }
    );
}

// `v:concat(sep, i, j)`, like `table.concat`: the entries from position `i` (1) to `j` (the last) as one string, with
// `sep` ("") between them. Strings are measured first and copied into one allocation of the exact size. Numbers are
// formatted as `tostring` formats them.
static int containerconcat(lua_State* L, Object* container)
{
    size_t seplen = 0;
    const char* sep = luaL_optlstring(L, 2, "", &seplen);
    LuauStorage* storage = luaR_storage(container);
    uint32_t count = storage ? storage->count : 0;
    double i = luaL_optnumber(L, 3, 1);
    double j = luaL_optnumber(L, 4, count);
    if (i > j)
    {
        lua_pushliteral(L, "");
        return 1;
    }

    checkconcatposition(L, "first", i, count);
    checkconcatposition(L, "last", j, count);
    uint32_t first = uint32_t(i);
    uint32_t last = uint32_t(j);

    const bool integers = storage->elementtag == LUAR_STORAGE_INTEGER;
    const bool payloads = storage->slotshift == LUAR_SLOT_PAYLOAD;
    if (!payloads && !integers)
        needselementtype(L, container, storage, "concat", "strings, numbers or integers");

    luaL_Strbuf b;
    // Luwu Integers (rfcs/integers.md): an integer is written in decimal like `tostring`, a bigint through a string
    if (integers)
    {
        luaL_buffinit(L, &b);
        for (uint32_t position = first; position <= last; position++)
        {
            if (position > first)
                luaL_addlstring(&b, sep, seplen);

            TValue entry;
            luaR_storageread(storage, position - 1, &entry);
            if (ttype(&entry) == LUA_TINTEGER)
            {
                char text[LUAI_MAXINT2STR];
                char* end = luaZ_formatinline(&entry, text);
                luaL_addlstring(&b, text, end - text);
            }
            else
            {
                // Formatting a bigint calls the interrupt callback, which can run Lua that changes the container or collects
                // garbage. The bigint stays on the stack while it's formatted, and the container is checked again after.
                luaL_checkstack(L, 2, "concat");
                luaC_threadbarrier(L);
                setobj2s(L, L->top, &entry);
                incr_top(L);
                luaZ_pushstring(L, L->top - 1);
                lua_remove(L, -2);
                luaL_addvalue(&b);

                storage = luaR_storage(container);
                bool unchanged = storage && storage->count >= last && storage->elementtag == LUAR_STORAGE_INTEGER;
                if (!unchanged)
                {
                    char functionname[96];
                    runningfunction(L, functionname, sizeof(functionname));
                    raiseinvalidstate(L, functionname, "the interrupt callback changed the container");
                }
            }
        }
        luaL_pushresult(&b);
        return 1;
    }

    if (storage->elementtag == LUA_TNUMBER)
    {
        luaL_buffinit(L, &b);
        for (uint32_t position = first; position <= last; position++)
        {
            if (position > first)
                luaL_addlstring(&b, sep, seplen);

            TValue entry;
            luaR_storageread(storage, position - 1, &entry);
            char text[LUAI_MAXNUM2STR];
            char* end = luai_num2str(text, nvalue(&entry));
            luaL_addlstring(&b, text, end - text);
        }
        luaL_pushresult(&b);
        return 1;
    }

    size_t size = joinedsize(storage, first, last, seplen);
    joinstrings(storage, first, last, sep, seplen, luaL_buffinitsize(L, &b, size));
    luaL_pushresultsize(&b, size);
    return 1;
}

// Lets go of a buffer's share of the block `buffer` made it a view of
static void releaseview(lua_State* L, void* data, size_t size, void* userdata)
{
    LuauStorage* storage = static_cast<LuauStorage*>(userdata);
    LUAU_ASSERT(storage->views > 0);
    storage->views--;
    if (storage->views == 0 && storage->abandoned)
        luaM_free_(L, storage, luaR_storagesize(storage->capacity, storage->slotshift), storage->memcat);
}

// Pushes a frozen buffer over `size` bytes at `data` that it doesn't own, with `release` run when it's collected. The
// embedder API (lua_newexternalbuffer) has its own flag, which this doesn't need.
static void pushview(lua_State* L, size_t size, void* data, void* userdata, lua_BufferFree release)
{
    luaC_threadbarrier(L);
    Buffer* view = luaB_newexternalbuffer(L, size, data, userdata, release, LUA_BHOST_IMMUTABLE);
    setbufvalue(L, L->top, view);
    incr_top(L);
}

// `v:buffer(i, j)`: the bytes of the entries from position `i` (1) to `j` (the last), with `sub`'s rules for the range.
// A container of numbers gives a frozen view of their 8-byte doubles without copying them, and copies its block on its
// next change instead (ownstorage). A container of strings gives a new buffer holding their bytes one after another.
// Luwu Integers (rfcs/integers.md): a container of sized integers gives a frozen view like numbers do, of its integers'
// little-endian bytes.
static int containerbuffer(lua_State* L, Object* container)
{
    int first, last;
    checkrange(L, 2, int(countof(container)), &first, &last);

    // before the view count goes up, so nothing can raise between that and the view taking its share
    luaC_checkGC(L);

    LuauStorage* storage = luaR_storage(container);
    if (!storage)
    {
        // a buffer's data is never NULL: lua_tobuffer reads NULL as "not a buffer"
        static char empty[1];
        pushview(L, 0, empty, NULL, NULL);
        return 1;
    }

    // `int` slots are TValues, since an `int` can be a bigint
    bool viewable = storage->slotshift != LUAR_SLOT_TVALUE;
    if (!viewable)
        needselementtype(L, container, storage, "buffer", "numbers, strings or sized integers");

    // The buffer is allocated before the strings are copied into it, so nothing moves them
    if (storage->elementtag == LUA_TSTRING)
    {
        size_t size = joinedsize(storage, uint32_t(first), uint32_t(last), 0);
        char* out = static_cast<char*>(lua_newbuffer(L, size));
        joinstrings(storage, uint32_t(first), uint32_t(last), "", 0, out);
        return 1;
    }

    // A ring that wraps around the block's end is turned so its entries are one run
    if (storage->head + storage->count > storage->capacity)
    {
        storage = ownstorage(L, container);
        char* items = reinterpret_cast<char*>(storage->items);
        std::rotate(items, luaR_slotaddress(storage, storage->head), luaR_slotaddress(storage, storage->capacity));
        storage->head = 0;
    }

    // a failed allocation releases the share through releaseview
    // the entries are one run from the head now, so the range's bytes are too
    storage->views++;
    char* data = luaR_slotaddress(storage, storage->head) + (size_t(first - 1) << storage->slotshift);
    size_t size = size_t(last - first + 1) << storage->slotshift;
    pushview(L, size, data, storage, releaseview);
    return 1;
}

// An element type given as a value (`Vec.of(types.string)`): a primitive's tag, or LUA_TOBJECT and a class or trait.
// Luwu try expressions: or LUAR_STORAGE_ENUM and a builtin enum (`Vec.of(Option)`). Luwu Integers (rfcs/integers.md): or
// LUAR_STORAGE_INTEGER and an IntegerMode (`integer.u8`). Luwu Tags (rfcs/tags.md): or LUAR_STORAGE_TAG and
// the declaration id of a tag.
struct GivenType
{
    uint8_t tag;
    Class* elementclass;
    uint8_t elementenum;
    int elementtagid;
};

// The element type the value at stack `idx` names: a value of `types`, an integer mode, a class or a trait. `method`
// names the function taking it in the error.
static GivenType checkgiventype(lua_State* L, int idx, Class* containerclass, const char* method)
{
    const TValue* value = L->base + idx - 1;
    if (ttisclass(value))
    {
        for (int builtinenum = ENUM_OPTION; builtinenum <= ENUM_RESULT; builtinenum++)
        {
            if (classvalue(value) == enumclass(L, BuiltinEnum(builtinenum)))
                return {LUAR_STORAGE_ENUM, NULL, uint8_t(builtinenum), -1};
        }
        return {LUA_TOBJECT, classvalue(value), 0, -1};
    }

    // Luwu Integers (rfcs/integers.md): an `integer.Mode` object
    int mode = luaZ_modeof(L, value);
    if (mode >= 0)
        return {LUAR_STORAGE_INTEGER, NULL, uint8_t(mode), -1};

    const void* key = luaTY_typekey(L, value);
    int tag = key ? luaTY_primitivetag(key) : -1;
    // nil never goes in a container
    if (tag == LUA_TNIL)
        luaL_error(L, "%s.%s: a %s can't hold nil", getstr(containerclass->name), method, getstr(containerclass->name));
    if (tag >= 0)
        return {uint8_t(tag), NULL, 0, -1};

    // The values of `types` are tags too. Any other tag names its declaration as the element type.
    if (luaY_istype(value))
        return {LUAR_STORAGE_TAG, NULL, 0, tagid(value)};

    char functionname[96];
    snprintf(functionname, sizeof(functionname), "%s.%s", getstr(containerclass->name), method);
    raiseinvalidtype(L, functionname, "type", value, "type from 'types', an integer mode, a class or a trait");
}

// The block of an empty container with the element type `type` and room for `size` entries
static LuauStorage* newtypedstorage(lua_State* L, Object* container, GivenType type, uint32_t size)
{
    // Luwu Integers (rfcs/integers.md): integers are stored at their mode's width
    uint8_t slotshift = type.tag == LUAR_STORAGE_INTEGER ? luaR_slotshiftof(IntegerMode(type.elementenum)) : luaR_slotshiftfortag(type.tag);
    LuauStorage* storage = allocstorage(L, container, slotshift, size);
    storage->elementtag = type.tag;
    storage->elementclass = type.elementclass;
    storage->elementenum = type.elementenum;
    storage->elementtagid = type.elementtagid;
    return setstoragetyped(L, container, storage);
}

// Pushes a new empty object of the container class `containerclass`
static Object* pushnewcontainer(lua_State* L, Class* containerclass)
{
    setclassvalue(L, L->top, containerclass);
    incr_top(L);
    lua_call(L, 0, 1);
    return objectvalue(L->top - 1);
}

// Pushes a new container of the class and element type of `container`, holding its `count` entries from `offset` places
// from the front
static Object* pushcopy(lua_State* L, Object* container, uint32_t offset, uint32_t count)
{
    Object* result = pushnewcontainer(L, container->lclass);
    const LuauStorage* storage = luaR_storage(container);
    if (!storage)
        return result;

    // A class's constructor can give the new container an empty block of its own (ast.NodeList types its entries). The
    // copy's block replaces it, so it's freed here.
    if (LuauStorage* made = luaR_storage(result))
    {
        LUAU_ASSERT(made->count == 0 && made->views == 0);
        setstorage(result, NULL);
        luaM_free_(L, made, luaR_storagesize(made->capacity, made->slotshift), made->memcat);
    }

    LuauStorage* copy = newstoragelike(L, result, storage, count);
    for (uint32_t i = 0; i < count; i++)
    {
        TValue entry;
        luaR_storageread(luaR_storage(container), offset + i, &entry);
        storeentry(L, result, copy, i, &entry);
    }
    copy->count = count;
    return result;
}

// The size at stack `idx` for `presized` and `resize`, which `functionname` names: a whole number from 0 to kMaxEntries
static uint32_t checksize(lua_State* L, int idx, const char* functionname)
{
    double size = luaL_checknumber(L, idx);
    if (size != floor(size) || size < 0 || size > double(kMaxEntries))
        raiseoutofrange(L, functionname, "size", size, 0, double(kMaxEntries));
    return uint32_t(size);
}

// `Vec.of(t, ...)` and `VecDeque.of(t, ...)`: a container whose element type is `t`, a value of `types`, a class or a
// trait, holding the values after it. A trait takes objects of every class implementing it.
template<LuwuBuiltinClass Kind>
static int containerof(lua_State* L)
{
    Class* containerclass = builtinclass(L, Kind);
    GivenType type = checkgiventype(L, 1, containerclass, "of");
    int count = lua_gettop(L) - 1;
    Object* container = pushnewcontainer(L, containerclass);
    newtypedstorage(L, container, type, uint32_t(count));
    addback(L, container, {2, ENTRIES_ARGUMENTS, count});
    return 1;
}

// `Vec.presized(size, initial, t)` and `VecDeque.presized(...)`: a container with room for `size` entries. With
// `initial`, it holds `size` copies of it, as `table.create` does. With `t`, its element type is `t` (see `of`). With
// neither, the first value fixes the element type as usual.
template<LuwuBuiltinClass Kind>
static int containerpresized(lua_State* L)
{
    Class* containerclass = builtinclass(L, Kind);
    char functionname[96];
    snprintf(functionname, sizeof(functionname), "%s.presized", getstr(containerclass->name));
    uint32_t size = checksize(L, 1, functionname);
    bool filled = !lua_isnoneornil(L, 2);
    bool typed = !lua_isnoneornil(L, 3);
    lua_settop(L, 3);
    Object* container = pushnewcontainer(L, containerclass);

    if (!filled && !typed)
    {
        setnvalue(&luaR_members(container)[LUAR_STORAGE_MEMBER], double(size));
        return 1;
    }

    LuauStorage* storage = NULL;
    if (typed)
    {
        storage = newtypedstorage(L, container, checkgiventype(L, 3, containerclass, "presized"), size);
        if (filled)
            checkelementnamed(L, storage, L->base + 1, functionname, "initial");
    }
    else
    {
        setnvalue(&luaR_members(container)[LUAR_STORAGE_MEMBER], double(size));
        storage = newstorage(L, container, L->base + 1);
    }

    if (!filled)
        return 1;

    for (uint32_t i = 0; i < size; i++)
        storeentry(L, container, storage, i, L->base + 1);
    storage->count = size;
    return 1;
}

// `v:sub(i, j)`: a new container of the same class and element type holding the entries from position `i` to `j` (the
// last). `j` may be `i - 1` for an empty one, as with bundles. `i` is required: `clone` copies the whole container.
static int containersub(lua_State* L, Object* container)
{
    lua_settop(L, 3);
    if (lua_isnil(L, 2))
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidtype(L, functionname, "first", L->base + 1, "number");
    }

    LuauStorage* storage = luaR_storage(container);
    int first, last;
    checkrange(L, 2, int(storage ? storage->count : 0), &first, &last);
    lua_settop(L, 1);
    pushcopy(L, container, uint32_t(first - 1), uint32_t(last - first + 1));
    return 1;
}

// The number of slots from the one holding the entry `offset` places from the front to the block's end
static uint32_t slotstoend(const LuauStorage* storage, uint32_t offset)
{
    return storage->capacity - luaR_storageslot(storage, offset);
}

// Moves `count` entries from `from` places from the front to `to` places from the front. Each step moves the longest run
// that wraps around the block's end on neither side, so a Vec moves in one memmove and a ring in at most three. The
// runs go front to back when moving toward the front and back to front otherwise, so overlapping entries are read before
// they're overwritten.
static void moveentries(LuauStorage* storage, uint32_t from, uint32_t to, uint32_t count)
{
    bool forward = to < from;
    uint32_t done = 0;
    while (done < count)
    {
        uint32_t left = count - done;
        uint32_t run = left;
        if (forward)
        {
            run = std::min(run, std::min(slotstoend(storage, from + done), slotstoend(storage, to + done)));
            memmove(
                luaR_slotaddress(storage, luaR_storageslot(storage, to + done)),
                luaR_slotaddress(storage, luaR_storageslot(storage, from + done)),
                size_t(run) << storage->slotshift
            );
        }
        else
        {
            // the run ends at the last entry not yet moved, and starts no earlier than the slot 0 either side wraps to
            uint32_t lastfrom = luaR_storageslot(storage, from + left - 1);
            uint32_t lastto = luaR_storageslot(storage, to + left - 1);
            run = std::min(run, std::min(lastfrom, lastto) + 1);
            memmove(
                luaR_slotaddress(storage, lastto + 1 - run),
                luaR_slotaddress(storage, lastfrom + 1 - run),
                size_t(run) << storage->slotshift
            );
        }
        done += run;
    }
}

// Removes the `n` entries `start` places from the front. A `VecDeque` moves whichever side of them is shorter; a `Vec`
// keeps its head at slot 0, so it moves the entries after them.
static void removeentries(Object* container, LuauStorage* storage, uint32_t start, uint32_t n)
{
    uint32_t after = storage->count - start - n;
    bool movefront = container->storagekind == LUAR_STORAGE_RING && start < after;
    if (movefront)
    {
        moveentries(storage, 0, n, start);
        storage->head = (storage->head + n) & (storage->capacity - 1);
    }
    else
    {
        moveentries(storage, start + n, start, after);
    }
    storage->count -= n;
}

// Makes room for `n` entries `start` places from the front, which the caller then stores, moving the shorter side as
// removeentries does. The block must have room for them.
static void openentries(Object* container, LuauStorage* storage, uint32_t start, uint32_t n)
{
    LUAU_ASSERT(storage->count + n <= storage->capacity);
    uint32_t after = storage->count - start;
    bool movefront = container->storagekind == LUAR_STORAGE_RING && start < after;
    if (movefront)
    {
        storage->head = (storage->head - n) & (storage->capacity - 1);
        moveentries(storage, n, 0, start);
    }
    else
    {
        moveentries(storage, start, start + n, after);
    }
    storage->count += n;
}

// Stores `entries` from `offset` places from the front on, over slots the caller opened or is replacing. `storage` has
// the element type and room for them (storageforall).
static void storeentries(lua_State* L, Object* container, LuauStorage* storage, uint32_t offset, const NewEntries& entries)
{
    for (int i = 0; i < entries.count; i++)
    {
        TValue entry;
        newentry(L, entries, i, &entry);
        storeentry(L, container, storage, luaR_storageslot(storage, offset + uint32_t(i)), &entry);
    }
}

// Adds `entries` at `position`, from 1 to one past the last entry, in order
static void insertentries(lua_State* L, Object* container, uint32_t position, const NewEntries& entries)
{
    if (entries.count == 0)
        return;

    LuauStorage* storage = storageforall(L, container, entries);
    openentries(container, storage, position - 1, uint32_t(entries.count));
    storeentries(L, container, storage, position - 1, entries);
}

// `v:insert(position, ...)`: the values go in at `position`, from 1 to one past the last entry, in order. The position is
// required: there is no `table.insert(t, value)` form.
static int containerinsert(lua_State* L, Object* container)
{
    luaL_checkany(L, 3);
    uint32_t position = checkposition(L, 2, countof(container) + 1);
    insertentries(L, container, position, argumententries(L, 3));
    return 0;
}

// Luwu Integers (rfcs/integers.md): `v:extend(b)` and `dq:prepend(b)` add the bytes of a buffer `b` to a container of
// `u8` integers, or to an empty one without an element type, in one copy. Returns false when the argument at stack `idx`
// isn't a buffer.
static bool addbufferbytes(lua_State* L, Object* container, int idx, bool front)
{
    if (!lua_isbuffer(L, idx))
        return false;

    LuauStorage* storage = luaR_storage(container);
    bool holdsbytes = !storage || (storage->elementtag == LUAR_STORAGE_INTEGER && storage->elementenum == IntegerMode_U8);
    if (!holdsbytes)
    {
        luaL_Strbuf b;
        luaL_buffinit(L, &b);
        luaL_addstring(&b, runningname(L));
        luaL_addstring(&b, " takes a buffer only on a ");
        luaL_addstring(&b, getstr(container->lclass->name));
        luaL_addstring(&b, " of u8 integers, not one of ");
        addtypeplural(&b, storage);
        luaL_pushresult(&b);
        raisenotbytes(L, container);
    }

    size_t size = 0;
    const char* bytes = static_cast<const char*>(lua_tobuffer(L, idx, &size));
    if (size == 0)
        return true;

    // The first byte fixes the element type of an empty container to `u8`, whose slots are bytes
    if (!storage)
    {
        TValue first;
        luaZ_setint(&first, uint8_t(bytes[0]), IntegerMode_U8);
        newstorage(L, container, &first);
    }
    uint32_t count = luaR_storage(container)->count;
    uint32_t n = size > kMaxEntries ? kMaxEntries + 1 : uint32_t(size);
    // A buffer from `v:buffer()` shares the block, which reservestorage copies for the container first (ownstorage), so
    // the buffer's bytes stay where they are
    storage = reservestorage(L, container, count + n);
    uint32_t offset = count;
    if (front)
    {
        openentries(container, storage, 0, n);
        offset = 0;
    }

    // The bytes go in one run, or in two for a ring that wraps around the block's end
    uint32_t done = 0;
    while (done < n)
    {
        uint32_t run = std::min(n - done, slotstoend(storage, offset + done));
        memcpy(luaR_slotaddress(storage, luaR_storageslot(storage, offset + done)), bytes + done, run);
        done += run;
    }
    if (!front)
        storage->count += n;
    return true;
}

// `v:extend(items)`: the entries of `items`, a container of the same class, go after the last entry. A container of
// `u8` integers also takes a buffer's bytes.
static int containerextend(lua_State* L, Object* container)
{
    if (addbufferbytes(L, container, 2, false))
        return 0;
    addback(L, container, sameclassentries(L, container, 2));
    return 0;
}

// `v:remove(i, j)`: removes the entries from position `i` to `j` in one move, with `sub`'s rules for the range. Without
// `j`, removes and returns the entry at `i`, which must be one of the entries. A range gives nothing back: `drain` gives
// the removed entries. There is no `table.remove(t)` form that takes the last entry; that's `pop`.
static int containerremove(lua_State* L, Object* container)
{
    if (lua_isnoneornil(L, 3))
    {
        uint32_t position = checkposition(L, 2, countof(container));
        LuauStorage* storage = ownstorage(L, container);
        pushentry(L, storage, position - 1);
        removeentries(container, storage, position - 1, 1);
        return 1;
    }

    luaL_checknumber(L, 2);
    int first, last;
    checkrange(L, 2, int(countof(container)), &first, &last);
    if (last >= first)
        removeentries(container, ownstorage(L, container), uint32_t(first - 1), uint32_t(last - first + 1));
    return 0;
}

// `v:absorb(items, position)`: moves the items of `items`, a table's list or a container of the same class, after the
// last entry, or in before `position` (from 1 to one past the last entry), and then empties `items`. Nothing moves when
// an item has the wrong type or `items` is a frozen table. A container can't absorb itself.
static int containerabsorb(lua_State* L, Object* container)
{
    lua_settop(L, 3);
    readyargument(L, 2);
    const TValue* items = L->base + 1;
    bool istable = lua_istable(L, 2);
    bool sameclass = ttisobject(items) && objectvalue(items)->lclass == container->lclass;
    if (!istable && !sameclass)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        char expected[64];
        snprintf(expected, sizeof(expected), "table or %s", getstr(container->lclass->name));
        raiseinvalidtype(L, functionname, "items", items, expected);
    }
    if (sameclass && objectvalue(items) == container)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        const char* name = getstr(container->lclass->name);
        char expected[160];
        snprintf(expected, sizeof(expected), "a different %s, but found Nyla chasing her own tail: a %s cannot absorb itself", name, name);
        raiseinvalidvalue(L, functionname, "items", expected, NULL, NULL);
    }
    if (istable && hvalue(items)->readonly)
        luaG_readonlyerror(L);

    NewEntries entries = listentries(L, container, "absorb", 2);
    if (lua_isnoneornil(L, 3))
        addback(L, container, entries);
    else
        insertentries(L, container, checkposition(L, 3, countof(container) + 1), entries);

    if (istable)
        luaH_clear(hvalue(L->base + 1));
    else
        clearstorage(L, objectvalue(L->base + 1));
    return 0;
}

// `v:splice(items, i, j)`: replaces the entries from position `i` to `j` with the entries of `items`, a container of
// the same class, moving the entries after them once, with `sub`'s rules for the range. Without `j`, the entries go in before
// position `i` (from 1 to one past the last entry) and none are replaced.
static int containersplice(lua_State* L, Object* container)
{
    luaL_checknumber(L, 3);
    int first, last;
    if (lua_isnoneornil(L, 4))
    {
        first = int(checkposition(L, 3, countof(container) + 1));
        last = first - 1;
    }
    else
    {
        checkrange(L, 3, int(countof(container)), &first, &last);
    }
    NewEntries entries = sameclassentries(L, container, 2);

    uint32_t start = uint32_t(first - 1);
    uint32_t removed = uint32_t(last - first + 1);
    uint32_t added = uint32_t(entries.count);
    LuauStorage* storage = added > 0 ? storageforall(L, container, entries) : ownstorage(L, container);
    if (!storage)
        return 0;

    // only the difference moves: the replaced entries' slots are reused
    if (added > removed)
        openentries(container, storage, start + removed, added - removed);
    else if (removed > added)
        removeentries(container, storage, start + added, removed - added);
    storeentries(L, container, storage, start, entries);
    return 0;
}

// `v:drain(i, j)`: removes the entries from position `i` (1) to `j` (the last) and returns them in a new container of the
// same class and element type, with `sub`'s rules for the range
static int containerdrain(lua_State* L, Object* container)
{
    int first, last;
    checkrange(L, 2, int(countof(container)), &first, &last);
    lua_settop(L, 1);
    uint32_t count = uint32_t(last - first + 1);
    pushcopy(L, container, uint32_t(first - 1), count);
    if (count > 0)
        removeentries(container, ownstorage(L, container), uint32_t(first - 1), count);
    return 1;
}

// Whether payload `slot` of `storage`, a block of numbers or strings, holds `value`, which has the element type. Strings
// are interned, so equal ones are the same object. Numbers compare as numbers: NaN is never found, and 0 finds -0. Luwu
// Integers (rfcs/integers.md): an i64 or u64 is 8 bytes too, and equal integers of one mode have the same bits.
static bool payloadequals(LuauStorage* storage, uint32_t slot, const TValue* value)
{
    TValue entry;
    memcpy(&entry.value, luaR_slotaddress(storage, slot), sizeof(entry.value.gc));
    if (storage->elementtag == LUAR_STORAGE_INTEGER)
        return entry.value.l == value->value.l;
    return storage->elementtag == LUA_TNUMBER ? entry.value.n == nvalue(value) : entry.value.gc == gcvalue(value);
}

// Whether the entry at `position` equals `value`. Entries of a boxed block compare with `__eq`, which may change the
// container, so callers read its block and count again after each compare.
static bool entryequals(lua_State* L, Object* container, int position, const TValue* value)
{
    LuauStorage* storage = luaR_storage(container);
    if (storage->slotshift == LUAR_SLOT_PAYLOAD)
        return payloadequals(storage, luaR_storageslot(storage, uint32_t(position - 1)), value);

    TValue entry;
    luaR_storageread(storage, uint32_t(position - 1), &entry);
    return equalobj(L, value, &entry);
}

// Loops over payloads work on this many at a time, which the compiler can keep in vector registers
static const uint32_t kLanes = 8;

// The payload slots from `slot` on of a block of numbers (`T` is double) or strings (`T` is TString*)
template<typename T>
static const T* slotpayloads(LuauStorage* storage, uint32_t slot)
{
    return reinterpret_cast<const T*>(luaR_slotaddress(storage, slot));
}

// Luwu Integers (rfcs/integers.md): whether `storage` holds sized integers, one per 1, 2, 4 or 8-byte slot. A
// dynamically-sized `int` can be a bigint, so its slots are TValues.
static bool holdssizedintegers(const LuauStorage* storage)
{
    return storage && storage->elementtag == LUAR_STORAGE_INTEGER && storage->slotshift <= LUAR_SLOT_PAYLOAD;
}

// Whether a scan can compare `storage`'s payloads directly, as doubles for numbers and as pointers for strings. Any other
// element type compares through entryequals, even when its slots are payloads too.
static bool scansraw(const LuauStorage* storage)
{
    bool rawtype = storage->elementtag == LUA_TNUMBER || storage->elementtag == LUA_TSTRING;
    return (rawtype && storage->slotshift == LUAR_SLOT_PAYLOAD) || holdssizedintegers(storage);
}

// The index of the first of the `n` payloads from `payloads` that is `wanted`, or `n`. `==` compares them as
// payloadequals does. It tests kLanes at a time, which the compiler can do in vector registers.
template<typename T>
static uint32_t findinrun(const T* payloads, uint32_t n, T wanted)
{
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes)
    {
        bool any = false;
        for (uint32_t lane = 0; lane < kLanes; lane++)
            any |= payloads[i + lane] == wanted;
        if (any)
            break;
    }

    for (; i < n; i++)
    {
        if (payloads[i] == wanted)
            return i;
    }
    return n;
}

// The first position from `first` to `last` of a block of payloads whose payload is `wanted`, or 0
template<typename T>
static int findpayload(LuauStorage* storage, T wanted, int first, int last)
{
    int found = 0;
    int position = first;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            uint32_t index = found == 0 ? findinrun(slotpayloads<T>(storage, start), n, wanted) : n;
            if (index < n)
                found = position + int(index);
            position += int(n);
        }
    );
    return found;
}

// How many payloads from position `first` to `last` of a block of payloads are `wanted`
template<typename T>
static int countpayloads(LuauStorage* storage, T wanted, int first, int last)
{
    int found = 0;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const T* payloads = slotpayloads<T>(storage, start);
            for (uint32_t i = 0; i < n; i++)
                found += payloads[i] == wanted;
        }
    );
    return found;
}

// Luwu Integers (rfcs/integers.md): the first position from `first` to `last` of a block of 1-byte integers holding
// `byte`, or 0. memchr is vectorized by the C library, which beats findinrun's lanes.
static int findbyte(LuauStorage* storage, uint8_t byte, int first, int last)
{
    int found = 0;
    int position = first;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const char* run = luaR_slotaddress(storage, start);
            const char* hit = found == 0 ? static_cast<const char*>(memchr(run, byte, n)) : NULL;
            if (hit)
                found = position + int(hit - run);
            position += int(n);
        }
    );
    return found;
}

// findpayload over a block scansraw reads, for `value`, which has the element type. Luwu Integers (rfcs/integers.md):
// sized integers compare by the bits of their width, since equal bits are equal integers of one mode.
static int findraw(LuauStorage* storage, const TValue* value, int first, int last)
{
    if (storage->elementtag == LUA_TNUMBER)
        return findpayload<double>(storage, nvalue(value), first, last);
    if (storage->elementtag == LUA_TSTRING)
        return findpayload<TString*>(storage, tsvalue(value), first, last);

    uint64_t bits = luaZ_bits(value);
    switch (storage->slotshift)
    {
    case 0:
        return findbyte(storage, uint8_t(bits), first, last);
    case 1:
        return findpayload<uint16_t>(storage, uint16_t(bits), first, last);
    case 2:
        return findpayload<uint32_t>(storage, uint32_t(bits), first, last);
    default:
        return findpayload<uint64_t>(storage, bits, first, last);
    }
}

// countpayloads over a block scansraw reads, comparing as findraw does
static int countraw(LuauStorage* storage, const TValue* value, int first, int last)
{
    if (storage->elementtag == LUA_TNUMBER)
        return countpayloads<double>(storage, nvalue(value), first, last);
    if (storage->elementtag == LUA_TSTRING)
        return countpayloads<TString*>(storage, tsvalue(value), first, last);

    uint64_t bits = luaZ_bits(value);
    switch (storage->slotshift)
    {
    case 0:
        return countpayloads<uint8_t>(storage, uint8_t(bits), first, last);
    case 1:
        return countpayloads<uint16_t>(storage, uint16_t(bits), first, last);
    case 2:
        return countpayloads<uint32_t>(storage, uint32_t(bits), first, last);
    default:
        return countpayloads<uint64_t>(storage, bits, first, last);
    }
}

// The first position from `first` to `last` whose entry equals `value`, or 0. A value without the element type
// equals none of them. Payloads are compared in one pass, since nothing can change the container meanwhile.
// Whether `storage` holds vectors. A vector is inline in its TValue slot, or with LUA_VECTOR_DOUBLE a pointer to its
// components; vvalue reads either.
static bool holdsvectors(const LuauStorage* storage)
{
    return storage && storage->elementtag == LUA_TVECTOR;
}

// The components of the vector in slot `slot` of a block of vectors
static const LUA_VECTOR_TYPE* slotvector(LuauStorage* storage, uint32_t slot)
{
    return vvalue(reinterpret_cast<const TValue*>(luaR_slotaddress(storage, slot)));
}

// Whether two vectors' components are equal, as `==` compares vectors: NaN equals nothing, and 0 equals -0
static bool vectorsequal(const LUA_VECTOR_TYPE* a, const LUA_VECTOR_TYPE* b)
{
    bool equal = true;
    for (int c = 0; c < LUA_VECTOR_SIZE; c++)
        equal &= a[c] == b[c];
    return equal;
}

// The index of the first of the `n` vector slots from `slots` equal to `wanted`, or `n`
static uint32_t findvectorinrun(const TValue* slots, uint32_t n, const LUA_VECTOR_TYPE* wanted)
{
    for (uint32_t i = 0; i < n; i++)
    {
        if (vectorsequal(vvalue(&slots[i]), wanted))
            return i;
    }
    return n;
}

// The first position from `first` to `last` of a block of vectors whose entry equals `wanted`, or 0; with `all`, how
// many do
static int scanvectors(LuauStorage* storage, const LUA_VECTOR_TYPE* wanted, int first, int last, bool all)
{
    int found = 0;
    int position = first;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const TValue* slots = reinterpret_cast<const TValue*>(luaR_slotaddress(storage, start));
            if (all)
            {
                for (uint32_t i = 0; i < n; i++)
                    found += vectorsequal(vvalue(&slots[i]), wanted);
            }
            else if (found == 0)
            {
                uint32_t index = findvectorinrun(slots, n, wanted);
                if (index < n)
                    found = position + int(index);
            }
            position += int(n);
        }
    );
    return found;
}

static int findentry(lua_State* L, Object* container, const TValue* value, int first, int last)
{
    LuauStorage* storage = luaR_storage(container);
    bool comparable = storage && first <= last && hastype(L, storage, value);
    if (!comparable)
        return 0;

    if (scansraw(storage))
        return findraw(storage, value, first, last);
    if (holdsvectors(storage))
        return scanvectors(storage, vvalue(value), first, last, false);

    // `__eq` can grow the stack and free the block a stack `value` points into, but the stack slot still anchors it
    TValue copy;
    setobj(L, &copy, value);
    for (int position = first; position <= last && position <= int(countof(container)); position++)
    {
        if (entryequals(L, container, position, &copy))
            return position;
    }
    return 0;
}

// Whether the argument at stack `idx` is a needle of several entries rather than one entry: a container of the same class
// as `container` that isn't of its element type, which a container of containers can have
static bool isneedle(lua_State* L, Object* container, int idx)
{
    readyargument(L, idx);
    const TValue* value = L->base + idx - 1;
    const LuauStorage* storage = luaR_storage(container);
    if (storage && hastype(L, storage, value))
        return false;

    return ttisobject(value) && objectvalue(value)->lclass == container->lclass;
}

// Copies the `i`th entry of `needle`, from 0, to `out`. Returns false when a `__eq` call shrank a needle container below
// it.
static bool needleentry(lua_State* L, const NewEntries& needle, int i, TValue* out)
{
    bool gone = needle.source == ENTRIES_CONTAINER && uint32_t(i) >= countof(objectvalue(L->base + needle.first - 1));
    if (gone)
        return false;

    newentry(L, needle, i, out);
    return true;
}

// Whether the entries of `needle` equal the entries from `offset` places from the front on, as `find` compares them.
// `__eq` may change either side, so counts are checked again after each compare.
static LuauStorage* contiguousstorage(lua_State* L, Object* container);

// Luwu Integers (rfcs/integers.md): whether a block's entries are equal exactly when their slots' bytes are: interned
// strings, whose slots are pointers, and sized integers. Numbers aren't, since 0 equals -0 and NaN equals nothing.
static bool comparesbytes(const LuauStorage* storage)
{
    bool strings = storage->elementtag == LUA_TSTRING && storage->slotshift == LUAR_SLOT_PAYLOAD;
    return strings || holdssizedintegers(storage);
}

// When `container` and the container `needle` reads have one element type that comparesbytes, sets `*haystack` and
// `*pins` to their blocks with each one's entries in one run, and returns true
static bool bytewiseblocks(lua_State* L, Object* container, const NewEntries& needle, LuauStorage** haystack, LuauStorage** pins)
{
    if (needle.source != ENTRIES_CONTAINER)
        return false;

    Object* other = objectvalue(L->base + needle.first - 1);
    LuauStorage* storage = luaR_storage(container);
    LuauStorage* source = luaR_storage(other);
    bool bytewise = storage && source && comparesbytes(storage) && sameelementtype(storage, source);
    if (!bytewise)
        return false;

    *haystack = contiguousstorage(L, container);
    *pins = contiguousstorage(L, other);
    return true;
}

// How common byte `b` is in typical data, higher for more common: zeros, spaces, text and 0xFF rank high, and control
// and high bytes low. findbytes scans for a needle's least common byte, as Rust's memchr crate does.
static int byterank(uint8_t b)
{
    if (b == 0)
        return 255;
    if (b == ' ')
        return 250;
    if (b == 0xff)
        return 220;
    if (b == '\n' || b == '\r' || b == '\t')
        return 210;
    if (b >= 'a' && b <= 'z')
        return strchr("etaoinsrhl", b) ? 240 : 200;
    if (b >= '0' && b <= '9')
        return 190;
    if (b >= 'A' && b <= 'Z')
        return 170;
    if (b < 0x80)
        return b < 0x20 ? 60 : 150;
    return 80;
}

// The first match of `n` bytes at `needle` searched with the general algorithm, for findbytes to fall back on
static const char* searchbytes(const char* haystack, size_t size, const char* needle, size_t n)
{
#if defined(_WIN32)
    // MSVC's C library has no memmem: find each candidate's first byte with memchr and compare the rest
    const char* end = haystack + size;
    for (const char* at = haystack; size_t(end - at) >= n; at++)
    {
        at = static_cast<const char*>(memchr(at, needle[0], size_t(end - at) - n + 1));
        if (!at)
            return NULL;
        if (memcmp(at, needle, n) == 0)
            return at;
    }
    return NULL;
#else
    return static_cast<const char*>(memmem(haystack, size, needle, n));
#endif
}

// findbytes verifies this many candidates before it checks whether scanning for the rare byte pays
static const size_t kRareByteGrace = 64;

// The first `n` bytes at `needle` inside the `size` bytes at `haystack`, or NULL. It scans for the needle's least
// common byte with memchr, which the C library vectorizes, and compares each candidate with memcmp. When candidates keep
// failing (more than one per 16 bytes scanned), the rest goes to searchbytes, so the worst case stays linear.
static const char* findbytes(const char* haystack, size_t size, const char* needle, size_t n)
{
    if (n > size)
        return NULL;
    if (n == 1)
        return static_cast<const char*>(memchr(haystack, needle[0], size));

    size_t rare = 0;
    for (size_t k = 1; k < n; k++)
    {
        if (byterank(uint8_t(needle[k])) < byterank(uint8_t(needle[rare])))
            rare = k;
    }

    // the rare byte of a match starting at `at` is at `at + rare`, and a match starts no later than `size - n`
    const char* scan = haystack + rare;
    const char* lastscan = haystack + (size - n) + rare;
    size_t candidates = 0;
    while (scan <= lastscan)
    {
        const char* hit = static_cast<const char*>(memchr(scan, needle[rare], size_t(lastscan - scan) + 1));
        if (!hit)
            return NULL;

        const char* candidate = hit - rare;
        if (memcmp(candidate, needle, n) == 0)
            return candidate;

        candidates++;
        bool noisy = candidates > kRareByteGrace && candidates * 16 > size_t(hit - haystack);
        if (noisy)
            return searchbytes(candidate + 1, size - size_t(candidate + 1 - haystack), needle, n);
        scan = hit + 1;
    }
    return NULL;
}

// The first position from `first` to `last` where the entries of `pins` start in `storage`, or 0. Both blocks have one
// run of entries and compare them by their bytes (bytewiseblocks). A match of the bytes that doesn't start at an entry
// is skipped.
static int findbytewise(LuauStorage* storage, LuauStorage* pins, int first, int last)
{
    const size_t width = size_t(1) << storage->slotshift;
    const size_t n = size_t(pins->count) << storage->slotshift;
    const char* start = luaR_slotaddress(storage, storage->head);
    const char* from = start + (size_t(first - 1) << storage->slotshift);
    const char* end = start + (size_t(last) << storage->slotshift);
    const char* wanted = luaR_slotaddress(pins, pins->head);
    while (from < end && size_t(end - from) >= n)
    {
        const char* hit = findbytes(from, size_t(end - from), wanted, n);
        if (!hit)
            return 0;

        size_t offset = size_t(hit - start);
        if (offset % width == 0)
            return int(offset / width) + 1;
        from = start + (offset / width + 1) * width;
    }
    return 0;
}

static bool needleat(lua_State* L, Object* container, uint32_t offset, const NewEntries& needle);

// Whether the needle's entries equal `container`'s from `offset` places from the front: one memcmp for blocks that
// compare by bytes, and needleat otherwise
static bool needlematchesat(lua_State* L, Object* container, uint32_t offset, const NewEntries& needle)
{
    LuauStorage* storage = NULL;
    LuauStorage* pins = NULL;
    bool fits = needle.count > 0 && offset + uint32_t(needle.count) <= countof(container);
    if (fits && bytewiseblocks(L, container, needle, &storage, &pins))
    {
        const char* at = luaR_slotaddress(storage, storage->head) + (size_t(offset) << storage->slotshift);
        return memcmp(at, luaR_slotaddress(pins, pins->head), size_t(pins->count) << storage->slotshift) == 0;
    }
    return needleat(L, container, offset, needle);
}

static bool needleat(lua_State* L, Object* container, uint32_t offset, const NewEntries& needle)
{
    for (int i = 0; i < needle.count; i++)
    {
        TValue wanted;
        bool inside = offset + uint32_t(i) < countof(container) && needleentry(L, needle, i, &wanted);
        if (!inside || !hastype(L, luaR_storage(container), &wanted))
            return false;
        if (!entryequals(L, container, int(offset) + i + 1, &wanted))
            return false;
    }
    return true;
}

// The first position from `first` whose entries, ending by `last`, equal the entries of `needle` in order, or 0. An empty
// needle is found at `first`, as `string.find` finds "".
static int findneedle(lua_State* L, Object* container, const NewEntries& needle, int first, int last)
{
    if (needle.count == 0)
        return first <= last + 1 ? first : 0;

    if (last - first + 1 < needle.count)
        return 0;

    LuauStorage* haystack = NULL;
    LuauStorage* pins = NULL;
    if (bytewiseblocks(L, container, needle, &haystack, &pins))
        return findbytewise(haystack, pins, first, last);

    LuauStorage* storage = luaR_storage(container);
    if (!storage)
        return 0;

    // A payload block jumps to each entry equal to the needle's first with findpayload before comparing the rest
    // `__eq` from an earlier search can empty the needle, so its first entry is read only while it's there
    TValue head;
    if (!needleentry(L, needle, 0, &head))
        return 0;
    if (!hastype(L, storage, &head))
        return 0;

    for (int position = first; position + needle.count - 1 <= last && position <= int(countof(container)); position++)
    {
        storage = luaR_storage(container);
        if (scansraw(storage))
        {
            position = findraw(storage, &head, position, last - needle.count + 1);
            if (position == 0)
                return 0;
        }
        else if (holdsvectors(storage))
        {
            position = scanvectors(storage, vvalue(&head), position, last - needle.count + 1, false);
            if (position == 0)
                return 0;
        }

        if (needleat(L, container, uint32_t(position - 1), needle))
            return position;
    }
    return 0;
}

// `v:find(value, init)`, like `table.find`: the first position from `init` (1) whose entry equals `value`, or nil. A
// negative `init` counts from the end, as with `string.find`. A container of the same class that isn't of the element type is a
// needle instead, like a substring for `string.find`: the result is the first position where its entries start, in
// order.
static int containerfind(lua_State* L, Object* container)
{
    luaL_checkany(L, 2);
    lua_settop(L, 3);
    int count = int(countof(container));
    int init = luaL_optinteger(L, 3, 1);
    if (init < 0)
        init = count + init + 1 > 1 ? count + init + 1 : 1;
    else if (init == 0)
        init = 1;

    int position = 0;
    if (isneedle(L, container, 2))
        position = findneedle(L, container, sameclassentries(L, container, 2), init, count);
    else
        position = findentry(L, container, L->base + 1, init, count);

    if (position == 0)
        lua_pushnil(L);
    else
        lua_pushnumber(L, position);
    return 1;
}

// `v:contains(value)`: whether an entry equals `value`, or the entries of a needle appear in order, as `find` compares
// them
static int containercontains(lua_State* L, Object* container)
{
    luaL_checkany(L, 2);
    lua_settop(L, 2);
    int count = int(countof(container));
    bool found = false;
    if (isneedle(L, container, 2))
        found = findneedle(L, container, sameclassentries(L, container, 2), 1, count) != 0;
    else
        found = findentry(L, container, L->base + 1, 1, count) != 0;

    lua_pushboolean(L, found);
    return 1;
}

// `v:count(value, i, j)`: how many entries from position `i` (1) to `j` (the last) equal `value`, as `find` compares them.
// For a needle, how many times its entries appear in order without overlapping; an empty needle appears once before
// each entry and once after the last, as Python's `str.count` counts "".
static int containercount(lua_State* L, Object* container)
{
    luaL_checkany(L, 2);
    int first, last;
    checkrange(L, 3, int(countof(container)), &first, &last);
    lua_settop(L, 2);

    // a copy, since each findentry below can grow the stack with `__eq`; the stack slot still anchors the value
    TValue copy;
    setobj(L, &copy, L->base + 1);
    const TValue* value = &copy;
    if (isneedle(L, container, 2))
    {
        NewEntries needle = sameclassentries(L, container, 2);
        int found = 0;
        if (needle.count == 0)
        {
            found = last - first + 2;
        }
        else
        {
            int position = findneedle(L, container, needle, first, last);
            while (position != 0)
            {
                found++;
                position = findneedle(L, container, needle, position + needle.count, last);
            }
        }
        lua_pushnumber(L, found);
        return 1;
    }

    LuauStorage* storage = luaR_storage(container);
    bool payloads = storage && scansraw(storage) && hastype(L, storage, value);
    if (payloads)
    {
        lua_pushnumber(L, countraw(storage, value, first, last));
        return 1;
    }
    if (holdsvectors(storage) && hastype(L, storage, value))
    {
        lua_pushnumber(L, scanvectors(storage, vvalue(value), first, last, true));
        return 1;
    }

    int found = 0;
    int position = findentry(L, container, value, first, last);
    while (position != 0)
    {
        found++;
        position = findentry(L, container, value, position + 1, last);
    }

    lua_pushnumber(L, found);
    return 1;
}

// `v:startswith(items)`: whether the container's first entries equal the entries of `items`, a container of the same
// class, in order, as `find` compares them
static int containerstartswith(lua_State* L, Object* container)
{
    NewEntries needle = sameclassentries(L, container, 2);
    lua_pushboolean(L, uint32_t(needle.count) <= countof(container) && needlematchesat(L, container, 0, needle));
    return 1;
}

// `v:endswith(items)`: whether the container's last entries equal the entries of `items`, a container of the same class,
// in order
static int containerendswith(lua_State* L, Object* container)
{
    NewEntries needle = sameclassentries(L, container, 2);
    uint32_t count = countof(container);
    lua_pushboolean(L, uint32_t(needle.count) <= count && needlematchesat(L, container, count - uint32_t(needle.count), needle));
    return 1;
}

// `v:equals(items)`: whether `items`, a container of the same class, holds as many entries as the container and each
// equals the container's at the same position, as `find` compares them
static int containerequals(lua_State* L, Object* container)
{
    NewEntries needle = sameclassentries(L, container, 2);
    lua_pushboolean(L, uint32_t(needle.count) == countof(container) && needlematchesat(L, container, 0, needle));
    return 1;
}

// A block with its entries in one run from slot 0: a ring that wraps around the block's end is turned first
static LuauStorage* contiguousstorage(lua_State* L, Object* container)
{
    LuauStorage* storage = ownstorage(L, container);
    if (storage->head + storage->count > storage->capacity)
    {
        char* items = reinterpret_cast<char*>(storage->items);
        std::rotate(items, luaR_slotaddress(storage, storage->head), luaR_slotaddress(storage, storage->capacity));
        storage->head = 0;
    }
    return storage;
}

// Numbers in ascending order, NaN after every other number so the order stays a strict weak ordering
static bool numberbefore(double a, double b)
{
    return a < b || (a == a && b != b);
}

static bool stringbefore(const TString* a, const TString* b)
{
    return luaV_strcmp(a, b) < 0;
}

// Sorts a block of payloads in place: numbers ascending, strings by their bytes as `<` compares them
static void sortpayloads(LuauStorage* storage)
{
    char* first = luaR_slotaddress(storage, storage->head);
    if (storage->elementtag == LUA_TNUMBER)
    {
        double* numbers = reinterpret_cast<double*>(first);
        std::sort(numbers, numbers + storage->count, numberbefore);
    }
    else
    {
        TString** strings = reinterpret_cast<TString**>(first);
        std::sort(strings, strings + storage->count, stringbefore);
    }
}

// Whether `comesbefore`, at stack index 2, says the entry at `a` comes before the one at `b`, both indices of the table
// at stack index 3
static bool callcomesbefore(lua_State* L, int a, int b)
{
    lua_pushvalue(L, 2);
    lua_rawgeti(L, 3, a);
    lua_rawgeti(L, 3, b);
    lua_call(L, 2, 1);
    bool before = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return before;
}

// Whether `a` and `b` are the same value. Numbers and vectors compare by their bits: a NaN matches itself, and -0
// doesn't match 0. Luwu Tags (rfcs/tags.md): tags match when their declarations match and their payloads are
// the same value by this rule, down a chain of nested tags.
static bool samevalue(const TValue* a, const TValue* b)
{
    TValue x = *a;
    TValue y = *b;
    while (x.tt == y.tt && ttistag(&x))
    {
        if (tagid(&x) != tagid(&y))
            return false;

        TValue xpayload;
        TValue ypayload;
        bool xhas = luaY_getpayload(&x, &xpayload) != 0;
        bool yhas = luaY_getpayload(&y, &ypayload) != 0;
        if (!xhas || !yhas)
            return xhas == yhas;

        x = xpayload;
        y = ypayload;
    }

    if (x.tt != y.tt)
        return false;
    if (ttisnumber(&x))
        return memcmp(&x.value.n, &y.value.n, sizeof(double)) == 0;
    if (ttisvector(&x))
        return memcmp(&x.value, &y.value, sizeof(x.value)) == 0 && memcmp(x.extra, y.extra, sizeof(x.extra)) == 0;
    return luaO_rawequalObj(&x, &y) != 0;
}

// Whether the container holds exactly the `count` entries of the table at stack index 3, in order
static bool entriesunchanged(lua_State* L, Object* container, uint32_t count)
{
    if (countof(container) != count)
        return false;

    LuauStorage* storage = luaR_storage(container);
    LuaTable* copy = hvalue(L->base + 2);
    for (uint32_t i = 0; i < count; i++)
    {
        TValue entry;
        luaR_storageread(storage, i, &entry);
        if (!samevalue(&entry, luaH_getnum(copy, int(i + 1))))
            return false;
    }
    return true;
}

// `v:sort(comesbefore)`. Without `comesbefore`, numbers sort ascending and strings by their bytes, in C. With it, a stable
// merge sort calls `comesbefore(a, b)`, which says whether `a` goes first. The entries are sorted as a copy that the
// stack holds, so a comparator that isn't consistent or that changes the container can't break the sort. A comparator
// that changes the container's entries raises once the sort ends: the container must still hold the copied entries in
// their old order. A comparator that removes a value and puts the same value back changes nothing.
static int containersort(lua_State* L, Object* container)
{
    bool hascomparator = !lua_isnoneornil(L, 2);
    if (hascomparator)
        luaL_checktype(L, 2, LUA_TFUNCTION);
    uint32_t count = countof(container);
    if (count < 2)
        return 0;

    if (!hascomparator)
    {
        // Luwu Integers (rfcs/integers.md): 64-bit integers have payload slots too, which sortpayloads would read as strings
        LuauStorage* storage = luaR_storage(container);
        bool sortable = storage->slotshift == LUAR_SLOT_PAYLOAD && storage->elementtag != LUAR_STORAGE_INTEGER;
        if (!sortable)
            needselementtype(L, container, storage, "sort", "numbers or strings");
        sortpayloads(contiguousstorage(L, container));
        return 0;
    }

    // The entries at 3, and two runs of positions into them at 4 and 5, merged back and forth
    lua_settop(L, 2);
    lua_createtable(L, int(count), 0);
    for (uint32_t i = 0; i < count; i++)
    {
        pushentry(L, luaR_storage(container), i);
        lua_rawseti(L, 3, int(i + 1));
    }
    int* from = static_cast<int*>(lua_newbuffer(L, sizeof(int) * count));
    int* to = static_cast<int*>(lua_newbuffer(L, sizeof(int) * count));
    for (uint32_t i = 0; i < count; i++)
        from[i] = int(i + 1);

    for (uint32_t width = 1; width < count; width *= 2)
    {
        for (uint32_t low = 0; low < count; low += 2 * width)
        {
            uint32_t middle = low + width < count ? low + width : count;
            uint32_t high = low + 2 * width < count ? low + 2 * width : count;
            uint32_t left = low;
            uint32_t right = middle;
            for (uint32_t out = low; out < high; out++)
            {
                // the right run's entry goes first only when it comes strictly before, which keeps the sort stable
                bool takeright = right < high && (left >= middle || callcomesbefore(L, from[right], from[left]));
                to[out] = takeright ? from[right++] : from[left++];
            }
        }
        std::swap(from, to);
    }

    if (!entriesunchanged(L, container, count))
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidstate(L, functionname, "the comparator changed the container");
    }

    LuauStorage* storage = ownstorage(L, container);
    for (uint32_t i = 0; i < count; i++)
    {
        lua_rawgeti(L, 3, from[i]);
        checkelement(L, container, storage, L->top - 1);
        storeentry(L, container, storage, luaR_storageslot(storage, i), L->top - 1);
        lua_pop(L, 1);
    }
    return 0;
}

// The block of a container of numbers, or NULL for an empty container without an element type. Raises for a container
// of anything else.
static LuauStorage* numberstorage(lua_State* L, Object* container)
{
    LuauStorage* storage = luaR_storage(container);
    if (storage && storage->elementtag != LUA_TNUMBER && storage->elementtag != LUA_TVECTOR)
        needselementtype(L, container, storage, runningname(L), "numbers, vectors or sized integers");
    return storage;
}

// Luwu Integers (rfcs/integers.md): the sum of the `T`s from position `first` to `last`, for modes up to 32 bits. It
// can't overflow: a container holds at most 2^26 entries, so the sum stays under 2^58.
template<typename T>
static int64_t sumintegers(LuauStorage* storage, int first, int last)
{
    int64_t sum = 0;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const T* values = slotpayloads<T>(storage, start);
            for (uint32_t i = 0; i < n; i++)
                sum += values[i];
        }
    );
    return sum;
}

// Luwu Integers (rfcs/integers.md): the sum of 64-bit `T`s split as `*high` * 2^32 + `*low`, each part a sum of 32-bit
// halves that can't overflow (see sumintegers). The VM has no 128-bit type on every compiler, so the caller joins them.
template<typename T>
static void sumhalves(LuauStorage* storage, int first, int last, int64_t* high, int64_t* low)
{
    int64_t highsum = 0;
    int64_t lowsum = 0;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const T* values = slotpayloads<T>(storage, start);
            for (uint32_t i = 0; i < n; i++)
            {
                // an arithmetic shift for a signed T, so the high half carries the sign
                lowsum += int64_t(uint64_t(values[i]) & 0xffffffffu);
                highsum += int64_t(values[i] >> 32);
            }
        }
    );
    *high = highsum;
    *low = lowsum;
}

// Luwu Integers (rfcs/integers.md): pushes the sum of a block of sized integers from `first` to `last` as an exact `int`,
// a bigint when it doesn't fit 64 bits
static void pushintegersum(lua_State* L, LuauStorage* storage, int first, int last)
{
    TValue sum;
    IntegerMode mode = IntegerMode(storage->elementenum);
    switch (mode)
    {
    case IntegerMode_I8:
        luaZ_setint(&sum, sumintegers<int8_t>(storage, first, last), IntegerMode_Dynamic);
        break;
    case IntegerMode_U8:
        luaZ_setint(&sum, sumintegers<uint8_t>(storage, first, last), IntegerMode_Dynamic);
        break;
    case IntegerMode_I16:
        luaZ_setint(&sum, sumintegers<int16_t>(storage, first, last), IntegerMode_Dynamic);
        break;
    case IntegerMode_U16:
        luaZ_setint(&sum, sumintegers<uint16_t>(storage, first, last), IntegerMode_Dynamic);
        break;
    case IntegerMode_I32:
        luaZ_setint(&sum, sumintegers<int32_t>(storage, first, last), IntegerMode_Dynamic);
        break;
    case IntegerMode_U32:
        luaZ_setint(&sum, sumintegers<uint32_t>(storage, first, last), IntegerMode_Dynamic);
        break;
    default:
    {
        LUAU_ASSERT(mode == IntegerMode_I64 || mode == IntegerMode_U64);
        int64_t high = 0;
        int64_t low = 0;
        if (mode == IntegerMode_I64)
            sumhalves<int64_t>(storage, first, last, &high, &low);
        else
            sumhalves<uint64_t>(storage, first, last, &high, &low);

        // high * 2^32 + low, through `int` arithmetic so a sum past 64 bits becomes a bigint
        TValue highpart, shift, lowpart;
        luaZ_setint(&highpart, high, IntegerMode_Dynamic);
        luaZ_setint(&shift, int64_t(1) << 32, IntegerMode_Dynamic);
        luaZ_setint(&lowpart, low, IntegerMode_Dynamic);
        lua_pushnil(L);
        StkId result = L->top - 1;
        luaZ_arith(L, result, &highpart, &shift, TM_MUL);
        TValue product;
        setobj(L, &product, result);
        luaZ_arith(L, result, &product, &lowpart, TM_ADD);
        return;
    }
    }
    luaA_pushvalue(L, &sum);
}

// Luwu Integers (rfcs/integers.md): the smallest (`Max` false) or largest of the `T`s from `first` to `last`
template<typename T, bool Max>
static T integerextremum(LuauStorage* storage, int first, int last)
{
    T result = slotpayloads<T>(storage, luaR_storageslot(storage, uint32_t(first - 1)))[0];
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const T* values = slotpayloads<T>(storage, start);
            for (uint32_t i = 0; i < n; i++)
            {
                bool better = Max ? values[i] > result : values[i] < result;
                result = better ? values[i] : result;
            }
        }
    );
    return result;
}

// Luwu Integers (rfcs/integers.md): pushes the smallest (`Max` false) or largest of a block of sized integers from
// `first` to `last`, in the element mode
template<bool Max>
static void pushintegerextremum(lua_State* L, LuauStorage* storage, int first, int last)
{
    TValue result;
    IntegerMode mode = IntegerMode(storage->elementenum);
    switch (mode)
    {
    case IntegerMode_I8:
        luaZ_setint(&result, integerextremum<int8_t, Max>(storage, first, last), mode);
        break;
    case IntegerMode_U8:
        luaZ_setint(&result, integerextremum<uint8_t, Max>(storage, first, last), mode);
        break;
    case IntegerMode_I16:
        luaZ_setint(&result, integerextremum<int16_t, Max>(storage, first, last), mode);
        break;
    case IntegerMode_U16:
        luaZ_setint(&result, integerextremum<uint16_t, Max>(storage, first, last), mode);
        break;
    case IntegerMode_I32:
        luaZ_setint(&result, integerextremum<int32_t, Max>(storage, first, last), mode);
        break;
    case IntegerMode_U32:
        luaZ_setint(&result, integerextremum<uint32_t, Max>(storage, first, last), mode);
        break;
    case IntegerMode_I64:
        luaZ_setint(&result, integerextremum<int64_t, Max>(storage, first, last), mode);
        break;
    default:
        LUAU_ASSERT(mode == IntegerMode_U64);
        luaZ_setunsigned(L, &result, integerextremum<uint64_t, Max>(storage, first, last), mode);
        break;
    }
    luaA_pushvalue(L, &result);
}

// Pushes a vector of the `components`
static void pushvectorof(lua_State* L, const double* components)
{
#if LUA_VECTOR_SIZE == 4
    lua_pushvector(L, LUA_VECTOR_TYPE(components[0]), LUA_VECTOR_TYPE(components[1]), LUA_VECTOR_TYPE(components[2]), LUA_VECTOR_TYPE(components[3]));
#else
    lua_pushvector(L, LUA_VECTOR_TYPE(components[0]), LUA_VECTOR_TYPE(components[1]), LUA_VECTOR_TYPE(components[2]));
#endif
}

// Pushes the componentwise sum of the vectors from `first` to `last`, added up in doubles
static void pushvectorsum(lua_State* L, LuauStorage* storage, int first, int last)
{
    double sum[LUA_VECTOR_SIZE] = {};
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            const TValue* slots = reinterpret_cast<const TValue*>(luaR_slotaddress(storage, start));
            for (uint32_t i = 0; i < n; i++)
            {
                const LUA_VECTOR_TYPE* v = vvalue(&slots[i]);
                for (int c = 0; c < LUA_VECTOR_SIZE; c++)
                    sum[c] += v[c];
            }
        }
    );
    pushvectorof(L, sum);
}

// `sumnumbers` adds runs up to this long directly, and splits longer ones in half
static const uint32_t kSumBlock = 128;

// The `n` numbers from `numbers` added up by pairwise summation, as NumPy does. Its rounding error grows with the log of
// `n` rather than with `n`.
static double sumnumbers(const double* numbers, uint32_t n)
{
    if (n > kSumBlock)
    {
        uint32_t half = (n / 2) & ~(kLanes - 1);
        return sumnumbers(numbers, half) + sumnumbers(numbers + half, n - half);
    }

    double lanes[kLanes] = {};
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes)
    {
        for (uint32_t lane = 0; lane < kLanes; lane++)
            lanes[lane] += numbers[i + lane];
    }

    double rest = 0;
    for (; i < n; i++)
        rest += numbers[i];

    static_assert(kLanes == 8, "the lanes are added pairwise below");
    double front = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
    double back = (lanes[4] + lanes[5]) + (lanes[6] + lanes[7]);
    return (front + back) + rest;
}

// `v:sum(i, j)`: the entries from position `i` (1) to `j` (the last) of a container of numbers added up, or 0 when there
// are none. The sum is pairwise rather than left to right, so it can differ from a loop's in the last bits.
static int containersum(lua_State* L, Object* container)
{
    if (holdssizedintegers(luaR_storage(container)))
    {
        int first, last;
        checkrange(L, 2, int(countof(container)), &first, &last);
        pushintegersum(L, luaR_storage(container), first, last);
        return 1;
    }

    LuauStorage* storage = numberstorage(L, container);
    int first, last;
    checkrange(L, 2, int(countof(container)), &first, &last);
    if (holdsvectors(storage))
    {
        pushvectorsum(L, storage, first, last);
        return 1;
    }

    double sum = 0;
    if (storage)
    {
        eachrun(
            storage,
            uint32_t(first),
            uint32_t(last),
            [&](uint32_t start, uint32_t n)
            {
                sum += sumnumbers(slotpayloads<double>(storage, start), n);
            }
        );
    }
    lua_pushnumber(L, sum);
    return 1;
}

// Whether `number` should replace `best` as the smallest (`Max` false) or largest number so far
template<bool Max>
static bool better(double number, double best)
{
    return Max ? number > best : number < best;
}

// The smallest (`Max` false) or largest of `result` and the `n` numbers from `numbers`, setting `*sawnan` when one is
// NaN. It keeps kLanes running results so the compiler can use vector registers.
template<bool Max>
static double extremumnumbers(const double* numbers, uint32_t n, double result, bool* sawnan)
{
    double lanes[kLanes];
    bool nans[kLanes] = {};
    for (uint32_t lane = 0; lane < kLanes; lane++)
        lanes[lane] = result;

    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes)
    {
        for (uint32_t lane = 0; lane < kLanes; lane++)
        {
            double number = numbers[i + lane];
            nans[lane] |= number != number;
            lanes[lane] = better<Max>(number, lanes[lane]) ? number : lanes[lane];
        }
    }

    for (; i < n; i++)
    {
        *sawnan |= numbers[i] != numbers[i];
        result = better<Max>(numbers[i], result) ? numbers[i] : result;
    }

    for (uint32_t lane = 0; lane < kLanes; lane++)
    {
        *sawnan |= nans[lane];
        result = better<Max>(lanes[lane], result) ? lanes[lane] : result;
    }
    return result;
}

// Pushes the componentwise smallest (`Max` false) or largest of the vectors from `first` to `last`, which aren't empty.
// A component is NaN when any vector's is, as for numbers.
template<bool Max>
static void pushvectorextremum(lua_State* L, LuauStorage* storage, int first, int last)
{
    const LUA_VECTOR_TYPE* start = slotvector(storage, luaR_storageslot(storage, uint32_t(first - 1)));
    LUA_VECTOR_TYPE result[LUA_VECTOR_SIZE];
    bool sawnan[LUA_VECTOR_SIZE] = {};
    for (int c = 0; c < LUA_VECTOR_SIZE; c++)
        result[c] = start[c];

    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t run, uint32_t n)
        {
            const TValue* slots = reinterpret_cast<const TValue*>(luaR_slotaddress(storage, run));
            for (uint32_t i = 0; i < n; i++)
            {
                const LUA_VECTOR_TYPE* v = vvalue(&slots[i]);
                for (int c = 0; c < LUA_VECTOR_SIZE; c++)
                {
                    LUA_VECTOR_TYPE component = v[c];
                    sawnan[c] |= component != component;
                    bool replaces = Max ? component > result[c] : component < result[c];
                    result[c] = replaces ? component : result[c];
                }
            }
        }
    );

    double components[LUA_VECTOR_SIZE];
    for (int c = 0; c < LUA_VECTOR_SIZE; c++)
        components[c] = sawnan[c] ? NAN : double(result[c]);
    pushvectorof(L, components);
}

// `v:min(i, j)` with `Max` false, `v:max(i, j)` with it true: the smallest or largest entry from position `i` (1) to `j`
// (the last) of a container of numbers. Any NaN among them makes the result NaN. Raises when there are none.
template<bool Max>
static int containerextremum(lua_State* L, Object* container)
{
    bool integers = holdssizedintegers(luaR_storage(container));
    LuauStorage* storage = integers ? luaR_storage(container) : numberstorage(L, container);
    int first, last;
    checkrange(L, 2, int(countof(container)), &first, &last);
    if (last < first)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidstate(L, functionname, countof(container) == 0 ? "it's empty" : "the range is empty");
    }
    if (holdsvectors(storage))
    {
        pushvectorextremum<Max>(L, storage, first, last);
        return 1;
    }

    if (integers)
    {
        pushintegerextremum<Max>(L, storage, first, last);
        return 1;
    }

    double result = slotpayloads<double>(storage, luaR_storageslot(storage, uint32_t(first - 1)))[0];
    bool sawnan = false;
    eachrun(
        storage,
        uint32_t(first),
        uint32_t(last),
        [&](uint32_t start, uint32_t n)
        {
            result = extremumnumbers<Max>(slotpayloads<double>(storage, start), n, result, &sawnan);
        }
    );
    lua_pushnumber(L, sawnan ? NAN : result);
    return 1;
}

// `v:fill(value, i, j)`: sets the entries from position `i` (1) to `j` (the last) to `value`
static int containerfill(lua_State* L, Object* container)
{
    luaL_checkany(L, 2);
    int first, last;
    checkrange(L, 3, int(countof(container)), &first, &last);
    if (last < first)
        return 0;

    checkelement(L, container, luaR_storage(container), L->base + 1);
    LuauStorage* storage = ownstorage(L, container);
    for (uint32_t offset = uint32_t(first - 1); offset < uint32_t(last); offset++)
        storeentry(L, container, storage, luaR_storageslot(storage, offset), L->base + 1);
    return 0;
}

// `v:resize(size, fill)`: drops the entries past `size`, or adds copies of `fill` after the last entry until there are
// `size` of them. Growing needs `fill`, since nil can't be an entry.
static int containerresize(lua_State* L, Object* container)
{
    char functionname[96];
    runningfunction(L, functionname, sizeof(functionname));
    uint32_t size = checksize(L, 2, functionname);
    uint32_t count = countof(container);
    if (size <= count)
    {
        if (size < count)
            ownstorage(L, container)->count = size;
        return 0;
    }

    if (lua_isnoneornil(L, 3))
        raiseinvalidvalue(L, functionname, "fill", "a value when growing", luaO_nilobject, NULL);

    storageforone(L, container, 3);
    LuauStorage* storage = reservestorage(L, container, size);
    for (uint32_t offset = storage->count; offset < size; offset++)
        storeentry(L, container, storage, luaR_storageslot(storage, offset), L->base + 2);
    storage->count = size;
    return 0;
}

// `v:shrink()`: gives back the memory a container holds past what its entries need
static int containershrink(lua_State* L, Object* container)
{
    shrinkstorage(L, container);
    return 0;
}

// `v:clone()`: a new container of the same class and element type holding the same entries
static int containerclone(lua_State* L, Object* container)
{
    lua_settop(L, 1);
    pushcopy(L, container, 0, countof(container));
    return 1;
}

// `v:table()`: a new table holding the entries in order
static int containertable(lua_State* L, Object* container)
{
    uint32_t count = countof(container);
    lua_createtable(L, int(count), 0);
    LuauStorage* storage = luaR_storage(container);
    for (uint32_t offset = 0; offset < count; offset++)
    {
        pushentry(L, storage, offset);
        lua_rawseti(L, -2, int(offset + 1));
    }
    return 1;
}

// `v:unpack(i, j)`, like `table.unpack`: the entries from position `i` (1) to `j` (the last) as separate values
static int containerunpack(lua_State* L, Object* container)
{
    int first, last;
    checkrange(L, 2, int(countof(container)), &first, &last);
    int n = last - first + 1;
    if (n <= 0)
        return 0;
    if (!lua_checkstack(L, n))
        luaG_raisetoolarge(L, LUWU_ERRORAT_CALLER, n, luaG_errortext(L, "too many results to unpack"));

    LuauStorage* storage = luaR_storage(container);
    for (int position = first; position <= last; position++)
        pushentry(L, storage, uint32_t(position - 1));
    return n;
}

// `v:dedupe()`: removes every entry equal to an earlier one and keeps the order of the rest. Entries compare as table
// keys do, without `__eq`, so every NaN, every vector with a NaN component and every tag with a NaN payload stays.
static int containerdedupe(lua_State* L, Object* container)
{
    uint32_t count = countof(container);
    if (count < 2)
        return 0;

    LuauStorage* storage = ownstorage(L, container);
    lua_createtable(L, 0, int(count));
    uint32_t kept = 0;
    for (uint32_t offset = 0; offset < count; offset++)
    {
        TValue entry;
        luaR_storageread(storage, offset, &entry);
        bool isnan = (ttisnumber(&entry) && luai_numisnan(nvalue(&entry))) || (ttisvector(&entry) && luai_vecisnan(vvalue(&entry)));
        bool unequal = isnan || (ttistag(&entry) && luaY_hasnan(&entry));
        if (!unequal)
        {
            luaA_pushvalue(L, &entry);
            lua_pushvalue(L, -1);
            lua_rawget(L, -3);
            bool seen = !lua_isnil(L, -1);
            lua_pop(L, 1);
            if (seen)
            {
                lua_pop(L, 1);
                continue;
            }
            lua_pushboolean(L, 1);
            lua_rawset(L, -3);
        }

        moveentries(storage, offset, kept, 1);
        kept++;
    }
    storage->count = kept;
    lua_pop(L, 1);
    return 0;
}

// `v:swap(a, b)`: exchanges the entries at positions `a` and `b`
static int containerswap(lua_State* L, Object* container)
{
    uint32_t count = countof(container);
    uint32_t a = checkposition(L, 2, count);
    uint32_t b = checkposition(L, 3, count);
    LuauStorage* storage = ownstorage(L, container);
    TValue first, second;
    luaR_storageread(storage, a - 1, &first);
    luaR_storageread(storage, b - 1, &second);
    luaR_storagewrite(storage, luaR_storageslot(storage, a - 1), &second);
    luaR_storagewrite(storage, luaR_storageslot(storage, b - 1), &first);
    return 0;
}

// `v:swapremove(position)`: removes and returns the entry at `position` and moves the last entry into its place. Unlike
// `remove`, it takes the same time at any position, but it doesn't keep the order.
static int containerswapremove(lua_State* L, Object* container)
{
    uint32_t position = checkposition(L, 2, countof(container));
    LuauStorage* storage = ownstorage(L, container);
    pushentry(L, storage, position - 1);
    moveentries(storage, storage->count - 1, position - 1, 1);
    storage->count--;
    return 1;
}

static int containerfront(lua_State* L, Object* container)
{
    return pushentryat(L, container, 1);
}

static int containerback(lua_State* L, Object* container)
{
    return pushentryat(L, container, countof(container));
}

// `Vec.from(items, t)` and `VecDeque.from(items, t)`: a new container holding the values of a list or the entries of a
// container. Its element type is `t` (see `of`), or the first value's type without one. Luwu Integers (rfcs/integers.md):
// a string or a buffer gives a container of its bytes as `u8` integers in one pass, so `t` can only be `integer.u8`.
// `from(list, mode)` with an integer mode: a whole number in the mode's range is taken as an integer of `mode`, so a list
// of plain numbers names its mode once instead of each number carrying a suffix
static int integersfrom(lua_State* L, Class* containerclass, GivenType type)
{
    IntegerMode mode = IntegerMode(type.elementenum);
    int count = lua_objlen(L, 1);
    Object* container = pushnewcontainer(L, containerclass);
    LuauStorage* storage = newtypedstorage(L, container, type, uint32_t(count));
    NewEntries entries = {1, ENTRIES_LIST, count};
    for (int i = 0; i < count; i++)
    {
        TValue entry;
        newentry(L, entries, i, &entry);
        if (ttisnumber(&entry))
        {
            double n = nvalue(&entry);
            bool whole = n == n && !isinf(n) && n == floor(n);
            if (!whole || luaZ_fromnumber(L, &entry, n, mode) != IntegerConversion_Ok)
                luaG_raiseexpected(
                    L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDVALUE, "the item", "a whole number in the type's range", &entry,
                    luaG_errortext(
                        L, "%s.from: item %d, %.14g, isn't a whole number in the %s range", getstr(containerclass->name), i + 1, n, luaZ_modename(mode)
                    )
                );
        }
        checkelement(L, container, storage, &entry);
        storeentry(L, container, storage, luaR_storageslot(storage, storage->count), &entry);
        storage->count++;
    }
    return 1;
}

template<LuwuBuiltinClass Kind>
static int containerfrom(lua_State* L)
{
    Class* containerclass = builtinclass(L, Kind);
    bool typed = !lua_isnoneornil(L, 2);
    GivenType type = typed ? checkgiventype(L, 2, containerclass, "from") : GivenType{};

    readyargument(L, 1);
    const TValue* items = L->base;
    bool iscontainer = ttisobject(items) && (objectvalue(items)->storagekind & LUAR_STORAGE_CONTAINER) != 0;
    if (typed && type.tag == LUAR_STORAGE_INTEGER && lua_istable(L, 1))
        return integersfrom(L, containerclass, type);
    if (lua_istable(L, 1) || iscontainer)
    {
        Object* container = pushnewcontainer(L, containerclass);
        NewEntries entries = listentries(L, container, "from", 1);
        if (typed)
            newtypedstorage(L, container, type, uint32_t(entries.count));
        addback(L, container, entries);
        return 1;
    }

    size_t len = 0;
    const char* bytes = NULL;
    if (lua_type(L, 1) == LUA_TSTRING)
        bytes = lua_tolstring(L, 1, &len);
    else if (lua_isbuffer(L, 1))
        bytes = (const char*)lua_tobuffer(L, 1, &len);
    else
        luaL_typeerrorL(L, 1, "table, container, string or buffer");

    bool givesbytes = !typed || (type.tag == LUAR_STORAGE_INTEGER && type.elementenum == IntegerMode_U8);
    if (!givesbytes)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDVALUE, "type", "integer.u8", L->base + 1,
            luaG_errortext(L, "%s.from: a string or buffer gives u8 integers, so its type can only be integer.u8", getstr(containerclass->name))
        );

    Object* container = pushnewcontainer(L, containerclass);
    // an empty string still gives a container of u8 integers
    if (len == 0)
    {
        newtypedstorage(L, container, {LUAR_STORAGE_INTEGER, NULL, uint8_t(IntegerMode_U8)}, 0);
        return 1;
    }

    // The first byte fixes the element type to `u8`, whose slots are bytes. A new block's entries start at slot 0.
    TValue first;
    luaZ_setint(&first, uint8_t(bytes[0]), IntegerMode_U8);
    newstorage(L, container, &first);
    LuauStorage* storage = reservestorage(L, container, uint32_t(len));
    LUAU_ASSERT(storage->slotshift == 0 && storage->head == 0);
    memcpy(storage->items, bytes, len);
    storage->count = uint32_t(len);
    return 1;
}

// A method of a `Kind` container that `Method` implements for both: checks `self` and runs it
static Object* checkdeque(lua_State* L, const char* method);

template<LuwuBuiltinClass Kind, int (*Method)(lua_State*, Object*)>
static int containermethod(lua_State* L)
{
    if (Kind == LUWU_BUILTIN_VECDEQUE)
        return Method(L, checkdeque(L, runningname(L)));
    return Method(L, luaR_checknativeself(L, builtinclass(L, Kind), runningname(L)));
}

// Groups: what `v:groups(n)` gives, a loop over a container's entries `n` at a time. Each step gives the position of the
// group's first entry and then its entries. A container that doesn't split into whole groups raises when the loop
// starts, unless `v:groups(n, true)` asked for the last group to be filled with nil. luaR_collectionprep loops over it
// without a call.
//
// The class is an implementation detail of `groups()` until loops are values (`loop`): the collections library doesn't
// export it, nothing can construct it, `typeof` gives "object" for it and it's opaque (class.fields raises).

static Object* checkgroups(lua_State* L, const char* method)
{
    return luaR_checknativeself(L, builtinclass(L, LUWU_BUILTIN_GROUPS), method);
}

// Calling the class (which `class.of(v:groups(2))` gives) raises: only `groups()` makes a Groups
static int groupsinit(lua_State* L)
{
    luaG_raiseabout(
        L, LUWU_ERRORAT_NEARESTLUA, LUWU_BUILTIN_ERR_UNSUPPORTED, NULL,
        luaG_errortext(L, "Use 'v:groups(n)' to loop over a Vec or VecDeque n entries at a time; this class can't be constructed")
    );
}

// `v:groups(n, fill)`: `n` is a whole number from 1 on. With `fill`, a last group the container can't fill gets nil for
// its missing entries; without it, the loop raises.
static int containergroups(lua_State* L, Object* container)
{
    double size = luaL_checknumber(L, 2);
    if (size != floor(size) || size < 1 || size > double(kMaxEntries))
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "size", size, 1, double(kMaxEntries));
    }
    TValue fill;
    setbvalue(&fill, lua_toboolean(L, 3));

    luaC_checkGC(L);
    luaC_threadbarrier(L);
    luaD_checkstack(L, 1);
    Object* groups = luaR_newobject(L, builtinclass(L, LUWU_BUILTIN_GROUPS));
    setobjectvalue(L, L->top, groups);
    L->top++;

    setfield(L, groups, kGroupsContainer, L->base);
    setfield(L, groups, kGroupsSize, L->base + 1);
    setfield(L, groups, kGroupsFill, &fill);
    return 1;
}

// The iterator `__iter` returns: given the position of the last group's first entry, the next group. It raises or fills
// a last group the container can't fill as a loop does (groupsnextstep).
static int groupsnext(lua_State* L)
{
    Object* groups = checkgroups(L, "next");
    const TValue* fields = luaR_members(groups);
    Object* container = objectvalue(&fields[kGroupsContainer]);
    uint32_t size = uint32_t(nvalue(&fields[kGroupsSize]));
    bool fill = !l_isfalse(&fields[kGroupsFill]);
    uint32_t count = countof(container);
    double position = lua_isnoneornil(L, 2) ? 0 : luaL_checknumber(L, 2);

    // the loop passes back a whole position from 1 to the count, and any other number ends it
    bool known = position == 0 || (position == floor(position) && position >= 1 && position <= double(count));
    if (!known)
        return 0;

    uint32_t visited = position == 0 ? 0 : uint32_t(position) - 1 + size;
    if (visited >= count)
        return 0;

    uint32_t left = count - visited;
    if (left < size && !fill)
    {
        char functionname[96];
        snprintf(functionname, sizeof(functionname), "%s:groups", getstr(container->lclass->name));
        raiseinvalidstate(L, functionname, "the container's last group can't be filled");
    }

    lua_settop(L, 2);
    luaL_checkstack(L, int(size) + 1, "groups");
    lua_pushnumber(L, double(visited + 1));
    for (uint32_t i = 0; i < size; i++)
    {
        if (i < left)
            pushentry(L, luaR_storage(container), visited + i);
        else
            lua_pushnil(L);
    }
    return int(size) + 1;
}

static int groupsiter(lua_State* L)
{
    checkgroups(L, "__iter");
    lua_pushcfunction(L, groupsnext, "next");
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

static const luaR_NativeMember kGroupsMembers[] = {
    {"container", NULL, kPrivateField},
    {"size", NULL, kPrivateField},
    {"fill", NULL, kPrivateField},
    {"__iter", groupsiter, 0},
};

// VecDeque: a double-ended queue on a ring. Pushing at the front moves the head back one slot.

// The VecDeque `self` of `method`: a VecDeque, or an object of a class luaR_newdequeclass built, whose entries this builds
// when it hasn't yet
static Object* checkdeque(lua_State* L, const char* method)
{
    bool dequeclass = L->top > L->base && ttisobject(L->base) && objectvalue(L->base)->lclass->fill;
    if (!dequeclass)
        return luaR_checknativeself(L, builtinclass(L, LUWU_BUILTIN_VECDEQUE), method);

    Object* dq = objectvalue(L->base);
    luaR_readycontainer(L, dq);
    return dq;
}

static int vecdequepushback(lua_State* L)
{
    Object* dq = checkdeque(L, "pushback");
    luaL_checkany(L, 2);
    addback(L, dq, argumententries(L, 2));
    return 0;
}

static int vecdequepushfront(lua_State* L)
{
    Object* dq = checkdeque(L, "pushfront");
    luaL_checkany(L, 2);
    addfront(L, dq, argumententries(L, 2));
    return 0;
}

// `dq:prepend(items)`: the entries of `items`, a VecDeque, go before the first entry in their order. A VecDeque of `u8`
// integers also takes a buffer's bytes.
static int vecdequeprepend(lua_State* L)
{
    Object* dq = checkdeque(L, "prepend");
    if (addbufferbytes(L, dq, 2, true))
        return 0;
    addfront(L, dq, sameclassentries(L, dq, 2));
    return 0;
}

static int vecdequepopback(lua_State* L)
{
    return popback(L, checkdeque(L, "popback"));
}

static int vecdequepopfront(lua_State* L)
{
    Object* dq = checkdeque(L, "popfront");
    LuauStorage* storage = luaR_storage(dq);
    if (!storage || storage->count == 0)
    {
        lua_pushnil(L);
        return 1;
    }

    pushentry(L, storage, 0);
    storage->head = (storage->head + 1) & (storage->capacity - 1);
    storage->count--;
    return 1;
}

static int vecdequeat(lua_State* L)
{
    return pushentryorraise(L, checkdeque(L, "at"));
}

static int vecdequeget(lua_State* L)
{
    Object* dq = checkdeque(L, "get");
    return pushentryat(L, dq, luaL_checknumber(L, 2));
}

static int vecdequeset(lua_State* L)
{
    Object* dq = checkdeque(L, "set");
    luaL_checkany(L, 3);
    uint32_t position = checkposition(L, 2, countof(dq));
    checkelement(L, dq, luaR_storage(dq), L->base + 2);
    LuauStorage* storage = ownstorage(L, dq);
    storeentry(L, dq, storage, luaR_storageslot(storage, position - 1), L->base + 2);
    return 0;
}

static int vecdequeclear(lua_State* L)
{
    clearstorage(L, checkdeque(L, "clear"));
    return 0;
}

static int vecdequelen(lua_State* L)
{
    lua_pushnumber(L, countof(checkdeque(L, "__len")));
    return 1;
}

static int vecdequenext(lua_State* L)
{
    return containernext(L, checkdeque(L, "__iter"));
}

static int vecdequeiter(lua_State* L)
{
    checkdeque(L, "__iter");
    lua_pushcfunction(L, vecdequenext, "next");
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

static int vecdequeinit(lua_State* L)
{
    Object* dq = objectvalue(L->base);
    initstorage(L, dq, LUAR_STORAGE_RING);
    addback(L, dq, argumententries(L, 2));
    return 0;
}

static int vecdequetostring(lua_State* L)
{
    Object* dq = checkdeque(L, "__tostring");
    return containertostring(L, dq, countof(dq), vecdequeget);
}

static int vecdequeconcat(lua_State* L)
{
    return containerconcat(L, checkdeque(L, "concat"));
}

static int vecdequebuffer(lua_State* L)
{
    return containerbuffer(L, checkdeque(L, "buffer"));
}

static int vecdequesub(lua_State* L)
{
    return containersub(L, checkdeque(L, "sub"));
}

static int vecdequegroups(lua_State* L)
{
    return containergroups(L, checkdeque(L, "groups"));
}

static int vecdequeinsert(lua_State* L)
{
    return containerinsert(L, checkdeque(L, "insert"));
}

static int vecdequeremove(lua_State* L)
{
    return containerremove(L, checkdeque(L, "remove"));
}

static int vecdequedrain(lua_State* L)
{
    return containerdrain(L, checkdeque(L, "drain"));
}

static int vecdequesort(lua_State* L)
{
    return containersort(L, checkdeque(L, "sort"));
}

static int vecdequefind(lua_State* L)
{
    return containerfind(L, checkdeque(L, "find"));
}

static int vecdequebytes(lua_State* L)
{
    return bytestostring(L, checkdeque(L, "tostring"));
}

// VecDeque's fast methods (luaR_FastMethod) handle the common case and leave the rest to the C methods: a first or
// mistyped value, growing, a missing argument and a position that isn't a number.

static int vecdequepushbackfast(lua_State* L, Object* dq, StkId res, StkId args, int nargs)
{
    if (!fitsonemore(L, dq, args, nargs))
        return -1;

    LuauStorage* storage = luaR_storage(dq);
    storeentry(L, dq, storage, luaR_storageslot(storage, storage->count), args);
    storage->count++;
    return 0;
}

static int vecdequepushfrontfast(lua_State* L, Object* dq, StkId res, StkId args, int nargs)
{
    if (!fitsonemore(L, dq, args, nargs))
        return -1;

    LuauStorage* storage = luaR_storage(dq);
    storage->head = (storage->head - 1) & (storage->capacity - 1);
    storeentry(L, dq, storage, luaR_storageslot(storage, 0), args);
    storage->count++;
    return 0;
}

// `popback` of a Vec or VecDeque
static int popbackfast(lua_State* L, Object* container, StkId res, StkId args, int nargs)
{
    LuauStorage* storage = luaR_storage(container);
    if (!storage || storage->count == 0)
    {
        setnilvalue(res);
        return 1;
    }

    luaR_storageread(storage, storage->count - 1, res);
    storage->count--;
    return 1;
}

static int vecdequepopfrontfast(lua_State* L, Object* dq, StkId res, StkId args, int nargs)
{
    LuauStorage* storage = luaR_storage(dq);
    if (!storage || storage->count == 0)
    {
        setnilvalue(res);
        return 1;
    }

    luaR_storageread(storage, 0, res);
    storage->head = (storage->head + 1) & (storage->capacity - 1);
    storage->count--;
    return 1;
}

static int containerfrontfast(lua_State* L, Object* container, StkId res, StkId args, int nargs)
{
    return entryatfast(L, container, 1, res);
}

static int containerbackfast(lua_State* L, Object* container, StkId res, StkId args, int nargs)
{
    return entryatfast(L, container, countof(container), res);
}

// `at` leaves a position out of range to the C method, which raises
static int containeratfast(lua_State* L, Object* container, StkId res, StkId args, int nargs)
{
    bool inrange = nargs >= 1 && ttisnumber(args) && isposition(nvalue(args), countof(container));
    if (!inrange)
        return -1;
    return entryatfast(L, container, nvalue(args), res);
}

static int containergetfast(lua_State* L, Object* container, StkId res, StkId args, int nargs)
{
    if (nargs < 1 || !ttisnumber(args))
        return -1;
    return entryatfast(L, container, nvalue(args), res);
}

static int containersetfast(lua_State* L, Object* container, StkId res, StkId args, int nargs)
{
    if (!fitsset(L, container, args, nargs))
        return -1;

    LuauStorage* storage = luaR_storage(container);
    storeentry(L, container, storage, luaR_storageslot(storage, uint32_t(nvalue(args)) - 1), args + 1);
    return 0;
}

static const luaR_NativeMember kVecDequeMembers[] = {
    {"storage", NULL, kPrivateField},
    {"type", NULL, LBC_CLASSMEMBER_CONST},
    {"pushfront", vecdequepushfront, 0, vecdequepushfrontfast},
    {"pushback", vecdequepushback, 0, vecdequepushbackfast},
    {"extend", containermethod<LUWU_BUILTIN_VECDEQUE, containerextend>, 0},
    {"prepend", vecdequeprepend, 0},
    {"popfront", vecdequepopfront, 0, vecdequepopfrontfast},
    {"popback", vecdequepopback, 0, popbackfast},
    {"at", vecdequeat, 0, containeratfast},
    {"get", vecdequeget, 0, containergetfast},
    {"set", vecdequeset, 0, containersetfast},
    {"clear", vecdequeclear, 0},
    {"__len", vecdequelen, 0},
    {"__iter", vecdequeiter, 0},
    {"__tostring", vecdequetostring, 0},
    {"concat", vecdequeconcat, 0},
    {"buffer", vecdequebuffer, 0},
    {"sub", vecdequesub, 0},
    {"find", vecdequefind, 0},
    {"insert", vecdequeinsert, 0},
    {"remove", vecdequeremove, 0},
    {"groups", vecdequegroups, 0},
    {"drain", vecdequedrain, 0},
    {"sort", vecdequesort, 0},
    // Luwu Integers (rfcs/integers.md)
    {"tostring", vecdequebytes, 0},
    {"front", containermethod<LUWU_BUILTIN_VECDEQUE, containerfront>, 0, containerfrontfast},
    {"back", containermethod<LUWU_BUILTIN_VECDEQUE, containerback>, 0, containerbackfast},
    {"sum", containermethod<LUWU_BUILTIN_VECDEQUE, containersum>, 0},
    {"min", containermethod<LUWU_BUILTIN_VECDEQUE, containerextremum<false>>, 0},
    {"max", containermethod<LUWU_BUILTIN_VECDEQUE, containerextremum<true>>, 0},
    {"count", containermethod<LUWU_BUILTIN_VECDEQUE, containercount>, 0},
    {"contains", containermethod<LUWU_BUILTIN_VECDEQUE, containercontains>, 0},
    {"fill", containermethod<LUWU_BUILTIN_VECDEQUE, containerfill>, 0},
    {"resize", containermethod<LUWU_BUILTIN_VECDEQUE, containerresize>, 0},
    {"clone", containermethod<LUWU_BUILTIN_VECDEQUE, containerclone>, 0},
    {"shrink", containermethod<LUWU_BUILTIN_VECDEQUE, containershrink>, 0},
    {"table", containermethod<LUWU_BUILTIN_VECDEQUE, containertable>, 0},
    {"unpack", containermethod<LUWU_BUILTIN_VECDEQUE, containerunpack>, 0},
    {"dedupe", containermethod<LUWU_BUILTIN_VECDEQUE, containerdedupe>, 0},
    {"swap", containermethod<LUWU_BUILTIN_VECDEQUE, containerswap>, 0},
    {"swapremove", containermethod<LUWU_BUILTIN_VECDEQUE, containerswapremove>, 0},
    {"splice", containermethod<LUWU_BUILTIN_VECDEQUE, containersplice>, 0},
    {"absorb", containermethod<LUWU_BUILTIN_VECDEQUE, containerabsorb>, 0},
    {"startswith", containermethod<LUWU_BUILTIN_VECDEQUE, containerstartswith>, 0},
    {"endswith", containermethod<LUWU_BUILTIN_VECDEQUE, containerendswith>, 0},
    {"equals", containermethod<LUWU_BUILTIN_VECDEQUE, containerequals>, 0},
    {"of", containerof<LUWU_BUILTIN_VECDEQUE>, LBC_CLASSMEMBER_ONVALUE},
    {"presized", containerpresized<LUWU_BUILTIN_VECDEQUE>, LBC_CLASSMEMBER_ONVALUE},
    // Luwu Integers (rfcs/integers.md)
    {"from", containerfrom<LUWU_BUILTIN_VECDEQUE>, LBC_CLASSMEMBER_ONVALUE},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

// Vec: a growable array. Its head stays 0, so position `p` is slot `p - 1`.

static Object* checkvec(lua_State* L, const char* method)
{
    return luaR_checknativeself(L, builtinclass(L, LUWU_BUILTIN_VEC), method);
}

static int vecpush(lua_State* L)
{
    Object* vec = checkvec(L, "push");
    luaL_checkany(L, 2);
    addback(L, vec, argumententries(L, 2));
    return 0;
}

static int vecpop(lua_State* L)
{
    return popback(L, checkvec(L, "pop"));
}

static int vecat(lua_State* L)
{
    return pushentryorraise(L, checkvec(L, "at"));
}

static int vecget(lua_State* L)
{
    Object* vec = checkvec(L, "get");
    return pushentryat(L, vec, luaL_checknumber(L, 2));
}

static int vecset(lua_State* L)
{
    Object* vec = checkvec(L, "set");
    luaL_checkany(L, 3);
    uint32_t position = checkposition(L, 2, countof(vec));
    checkelement(L, vec, luaR_storage(vec), L->base + 2);
    LuauStorage* storage = ownstorage(L, vec);
    storeentry(L, vec, storage, position - 1, L->base + 2);
    return 0;
}

static int vecinsert(lua_State* L)
{
    return containerinsert(L, checkvec(L, "insert"));
}

static int vecremove(lua_State* L)
{
    return containerremove(L, checkvec(L, "remove"));
}

static int vecdrain(lua_State* L)
{
    return containerdrain(L, checkvec(L, "drain"));
}

static int vecsort(lua_State* L)
{
    return containersort(L, checkvec(L, "sort"));
}

static int vecclear(lua_State* L)
{
    clearstorage(L, checkvec(L, "clear"));
    return 0;
}

static int veclen(lua_State* L)
{
    lua_pushnumber(L, countof(checkvec(L, "__len")));
    return 1;
}

static int vecnext(lua_State* L)
{
    return containernext(L, checkvec(L, "__iter"));
}

static int veciter(lua_State* L)
{
    checkvec(L, "__iter");
    lua_pushcfunction(L, vecnext, "next");
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

static int vecinit(lua_State* L)
{
    Object* vec = objectvalue(L->base);
    initstorage(L, vec, LUAR_STORAGE_VEC);
    addback(L, vec, argumententries(L, 2));
    return 0;
}

static int vectostring(lua_State* L)
{
    Object* vec = checkvec(L, "__tostring");
    return containertostring(L, vec, countof(vec), vecget);
}

static int vecconcat(lua_State* L)
{
    return containerconcat(L, checkvec(L, "concat"));
}

static int vecbuffer(lua_State* L)
{
    return containerbuffer(L, checkvec(L, "buffer"));
}

static int vecsub(lua_State* L)
{
    return containersub(L, checkvec(L, "sub"));
}

static int vecgroups(lua_State* L)
{
    return containergroups(L, checkvec(L, "groups"));
}

static int vecfind(lua_State* L)
{
    return containerfind(L, checkvec(L, "find"));
}

static int vecbytes(lua_State* L)
{
    return bytestostring(L, checkvec(L, "tostring"));
}

// Vec's fast methods (luaR_FastMethod) handle the common case and leave the rest to the C methods: a first or mistyped
// value, growing, a missing argument and a position that isn't a number.

// `v:push(...)` without a frame when every value has the Vec's type and fits in the block
static int vecpushfast(lua_State* L, Object* vec, StkId res, StkId args, int nargs)
{
    if (nargs == 1)
    {
        if (!fitsonemore(L, vec, args, nargs))
            return -1;

        LuauStorage* storage = luaR_storage(vec);
        storeentry(L, vec, storage, storage->count, args);
        storage->count++;
        return 0;
    }

    LuauStorage* storage = luaR_storage(vec);
    if (nargs < 1 || !storage || storage->views != 0 || uint32_t(nargs) > storage->capacity - storage->count)
        return -1;
    for (int i = 0; i < nargs; i++)
    {
        if (!fitselement(L, storage, args + i))
            return -1;
    }

    for (int i = 0; i < nargs; i++)
        storeentry(L, vec, storage, storage->count + uint32_t(i), args + i);
    storage->count += uint32_t(nargs);
    return 0;
}

static const luaR_NativeMember kVecMembers[] = {
    {"storage", NULL, kPrivateField},
    {"type", NULL, LBC_CLASSMEMBER_CONST},
    {"push", vecpush, 0, vecpushfast},
    {"extend", containermethod<LUWU_BUILTIN_VEC, containerextend>, 0},
    {"pop", vecpop, 0, popbackfast},
    {"at", vecat, 0, containeratfast},
    {"get", vecget, 0, containergetfast},
    {"set", vecset, 0, containersetfast},
    {"insert", vecinsert, 0},
    {"remove", vecremove, 0},
    {"clear", vecclear, 0},
    {"__len", veclen, 0},
    {"__iter", veciter, 0},
    {"__tostring", vectostring, 0},
    {"concat", vecconcat, 0},
    {"buffer", vecbuffer, 0},
    {"sub", vecsub, 0},
    {"find", vecfind, 0},
    {"drain", vecdrain, 0},
    {"sort", vecsort, 0},
    {"groups", vecgroups, 0},
    // Luwu Integers (rfcs/integers.md)
    {"tostring", vecbytes, 0},
    {"front", containermethod<LUWU_BUILTIN_VEC, containerfront>, 0, containerfrontfast},
    {"back", containermethod<LUWU_BUILTIN_VEC, containerback>, 0, containerbackfast},
    {"sum", containermethod<LUWU_BUILTIN_VEC, containersum>, 0},
    {"min", containermethod<LUWU_BUILTIN_VEC, containerextremum<false>>, 0},
    {"max", containermethod<LUWU_BUILTIN_VEC, containerextremum<true>>, 0},
    {"count", containermethod<LUWU_BUILTIN_VEC, containercount>, 0},
    {"contains", containermethod<LUWU_BUILTIN_VEC, containercontains>, 0},
    {"fill", containermethod<LUWU_BUILTIN_VEC, containerfill>, 0},
    {"resize", containermethod<LUWU_BUILTIN_VEC, containerresize>, 0},
    {"clone", containermethod<LUWU_BUILTIN_VEC, containerclone>, 0},
    {"shrink", containermethod<LUWU_BUILTIN_VEC, containershrink>, 0},
    {"table", containermethod<LUWU_BUILTIN_VEC, containertable>, 0},
    {"unpack", containermethod<LUWU_BUILTIN_VEC, containerunpack>, 0},
    {"dedupe", containermethod<LUWU_BUILTIN_VEC, containerdedupe>, 0},
    {"swap", containermethod<LUWU_BUILTIN_VEC, containerswap>, 0},
    {"swapremove", containermethod<LUWU_BUILTIN_VEC, containerswapremove>, 0},
    {"splice", containermethod<LUWU_BUILTIN_VEC, containersplice>, 0},
    {"absorb", containermethod<LUWU_BUILTIN_VEC, containerabsorb>, 0},
    {"startswith", containermethod<LUWU_BUILTIN_VEC, containerstartswith>, 0},
    {"endswith", containermethod<LUWU_BUILTIN_VEC, containerendswith>, 0},
    {"equals", containermethod<LUWU_BUILTIN_VEC, containerequals>, 0},
    {"of", containerof<LUWU_BUILTIN_VEC>, LBC_CLASSMEMBER_ONVALUE},
    {"presized", containerpresized<LUWU_BUILTIN_VEC>, LBC_CLASSMEMBER_ONVALUE},
    // Luwu Integers (rfcs/integers.md)
    {"from", containerfrom<LUWU_BUILTIN_VEC>, LBC_CLASSMEMBER_ONVALUE},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

static int textpushfast(lua_State* L, Object* text, StkId res, StkId args, int nargs);

int luaR_collectionfastcall(lua_State* L, int bfid, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    // Luwu Text: `text:push(s)` compiles to the same builtin as `v:push(x)`, so a Text runs its push here too
    if (bfid == LBF_VEC_PUSH && ttisobject(arg0) && objectvalue(arg0)->storagekind == LUAR_STORAGE_TEXT)
        return nresults <= 1 ? textpushfast(L, objectvalue(arg0), res, args, nparams - 1) : -1;

    if (ttisobject(arg0) && objectvalue(arg0)->storagekind == LUAR_STORAGE_MAP)
        return orderedmapfastcall(L, bfid, objectvalue(arg0), res, args, nresults, nparams - 1);

    luaR_FastMethod method = NULL;
    uint8_t kind = LUAR_STORAGE_CONTAINER;
    int results = 1;
    switch (bfid)
    {
    case LBF_VEC_PUSH:
        method = vecpushfast;
        kind = LUAR_STORAGE_VEC;
        results = 0;
        break;
    case LBF_VEC_POP:
        method = popbackfast;
        kind = LUAR_STORAGE_VEC;
        break;
    case LBF_COLLECTION_AT:
        method = containeratfast;
        break;
    case LBF_COLLECTION_GET:
        method = containergetfast;
        break;
    case LBF_COLLECTION_SET:
        method = containersetfast;
        results = 0;
        break;
    case LBF_VECDEQUE_PUSHBACK:
        method = vecdequepushbackfast;
        kind = LUAR_STORAGE_RING;
        results = 0;
        break;
    case LBF_VECDEQUE_PUSHFRONT:
        method = vecdequepushfrontfast;
        kind = LUAR_STORAGE_RING;
        results = 0;
        break;
    case LBF_VECDEQUE_POPBACK:
        method = popbackfast;
        kind = LUAR_STORAGE_RING;
        break;
    case LBF_VECDEQUE_POPFRONT:
        method = vecdequepopfrontfast;
        kind = LUAR_STORAGE_RING;
        break;
    case LBF_COLLECTION_FRONT:
        method = containerfrontfast;
        break;
    case LBF_COLLECTION_BACK:
        method = containerbackfast;
        break;
    default:
        LUAU_ASSERT(!"not a collection method builtin");
        return -1;
    }

    // Only a builtin container's `__init` sets a storage kind, so it proves the receiver's class. A call that wants
    // more results than the method gives goes through the call, which fills them with nil.
    bool hasmethod = ttisobject(arg0) && (objectvalue(arg0)->storagekind & kind) != 0;
    if (!hasmethod || nresults > results)
        return -1;
    return method(L, objectvalue(arg0), res, args, nparams - 1);
}

bool luaR_collectionprep(lua_State* L, StkId ra)
{
    Object* object = objectvalue(ra);
    Class** builtins = L->global->builtinclasses;
    if (object->lclass == builtins[LUWU_BUILTIN_ORDEREDMAP])
    {
        setobj2s(L, ra + 1, ra);
        setnilvalue(ra + 2);
        setbvalue(ra, false);
        ra->extra[0] = 0;
        return true;
    }

    // `v:groups(n)` loops over its container `n` entries at a time, and raises now unless they split into whole groups
    // or the last one is filled with nil
    int group = 1;
    if (object->lclass == builtins[LUWU_BUILTIN_GROUPS])
    {
        const TValue* fields = luaR_members(object);
        group = int(nvalue(&fields[kGroupsSize]));
        bool fill = !l_isfalse(&fields[kGroupsFill]);
        Object* container = objectvalue(&fields[kGroupsContainer]);
        uint32_t count = countof(container);
        if (!fill && count % uint32_t(group) != 0)
        {
            char functionname[96];
            snprintf(functionname, sizeof(functionname), "%s:groups", getstr(container->lclass->name));
            char detail[160];
            snprintf(detail, sizeof(detail), "%u entries don't split into groups of %d; groups(%d, true) fills the last one with nil", count, group, group);
            raiseinvalidstate(L, functionname, detail);
        }
        setobjectvalue(L, ra, container);
        object = container;
        group = fill ? -group : group;
    }

    // A container whose entries aren't built yet loops through its `__iter` the first time: building them can grow the
    // stack, which the loop's registers point into
    bool dequeclass = object->lclass->fill != NULL;
    if (dequeclass && object->storagekind == LUAR_STORAGE_NONE)
        return false;
    if (!dequeclass && object->lclass != builtins[LUWU_BUILTIN_VEC] && object->lclass != builtins[LUWU_BUILTIN_VECDEQUE])
        return false;

    setobj2s(L, ra + 1, ra);
    setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(0)), LU_TAG_ITERATOR);
    setbvalue(ra, true);
    ra->extra[0] = group;
    return true;
}

// Raises the error a loop's step gets when the map lost the key it gave last. The step runs in the loop's Lua frame,
// where nothing can be pushed, so the C iterator raises it from a frame of its own, as when a loop called it.
static l_noret omlostkey(lua_State* L, StkId ra)
{
    Closure* iterator = luaF_newCclosure(L, 0, L->gt);
    iterator->c.f = orderedmapnext;
    iterator->c.debugname = "next";

    // note: like FORGLOOP's call, this writes past top, which the stack always has room for
    setclvalue(L, ra + 3, iterator);
    setobj2s(L, ra + 4, ra + 1);
    setobj2s(L, ra + 5, ra + 2);
    L->top = ra + 6;
    luaD_call(L, ra + 3, 0);
    LUAU_ASSERT(!"orderedmapnext raises for a lost key");
    LUAU_UNREACHABLE();
}

// One step of a `v:groups(n)` loop (`ra`'s extra field is `n`, or `-n` for `v:groups(n, true)`): the position of the
// group's first entry, then its entries. A container that changed during the loop so its last group can't be filled
// raises, unless the loop fills it with nil.
static bool groupsnextstep(lua_State* L, StkId ra, int aux)
{
    Object* container = objectvalue(ra + 1);
    LuauStorage* storage = luaR_storage(container);
    uint32_t visited = uint32_t(reinterpret_cast<uintptr_t>(pvalue(ra + 2)));
    bool fill = ra->extra[0] < 0;
    uint32_t group = uint32_t(fill ? -ra->extra[0] : ra->extra[0]);
    uint32_t count = storage ? storage->count : 0;
    if (visited >= count)
        return false;

    uint32_t left = count - visited;
    if (left < group && !fill)
    {
        char functionname[96];
        snprintf(functionname, sizeof(functionname), "%s:groups", getstr(container->lclass->name));
        raiseinvalidstate(L, functionname, "the container changed during the loop and its last group can't be filled");
    }

    setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(visited + group)), LU_TAG_ITERATOR);
    setnvalue(ra + 3, double(visited + 1));
    int values = aux > 2 ? aux - 1 : 1;
    for (int i = 0; i < values; i++)
    {
        if (uint32_t(i) < group && uint32_t(i) < left)
            luaR_storageread(storage, visited + uint32_t(i), ra + 4 + i);
        else
            setnilvalue(ra + 4 + i);
    }
    return true;
}

bool luaR_collectionnext(lua_State* L, StkId ra, int aux)
{
    if (bvalue(ra))
        return ra->extra[0] == 1 ? luaR_storagenext(L, objectvalue(ra + 1), ra, aux) : groupsnextstep(L, ra, aux);

    Object* map = objectvalue(ra + 1);
    LUAU_ASSERT(map->lclass == builtinclass(L, LUWU_BUILTIN_ORDEREDMAP));

    LuauMapStorage* storage = luaR_mapstorage(map);
    uint32_t slot = kNoSlot;
    if (ttisnil(ra + 2))
    {
        if (omcount(map) > 0)
            slot = omslotat(storage, 1);
    }
    else
    {
        // The last step kept the slot of the previous key in the loop marker's extra field. When the entry there is
        // still that key, nothing moved it and the hash lookup isn't needed.
        uint32_t previous = uint32_t(ra->extra[0]);
        bool moved = !storage || !omslotused(storage, previous) ||
                     !luaO_rawequalObj(&omentry(storage, omorder(storage)[previous])->key, ra + 2);
        if (moved)
        {
            uint32_t id = omidof(map, ra + 2);
            if (id == 0)
                omlostkey(L, ra);
            previous = omslots(storage)[id - 1];
        }
        slot = omslotafter(storage, previous);
    }
    if (slot == kNoSlot)
        return false;

    const LuauMapEntry* entry = omentry(storage, omorder(storage)[slot]);
    setobj2s(L, ra + 3, &entry->key);
    setobj2s(L, ra + 4, &entry->value);
    setobj2s(L, ra + 2, ra + 3);
    ra->extra[0] = int(slot);
    for (int i = 2; i < aux; ++i)
        setnilvalue(ra + 3 + i);
    return true;
}

// The element tag of the host element type `kind` (LUA_VEC*), or -1 for no such type
static int hostkindtag(int kind)
{
    return kind == LUA_VECNUMBER ? LUA_TNUMBER : -1;
}

// The container at stack `idx`, or NULL when the value there isn't a `Vec` or `VecDeque`
static Object* hostcontainer(lua_State* L, int idx)
{
    const TValue* value = luaA_toobject(L, idx);
    bool iscontainer = value && ttisobject(value) && (objectvalue(value)->storagekind & LUAR_STORAGE_CONTAINER) != 0;
    return iscontainer ? objectvalue(value) : NULL;
}

// The block of `container` with room for `capacity` entries in one run from slot 0, for the host to write, or NULL when
// the container holds values of another type than `kind` or `capacity` is more than it can hold. An empty container
// without an element type gets `kind`.
static LuauStorage* hostwritable(lua_State* L, Object* container, int kind, int capacity)
{
    int tag = hostkindtag(kind);
    bool fits = tag >= 0 && capacity >= 0 && uint32_t(capacity) <= kMaxEntries;
    if (!fits)
        return NULL;

    LuauStorage* storage = luaR_storage(container);
    if (!storage)
    {
        GivenType type = {uint8_t(tag), NULL, 0, -1};
        return newtypedstorage(L, container, type, uint32_t(capacity));
    }
    if (storage->elementtag != tag)
        return NULL;

    storage = contiguousstorage(L, container);
    if (storage->head != 0)
    {
        memmove(storage->items, luaR_slotaddress(storage, storage->head), size_t(storage->count) << storage->slotshift);
        storage->head = 0;
    }
    return reservestorage(L, container, uint32_t(capacity));
}

LUA_API void* lua_newvec(lua_State* L, int kind, int capacity)
{
    Class* vecclass = builtinclass(L, LUWU_BUILTIN_VEC);
    bool valid = vecclass && hostkindtag(kind) >= 0 && capacity >= 0 && uint32_t(capacity) <= kMaxEntries;
    if (!valid)
        return NULL;

    Object* vec = pushnewcontainer(L, vecclass);
    return luaR_slotaddress(hostwritable(L, vec, kind, capacity), 0);
}

LUA_API void* lua_vecdata(lua_State* L, int idx, int kind, int capacity, int* count)
{
    Object* container = hostcontainer(L, idx);
    LuauStorage* storage = container ? hostwritable(L, container, kind, capacity) : NULL;
    if (!storage)
        return NULL;

    if (count)
        *count = int(storage->count);
    return luaR_slotaddress(storage, 0);
}

LUA_API void lua_setveccount(lua_State* L, int idx, int count)
{
    Object* container = hostcontainer(L, idx);
    api_check(L, container && count >= 0);
    LuauStorage* storage = luaR_storage(container);
    if (!storage)
    {
        api_check(L, count == 0);
        return;
    }

    // the host wrote a run from slot 0 that lua_newvec or lua_vecdata gave it, with nothing moving the head since
    api_check(L, uint32_t(count) <= storage->capacity && (storage->head == 0 || uint32_t(count) <= storage->count));
    api_check(L, storage->views == 0);
    storage->count = uint32_t(count);
}

LUA_API int lua_vecview(lua_State* L, int idx, int kind, lua_VecView* view)
{
    view->data = NULL;
    view->count = 0;
    view->block = NULL;

    Object* container = hostcontainer(L, idx);
    int tag = hostkindtag(kind);
    if (!container || tag < 0)
        return 0;

    LuauStorage* storage = luaR_storage(container);
    if (!storage)
        return 1;
    if (storage->elementtag != tag)
        return 0;

    // A view is one run of entries. Turning a ring that wraps moves its entries, so it happens before the view shares them.
    if (storage->head + storage->count > storage->capacity)
        storage = contiguousstorage(L, container);
    storage->views++;
    view->data = luaR_slotaddress(storage, storage->head);
    view->count = int(storage->count);
    view->block = storage;
    return 1;
}

LUA_API void lua_releasevecview(lua_State* L, lua_VecView* view)
{
    if (view->block)
        releaseview(L, NULL, 0, view->block);
    view->data = NULL;
    view->count = 0;
    view->block = NULL;
}

// Luwu Text: `collections.Text`, mutable UTF-8 text. A Text owns a block of bytes like a `Vec<u8>`'s
// (LUAR_STORAGE_TEXT). Every change keeps the bytes valid UTF-8. Positions count extended grapheme clusters, what a
// reader sees as one character, like string.textsub and string.textlen.
//
// Text that's all ASCII without a carriage return is "simple": each byte is a cluster, so positions are byte offsets.
// Other text keeps an index of the byte offsets where clusters start, in a buffer, built as far as positions need it. An
// edit keeps the starts before the cluster it touches and drops the rest, and appending keeps them all: only the last
// cluster can grow.

// true while every byte is ASCII and none is a carriage return
static const int kTextSimple = LUAR_TEXT_SIMPLE_MEMBER;
// a buffer of uint32 byte offsets where clusters start, or nil
static const int kTextIndex = LUAR_STORAGE_MEMBER + 2;
// how many offsets at the start of the index are right
static const int kTextIndexed = LUAR_STORAGE_MEMBER + 3;
// the number of clusters, or -1 until the index reaches the end
static const int kTextClusters = LUAR_TEXT_CLUSTERS_MEMBER;

static bool istext(lua_State* L, const TValue* value)
{
    return ttisobject(value) && objectvalue(value)->lclass == builtinclass(L, LUWU_BUILTIN_TEXT);
}

static TValue* textfield(Object* text, int field)
{
    return &luaR_members(text)[field];
}

static bool issimple(Object* text)
{
    return !l_isfalse(textfield(text, kTextSimple));
}

static uint32_t indexed(Object* text)
{
    return uint32_t(nvalue(textfield(text, kTextIndexed)));
}

static void setindexed(Object* text, uint32_t count)
{
    setnvalue(textfield(text, kTextIndexed), double(count));
}

static double knownclusters(Object* text)
{
    return nvalue(textfield(text, kTextClusters));
}

static void setclusters(Object* text, double count)
{
    setnvalue(textfield(text, kTextClusters), count);
}

static uint32_t* indexstarts(Object* text)
{
    const TValue* index = textfield(text, kTextIndex);
    return ttisbuffer(index) ? reinterpret_cast<uint32_t*>(bufvalue(index)->data) : NULL;
}

// The bytes of `text`, which start at slot 0 like a Vec's and are always one run
static const char* textdata(Object* text, uint32_t* size)
{
    LuauStorage* storage = luaR_storage(text);
    *size = storage ? storage->count : 0;
    return storage ? reinterpret_cast<const char*>(storage->items) : "";
}

// Whether `n` bytes of valid UTF-8 are all ASCII with no carriage return
static bool simplebytes(const char* data, size_t n)
{
    return Luau::Unicode::findNonAscii(data, n) == n && !memchr(data, '\r', n);
}

// Whether a string of valid UTF-8 is all ASCII with no carriage return. The string caches both answers
// (luaU_textstate and TString::carriagereturn), so a string seen before isn't scanned again.
static bool simplestring(TString* ts, uint8_t state)
{
    if (state != LUAU_TEXT_ASCII)
        return false;
    if (ts->carriagereturn == LUAU_CR_UNKNOWN)
        ts->carriagereturn = memchr(getstr(ts), '\r', ts->len) ? LUAU_CR_SOME : LUAU_CR_NONE;
    return ts->carriagereturn == LUAU_CR_NONE;
}

// Records that `text` changed from the cluster `keep` (from 0) on: the starts before it stay, the rest of the index goes
// and the count is unknown again. A simple Text stays simple only when `stayssimple`.
static void textedited(Object* text, uint32_t keep, bool stayssimple)
{
    if (issimple(text) && !stayssimple)
    {
        // a simple Text has no index: positions were byte offsets
        setbvalue(textfield(text, kTextSimple), false);
        keep = 0;
    }
    if (indexed(text) > keep)
        setindexed(text, keep);
    setclusters(text, issimple(text) ? -2 : -1);
}

// The number of clusters in a simple Text is its size; -2 marks it as not counted in the index
static uint32_t simpleclusters(Object* text)
{
    uint32_t size;
    textdata(text, &size);
    return size;
}

// The end of the cluster starting at byte `pos`. An ASCII byte other than a carriage return, followed by another ASCII
// byte or the end, is a cluster alone.
static size_t clusterend(const char* data, size_t size, size_t pos)
{
    uint8_t byte = uint8_t(data[pos]);
    bool alone = byte < 0x80 && byte != '\r' && (pos + 1 == size || uint8_t(data[pos + 1]) < 0x80);
    return alone ? pos + 1 : Luau::Unicode::nextGraphemeBoundary(data, size, pos);
}

// Gives the index of `text` room for `count` starts, keeping the first `have`
static uint32_t* reserveindex(lua_State* L, Object* text, uint32_t count, uint32_t have)
{
    uint32_t* starts = indexstarts(text);
    uint32_t capacity = starts ? bufvalue(textfield(text, kTextIndex))->len / sizeof(uint32_t) : 0;
    if (count <= capacity)
        return starts;

    uint32_t grown = capacity < 16 ? 16 : capacity;
    while (grown < count)
        grown *= 2;
    Buffer* buffer = luaB_newbuffer(L, size_t(grown) * sizeof(uint32_t));
    if (starts)
        memcpy(buffer->data, starts, size_t(have) * sizeof(uint32_t));
    TValue index;
    setbufvalue(L, &index, buffer);
    setfield(L, text, kTextIndex, &index);
    return reinterpret_cast<uint32_t*>(buffer->data);
}


// Extends the index of a Text that isn't simple until it holds the starts of the first `want` clusters, or of all of
// them, and returns how many it holds. Reaching the end records the count.
static uint32_t extendindex(lua_State* L, Object* text, uint32_t want)
{
    uint32_t have = indexed(text);
    if (have >= want || knownclusters(text) >= 0)
        return have;

    uint32_t size;
    const char* data = textdata(text, &size);
    uint32_t* starts = indexstarts(text);
    uint32_t capacity = starts ? bufvalue(textfield(text, kTextIndex))->len / sizeof(uint32_t) : 0;
    size_t pos = have == 0 ? 0 : clusterend(data, size, starts[have - 1]);
    while (have < want && pos < size)
    {
        if (have == capacity)
        {
            starts = reserveindex(L, text, have + 1, have);
            capacity = bufvalue(textfield(text, kTextIndex))->len / sizeof(uint32_t);
        }
        starts[have++] = uint32_t(pos);
        pos = clusterend(data, size, pos);
    }
    setindexed(text, have);
    if (pos >= size)
        setclusters(text, have);
    return have;
}

// The most clusters an edit re-segments before it gives up on repairing the index and drops what follows instead
static const uint32_t kRepairWindow = 64;

/**
 * Repairs the index of a Text that isn't simple after its bytes from `from` to `oldto` became `n` new bytes. The first
 * `keep` starts are before the edit and stay. Clusters are re-segmented from the last of them until a boundary lands on
 * an old start past the edit. Segmenting from a boundary depends only on the bytes after it: every old start from there
 * on is still right once shifted by the change in size. When kRepairWindow clusters pass without meeting an old start,
 * the starts after `keep` go, and positions past them are segmented again when they're needed.
 */
static void repairindex(lua_State* L, Object* text, uint32_t keep, uint32_t from, uint32_t oldto, uint32_t n)
{
    uint32_t have = indexed(text);
    if (keep > have)
        keep = have;
    uint32_t* starts = indexstarts(text);
    int64_t delta = int64_t(n) - int64_t(oldto - from);
    uint32_t size;
    const char* data = textdata(text, &size);

    uint32_t fresh[kRepairWindow];
    uint32_t made = 0;
    uint32_t old = starts ? uint32_t(std::lower_bound(starts + keep, starts + have, oldto) - starts) : have;
    size_t pos = keep == 0 ? 0 : clusterend(data, size, starts[keep - 1]);
    bool resynced = false;
    while (pos < size)
    {
        while (old < have && int64_t(starts[old]) + delta < int64_t(pos))
            old++;
        if (old < have && int64_t(starts[old]) + delta == int64_t(pos))
        {
            resynced = true;
            break;
        }
        if (made == kRepairWindow)
        {
            setindexed(text, keep);
            setclusters(text, -1);
            return;
        }
        fresh[made++] = uint32_t(pos);
        pos = clusterend(data, size, pos);
    }

    uint32_t tail = resynced ? have - old : 0;
    bool complete = !resynced || knownclusters(text) >= 0;
    uint32_t total = keep + made + tail;
    if (tail > 0)
    {
        // the old starts move before the buffer can grow, so they're shifted in place first
        for (uint32_t i = old; i < have; i++)
            starts[i] = uint32_t(int64_t(starts[i]) + delta);
    }
    uint32_t* grown = reserveindex(L, text, total, have);
    memmove(grown + keep + made, grown + old, size_t(tail) * sizeof(uint32_t));
    memcpy(grown + keep, fresh, size_t(made) * sizeof(uint32_t));
    setindexed(text, total);
    setclusters(text, complete ? double(total) : -1);
}

// Keeps what `text` knows about its clusters right after its bytes from `from` to `oldto` became `n` new bytes, all
// simple when `stayssimple`. The first `keep` clusters are before the edit.
static void textchanged(lua_State* L, Object* text, bool stayssimple, uint32_t keep, uint32_t from, uint32_t oldto, uint32_t n)
{
    if (issimple(text) && stayssimple)
        return;
    if (issimple(text))
    {
        // a simple Text has no index: positions were byte offsets
        setbvalue(textfield(text, kTextSimple), false);
        setindexed(text, 0);
        setclusters(text, -1);
        return;
    }
    repairindex(L, text, keep, from, oldto, n);
}

// The number of clusters in `text`
static uint32_t clustercount(lua_State* L, Object* text)
{
    if (issimple(text))
        return simpleclusters(text);
    double known = knownclusters(text);
    return known >= 0 ? uint32_t(known) : extendindex(L, text, UINT32_MAX);
}

// The byte offset where the cluster `index` (from 0) starts, or the size for the end
static uint32_t clusteroffset(lua_State* L, Object* text, uint32_t index)
{
    uint32_t size;
    textdata(text, &size);
    if (issimple(text))
        return index < size ? index : size;

    uint32_t have = extendindex(L, text, index + 1);
    return index < have ? indexstarts(text)[index] : size;
}

// The cluster (from 0) that starts at byte `offset`, the count for the end, or -1 when `offset` is inside a cluster
static int64_t clusterat(lua_State* L, Object* text, uint32_t offset)
{
    uint32_t size;
    textdata(text, &size);
    if (issimple(text))
        return offset;
    if (offset >= size)
        return clustercount(L, text);

    // the index grows until it passes `offset`
    uint32_t have = indexed(text);
    while ((have == 0 || indexstarts(text)[have - 1] < offset) && knownclusters(text) < 0)
        have = extendindex(L, text, have < 16 ? 16 : have * 2);

    const uint32_t* starts = indexstarts(text);
    const uint32_t* found = std::lower_bound(starts, starts + have, offset);
    return found != starts + have && *found == offset ? int64_t(found - starts) : -1;
}

// The block of `text` with room for `n` more bytes, made on the first write. More bytes than a block can hold raise.
// The most bytes a Text holds: the longest string `tostring` can give, more than a Vec's kMaxEntries
static const size_t kMaxTextBytes = MAXSSIZE;

static LuauStorage* textroom(lua_State* L, Object* text, size_t n)
{
    LuauStorage* storage = luaR_storage(text);
    size_t count = storage ? storage->count : 0;
    if (n > kMaxTextBytes - count)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "size", double(count + n), NAN, double(kMaxTextBytes));
    }

    uint32_t size = uint32_t(count + n);
    if (!storage)
    {
        storage = allocstorage(L, text, 0, size);
        storage->elementtag = LUAR_STORAGE_INTEGER;
        storage->elementenum = IntegerMode_U8;
        storage->elementclass = NULL;
        setstorage(text, storage);
        return storage;
    }

    storage = ownstorage(L, text);
    if (size <= storage->capacity)
        return storage;
    uint32_t capacity = storage->capacity;
    while (capacity < size)
        capacity *= 2;
    return resizestorage(L, text, capacity);
}

// Replaces every byte of `text` with `n` bytes of valid UTF-8, which must not point into its block
static void settextbytes(lua_State* L, Object* text, const char* bytes, size_t n)
{
    clearstorage(L, text);
    setbvalue(textfield(text, kTextSimple), simplebytes(bytes, n));
    setindexed(text, 0);
    setclusters(text, issimple(text) ? -2 : -1);
    if (n == 0)
        return;

    LuauStorage* storage = textroom(L, text, n);
    memcpy(storage->items, bytes, n);
    storage->count = uint32_t(n);
}

// Writes the UTF-8 encoding of a valid codepoint and returns its length
static int encodeutf8(char* out, uint32_t codepoint)
{
    if (codepoint < 0x80)
    {
        out[0] = char(codepoint);
        return 1;
    }
    if (codepoint < 0x800)
    {
        out[0] = char(0xC0 | (codepoint >> 6));
        out[1] = char(0x80 | (codepoint & 0x3F));
        return 2;
    }
    if (codepoint < 0x10000)
    {
        out[0] = char(0xE0 | (codepoint >> 12));
        out[1] = char(0x80 | ((codepoint >> 6) & 0x3F));
        out[2] = char(0x80 | (codepoint & 0x3F));
        return 3;
    }
    out[0] = char(0xF0 | (codepoint >> 18));
    out[1] = char(0x80 | ((codepoint >> 12) & 0x3F));
    out[2] = char(0x80 | ((codepoint >> 6) & 0x3F));
    out[3] = char(0x80 | (codepoint & 0x3F));
    return 4;
}

// Raises that argument `argument` isn't valid UTF-8 because of its byte `invalid` (from 0). `functionname` names the
// function, or NULL for the running one.
static l_noret raiseinvalidutf8(lua_State* L, const char* functionname, const char* argument, size_t invalid)
{
    char running[96];
    if (!functionname)
    {
        runningfunction(L, running, sizeof(running));
        functionname = running;
    }
    char reason[64];
    snprintf(reason, sizeof(reason), "an invalid byte at %u", unsigned(invalid + 1));
    raiseinvalidvalue(L, functionname, argument, "valid UTF-8", NULL, reason);
}

// The bytes of the string or Text at stack `idx`, which the running function takes as `argument`. A string must be
// valid UTF-8. Strings cache whether they are (luaU_textstate), so a string seen before isn't scanned again.
// `simple` is set to whether the bytes are all ASCII without a carriage return.
static const char* checktextarg(lua_State* L, int idx, const char* argument, size_t* size, bool* simple)
{
    const TValue* value = L->base + idx - 1;
    bool given = idx <= lua_gettop(L);
    if (given && istext(L, value))
    {
        uint32_t bytes;
        const char* data = textdata(objectvalue(value), &bytes);
        *size = bytes;
        *simple = issimple(objectvalue(value));
        return data;
    }
    if (!given || !ttisstring(value))
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidtype(L, functionname, argument, given ? value : luaO_nilobject, "string or Text");
    }

    TString* ts = tsvalue(value);
    uint8_t state = luaU_textstate(ts);
    if (state == LUAU_TEXT_INVALID)
        raiseinvalidutf8(L, NULL, argument, Luau::Unicode::findInvalidUtf8(getstr(ts), ts->len));
    *size = ts->len;
    *simple = simplestring(ts, state);
    return getstr(ts);
}

// The codepoint at stack `idx` encoded into `utf8`, returning its size. Raises unless it's a whole number from 0 to
// U+10FFFF that isn't a surrogate.
static int checkcodepoint(lua_State* L, int idx, char* utf8)
{
    double codepoint = nvalue(L->base + idx - 1);
    bool surrogate = codepoint >= 0xD800 && codepoint <= 0xDFFF;
    bool valid = codepoint >= 0 && codepoint <= Luau::Unicode::kMaxCodepoint && codepoint == floor(codepoint) && !surrogate;
    if (!valid)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseoutofrange(L, functionname, "codepoint", codepoint, 0, Luau::Unicode::kMaxCodepoint, surrogate ? "(a surrogate)" : NULL);
    }
    return encodeutf8(utf8, uint32_t(codepoint));
}

static int texttostring(lua_State* L, Object* text);

// Replaces the bytes from `at` to `oldto`, both cluster boundaries, with the pieces from stack `first` on: strings and
// Texts as they are, and numbers as the character with that codepoint. The first `keep` clusters keep their starts.
static void replacepieces(
    lua_State* L,
    Object* text,
    uint32_t at,
    uint32_t oldto,
    uint32_t keep,
    int first
)
{
    int top = lua_gettop(L);
    uint32_t removed = oldto - at;

    // The first pass checks every piece and adds up their sizes, so the block grows at most once
    size_t total = 0;
    bool simple = true;
    for (int i = first; i <= top; i++)
    {
        const TValue* piece = L->base + i - 1;
        if (removed > 0 && istext(L, piece) && objectvalue(piece) == text)
        {
            // the bytes being replaced are gone before the second pass, so `text` goes in as a string of its old bytes
            texttostring(L, text);
            lua_replace(L, i);
            // pushing the string can move the stack
            piece = L->base + i - 1;
        }
        size_t size;
        bool piecesimple;
        if (ttisnumber(piece))
        {
            char utf8[4];
            size = checkcodepoint(L, i, utf8);
            piecesimple = size == 1 && utf8[0] != '\r';
        }
        else
        {
            checktextarg(L, i, "value", &size, &piecesimple);
        }
        total += size;
        simple = simple && piecesimple;
    }
    if (total == 0 && removed == 0)
        return;

    uint32_t oldsize = luaR_storage(text) ? luaR_storage(text)->count : 0;
    LuauStorage* storage = total > removed ? textroom(L, text, total - removed) : ownstorage(L, text);
    char* data = reinterpret_cast<char*>(storage->items);
    memmove(data + at + total, data + oldto, oldsize - oldto);

    // The second pass copies the pieces in. A piece that's `text` itself copies its old bytes, which are now before `at`
    // and after the gap.
    char* out = data + at;
    for (int i = first; i <= top; i++)
    {
        const TValue* piece = L->base + i - 1;
        if (ttisnumber(piece))
        {
            out += checkcodepoint(L, i, out);
        }
        else if (ttisstring(piece))
        {
            memcpy(out, svalue(piece), tsvalue(piece)->len);
            out += tsvalue(piece)->len;
        }
        else if (objectvalue(piece) == text)
        {
            memcpy(out, data, at);
            memcpy(out + at, data + at + total, oldsize - at);
            out += oldsize;
        }
        else
        {
            uint32_t size;
            const char* bytes = textdata(objectvalue(piece), &size);
            memcpy(out, bytes, size);
            out += size;
        }
    }
    LUAU_ASSERT(out == data + at + total);
    storage->count = oldsize - removed + uint32_t(total);
    textchanged(L, text, simple, keep, at, oldto, uint32_t(total));
}

// Inserts the pieces from stack `first` on at byte `at`, a cluster boundary. The first `keep` clusters keep their starts.
static void insertpieces(lua_State* L, Object* text, uint32_t at, uint32_t keep, int first)
{
    replacepieces(L, text, at, at, keep, first);
}

// Removes the bytes from `from` to `to`, both cluster boundaries. The first `keep` clusters are before them.
static void removebytes(lua_State* L, Object* text, uint32_t keep, uint32_t from, uint32_t to)
{
    if (from == to)
        return;

    LuauStorage* storage = ownstorage(L, text);
    char* data = reinterpret_cast<char*>(storage->items);
    memmove(data + from, data + to, storage->count - to);
    storage->count -= to - from;
    // the cluster before the removed ones can join what follows them, but its start stays
    textchanged(L, text, true, keep, from, to, 0);
}

// Returns the Text a method changed, so calls chain
static int returnself(lua_State* L)
{
    lua_settop(L, 1);
    return 1;
}

// Pushes a new Text holding `n` bytes of valid UTF-8, which must not point into a block the new Text could move
static Object* pushnewtext(lua_State* L, const char* bytes, size_t n)
{
    Object* text = pushnewcontainer(L, builtinclass(L, LUWU_BUILTIN_TEXT));
    settextbytes(L, text, bytes, n);
    return text;
}

// A position from stack `idx` the way string.sub reads one: negative positions count back from the end
static int64_t relposition(lua_State* L, int idx, int fallback, uint32_t length)
{
    int64_t position = luaL_optinteger(L, idx, fallback);
    if (position >= 0)
        return position;
    return -position > int64_t(length) ? 0 : int64_t(length) + position + 1;
}

template<int (*Method)(lua_State*, Object*)>
static int textmethod(lua_State* L)
{
    return Method(L, luaR_checknativeself(L, builtinclass(L, LUWU_BUILTIN_TEXT), runningname(L)));
}

// `Text(...)`: the strings, Texts and codepoints given, joined
static int textinit(lua_State* L)
{
    Object* text = objectvalue(L->base);
    setnilvalue(&luaR_members(text)[LUAR_STORAGE_MEMBER]);
    text->storagekind = LUAR_STORAGE_TEXT;
    setbvalue(textfield(text, kTextSimple), true);
    setnilvalue(textfield(text, kTextIndex));
    setindexed(text, 0);
    setclusters(text, -2);
    insertpieces(L, text, 0, 0, 2);
    return 0;
}

// `text:push(...)`: adds strings, Texts and codepoints at the end. Only the last cluster can take in what's added, so
// every start in the index stays.
static int textpush(lua_State* L, Object* text)
{
    uint32_t size;
    textdata(text, &size);
    insertpieces(L, text, size, indexed(text), 2);
    return returnself(L);
}

// Copies `n` bytes. Pieces are usually a few bytes long, where a call to memcpy costs more than the copy: two
// overlapping fixed-size copies cover any size from 4 to 16 bytes.
static void copypiece(char* out, const char* in, uint32_t n)
{
    if (n >= 8 && n <= 16)
    {
        memcpy(out, in, 8);
        memcpy(out + n - 8, in + n - 8, 8);
    }
    else if (n >= 4 && n < 8)
    {
        memcpy(out, in, 4);
        memcpy(out + n - 4, in + n - 4, 4);
    }
    else if (n < 4)
    {
        for (uint32_t i = 0; i < n; i++)
            out[i] = in[i];
    }
    else
    {
        memcpy(out, in, n);
    }
}

// `text:push(...)` without a frame when every piece is a string of valid UTF-8 that fits in the block. Anything else
// goes to textpush, which grows the block and raises.
static int textpushfast(lua_State* L, Object* text, StkId res, StkId args, int nargs)
{
    LuauStorage* storage = luaR_storage(text);
    if (!storage || storage->views != 0)
        return -1;

    uint32_t count = storage->count;
    uint32_t room = storage->capacity - count;
    char* out = reinterpret_cast<char*>(storage->items) + count;
    bool simple = issimple(text);
    for (int i = 0; i < nargs; i++)
    {
        if (!ttisstring(args + i))
            return -1;

        TString* ts = tsvalue(args + i);
        uint8_t state = ts->textstate != LUAU_TEXT_UNKNOWN ? ts->textstate : luaU_textstate(ts);
        uint32_t len = ts->len;
        if (state == LUAU_TEXT_INVALID || len > room)
            return -1;

        // bytes past `count` aren't entries yet, so bailing leaves the Text as it was
        copypiece(out, getstr(ts), len);
        out += len;
        room -= len;
        simple = simple && simplestring(ts, state);
    }
    storage->count = storage->capacity - room;
    if (!simple)
        textedited(text, indexed(text), false);
    setobjectvalue(L, res, text);
    return 1;
}

bool luaR_textappend(lua_State* L, Object* text, StkId pieces, int n)
{
    size_t total = 0;
    bool simple = issimple(text);
    for (int i = 0; i < n; i++)
    {
        const TValue* piece = pieces + i;
        if (ttisstring(piece))
        {
            TString* ts = tsvalue(piece);
            uint8_t state = ts->textstate != LUAU_TEXT_UNKNOWN ? ts->textstate : luaU_textstate(ts);
            if (state == LUAU_TEXT_INVALID)
                return false;
            total += ts->len;
            simple = simple && simplestring(ts, state);
        }
        else if (istext(L, piece) && objectvalue(piece) != text)
        {
            uint32_t size;
            textdata(objectvalue(piece), &size);
            total += size;
            simple = simple && issimple(objectvalue(piece));
        }
        else
        {
            return false;
        }
    }
    if (total == 0)
        return true;
    // `__concat` raises for a Text that would grow past kMaxTextBytes, naming the function
    uint32_t held = luaR_storage(text) ? luaR_storage(text)->count : 0;
    if (total > kMaxTextBytes - held)
        return false;

    // the block usually has room already, and growing goes through the shared path
    LuauStorage* storage = luaR_storage(text);
    bool fits = storage && storage->views == 0 && total <= storage->capacity - storage->count;
    if (!fits)
        storage = textroom(L, text, total);
    char* out = reinterpret_cast<char*>(storage->items) + storage->count;
    for (int i = 0; i < n; i++)
    {
        const TValue* piece = pieces + i;
        uint32_t size;
        const char* bytes = ttisstring(piece) ? svalue(piece) : textdata(objectvalue(piece), &size);
        if (ttisstring(piece))
            size = tsvalue(piece)->len;
        copypiece(out, bytes, size);
        out += size;
    }
    storage->count += uint32_t(total);
    // only the last cluster can take in what's added, so every start in the index stays
    if (!simple)
        textedited(text, indexed(text), false);
    return true;
}

// Appends `n` bytes from a host to `text`. Returns false and leaves `text` as it was when the bytes aren't valid UTF-8
// or `text` would hold more than kMaxTextBytes.
static bool appendhostbytes(lua_State* L, Object* text, const char* bytes, size_t n)
{
    bool valid = Luau::Unicode::findInvalidUtf8(bytes, n) == n;
    uint32_t held = luaR_storage(text) ? luaR_storage(text)->count : 0;
    bool fits = n <= kMaxTextBytes - held;
    if (!valid || !fits)
        return false;
    if (n == 0)
        return true;

    bool simple = issimple(text) && simplebytes(bytes, n);
    LuauStorage* storage = textroom(L, text, n);
    memcpy(reinterpret_cast<char*>(storage->items) + storage->count, bytes, n);
    storage->count += uint32_t(n);
    // only the last cluster can take in what's added, so every start in the index stays
    if (!simple)
        textedited(text, indexed(text), false);
    return true;
}

LUA_API int lua_newtext(lua_State* L, const char* s, size_t len)
{
    Class* textclass = builtinclass(L, LUWU_BUILTIN_TEXT);
    bool valid = textclass && len <= kMaxTextBytes && Luau::Unicode::findInvalidUtf8(s, len) == len;
    if (!valid)
        return 0;

    pushnewtext(L, s, len);
    return 1;
}

LUA_API int lua_textpush(lua_State* L, int idx, const char* s, size_t len)
{
    const TValue* value = luaA_toobject(L, idx);
    if (!value || !istext(L, value))
        return 0;
    return appendhostbytes(L, objectvalue(value), s, len) ? 1 : 0;
}

// `text .. s` (`Front` false) and `s .. text` (`Front` true): adds `s`, a string, a Text or a number, at the end or the
// start of `text` in place and gives back `text` itself, so `text ..= s` never makes a new Text. A number is added as its
// digits, the way `..` writes one, not as a codepoint.
template<bool Front>
static int textconcat(lua_State* L, Object* text)
{
    lua_settop(L, 2);
    if (lua_type(L, 2) == LUA_TNUMBER)
        lua_tolstring(L, 2, NULL);

    uint32_t size;
    textdata(text, &size);
    if (Front)
        insertpieces(L, text, 0, 0, 2);
    else
        insertpieces(L, text, size, indexed(text), 2);
    return returnself(L);
}

// `text:insert(position, ...)`: adds strings, Texts and codepoints before the cluster at `position`, or at the end for
// the position after the last one
static int textinsert(lua_State* L, Object* text)
{
    uint32_t position = checkposition(L, 2, clustercount(L, text) + 1);
    // the cluster before `position` can take in what's inserted, but its start stays
    insertpieces(L, text, clusteroffset(L, text, position - 1), position - 1, 3);
    return returnself(L);
}

// `text:remove(first, last?)`: removes the clusters from `first` to `last` and returns them as a string
static int textremove(lua_State* L, Object* text)
{
    uint32_t length = clustercount(L, text);
    uint32_t first = checkposition(L, 2, length);
    uint32_t last = lua_isnoneornil(L, 3) ? first : checkposition(L, 3, length);
    if (last < first)
    {
        lua_pushliteral(L, "");
        return 1;
    }

    uint32_t from = clusteroffset(L, text, first - 1);
    uint32_t to = clusteroffset(L, text, last);
    uint32_t size;
    const char* data = textdata(text, &size);
    lua_pushlstring(L, data + from, to - from);
    removebytes(L, text, first - 1, from, to);
    return 1;
}

// The clusters from `first` to `last` (stack `idx` and `idx + 1`, the whole Text by default) as byte offsets, with
// sub's rules for the range. `firstcluster` is set to the first one's index from 0, and the result is how many there are.
static uint32_t checktextrange(
    lua_State* L,
    Object* text,
    int idx,
    uint32_t* firstcluster,
    uint32_t* from,
    uint32_t* to
)
{
    int first, last;
    checkrange(L, idx, int(clustercount(L, text)), &first, &last);
    *firstcluster = uint32_t(first - 1);
    *from = clusteroffset(L, text, uint32_t(first - 1));
    *to = clusteroffset(L, text, uint32_t(last));
    return uint32_t(last - first + 1);
}

// Pushes the cluster at `position` (from 1) as a string, or nil when there's none
static int pushclusterat(lua_State* L, Object* text, double position)
{
    if (!isposition(position, clustercount(L, text)))
    {
        lua_pushnil(L);
        return 1;
    }

    uint32_t from = clusteroffset(L, text, uint32_t(position) - 1);
    uint32_t to = clusteroffset(L, text, uint32_t(position));
    uint32_t size;
    const char* data = textdata(text, &size);
    lua_pushlstring(L, data + from, to - from);
    return 1;
}

// `text:get(position)`: the cluster at `position` as a string, or nil when there's none
static int textget(lua_State* L, Object* text)
{
    return pushclusterat(L, text, luaL_checknumber(L, 2));
}

// `text:front()`: the first cluster, or nil for an empty Text. It doesn't count the clusters.
static int textfront(lua_State* L, Object* text)
{
    uint32_t size;
    const char* data = textdata(text, &size);
    if (size == 0)
        lua_pushnil(L);
    else
        lua_pushlstring(L, data, clusterend(data, size, 0));
    return 1;
}

static int textback(lua_State* L, Object* text)
{
    return pushclusterat(L, text, clustercount(L, text));
}

// `text:pop()`: removes the last cluster and returns it, or nil for an empty Text
static int textpop(lua_State* L, Object* text)
{
    uint32_t length = clustercount(L, text);
    if (length == 0)
    {
        lua_pushnil(L);
        return 1;
    }

    uint32_t from = clusteroffset(L, text, length - 1);
    uint32_t size;
    const char* data = textdata(text, &size);
    lua_pushlstring(L, data + from, size - from);
    removebytes(L, text, length - 1, from, size);
    return 1;
}

// `text:set(position, value)`: replaces the cluster at `position` with a string, a Text or a codepoint
static int textset(lua_State* L, Object* text)
{
    uint32_t position = checkposition(L, 2, clustercount(L, text));
    lua_settop(L, 3);
    uint32_t from = clusteroffset(L, text, position - 1);
    uint32_t to = clusteroffset(L, text, position);
    replacepieces(L, text, from, to, position - 1, 3);
    return returnself(L);
}

// `text:splice(value, first, last?)`: replaces the clusters from `first` to `last` with `value`, with sub's rules for the
// range. Without `last`, `value` goes in before `first` (from 1 to one past the last cluster) and nothing is replaced.
static int textsplice(lua_State* L, Object* text)
{
    uint32_t length = clustercount(L, text);
    luaL_checknumber(L, 3);
    int first, last;
    if (lua_isnoneornil(L, 4))
    {
        first = int(checkposition(L, 3, length + 1));
        last = first - 1;
    }
    else
    {
        checkrange(L, 3, int(length), &first, &last);
    }
    lua_settop(L, 2);
    uint32_t from = clusteroffset(L, text, uint32_t(first - 1));
    uint32_t to = clusteroffset(L, text, uint32_t(last));
    replacepieces(L, text, from, to, uint32_t(first - 1), 2);
    return returnself(L);
}

// `text:drain(first?, last?)`: removes the clusters from `first` to `last` and returns them as a new Text
static int textdrain(lua_State* L, Object* text)
{
    uint32_t firstcluster, from, to;
    checktextrange(L, text, 2, &firstcluster, &from, &to);
    uint32_t size;
    const char* data = textdata(text, &size);
    // the new Text copies the bytes into a separate block
    pushnewtext(L, data + from, to - from);
    removebytes(L, text, firstcluster, from, to);
    return 1;
}

static int64_t findneedle(lua_State* L, Object* text, const char* needle, size_t n, uint32_t start);

// `text:count(needle, first?, last?)`: how many times `needle` appears from the cluster `first` to `last` without
// overlapping. Matches are plain text at cluster boundaries. An empty needle appears once before each cluster and once
// after the last, like Vec:count.
static int textcount(lua_State* L, Object* text)
{
    size_t n;
    bool simple;
    const char* needle = checktextarg(L, 2, "needle", &n, &simple);
    uint32_t firstcluster, start, end;
    uint32_t clusters = checktextrange(L, text, 3, &firstcluster, &start, &end);
    if (n == 0)
    {
        lua_pushinteger(L, int(clusters + 1));
        return 1;
    }

    int found = 0;
    int64_t at = findneedle(L, text, needle, n, start);
    while (at >= 0 && at + int64_t(n) <= int64_t(end))
    {
        found++;
        at = findneedle(L, text, needle, n, uint32_t(at) + uint32_t(n));
    }
    lua_pushinteger(L, found);
    return 1;
}

// `text:buffer(first?, last?)`: the bytes of the clusters from `first` to `last` in a new buffer
static int textbuffer(lua_State* L, Object* text)
{
    uint32_t firstcluster, from, to;
    checktextrange(L, text, 2, &firstcluster, &from, &to);
    void* out = lua_newbuffer(L, to - from);
    uint32_t size;
    const char* data = textdata(text, &size);
    memcpy(out, data + from, to - from);
    return 1;
}

// `text:unpack(first?, last?)`, like `table.unpack`: the clusters from `first` to `last` as separate strings
static int textunpack(lua_State* L, Object* text)
{
    uint32_t firstcluster, from, to;
    uint32_t clusters = checktextrange(L, text, 2, &firstcluster, &from, &to);
    if (clusters == 0)
        return 0;
    if (!lua_checkstack(L, int(clusters)))
        luaL_error(L, "too many results to unpack");

    uint32_t size;
    const char* data = textdata(text, &size);
    size_t start = from;
    while (start < to)
    {
        size_t end = clusterend(data, size, start);
        lua_pushlstring(L, data + start, end - start);
        start = end;
    }
    return int(clusters);
}

static int textclear(lua_State* L, Object* text)
{
    settextbytes(L, text, "", 0);
    return returnself(L);
}

// `text:shrink()`: gives back the memory the bytes don't need. The block grows by doubling, so a finished Text can hold
// up to twice its size.
static int textshrink(lua_State* L, Object* text)
{
    shrinkstorage(L, text);
    return returnself(L);
}

static int textlen(lua_State* L, Object* text)
{
    lua_pushinteger(L, int(clustercount(L, text)));
    return 1;
}

static int texttostring(lua_State* L, Object* text)
{
    uint32_t size;
    const char* data = textdata(text, &size);
    lua_pushlstring(L, data, size);
    return 1;
}

// `text:sub(first?, last?)`: a new Text of the clusters from `first` to `last`, read like string.textsub's positions
static int textsub(lua_State* L, Object* text)
{
    uint32_t length = clustercount(L, text);
    int64_t first = relposition(L, 2, 1, length);
    int64_t last = relposition(L, 3, -1, length);
    if (first < 1)
        first = 1;
    if (last > int64_t(length))
        last = length;
    if (first > last)
    {
        pushnewtext(L, "", 0);
        return 1;
    }

    uint32_t from = clusteroffset(L, text, uint32_t(first - 1));
    uint32_t to = clusteroffset(L, text, uint32_t(last));
    uint32_t size;
    const char* data = textdata(text, &size);
    // growing the new Text never moves this Text's block
    pushnewtext(L, data + from, to - from);
    return 1;
}

static int textclone(lua_State* L, Object* text)
{
    uint32_t size;
    const char* data = textdata(text, &size);
    pushnewtext(L, data, size);
    return 1;
}

// `text:at(position)`: the cluster at `position` as a string, raising when there's none
static int textat(lua_State* L, Object* text)
{
    uint32_t position = checkposition(L, 2, clustercount(L, text));
    uint32_t from = clusteroffset(L, text, position - 1);
    uint32_t to = clusteroffset(L, text, position);
    uint32_t size;
    const char* data = textdata(text, &size);
    lua_pushlstring(L, data + from, to - from);
    return 1;
}

// `text:codepoint(first?, last?)`: the codepoints of the clusters from `first` (1) to `last` (`first`)
static int textcodepoint(lua_State* L, Object* text)
{
    uint32_t length = clustercount(L, text);
    int64_t first = relposition(L, 2, 1, length);
    int64_t last = lua_isnoneornil(L, 3) ? first : relposition(L, 3, -1, length);
    if (first < 1 || last > int64_t(length))
        raiseposition(L, first < 1 ? "first" : "last", double(first < 1 ? first : last), length);
    if (first > last)
        return 0;

    uint32_t size;
    const char* data = textdata(text, &size);
    size_t at = clusteroffset(L, text, uint32_t(first - 1));
    size_t end = clusteroffset(L, text, uint32_t(last));
    int n = 0;
    while (at < end)
    {
        luaL_checkstack(L, 1, "too many codepoints");
        lua_pushinteger(L, Luau::Unicode::decodeUtf8(data, size, at));
        n++;
    }
    return n;
}

// The byte offset of the first match of `needle` (`n` bytes) in `text` at or after byte `start`, or -1. A match starts
// and ends at cluster boundaries, so "e" doesn't match the start of "é" written as e and a combining accent.
static int64_t findneedle(lua_State* L, Object* text, const char* needle, size_t n, uint32_t start)
{
    uint32_t size;
    const char* data = textdata(text, &size);
    if (n == 0)
        return start;

    while (start + n <= size)
    {
        // a valid UTF-8 needle can only match where a codepoint starts
        const char* found = findbytes(data + start, size - start, needle, n);
        if (!found)
            return -1;

        uint32_t offset = uint32_t(found - data);
        bool bounded = issimple(text) || (clusterat(L, text, offset) >= 0 && clusterat(L, text, offset + uint32_t(n)) >= 0);
        if (bounded)
            return offset;
        start = offset + 1;
    }
    return -1;
}

// `text:find(needle, init?)`: the positions of the first and last cluster of the first match of `needle` at or after the
// cluster `init`, or nil. Matches are plain text, not patterns.
static int textfind(lua_State* L, Object* text)
{
    size_t n;
    bool simple;
    const char* needle = checktextarg(L, 2, "needle", &n, &simple);
    uint32_t length = clustercount(L, text);
    int64_t init = relposition(L, 3, 1, length);
    if (init < 1)
        init = 1;
    if (init > int64_t(length) + 1)
    {
        lua_pushnil(L);
        return 1;
    }

    int64_t found = findneedle(L, text, needle, n, clusteroffset(L, text, uint32_t(init - 1)));
    if (found < 0)
    {
        lua_pushnil(L);
        return 1;
    }

    int64_t first = clusterat(L, text, uint32_t(found));
    int64_t end = clusterat(L, text, uint32_t(found + int64_t(n)));
    lua_pushinteger(L, int(first + 1));
    lua_pushinteger(L, int(end));
    return 2;
}

static int textcontains(lua_State* L, Object* text)
{
    size_t n;
    bool simple;
    const char* needle = checktextarg(L, 2, "needle", &n, &simple);
    lua_pushboolean(L, findneedle(L, text, needle, n, 0) >= 0);
    return 1;
}

// Whether `text` starts (or ends) with the string or Text at stack 2, ending (or starting) at a cluster boundary
template<bool End>
static int textaffix(lua_State* L, Object* text)
{
    size_t n;
    bool simple;
    const char* affix = checktextarg(L, 2, End ? "suffix" : "prefix", &n, &simple);

    uint32_t size;
    const char* data = textdata(text, &size);
    bool matches = n <= size && memcmp(End ? data + size - n : data, affix, n) == 0;
    lua_pushboolean(L, matches && clusterat(L, text, uint32_t(End ? size - n : n)) >= 0);
    return 1;
}

static int textequals(lua_State* L, Object* text)
{
    size_t n;
    bool simple;
    const char* other = checktextarg(L, 2, "other", &n, &simple);

    uint32_t size;
    const char* data = textdata(text, &size);
    lua_pushboolean(L, n == size && memcmp(data, other, n) == 0);
    return 1;
}

// `text:replace(old, new, max?)`: replaces matches of `old` with `new`, at most `max` of them, and returns how many it
// replaced. Matches are plain text at cluster boundaries and don't overlap.
static int textreplace(lua_State* L, Object* text)
{
    size_t oldsize;
    bool oldsimple;
    const char* old = checktextarg(L, 2, "old", &oldsize, &oldsimple);
    if (oldsize == 0)
    {
        char functionname[96];
        runningfunction(L, functionname, sizeof(functionname));
        raiseinvalidvalue(L, functionname, "old", "not empty", NULL, NULL);
    }
    size_t newsize;
    bool newsimple;
    const char* replacement = checktextarg(L, 3, "new", &newsize, &newsimple);
    double max = luaL_optnumber(L, 4, HUGE_VAL);

    uint32_t size;
    const char* data = textdata(text, &size);
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    uint32_t start = 0;
    int replaced = 0;
    while (replaced < max)
    {
        int64_t found = findneedle(L, text, old, oldsize, start);
        if (found < 0)
            break;
        luaL_addlstring(&b, data + start, size_t(found) - start);
        luaL_addlstring(&b, replacement, newsize);
        start = uint32_t(found) + uint32_t(oldsize);
        replaced++;
    }
    if (replaced == 0)
    {
        lua_pushinteger(L, 0);
        return 1;
    }
    luaL_addlstring(&b, data + start, size - start);
    luaL_pushresult(&b);

    size_t n;
    const char* bytes = lua_tolstring(L, -1, &n);
    settextbytes(L, text, bytes, n);
    lua_pushinteger(L, replaced);
    return 1;
}

// `text:split(separator?)`: the pieces between matches of `separator` (",") as new Texts
static int textsplit(lua_State* L, Object* text)
{
    size_t sepsize = 1;
    bool sepsimple = true;
    const char* separator = lua_isnoneornil(L, 2) ? "," : checktextarg(L, 2, "separator", &sepsize, &sepsimple);

    uint32_t size;
    const char* data = textdata(text, &size);
    lua_createtable(L, 0, 0);
    int n = 0;
    uint32_t start = 0;
    while (true)
    {
        int64_t found = sepsize == 0 ? -1 : findneedle(L, text, separator, sepsize, start);
        uint32_t end = found >= 0 ? uint32_t(found) : size;
        pushnewtext(L, data + start, end - start);
        lua_rawseti(L, -2, ++n);
        if (found < 0)
            break;
        start = end + uint32_t(sepsize);
    }
    return 1;
}

// Replaces the bytes of `text` with the string on top of the stack, which must be valid UTF-8, and pops the string
static void settextfromtop(lua_State* L, Object* text)
{
    size_t n;
    const char* bytes = lua_tolstring(L, -1, &n);
    settextbytes(L, text, bytes, n);
    lua_pop(L, 1);
}

typedef void (*TextCaseFunction)(std::string& out, const char* data, size_t size, Luau::Unicode::CaseLocale locale);

// `text:uppercase(locale?)` and `text:lowercase(locale?)`: maps the case of `text` with `Map` in place
template<TextCaseFunction Map>
static int textcase(lua_State* L, Object* text)
{
    Luau::Unicode::CaseLocale locale = luaU_optcaselocale(L, 2);
    if (!Luau::Unicode::kFullUnicode && (!issimple(text) || locale != Luau::Unicode::CaseLocale::Default))
        luaU_nofullunicode(L, Map == Luau::Unicode::uppercase ? "Text:uppercase" : "Text:lowercase");
    uint32_t size;
    const char* data = textdata(text, &size);
    std::string mapped;
    Map(mapped, data, size, locale);
    luaU_pushstdstring(L, mapped);
    settextfromtop(L, text);
    return returnself(L);
}

// `text:casefold(locale?)`: the text casefolded as a string, for comparing text without case like string.casefold
static int textcasefold(lua_State* L, Object* text)
{
    Luau::Unicode::CaseLocale locale = luaU_optcaselocale(L, 2);
    if (!Luau::Unicode::kFullUnicode && (!issimple(text) || locale != Luau::Unicode::CaseLocale::Default))
        luaU_nofullunicode(L, "Text:casefold");
    uint32_t size;
    const char* data = textdata(text, &size);
    std::string folded;
    Luau::Unicode::casefold(folded, data, size, locale);
    luaU_pushstdstring(L, folded);
    return 1;
}

// `text:normalize(form?)`: puts `text` in a Unicode normalization form ("nfc", "nfd", "nfkc" or "nfkd") in place, like
// utf8.normalize. ASCII text and text already in the form stay as they are.
static int textnormalize(lua_State* L, Object* text)
{
    static const char* const forms[] = {"nfc", "nfd", "nfkc", "nfkd", NULL};
    Luau::Unicode::NormalizationForm form = Luau::Unicode::NormalizationForm(luaL_checkoption(L, 2, "nfc", forms));
    uint32_t size;
    const char* data = textdata(text, &size);
    if (issimple(text))
        return returnself(L);
    if (!Luau::Unicode::kFullUnicode)
        luaU_nofullunicode(L, "Text:normalize");
    if (Luau::Unicode::isNormalized(data, size, form))
        return returnself(L);

    std::string normalized;
    Luau::Unicode::normalize(normalized, data, size, form);
    luaU_pushstdstring(L, normalized);
    settextfromtop(L, text);
    return returnself(L);
}

// `text:reverse()`: reverses the order of the clusters in place. Accents stay on their letter.
static int textreverse(lua_State* L, Object* text)
{
    uint32_t size;
    const char* data = textdata(text, &size);
    luaL_Strbuf b;
    char* out = luaL_buffinitsize(L, &b, size);
    size_t start = 0;
    while (start < size)
    {
        size_t end = clusterend(data, size, start);
        memcpy(out + (size - end), data + start, end - start);
        start = end;
    }
    luaL_pushresultsize(&b, size);
    settextfromtop(L, text);
    return returnself(L);
}

// Where a loop over `text` goes on after stopping at byte `offset`: the first cluster start at or after that byte, or
// the size at the end. The loop's body can change the Text and leave `offset` inside a cluster or a character.
// Sets `*position` to the position of the cluster found, from 1.
static uint32_t textresume(lua_State* L, Object* text, uint32_t offset, uint32_t* position)
{
    uint32_t size;
    textdata(text, &size);
    offset = std::min(offset, size);
    int64_t cluster = clusterat(L, text, offset);
    if (cluster < 0)
    {
        // clusterat indexed every start up to the first one past `offset`
        const uint32_t* starts = indexstarts(text);
        const uint32_t* next = std::upper_bound(starts, starts + indexed(text), offset);
        cluster = next - starts;
        offset = next != starts + indexed(text) ? *next : size;
    }
    *position = uint32_t(cluster) + 1;
    return offset;
}

// The iterator `text:graphemes()` and `for position, cluster in text` use. Its upvalues are the Text, the byte offset of
// the next cluster and its position. A Text changed during the loop ends it at its new end.
static int textstep(lua_State* L)
{
    Closure* cl = curr_func(L);
    Object* text = objectvalue(&cl->c.upvals[0]);
    uint32_t position;
    uint32_t start = textresume(L, text, uint32_t(nvalue(&cl->c.upvals[1])), &position);
    uint32_t size;
    const char* data = textdata(text, &size);
    if (start >= size)
        return 0;

    size_t end = clusterend(data, size, start);
    setnvalue(&cl->c.upvals[1], double(end));
    setnvalue(&cl->c.upvals[2], double(position + 1));

    lua_pushinteger(L, int(position));
    lua_pushlstring(L, data + start, end - start);
    return 2;
}

static int textgraphemes(lua_State* L, Object* text)
{
    lua_settop(L, 1);
    lua_pushinteger(L, 0);
    lua_pushinteger(L, 1);
    lua_pushcclosure(L, textstep, "graphemes", 3);
    return 1;
}

// What `text:words` counts as a word
enum WordMode
{
    WordsUax29,
    WordsName,
    WordsAscii,
};

// Whether `codepoint` can start a name (`start`) or continue one, by the rule the lexer reads names with
static bool namecodepoint(int32_t codepoint, bool start)
{
    if (codepoint == '_')
        return true;
    return start ? Luau::Unicode::isIdentifierStart(codepoint) : Luau::Unicode::isIdentifierContinue(codepoint);
}

static bool isasciiword(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

// The first word that starts at byte `at` or after it, as the bytes from `*start` to `*end`. False when there's none.
// In WordsUax29 mode `at` must be a word boundary.
static bool findword(
    const char* data,
    size_t size,
    size_t at,
    WordMode mode,
    size_t* start,
    size_t* end
)
{
    while (at < size)
    {
        size_t next = at;
        bool found = false;
        if (mode == WordsUax29)
        {
            next = Luau::Unicode::nextWordBoundary(data, size, at);
            found = Luau::Unicode::isWordLike(data + at, next - at);
        }
        else if (mode == WordsName)
        {
            found = namecodepoint(Luau::Unicode::decodeUtf8(data, size, next), true);
            for (size_t after = next; found && next < size && namecodepoint(Luau::Unicode::decodeUtf8(data, size, after), false);)
                next = after;
        }
        else
        {
            found = isasciiword(data[at]);
            next = at + 1;
            while (found && next < size && isasciiword(data[next]))
                next++;
        }

        if (found)
        {
            *start = at;
            *end = next;
            return true;
        }
        at = next;
    }
    return false;
}

// Whether the name at byte `at` started before it: a name character comes first in the run of them that holds `at`
static bool insidename(const char* data, size_t size, size_t at)
{
    size_t next = at;
    if (at == 0 || !namecodepoint(Luau::Unicode::decodeUtf8(data, size, next), false))
        return false;

    while (at > 0)
    {
        size_t start = at - 1;
        while (start > 0 && (data[start] & 0xC0) == 0x80)
            start--;
        size_t end = start;
        int32_t codepoint = Luau::Unicode::decodeUtf8(data, size, end);
        if (!namecodepoint(codepoint, false))
            return false;
        if (namecodepoint(codepoint, true))
            return true;
        at = start;
    }
    return false;
}

// The end of the word that holds byte `at` and started before it, or `at` itself when no word does. In WordsUax29 mode
// it segments from the last ASCII space or line break before `at`, which always ends a word.
static size_t wordendbefore(const char* data, size_t size, size_t at, WordMode mode)
{
    if (at == 0 || at >= size)
        return at;

    if (mode == WordsAscii)
    {
        size_t end = at;
        while (end < size && isasciiword(data[at - 1]) && isasciiword(data[end]))
            end++;
        return end;
    }
    if (mode == WordsName)
    {
        if (!insidename(data, size, at))
            return at;
        size_t end = at;
        for (size_t after = end; end < size && namecodepoint(Luau::Unicode::decodeUtf8(data, size, after), false);)
            end = after;
        return end;
    }

    size_t start = at;
    while (start > 0 && data[start - 1] != ' ' && data[start - 1] != '\t' && data[start - 1] != '\n' && data[start - 1] != '\r')
        start--;
    while (start < at)
    {
        size_t end = Luau::Unicode::nextWordBoundary(data, size, start);
        if (end > at)
            return Luau::Unicode::isWordLike(data + start, end - start) ? end : at;
        start = end;
    }
    return at;
}

// The iterator `text:words()` gives. Its upvalues are the Text, the byte offset and position of the next cluster to read,
// the byte offset the words must end by, and the WordMode. A word that starts or ends inside a cluster is skipped.
static int textwordstep(lua_State* L)
{
    Closure* cl = curr_func(L);
    Object* text = objectvalue(&cl->c.upvals[0]);
    uint32_t position;
    size_t at = textresume(L, text, uint32_t(nvalue(&cl->c.upvals[1])), &position);
    WordMode mode = WordMode(int(nvalue(&cl->c.upvals[4])));
    uint32_t size;
    const char* data = textdata(text, &size);
    size_t to = std::min(size_t(nvalue(&cl->c.upvals[3])), size_t(size));

    size_t wordstart;
    size_t wordend;
    while (at < to && findword(data, size, at, mode, &wordstart, &wordend))
    {
        for (; at < wordstart; position++)
            at = clusterend(data, size, at);

        uint32_t wordposition = position;
        bool startsatcluster = at == wordstart;
        for (; at < wordend; position++)
            at = clusterend(data, size, at);

        bool endsatcluster = at == wordend;
        if (!startsatcluster || !endsatcluster)
            continue;
        if (wordend > to)
            break;

        setnvalue(&cl->c.upvals[1], double(at));
        setnvalue(&cl->c.upvals[2], double(position));
        lua_pushinteger(L, int(wordposition));
        pushnewtext(L, data + wordstart, wordend - wordstart);
        return 2;
    }
    setnvalue(&cl->c.upvals[1], double(to));
    return 0;
}

// `text:words(first?, last?, mode?)`: each word in the clusters from `first` (1) to `last` (the end), as its position and
// a new Text. Words cut by the range are left out. `mode` picks what a word is: "uax29" (the default) for UAX #29's
// words, "name" for the names the lexer reads, or "ascii" for runs of ASCII letters and digits.
static int textwords(lua_State* L, Object* text)
{
    static const char* const modes[] = {"uax29", "name", "ascii", NULL};
    WordMode mode = WordMode(luaL_checkoption(L, 4, "uax29", modes));
    if (mode == WordsUax29 && !Luau::Unicode::kFullUnicode)
        luaU_nofullunicode(L, "Text:words");

    uint32_t length = clustercount(L, text);
    int64_t first = relposition(L, 2, 1, length);
    int64_t last = relposition(L, 3, -1, length);
    first = std::max(first, int64_t(1));
    last = std::min(last, int64_t(length));
    uint32_t from = first > last ? 0 : clusteroffset(L, text, uint32_t(first - 1));
    uint32_t to = first > last ? 0 : clusteroffset(L, text, uint32_t(last));

    // a word that starts before `first` isn't one of the range's words: skip the rest of it
    uint32_t size;
    const char* data = textdata(text, &size);
    size_t skipto = wordendbefore(data, size, from, mode);
    while (from < to && from < skipto)
    {
        from = uint32_t(clusterend(data, size, from));
        first++;
    }

    lua_settop(L, 1);
    lua_pushnumber(L, double(from));
    lua_pushinteger(L, int(first));
    lua_pushnumber(L, double(to));
    lua_pushinteger(L, int(mode));
    lua_pushcclosure(L, textwordstep, "words", 5);
    return 1;
}

// `for position, cluster in text`: each cluster and its position. The iterator ignores the loop's state, the Text.
static int textiter(lua_State* L, Object* text)
{
    textgraphemes(L, text);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

// `text:bytes()`: a copy of the bytes as a `Vec<u8>`
static int textbytes(lua_State* L, Object* text)
{
    Object* copy = pushnewcontainer(L, builtinclass(L, LUWU_BUILTIN_VEC));
    LuauStorage* storage = luaR_storage(text);
    if (!storage || storage->count == 0)
        return 1;

    LuauStorage* bytes = newstoragelike(L, copy, storage, storage->count);
    memcpy(bytes->items, storage->items, storage->count);
    bytes->count = storage->count;
    return 1;
}

// `Text.presized(bytes)`: an empty Text with room for `bytes` bytes, so pushing that many never grows its block
static int textpresized(lua_State* L)
{
    double bytes = luaL_checknumber(L, 1);
    bool fits = bytes >= 0 && bytes <= double(kMaxTextBytes) && bytes == floor(bytes);
    if (!fits)
        raiseoutofrange(L, "Text.presized", "bytes", bytes, 0, double(kMaxTextBytes));

    Object* text = pushnewcontainer(L, builtinclass(L, LUWU_BUILTIN_TEXT));
    if (bytes > 0)
        textroom(L, text, size_t(bytes));
    return 1;
}

// `Text.from(bytes)`: a Text of the bytes of a string, a buffer or a `Vec<u8>`, which must be valid UTF-8
static int textfrom(lua_State* L)
{
    size_t size = 0;
    const char* data = NULL;
    const TValue* value = L->base;
    if (lua_type(L, 1) == LUA_TSTRING)
    {
        data = lua_tolstring(L, 1, &size);
    }
    else if (lua_isbuffer(L, 1))
    {
        data = static_cast<const char*>(lua_tobuffer(L, 1, &size));
    }
    else if (lua_gettop(L) >= 1 && ttisobject(value) && objectvalue(value)->lclass == builtinclass(L, LUWU_BUILTIN_VEC))
    {
        LuauStorage* storage = luaR_storage(objectvalue(value));
        bool holdsbytes = !storage || (storage->elementtag == LUAR_STORAGE_INTEGER && storage->elementenum == IntegerMode_U8);
        if (!holdsbytes)
            raiseinvalidtype(L, "Text.from", "bytes", value, "string, buffer or Vec of u8 integers");
        size = storage ? storage->count : 0;
        data = storage ? reinterpret_cast<const char*>(storage->items) : "";
    }
    else
    {
        raiseinvalidtype(L, "Text.from", "bytes", lua_gettop(L) >= 1 ? value : luaO_nilobject, "string, buffer or Vec of u8 integers");
    }

    size_t invalid = Luau::Unicode::findInvalidUtf8(data, size);
    if (invalid != size)
        raiseinvalidutf8(L, "Text.from", "bytes", invalid);
    // the new Text copies the bytes into a separate block
    pushnewtext(L, data, size);
    return 1;
}

// `s:text()`: a Text of a string's bytes, which must be valid UTF-8. Strings cache whether they're ASCII or valid UTF-8
// and whether they hold a carriage return (simplestring), so a string seen before isn't scanned again.
static int stringtext(lua_State* L)
{
    size_t size;
    luaL_checklstring(L, 1, &size);
    TString* ts = tsvalue(L->base);
    uint8_t state = luaU_textstate(ts);
    if (state == LUAU_TEXT_INVALID)
        raiseinvalidutf8(L, "string.text", "s", Luau::Unicode::findInvalidUtf8(getstr(ts), size));

    Object* text = pushnewcontainer(L, builtinclass(L, LUWU_BUILTIN_TEXT));
    if (size > 0)
    {
        LuauStorage* storage = textroom(L, text, size);
        memcpy(storage->items, getstr(ts), size);
        storage->count = uint32_t(size);
    }
    bool simple = simplestring(ts, state);
    setbvalue(textfield(text, kTextSimple), simple);
    setclusters(text, simple ? -2 : -1);
    return 1;
}

static const luaR_NativeMember kTextMembers[] = {
    {"storage", NULL, kPrivateField},
    {"simple", NULL, kPrivateField},
    {"index", NULL, kPrivateField},
    {"indexed", NULL, kPrivateField},
    {"clusters", NULL, kPrivateField},
    {"push", textmethod<textpush>, 0, textpushfast},
    {"insert", textmethod<textinsert>, 0},
    {"remove", textmethod<textremove>, 0},
    {"replace", textmethod<textreplace>, 0},
    {"clear", textmethod<textclear>, 0},
    {"shrink", textmethod<textshrink>, 0},
    {"len", textmethod<textlen>, 0},
    {"sub", textmethod<textsub>, 0},
    {"at", textmethod<textat>, 0},
    {"codepoint", textmethod<textcodepoint>, 0},
    {"find", textmethod<textfind>, 0},
    {"contains", textmethod<textcontains>, 0},
    {"startswith", textmethod<textaffix<false>>, 0},
    {"endswith", textmethod<textaffix<true>>, 0},
    {"equals", textmethod<textequals>, 0},
    {"split", textmethod<textsplit>, 0},
    {"uppercase", textmethod<textcase<Luau::Unicode::uppercase>>, 0},
    {"lowercase", textmethod<textcase<Luau::Unicode::lowercase>>, 0},
    {"casefold", textmethod<textcasefold>, 0},
    {"normalize", textmethod<textnormalize>, 0},
    {"reverse", textmethod<textreverse>, 0},
    {"graphemes", textmethod<textgraphemes>, 0},
    {"words", textmethod<textwords>, 0},
    {"bytes", textmethod<textbytes>, 0},
    {"clone", textmethod<textclone>, 0},
    {"pop", textmethod<textpop>, 0},
    {"front", textmethod<textfront>, 0},
    {"back", textmethod<textback>, 0},
    {"get", textmethod<textget>, 0},
    {"set", textmethod<textset>, 0},
    {"splice", textmethod<textsplice>, 0},
    {"drain", textmethod<textdrain>, 0},
    {"count", textmethod<textcount>, 0},
    {"extend", textmethod<textpush>, 0},
    {"buffer", textmethod<textbuffer>, 0},
    {"unpack", textmethod<textunpack>, 0},
    {"tostring", textmethod<texttostring>, 0},
    {"__len", textmethod<textlen>, 0},
    {"__iter", textmethod<textiter>, 0},
    {"__tostring", textmethod<texttostring>, 0},
    {"__concat", textmethod<textconcat<false>>, 0},
    {"__rconcat", textmethod<textconcat<true>>, 0},
    {"from", textfrom, LBC_CLASSMEMBER_ONVALUE},
    {"presized", textpresized, LBC_CLASSMEMBER_ONVALUE},
    {"__tostring", luaR_builtinclasstostring, LBC_CLASSMEMBER_ONVALUE},
};

// Builds a class, records it as builtin `kind`, and stores it in the library table on top of the stack.
// `typeofname` is what `typeof` gives an object of the class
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
    lua_setfield(L, -2, name);
}

Class* luaR_newdequeclass(
    lua_State* L,
    const char* name,
    const char* typeofname,
    const luaR_NativeMember* extra,
    int extracount,
    lua_CFunction init,
    luaR_ContainerFill fill
)
{
    // VecDeque's fields come first and keep their offsets (LUAR_STORAGE_MEMBER, kTypeMember), then the extra fields,
    // then VecDeque's methods, then the extra functions. VecDeque's statics build VecDeques, so they're left out.
    std::vector<luaR_NativeMember> members;
    const size_t dequecount = sizeof(kVecDequeMembers) / sizeof(kVecDequeMembers[0]);
    auto isfield = [](const luaR_NativeMember& member)
    {
        return member.method == NULL && !member.isfunction;
    };
    auto isstatic = [](const luaR_NativeMember& member)
    {
        return (member.flags & LBC_CLASSMEMBER_ONVALUE) != 0 && (member.flags & LBC_CLASSMEMBER_OBJECTS) == 0;
    };

    for (size_t i = 0; i < dequecount; ++i)
    {
        if (isfield(kVecDequeMembers[i]))
            members.push_back(kVecDequeMembers[i]);
    }
    for (int i = 0; i < extracount; ++i)
    {
        if (isfield(extra[i]))
            members.push_back(extra[i]);
    }
    for (size_t i = 0; i < dequecount; ++i)
    {
        const luaR_NativeMember& member = kVecDequeMembers[i];
        if (isfield(member) || isstatic(member))
            continue;

        // The fast methods treat a container without a block as empty, which a container whose entries aren't built yet
        // isn't. Its methods go through the C functions, which build them first (checkdeque).
        luaR_NativeMember method = member;
        method.fast = NULL;
        members.push_back(method);
    }
    for (int i = 0; i < extracount; ++i)
    {
        if (!isfield(extra[i]))
            members.push_back(extra[i]);
    }

    Class* classdef = luaR_newbuiltinclass(L, name, members.data(), int(members.size()), init ? init : vecdequeinit);
    classdef->typeofname = luaS_new(L, typeofname);
    classdef->fill = fill;
    return classdef;
}

void luaR_dequeinit(lua_State* L, Object* dq, Class* elementclass, uint32_t size)
{
    // allocated before `dq` changes, so running out of memory leaves it without a storage kind, to be filled again
    LuauStorage* storage = elementclass ? allocstorage(L, dq, luaR_slotshiftfortag(LUA_TOBJECT), size) : NULL;
    initstorage(L, dq, LUAR_STORAGE_RING);
    if (storage)
    {
        storage->elementtag = LUA_TOBJECT;
        storage->elementclass = elementclass;
        setstoragetyped(L, dq, storage);
    }
}

void luaR_dequepushback(lua_State* L, Object* dq, const TValue* value)
{
    LuauStorage* storage = luaR_storage(dq);
    if (storage)
    {
        checkelement(L, dq, storage, value);
        storage = reservestorage(L, dq, storage->count + 1);
    }
    else
    {
        storage = newstorage(L, dq, value);
    }
    storeentry(L, dq, storage, luaR_storageslot(storage, storage->count), value);
    storage->count++;
}

// Builds a builtin class the library uses without exporting it. `typeof` gives "object" for its objects, and it's
// opaque.
template<size_t N>
static void addinternalclass(lua_State* L, LuwuBuiltinClass kind, const char* name, const luaR_NativeMember (&members)[N], lua_CFunction init)
{
    Class* classdef = luaR_newbuiltinclass(L, name, members, int(N), init);
    classdef->isopaque = true;
    L->global->builtinclasses[kind] = classdef;
    lua_pop(L, 1);
}

int luaopen_collections(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    lua_createtable(L, 0, 3);
    addclass(L, LUWU_BUILTIN_ORDEREDMAP, "OrderedMap", "orderedmap", kOrderedMapMembers, orderedmapinit);
    addclass(L, LUWU_BUILTIN_VEC, "Vec", "vec", kVecMembers, vecinit);
    addclass(L, LUWU_BUILTIN_VECDEQUE, "VecDeque", "vecdeque", kVecDequeMembers, vecdequeinit);
    addinternalclass(L, LUWU_BUILTIN_GROUPS, "Groups", kGroupsMembers, groupsinit);
    // Luwu Text needs `u8` integers for its bytes and the Unicode text functions for its case and grapheme methods
    if (FFlag::DebugLuwuIntegers && FFlag::DebugLuwuUnicodeText)
    {
        addclass(L, LUWU_BUILTIN_TEXT, "Text", "text", kTextMembers, textinit);

        // `("foo"):text()`: the string library opens first, and its table is every string's `__index`
        lua_getglobal(L, LUA_STRLIBNAME);
        if (lua_istable(L, -1))
        {
            lua_pushcfunction(L, stringtext, "text");
            lua_setfield(L, -2, "text");
        }
        lua_pop(L, 1);
    }

    lua_pushvalue(L, -1);
    lua_setglobal(L, LUA_COLLECTIONSLIBNAME);
    return 1;
}

int luaopen_bundle(lua_State* L)
{
    LuaOpeningBuiltins opening(L);

    addbundleclasses(L);

    lua_createtable(L, 0, 5);
    luaL_register(L, NULL, kBundleFunctions);

    lua_pushvalue(L, -1);
    lua_setglobal(L, LUA_BUNDLELIBNAME);
    return 1;
}
