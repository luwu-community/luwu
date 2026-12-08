// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lstate.h"

// Luwu Symbols (rfcs/symbols.md): a symbol is a value with at most one const payload that compares by declaration and
// payload. It lives in the TValue: `extra[0]` holds the declaration's id and the payload's tag, and `value` holds the
// payload's value. A payload that's a GC object makes the symbol a LUA_TGCSYMBOL, so the GC traces it like the payload
// itself; any other payload, or none, makes it a LUA_TSYMBOL.
//
// The encoding is in lobject.h (`symbolid`, `symbolpayloadtag`).

// What a declaration registered: its name for tostring/typeof, and the class holding a `symbol class`'s methods
struct LuwuSymbolInfo
{
    TString* name;
    struct LuauClass* lclass; // NULL for a bodyless `symbol`
    bool hasfield;            // a constructor: `symbol Wins(count: number)`, not `symbol Continue`
};

// Registers a declaration and returns its id. Raises when every id is taken.
LUAI_FUNC int luaY_register(lua_State* L, TString* name, struct LuauClass* lclass, bool hasfield);
LUAI_FUNC const LuwuSymbolInfo* luaY_info(global_State* g, int id);

// Writes the symbol with declaration `id` and `payload` to `out`. A NULL payload builds the payload-less value: a
// bodyless `symbol Continue`, or the constructor `Wins` itself.
LUAI_FUNC void luaY_setsymbol(lua_State* L, TValue* out, int id, const TValue* payload);

// Writes the payload of `sym` to `out` and returns 1, or returns 0 when it has none.
LUAI_FUNC int luaY_getpayload(const TValue* sym, TValue* out);

// Two symbols are equal when they come from the same declaration and their payloads are raw-equal
LUAI_FUNC int luaY_rawequal(const TValue* t1, const TValue* t2);
LUAI_FUNC unsigned luaY_hash(const TValue* sym);

LUAI_FUNC void luaY_free(lua_State* L);
