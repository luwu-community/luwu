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

#include "lbytecode.h"

#include <string.h>

// A payload that needs `extra` itself can't share the tag's TValue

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
    g->tags[id] = {name, field, lclass, pinned, -1, privatefield ? NULL : field, NULL};

    // marking may have passed the code declaring it already, so this cycle keeps it
    luaC_marktag(g, id);
    return id;
}

const LuwuTagInfo* luaY_info(global_State* g, int id)
{
    LUAU_ASSERT(unsigned(id) < unsigned(g->tagcount) && g->tags[id].name);
    return &g->tags[id];
}

void luaY_sethiddenclass(lua_State* L, int id, LuauClass* lclass)
{
    LUAU_ASSERT(!luaY_info(L->global, id)->field && !luaY_info(L->global, id)->lclass);
    lclass->tagid = id;
    L->global->tags[id].lclass = lclass;
    luaC_tagbarrier(L->global, id, obj2gco(lclass));
}

void luaY_setouterclass(lua_State* L, int id, LuauClass* outerclass)
{
    LUAU_ASSERT(!luaY_info(L->global, id)->field);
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
        out->extra[0] = header | LUAY_PAYLOAD_ABSENT;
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

    if (tag == LUAY_PAYLOAD_ABSENT)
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

const TValue* luaY_gettmcall(lua_State* L, const TValue* func)
{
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

    if (!info->field)
    {
        luaY_settag(L, ra, classdef->tagid, NULL);
        return;
    }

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
        setobj2s(L, val, &payload);
        return;
    }

    // a tag class's value misses a member as its objects would
    if (lclass && info->field)
        luaG_missingmembererror(L, sym, key);

    luaG_runerror(L, "Tag '%s' has no field '%s'", name, svalue(key));
}

l_noret luaY_assignerror(lua_State* L, const TValue* sym, const TValue* key)
{
    const LuwuTagInfo* info = luaY_info(L->global, tagid(sym));

    if (ttisstring(key) && tsvalue(key) == info->field)
        luaG_constassignerror(L, sym, key);

    const LuauClass* lclass = info->lclass;
    if (!lclass || !info->field || !ttisstring(key))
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

    return ttistag(type) && !taghaspayload(type) && !luaY_info(g, tagid(type))->field;
}

bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type)
{
    if (!ttistag(value))
        return false;

    if (ttisclass(type))
        return classvalue(type)->tagid == tagid(value);

    LUAU_ASSERT(luaY_istype(g, type));
    return tagid(type) == tagid(value);
}

void luaY_declaration(lua_State* L, int id, TValue* out)
{
    const LuwuTagInfo* info = luaY_info(L->global, id);
    if (!info->field)
    {
        luaY_settag(L, out, id, NULL);
    }
    else if (info->lclass)
    {
        setclassvalue(L, out, info->lclass);
    }
    else
    {
        setnilvalue(out);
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
