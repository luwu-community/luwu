// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ltag.h"

#include "lclass.h"
#include "lfunc.h"
#include "ldebug.h"
#include "lgc.h"
#include "lmem.h"
#include "lnumutils.h"
#include "lstate.h"
#include "ltable.h"
#include "ltm.h"

#include "lualib.h"
#include "lbytecode.h"

#include <string.h>

// One mark bit per id
static int markwords(int capacity)
{
    return (capacity + 31) / 32;
}

static int newid(lua_State* L)
{
    global_State* g = L->global;

    if (g->tagfree >= 0)
    {
        int id = g->tagfree;
        g->tagfree = g->tags[id].nextfree;
        return id;
    }

    if (g->tagcount >= LUAY_MAX_ID)
        luaG_runerror(L, "Too many tag declarations; the limit is %d", LUAY_MAX_ID);

    if (g->tagcount == g->tagcapacity)
    {
        int newcapacity = g->tagcapacity ? g->tagcapacity * 2 : 16;
        int oldwords = markwords(g->tagcapacity);
        int newwords = markwords(newcapacity);

        luaM_reallocarray(L, g->tags, g->tagcapacity, newcapacity, LuwuTagInfo, 0);
        luaM_reallocarray(L, g->tagmarks, oldwords, newwords, uint32_t, 0);
        memset(g->tagmarks + oldwords, 0, (newwords - oldwords) * sizeof(uint32_t));
        g->tagcapacity = newcapacity;
    }

    return g->tagcount++;
}

int luaY_register(lua_State* L, TString* name, TString* field, LuauClass* lclass, bool pinned)
{
    int id = newid(L);
    global_State* g = L->global;
    // a tag class's field is its first member
    bool privatefield = field && lclass && lclass->memberflags && (lclass->memberflags[0] & LBC_CLASSMEMBER_PRIVATE);

    LuwuTagInfo& info = g->tags[id];
    info = {};
    info.name = name;
    info.field = field;
    info.lclass = lclass;
    info.nextfree = -1;
    info.pinned = pinned;
    info.privatefield = privatefield;

    // marking may have passed the code declaring it already, so this cycle keeps it
    luaC_marktag(g, id);
    return id;
}

static int registerlike(lua_State* L, int source)
{
    global_State* g = L->global;

    // Registering allocates only when the registry grows. Garbage declarations could use up the ids before the heap's size
    // starts a collection. Each declaration brings the next collection closer by the size of its entry, plus enough that a
    // large heap is collected about once per million declarations. A stopped collector (SIZE_MAX) stays stopped.
    size_t debt = sizeof(LuwuTagInfo) + (g->totalbytes >> 20);
    if (g->GCthreshold != SIZE_MAX)
        g->GCthreshold -= g->GCthreshold > debt ? debt : g->GCthreshold;

    // copied because registering can move the registry
    LuwuTagInfo info = *luaY_info(g, source);
    LUAU_ASSERT(!info.lclass);
    int id = luaY_register(L, info.name, info.field, NULL, /* pinned= */ false);
    if (info.traits)
        luaY_settraits(L, id, info.traits);
    return id;
}

void luaY_reserveid(lua_State* L)
{
    global_State* g = L->global;
    bool outofids = g->tagfree < 0 && g->tagcount >= LUAY_MAX_ID;
    if (outofids && g->GCthreshold != SIZE_MAX)
        luaC_fullgc(L);
}

void luaY_declare(lua_State* L, StkId ra, const TValue* like, const TValue* fielddefault)
{
    global_State* g = L->global;

    if (like)
    {
        ptrdiff_t slot = savestack(L, ra);
        ptrdiff_t defaultslot = fielddefault ? savestack(L, fielddefault) : 0;
        luaY_reserveid(L);
        ra = restorestack(L, slot);
        fielddefault = fielddefault ? restorestack(L, defaultslot) : NULL;

        luaY_settag(L, ra, registerlike(L, tagid(like)), NULL);
    }

    if (fielddefault)
    {
        int id = tagid(ra);
        LUAU_ASSERT(g->tags[id].field && luaY_namedbytag(luaY_info(g, id)));
        g->tags[id].fielddefault = clvalue(fielddefault);
        luaC_tagbarrier(g, id, obj2gco(clvalue(fielddefault)));
    }

    luaC_checkGC(L);
}

