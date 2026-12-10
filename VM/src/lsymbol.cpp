// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lsymbol.h"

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

// A payload that needs `extra` itself can't share the symbol's TValue
static bool needsbox(int tag)
{
    switch (tag)
    {
#if LUA_VECTOR_DOUBLE == 0
    case LUA_TVECTOR:
#endif
    case LUA_TLIGHTUSERDATA:
    case LUA_TSYMBOL:
    case LUA_TGCSYMBOL:
        return true;
    default:
        return false;
    }
}

// One mark bit per id
static int markwords(int capacity)
{
    return (capacity + 31) / 32;
}

static int newid(lua_State* L)
{
    global_State* g = L->global;

    if (g->symbolfree >= 0)
    {
        int id = g->symbolfree;
        g->symbolfree = g->symbols[id].nextfree;
        return id;
    }

    if (g->symbolcount >= LUAY_MAX_ID)
        luaG_runerror(L, "Too many symbol declarations; the limit is %d", LUAY_MAX_ID);

    if (g->symbolcount == g->symbolcapacity)
    {
        int newcapacity = g->symbolcapacity ? g->symbolcapacity * 2 : 16;
        int oldwords = markwords(g->symbolcapacity);
        int newwords = markwords(newcapacity);

        luaM_reallocarray(L, g->symbols, g->symbolcapacity, newcapacity, LuwuSymbolInfo, 0);
        luaM_reallocarray(L, g->symbolmarks, oldwords, newwords, uint32_t, 0);
        memset(g->symbolmarks + oldwords, 0, (newwords - oldwords) * sizeof(uint32_t));
        g->symbolcapacity = newcapacity;
    }

    return g->symbolcount++;
}

int luaY_register(lua_State* L, TString* name, TString* field, LuauClass* lclass, bool pinned)
{
    int id = newid(L);
    global_State* g = L->global;
    g->symbols[id] = {name, field, lclass, pinned, -1};

    // marking may have passed the code declaring it already, so this cycle keeps it
    luaC_marksymbol(g, id);
    return id;
}

const LuwuSymbolInfo* luaY_info(global_State* g, int id)
{
    LUAU_ASSERT(unsigned(id) < unsigned(g->symbolcount) && g->symbols[id].name);
    return &g->symbols[id];
}

void luaY_setsymbol(lua_State* L, TValue* out, int id, const TValue* payload)
{
    LUAU_ASSERT(unsigned(id) < unsigned(L->global->symbolcount));
    int header = id << LUAY_ID_SHIFT;

    if (!payload)
    {
        out->value.gc = NULL;
        out->extra[0] = header | LUAY_PAYLOAD_ABSENT;
        out->tt = LUA_TSYMBOL;
        return;
    }

    int tag = ttype(payload);

    if (needsbox(tag))
    {
        LuaTable* box = luaH_new(L, 1, 0);
        setobj(L, &box->array[0], payload);
        out->value.gc = obj2gco(box);
        out->extra[0] = header | LUAY_PAYLOAD_BOXED;
        out->tt = LUA_TGCSYMBOL;
        return;
    }

    int mode = ttisinteger(payload) ? payload->extra[0] : 0;
    out->value = payload->value;
    out->extra[0] = header | (mode << LUAY_TAG_BITS) | tag;
    out->tt = iscollectable(payload) ? LUA_TGCSYMBOL : LUA_TSYMBOL;
}

int luaY_getpayload(const TValue* sym, TValue* out)
{
    int tag = symbolpayloadtag(sym);

    if (tag == LUAY_PAYLOAD_ABSENT)
        return 0;

    if (tag == LUAY_PAYLOAD_BOXED)
    {
        const LuaTable* box = &sym->value.gc->h;
        *out = box->array[0];
        return 1;
    }

    out->value = sym->value;
    out->extra[0] = (unsigned(sym->extra[0]) >> LUAY_TAG_BITS) & ((1 << LUAY_MODE_BITS) - 1);
    out->tt = tag;
    return 1;
}

const TValue* luaY_gettmcall(lua_State* L, const TValue* func)
{
    const LuwuSymbolInfo* info = luaY_info(L->global, symbolid(func));
    if (!info->lclass && !symbolhaspayload(func))
        luaG_runerror(L, "Can't call symbol '%s': it's a value, so write '%s' without parentheses", getstr(info->name), getstr(info->name));

    return luaT_gettmbyobj(L, func, TM_CALL);
}

