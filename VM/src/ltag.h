// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lstate.h"

// Luwu Tags (rfcs/tags.md): a tag is a value with at most one const payload that compares by declaration and
// payload. It lives in the TValue: `extra[0]` holds the declaration's id and the payload's type tag, and `value` holds the
// payload's value. A payload that's a GC object makes the tag a LUA_TGCTAG, so the GC traces it like the payload
// itself; any other payload, or none, makes it a LUA_TTAG.
//
// The encoding is in lobject.h (`tagid`, `tagpayloadtt`).

// What a declaration registered: its name for tostring/typeof, and the class holding a `tag class`'s methods. A
// freed entry has no name.
struct LuwuTagInfo
{
    TString* name;
    TString* field;           // `count` for `tag Wins(count: number)`, NULL for `tag Continue`
    // The class of a `tag class`. A bodyless tag that implements traits has one too, holding the traits' functions. That
    // one is hidden: code is always given the tag instead (luaY_declaration). NULL for any other bodyless tag.
    struct LuauClass* lclass;
    bool pinned;              // declared by the embedder or a builtin library, so the GC never frees it
    int nextfree;             // once freed, the next freed id, or -1
    TString* readablefield;   // `field` when code anywhere may read it, so a read needn't ask who's reading; else NULL
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the class or trait a bodyless tag is declared in. NULL at
    // the top level, and for a tag class, whose LuauClass::outerclass says it.
    struct LuauClass* outerclass;
};

// The tag class of `sym`, or a bodyless tag's hidden class. NULL for a bodyless tag that implements nothing.
inline struct LuauClass* luaY_classof(global_State* g, const TValue* sym)
{
    return g->tags[tagid(sym)].lclass;
}

// The class of an object or of a tag class's value, NULL for anything else
inline struct LuauClass* luaY_instanceclass(global_State* g, const TValue* o)
{
    if (ttisobject(o))
        return objectvalue(o)->lclass;

    return ttistag(o) ? luaY_classof(g, o) : NULL;
}

// Registers a declaration and returns its id, reusing a freed one first. Raises when every id is taken. A pinned
// declaration is never freed; any other lasts while the GC reaches a value of it, its class or a constant holding it.
LUAI_FUNC int luaY_register(lua_State* L, TString* name, TString* field, struct LuauClass* lclass, bool pinned);
LUAI_FUNC const LuwuTagInfo* luaY_info(global_State* g, int id);
// Gives the bodyless tag `id` the class holding the functions of the traits it implements (LuwuTagInfo::lclass)
LUAI_FUNC void luaY_sethiddenclass(lua_State* L, int id, struct LuauClass* lclass);
// Says that the bodyless tag `id` is declared in the body of `outerclass`
LUAI_FUNC void luaY_setouterclass(lua_State* L, int id, struct LuauClass* outerclass);

// Whether a payload of type `tag` can't share the tag's TValue, so luaY_settag boxes it
inline bool luaY_needsbox(int tag)
{
    switch (tag)
    {
#if LUA_VECTOR_DOUBLE == 0
    case LUA_TVECTOR:
#endif
    case LUA_TLIGHTUSERDATA:
    case LUA_TTAG:
    case LUA_TGCTAG:
        return true;
    default:
        return false;
    }
}

// Writes the tag of declaration `id` holding `payload`, which isn't boxed (luaY_needsbox), to `out`. `out` may be
// `payload` itself, so every part of `payload` is read before anything is written.
inline void luaY_settagdirect(TValue* out, int id, const TValue* payload)
{
    int tt = ttype(payload);
    LUAU_ASSERT(!luaY_needsbox(tt));
    unsigned mode = ttisinteger(payload) ? unsigned(payload->extra[0]) : 0;
    int outtt = iscollectable(payload) ? LUA_TGCTAG : LUA_TTAG;
    Value value = payload->value;

    out->value = value;
    out->extra[0] = int((unsigned(id) << LUAY_ID_SHIFT) | (mode << LUAY_TAG_BITS) | unsigned(tt));
    out->tt = outtt;
}