const LuwuTagInfo* luaY_info(global_State* g, int id)
{
    LUAU_ASSERT(unsigned(id) < unsigned(g->tagcount) && g->tags[id].name);
    return &g->tags[id];
}

void luaY_settraits(lua_State* L, int id, LuaTable* traits)
{
    LUAU_ASSERT(luaY_namedbytag(luaY_info(L->global, id)));
    LuwuTagInfo& info = L->global->tags[id];
    info.traits = traits;
    info.hookspending = !ttisnil(luaH_getnum(traits, -1));
    luaC_tagbarrier(L->global, id, obj2gco(traits));
}

bool luaY_implements(global_State* g, const TValue* sym, const LuauClass* trait)
{
    const LuwuTagInfo* info = luaY_info(g, tagid(sym));
    if (info->lclass)
        return luaR_implements(info->lclass, trait);

    return info->traits && luaR_tagtraitentry(info->traits, trait);
}

void luaY_setouterclass(lua_State* L, int id, LuauClass* outerclass)
{
    LUAU_ASSERT(luaY_namedbytag(luaY_info(L->global, id)));
    L->global->tags[id].outerclass = outerclass;
    luaC_tagbarrier(L->global, id, obj2gco(outerclass));
}

void luaY_settag(lua_State* L, TValue* out, int id, const TValue* payload)
{
    LUAU_ASSERT(unsigned(id) < unsigned(L->global->tagcount));
    int header = id << LUAY_ID_SHIFT;

    if (!payload)
    {
        out->value.gc = NULL;
        out->extra[0] = header | (L->global->tags[id].field ? LUAY_PAYLOAD_CONSTRUCTOR : LUAY_PAYLOAD_ABSENT);
        out->tt = LUA_TTAG;
        return;
    }

    if (luaY_needsbox(ttype(payload)))
    {
        LuaTable* box = luaH_new(L, 1, 0);
        setobj(L, &box->array[0], payload);
        out->value.gc = obj2gco(box);
        out->extra[0] = header | LUAY_PAYLOAD_BOXED;
        out->tt = LUA_TGCTAG;
        return;
    }

    luaY_settagdirect(out, id, payload);
}

void luaY_newtag(lua_State* L, LuauClass* classdef, TValue* out, const TValue* value)
{
    TValue field = *value;
    if (ttisnil(&field) && classdef->memberdefaults)
        setobj(L, &field, &classdef->memberdefaults[0]);

    luaY_settag(L, out, classdef->tagid, &field);
}

int luaY_getpayload(const TValue* sym, TValue* out)
{
    int tag = tagpayloadtt(sym);

    if (tag >= LUAY_PAYLOAD_CONSTRUCTOR)
        return 0;

    if (tag == LUAY_PAYLOAD_BOXED)
    {
        const LuaTable* box = &sym->value.gc->h;
        *out = box->array[0];
        return 1;
    }

    luaY_unboxedpayload(sym, out);
    return 1;
}

// Makes the tag from the constructor at the bottom of the stack and the field's value at the top
static int finishconstruct(lua_State* L)
{
    LUAU_ASSERT(ttistagconstructor(L->base));
    luaC_checkGC(L);
    luaC_threadbarrier(L);
    StkId value = L->top - 1;
    luaY_settag(L, value, tagid(L->base), value);
    return 1;
}

// The stack is the constructor and the argument or what `__wrap` returned. A nil one takes the field's default.
static int constructfrom(lua_State* L)
{
    LUAU_ASSERT(L->top - L->base == 2);
    Closure* fielddefault = luaY_info(L->global, tagid(L->base))->fielddefault;
    if (!ttisnil(L->top - 1) || !fielddefault)
        return finishconstruct(L);

    // A default is any expression and can yield. One that calls this same constructor reaches the limit on C calls.
    // Its result lands above the nil. constructcont tells by that slot that the default ran.
    luaC_threadbarrier(L);
    setclvalue(L, L->top, fielddefault);
    L->top++;
    return luaL_callyieldable(L, 0, 1);
}

static int constructcont(lua_State* L, int status)
{
    return L->top - L->base == 2 ? constructfrom(L) : finishconstruct(L);
}