void luaY_newclasssymbol(lua_State* L, LuauClass* classdef, StkId ra, int form, uint32_t aux)
{
    const LuwuSymbolInfo* info = luaY_info(L->global, classdef->symbolid);

    if (form == LBC_NEWOBJECT_ALLOC)
        luaG_runerror(L, "Symbol class '%s' can't implement traits yet", getstr(info->name));

    if (!info->field)
    {
        luaY_setsymbol(L, ra, classdef->symbolid, NULL);
        return;
    }

    // the object `__init` filled in
    if (form == LBC_NEWOBJECT_SYMBOL)
    {
        LUAU_ASSERT(ttisobject(ra) && objectvalue(ra)->lclass == classdef);
        TValue field;
        setobj(L, &field, &luaR_members(objectvalue(ra))[0]);
        luaY_setsymbol(L, ra, classdef->symbolid, &field);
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

    luaY_setsymbol(L, ra, classdef->symbolid, &field);
}

void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor)
{
    const LuwuSymbolInfo* info = luaY_info(L->global, symbolid(sym));
    const char* name = getstr(info->name);

    if (!ttisstring(key))
        luaG_runerror(L, "Can't index symbol '%s' with a %s: its field is read by name", name, luaT_objtypename(L, key));

    // A symbol class's field is its first member, and the members after the fields are on the class value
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

    // a symbol class's value misses a member as its objects would
    if (lclass)
        luaG_missingmembererror(L, sym, key);

    luaG_runerror(L, "Symbol '%s' has no field '%s'", name, svalue(key));
}

l_noret luaY_assignerror(lua_State* L, const TValue* sym, const TValue* key)
{
    const LuwuSymbolInfo* info = luaY_info(L->global, symbolid(sym));

    if (ttisstring(key) && tsvalue(key) == info->field)
        luaG_constassignerror(L, sym, key);

    const LuauClass* lclass = info->lclass;
    if (!lclass || !ttisstring(key))
        luaG_runerror(L, "Can't assign to symbol '%s': symbols can't be changed", getstr(info->name));

    const TValue* offset = luaH_get(lclass->memberstooffset, key);
    if (ttisnil(offset) || uint32_t(nvalue(offset)) >= lclass->numberofobjectmembers)
        luaG_missingmembererror(L, sym, key);

    luaG_indexerror(L, sym, key);
}

bool luaY_istype(global_State* g, const TValue* type)
{
    if (ttisclass(type))
        return classvalue(type)->symbolid >= 0;

    return ttissymbol(type) && !symbolhaspayload(type) && !luaY_info(g, symbolid(type))->field;
}

bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type)
{
    if (!ttissymbol(value))
        return false;

    if (ttisclass(type))
        return classvalue(type)->symbolid == symbolid(value);

    LUAU_ASSERT(luaY_istype(g, type));
    return symbolid(type) == symbolid(value);
}

void luaY_declaration(lua_State* L, int id, TValue* out)
{
    const LuwuSymbolInfo* info = luaY_info(L->global, id);
    if (info->lclass)
    {
        setclassvalue(L, out, info->lclass);
    }
    else if (!info->field)
    {
        luaY_setsymbol(L, out, id, NULL);
    }
    else
    {
        setnilvalue(out);
    }
}

void luaY_pushdeclaration(lua_State* L, const TValue* sym)
{
    luaY_declaration(L, symbolid(sym), L->top);
    L->top++;
}

// Equality and hashing walk a chain of nested symbols in a loop: a payload can be another symbol, nested as deep as a list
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
        if (!ttissymbol(&p1))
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

        if (!ttissymbol(&payload))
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
        h = (h * 0x01000193u) ^ (unsigned(symbolid(&value)) * 0x9E3779B1u);

        TValue payload;
        if (!luaY_getpayload(&value, &payload))
            return h;

        if (!ttissymbol(&payload))
            return h ^ (luaR_valuehash(&payload) + 0x7F4A7C15u + (h << 6) + (h >> 2));

        value = payload;
    }
}

void luaY_free(lua_State* L)
{
    global_State* g = L->global;
    luaM_freearray(L, g->symbols, g->symbolcapacity, LuwuSymbolInfo, 0);
    luaM_freearray(L, g->symbolmarks, markwords(g->symbolcapacity), uint32_t, 0);
}
