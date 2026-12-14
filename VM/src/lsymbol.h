// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lstate.h"

// Luwu Symbols (rfcs/symbols.md): a symbol is a value with at most one const payload that compares by declaration and
// payload. It lives in the TValue: `extra[0]` holds the declaration's id and the payload's tag, and `value` holds the
// payload's value. A payload that's a GC object makes the symbol a LUA_TGCSYMBOL, so the GC traces it like the payload
// itself; any other payload, or none, makes it a LUA_TSYMBOL.
//
// The encoding is in lobject.h (`symbolid`, `symbolpayloadtag`).

// What a declaration registered: its name for tostring/typeof, and the class holding a `symbol class`'s methods. A
// freed entry has no name.
struct LuwuSymbolInfo
{
    TString* name;
    TString* field;           // `count` for `symbol Wins(count: number)`, NULL for `symbol Continue`
    struct LuauClass* lclass; // NULL for a bodyless `symbol`
    bool pinned;              // declared by the embedder or a builtin library, so the GC never frees it
    int nextfree;             // once freed, the next freed id, or -1
};

// The symbol class of `sym`, NULL for a bodyless symbol
inline struct LuauClass* luaY_classof(global_State* g, const TValue* sym)
{
    return g->symbols[symbolid(sym)].lclass;
}

// The class of an object or of a symbol class's value, NULL for anything else
inline struct LuauClass* luaY_instanceclass(global_State* g, const TValue* o)
{
    if (ttisobject(o))
        return objectvalue(o)->lclass;

    return ttissymbol(o) ? luaY_classof(g, o) : NULL;
}

// Registers a declaration and returns its id, reusing a freed one first. Raises when every id is taken. A pinned
// declaration is never freed; any other lasts while the GC reaches a value of it, its class or a constant holding it.
LUAI_FUNC int luaY_register(lua_State* L, TString* name, TString* field, struct LuauClass* lclass, bool pinned);
LUAI_FUNC const LuwuSymbolInfo* luaY_info(global_State* g, int id);

// Writes the symbol with declaration `id` and `payload` to `out`. A NULL payload builds the payload-less value: a
// bodyless `symbol Continue`, or the constructor `Wins` itself.
LUAI_FUNC void luaY_setsymbol(lua_State* L, TValue* out, int id, const TValue* payload);

// Writes the payload of `sym` to `out` and returns 1, or returns 0 when it has none.
LUAI_FUNC int luaY_getpayload(const TValue* sym, TValue* out);

// What a call on the symbol `func` runs: its symbol class's `__call`. Raises for a bodyless symbol.
LUAI_FUNC const TValue* luaY_gettmcall(lua_State* L, const TValue* func);

// NEWOBJECT for a symbol class: writes the symbol its FIELDS or DEFAULT `form` builds from the `aux` values above
// `ra` to `ra`, or the SYMBOL form builds from the object `__init` filled in. A missing or nil field takes the field's
// default.
LUAI_FUNC void luaY_newclasssymbol(lua_State* L, struct LuauClass* classdef, StkId ra, int form, uint32_t aux);

// `sym[key]`: the payload for the field's name, and a symbol class's functions and the members its objects could read.
// Raises for any other key, and for a private member `accessor` can't read.
LUAI_FUNC void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor);

// Whether `type` names a kind of symbol: a symbol class, or a bodyless symbol (`Continue`), which is its one value
LUAI_FUNC bool luaY_istype(global_State* g, const TValue* type);
// `class.isinstance(value, type)` for a symbol `type` (luaY_istype). A bodyless symbol matches itself.
LUAI_FUNC bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type);
// Writes the value naming declaration `id` to `out`: its symbol class, the bodyless symbol itself, or nil for a symbol an
// embedder declared with a field and no class (lua_newsymboltype)
LUAI_FUNC void luaY_declaration(lua_State* L, int id, TValue* out);
// `class.of(sym)`: pushes the declaration of `sym` (luaY_declaration)
LUAI_FUNC void luaY_pushdeclaration(lua_State* L, const TValue* sym);

// `sym[key] = value`, which always raises: the field is const, and a symbol class's other members are read-only
// through its values, as through its objects
LUAI_FUNC l_noret luaY_assignerror(lua_State* L, const TValue* sym, const TValue* key);

// Two symbols are equal when they come from the same declaration and their payloads are raw-equal
LUAI_FUNC int luaY_rawequal(const TValue* t1, const TValue* t2);
// Whether the payload at the end of `sym`'s chain of nested symbols is NaN or a vector with a NaN component. Such a
// symbol never equals itself, so it can't be a table key.
LUAI_FUNC bool luaY_hasnan(const TValue* sym);
LUAI_FUNC unsigned luaY_hash(const TValue* sym);

LUAI_FUNC void luaY_free(lua_State* L);
