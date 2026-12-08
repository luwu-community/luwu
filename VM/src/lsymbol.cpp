// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lsymbol.h"

#include "lclass.h"
#include "ldebug.h"
#include "lgc.h"
#include "lmem.h"
#include "lstate.h"
#include "ltable.h"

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

int luaY_register(lua_State* L, TString* name, LuauClass* lclass, bool hasfield)
{
    global_State* g = L->global;

    if (g->symbolcount >= LUAY_MAX_ID)
        luaG_runerror(L, "too many symbol declarations (the limit is %d)", LUAY_MAX_ID);

    if (g->symbolcount == g->symbolcapacity)
    {
        int newcapacity = g->symbolcapacity ? g->symbolcapacity * 2 : 16;
        luaM_reallocarray(L, g->symbols, g->symbolcapacity, newcapacity, LuwuSymbolInfo, 0);
        g->symbolcapacity = newcapacity;
    }

    int id = g->symbolcount++;
    g->symbols[id] = {name, lclass, hasfield};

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
