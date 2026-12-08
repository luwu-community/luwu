// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lsymbol.h"

#include "lclass.h"
#include "lfunc.h"
#include "ldebug.h"
#include "lgc.h"
#include "lmem.h"
#include "lstate.h"
#include "ltable.h"
#include "ltm.h"

#include "lbytecode.h"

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

int luaY_register(lua_State* L, TString* name, TString* field, LuauClass* lclass)
{
    global_State* g = L->global;

    if (g->symbolcount >= LUAY_MAX_ID)
        luaG_runerror(L, "Too many symbol declarations; the limit is %d", LUAY_MAX_ID);

    if (g->symbolcount == g->symbolcapacity)
    {
        int newcapacity = g->symbolcapacity ? g->symbolcapacity * 2 : 16;
        luaM_reallocarray(L, g->symbols, g->symbolcapacity, newcapacity, LuwuSymbolInfo, 0);
        g->symbolcapacity = newcapacity;
    }

    int id = g->symbolcount++;
    g->symbols[id] = {name, field, lclass};

    // The registry is a GC root that markroot has already read when the declaration runs mid-cycle, so the atomic
    // phase marks it again
    g->symbolsgray = true;
    return id;
}

const LuwuSymbolInfo* luaY_info(global_State* g, int id)
{
    LUAU_ASSERT(unsigned(id) < unsigned(g->symbolcount));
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

// A call on a symbol constructor: the constructor is the first argument and the payload the second, nil when missing
static int constructsymbol(lua_State* L)
{
    const TValue* constructor = L->base;
    const TValue* payload = L->base + 1 < L->top ? L->base + 1 : luaO_nilobject;
    LUAU_ASSERT(ttissymbol(constructor) && !symbolhaspayload(constructor));

    TValue sym;
    luaY_setsymbol(L, &sym, symbolid(constructor), payload);
    setobj2s(L, L->top, &sym);
    L->top++;
    return 1;
}

const TValue* luaY_gettmcall(lua_State* L, const TValue* func)
{
    global_State* g = L->global;

    if (!symbolhaspayload(func))
    {
        const LuwuSymbolInfo* info = luaY_info(g, symbolid(func));
        if (!info->field)
            luaG_runerror(L, "Can't call symbol '%s': it has no field, so write '%s' without parentheses", getstr(info->name), getstr(info->name));

        if (ttisnil(&g->symbolconstructor))
        {
            Closure* cl = luaF_newCclosure(L, 0, L->gt);
            cl->c.f = constructsymbol;
            cl->c.debugname = "symbol";
            setclvalue(L, &g->symbolconstructor, cl);
        }

        return &g->symbolconstructor;
    }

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

    if (tsvalue(key) == info->field)
    {
        TValue payload;
        if (!luaY_getpayload(sym, &payload))
            luaG_runerror(L, "Can't read '%s' from the constructor '%s'; read it from a value, like '%s(...).%s'", getstr(info->field), name, name, getstr(info->field));

        setobj2s(L, val, &payload);
        return;
    }

    luaG_runerror(L, "Symbol '%s' has no field '%s'", name, svalue(key));
}

bool luaY_istype(const TValue* type)
{
    return (ttisclass(type) && classvalue(type)->symbolid >= 0) || (ttissymbol(type) && !symbolhaspayload(type));
}

bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type)
{
    if (!ttissymbol(value))
        return false;

    if (ttisclass(type))
        return classvalue(type)->symbolid == symbolid(value);

    LUAU_ASSERT(luaY_istype(type));
    if (symbolid(type) != symbolid(value))
        return false;

    return luaY_info(g, symbolid(type))->field ? symbolhaspayload(value) : true;
}

void luaY_pushdeclaration(lua_State* L, const TValue* sym)
{
    if (LuauClass* lclass = luaY_classof(L->global, sym))
    {
        setclassvalue(L, L->top, lclass);
    }
    else
    {
        luaY_setsymbol(L, L->top, symbolid(sym), NULL);
    }
    L->top++;
}

int luaY_rawequal(const TValue* t1, const TValue* t2)
{
    // The same declaration, payload tag and integer mode
    if (ttype(t1) != ttype(t2) || t1->extra[0] != t2->extra[0])
        return 0;

    TValue p1, p2;
    if (!luaY_getpayload(t1, &p1))
        return 1;

    luaY_getpayload(t2, &p2);
    return luaO_rawequalObj(&p1, &p2);
}

unsigned luaY_hash(const TValue* sym)
{
    unsigned h = unsigned(symbolid(sym)) * 0x9E3779B1u;

    TValue payload;
    if (luaY_getpayload(sym, &payload))
        h ^= luaR_valuehash(&payload) + 0x7F4A7C15u + (h << 6) + (h >> 2);

    return h;
}

void luaY_free(lua_State* L)
{
    global_State* g = L->global;
    luaM_freearray(L, g->symbols, g->symbolcapacity, LuwuSymbolInfo, 0);
}