// `Some(...)` where the compiler didn't know that `Some` is a constructor. It drops extra arguments and reads a missing one
// as nil, like a function does. A `__wrap` in the tag's `with` body gets every argument.
static int construct(lua_State* L)
{
    LUAU_ASSERT(L->top > L->base && ttistagconstructor(L->base));
    const LuwuTagInfo* info = luaY_info(L->global, tagid(L->base));

    if (info->privateconstructor && !luaR_ownstag(info->traits, luaR_callinglua(L)))
        luaG_privateconstructorerror(L, info->name);

    if (const TValue* wrap = info->traits ? luaR_tagwrap(L, info->traits) : NULL)
    {
        luaL_checkstack(L, 1, "too many arguments");
        luaC_threadbarrier(L);
        setobj2s(L, L->top, wrap);
        L->top++;
        lua_insert(L, 2);
        return luaL_callyieldable(L, lua_gettop(L) - 2, 1);
    }

    lua_settop(L, 2);
    return constructfrom(L);
}

static const TValue* constructfunction(lua_State* L)
{
    TValue* fn = &L->global->tagconstruct;
    if (ttisnil(fn))
    {
        Closure* cl = luaF_newCclosure(L, 0, L->global->mainthread->gt);
        cl->c.f = construct;
        cl->c.cont = constructcont;
        cl->c.debugname = "tag";
        setclvalue(L, fn, cl);
    }
    return fn;
}

const TValue* luaY_gettmcall(lua_State* L, const TValue* func)
{
    if (ttistagconstructor(func))
        return constructfunction(L);

    const LuwuTagInfo* info = luaY_info(L->global, tagid(func));
    const TValue* call = luaT_gettmbyobj(L, func, TM_CALL);

    // a bodyless tag gets a `__call` only from a trait it implements
    if (ttisnil(call) && !info->field)
        luaG_runerror(L, "Can't call tag '%s': it's a value, so write '%s' without parentheses", getstr(info->name), getstr(info->name));

    return call;
}

void luaY_newclasstag(lua_State* L, LuauClass* classdef, StkId ra, int form, uint32_t aux)
{
    const LuwuTagInfo* info = luaY_info(L->global, classdef->tagid);

    if (form == LBC_NEWOBJECT_ALLOC)
        luaG_runerror(L, "Tag class '%s' can't implement traits yet", getstr(info->name));

    // the object `__init` filled in
    if (form == LBC_NEWOBJECT_TAG)
    {
        LUAU_ASSERT(ttisobject(ra) && objectvalue(ra)->lclass == classdef);
        TValue field;
        setobj(L, &field, &luaR_members(objectvalue(ra))[0]);
        luaY_settag(L, ra, classdef->tagid, &field);
        return;
    }

    // FIELDS passes the field's value, and DEFAULT a table of fields, when it has an argument
    TValue field;
    setnilvalue(&field);
    if (aux == 1 && form == LBC_NEWOBJECT_FIELDS)
    {
        setobj(L, &field, ra + 1);
    }
    else if (aux == 1 && ttistable(ra + 1))
    {
        setobj(L, &field, luaH_getstr(hvalue(ra + 1), info->field));
    }

    if (ttisnil(&field) && classdef->memberdefaults)
        setobj(L, &field, &classdef->memberdefaults[0]);

    luaY_settag(L, ra, classdef->tagid, &field);
}

void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor)
{
    if (ttisstring(key) && luaY_readpublicfield(L->global, sym, tsvalue(key), val))
        return;

    const LuwuTagInfo* info = luaY_info(L->global, tagid(sym));
    const char* name = getstr(info->name);

    if (!ttisstring(key))
        luaG_runerror(L, "Can't index tag '%s' with a %s: its field is read by name", name, luaT_objtypename(L, key));

    if (info->traits && luaR_readtagmember(L, sym, tsvalue(key), accessor, val))
        return;

    // A tag class's field is its first member, and the members after the fields are on the class value
    const LuauClass* lclass = info->lclass;
    if (lclass)
    {
        const TValue* offsettval = luaH_get(lclass->memberstooffset, key);
        uint32_t offset = ttisnil(offsettval) ? UINT32_MAX : uint32_t(nvalue(offsettval));

        if (offset < lclass->numberofobjectmembers)
            luaR_checkprivateaccessfast(L, key, lclass, accessor, offset);

        if (offset >= lclass->numberofinstancemembers && offset < lclass->numberofobjectmembers)
        {
            setobj2s(L, val, &lclass->staticmembers[offset - lclass->numberofinstancemembers]);
            return;
        }
    }

    TValue payload;
    if (tsvalue(key) == info->field && luaY_getpayload(sym, &payload))
    {
        if (info->privatefield && !lclass && !luaR_ownstag(info->traits, accessor))
            luaG_privateaccesserror(L, key, info->name, "tag");

        setobj2s(L, val, &payload);
        return;
    }

    if (tsvalue(key) == info->field && ttistagconstructor(sym))
    {
        // TODO: replace with Error.MissingMember in try-expressions
        luaG_runerror(L, "Can't read '%s' of '%s' itself: call '%s(...)' to make a tag that holds one", svalue(key), name, name);
    }

    // a tag class's value misses a member as its objects would
    if (!luaY_namedbytag(info))
        luaG_missingmembererror(L, sym, key);

    luaG_runerror(L, "Tag '%s' has no field '%s'", name, svalue(key));
}