// Writes the payload of `sym`, which isn't absent or boxed, to `out`. `out` may be `sym` itself, so every part of
// `sym` is read before anything is written.
inline void luaY_unboxedpayload(const TValue* sym, TValue* out)
{
    int tt = tagpayloadtt(sym);
    LUAU_ASSERT(tt < LUAY_PAYLOAD_BOXED);
    int mode = (unsigned(sym->extra[0]) >> LUAY_TAG_BITS) & ((1 << LUAY_MODE_BITS) - 1);
    Value value = sym->value;

    out->value = value;
    out->extra[0] = mode;
    out->tt = tt;
}

// The fast path of `sym.key`: writes the field to `out` when `key` names a public field and the payload isn't boxed.
// Returns false for every other read, which luaY_index does.
LUAU_FORCEINLINE bool luaY_readpublicfield(global_State* g, const TValue* sym, const TString* key, TValue* out)
{
    if (tagpayloadtt(sym) >= LUAY_PAYLOAD_BOXED || key != g->tags[tagid(sym)].readablefield)
        return false;

    luaY_unboxedpayload(sym, out);
    return true;
}

// Writes the tag with declaration `id` and `payload` to `out`. A NULL payload builds the payload-less value: a
// bodyless `tag Continue`, or the constructor `Wins` itself.
LUAI_FUNC void luaY_settag(lua_State* L, TValue* out, int id, const TValue* payload);

// Writes the payload of `sym` to `out` and returns 1, or returns 0 when it has none.
LUAI_FUNC int luaY_getpayload(const TValue* sym, TValue* out);

// What a call on the tag `func` runs: its tag class's `__call`. Raises for a bodyless tag.
LUAI_FUNC const TValue* luaY_gettmcall(lua_State* L, const TValue* func);

// NEWTAG's slow path: writes the tag of `classdef` holding `value` to `out`, which may be `value` itself. A nil value
// takes the field's default, and a payload that's boxed allocates.
LUAI_FUNC void luaY_newtag(lua_State* L, struct LuauClass* classdef, TValue* out, const TValue* value);

// NEWOBJECT for a tag class: writes the tag its FIELDS or DEFAULT `form` builds from the `aux` values above
// `ra` to `ra`, or the TAG form builds from the object `__init` filled in. A missing or nil field takes the field's
// default.
LUAI_FUNC void luaY_newclasstag(lua_State* L, struct LuauClass* classdef, StkId ra, int form, uint32_t aux);

// `sym[key]`: the payload for the field's name, and a tag class's functions and the members its objects could read.
// Raises for any other key, and for a private member `accessor` can't read.
LUAI_FUNC void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor);

// Whether `type` names a kind of tag: a tag class, or a bodyless tag (`Continue`), which is its one value
LUAI_FUNC bool luaY_istype(global_State* g, const TValue* type);
// `class.isinstance(value, type)` for a tag `type` (luaY_istype). A bodyless tag matches itself.
LUAI_FUNC bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type);
// Writes the value naming declaration `id` to `out`: its tag class, the bodyless tag itself, or nil for a tag an
// embedder declared with a field and no class (lua_newtagtype)
LUAI_FUNC void luaY_declaration(lua_State* L, int id, TValue* out);
// `class.of(sym)`: pushes the declaration of `sym` (luaY_declaration)
LUAI_FUNC void luaY_pushdeclaration(lua_State* L, const TValue* sym);

// `sym[key] = value`, which always raises: the field is const, and a tag class's other members are read-only
// through its values, as through its objects
LUAI_FUNC l_noret luaY_assignerror(lua_State* L, const TValue* sym, const TValue* key);

// Two tags are equal when they come from the same declaration and their payloads are raw-equal
LUAI_FUNC int luaY_rawequal(const TValue* t1, const TValue* t2);
// Whether the payload at the end of `sym`'s chain of nested tags is NaN or a vector with a NaN component. Such a
// tag never equals itself, so it can't be a table key.
LUAI_FUNC bool luaY_hasnan(const TValue* sym);
LUAI_FUNC unsigned luaY_hash(const TValue* sym);

LUAI_FUNC void luaY_free(lua_State* L);