l_noret luaY_assignerror(lua_State* L, const TValue* sym, const TValue* key)
{
    const LuwuTagInfo* info = luaY_info(L->global, tagid(sym));

    if (ttisstring(key) && tsvalue(key) == info->field && !luaY_namedbytag(info))
        luaG_constassignerror(L, sym, key);

    const LuauClass* lclass = info->lclass;
    if (luaY_namedbytag(info) || !ttisstring(key))
        luaG_runerror(L, "Can't assign to tag '%s': tags can't be changed", getstr(info->name));

    const TValue* offset = luaH_get(lclass->memberstooffset, key);
    if (ttisnil(offset) || uint32_t(nvalue(offset)) >= lclass->numberofobjectmembers)
        luaG_missingmembererror(L, sym, key);

    luaG_indexerror(L, sym, key);
}

bool luaY_istype(global_State* g, const TValue* type)
{
    if (ttisclass(type))
        return classvalue(type)->tagid >= 0;

    return ttistag(type) && !taghaspayload(type);
}

bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type)
{
    if (ttisclass(type))
        return luaY_istagof(value, classvalue(type));

    // `Some` only makes tags: it isn't an instance
    if (!ttistag(value) || ttistagconstructor(value))
        return false;

    LUAU_ASSERT(luaY_istype(g, type));
    return tagid(type) == tagid(value);
}

void luaY_declaration(lua_State* L, int id, TValue* out)
{
    const LuwuTagInfo* info = luaY_info(L->global, id);
    if (luaY_namedbytag(info))
    {
        luaY_settag(L, out, id, NULL);
    }
    else
    {
        setclassvalue(L, out, info->lclass);
    }
}

void luaY_pushdeclaration(lua_State* L, const TValue* sym)
{
    luaY_declaration(L, tagid(sym), L->top);
    L->top++;
}

// Equality and hashing walk a chain of nested tags in a loop: a payload can be another tag, nested as deep as a list
int luaY_rawequal(const TValue* t1, const TValue* t2)
{
    TValue a = *t1;
    TValue b = *t2;

    for (;;)
    {
        // The same declaration, payload tag and integer mode
        if (ttype(&a) != ttype(&b) || a.extra[0] != b.extra[0])
            return 0;

        TValue p1, p2;
        if (!luaY_getpayload(&a, &p1))
            return 1;

        luaY_getpayload(&b, &p2);
        if (!ttistag(&p1))
            return luaO_rawequalObj(&p1, &p2);

        a = p1;
        b = p2;
    }
}

bool luaY_hasnan(const TValue* sym)
{
    TValue value = *sym;
    TValue payload;
    while (luaY_getpayload(&value, &payload))
    {
        if (ttisnumber(&payload))
            return luai_numisnan(nvalue(&payload));

        if (ttisvector(&payload))
            return luai_vecisnan(vvalue(&payload));

        if (!ttistag(&payload))
            return false;

        value = payload;
    }
    return false;
}

unsigned luaY_hash(const TValue* sym)
{
    TValue value = *sym;
    unsigned h = 0;

    for (;;)
    {
        h = (h * 0x01000193u) ^ (unsigned(tagid(&value)) * 0x9E3779B1u);

        TValue payload;
        if (!luaY_getpayload(&value, &payload))
            return h;

        if (!ttistag(&payload))
            return h ^ (luaR_valuehash(&payload) + 0x7F4A7C15u + (h << 6) + (h >> 2));

        value = payload;
    }
}

void luaY_free(lua_State* L)
{
    global_State* g = L->global;
    luaM_freearray(L, g->tags, g->tagcapacity, LuwuTagInfo, 0);
    luaM_freearray(L, g->tagmarks, markwords(g->tagcapacity), uint32_t, 0);
}
