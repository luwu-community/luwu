// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lstate.h"

// Luwu Tags (rfcs/tags.md): a tag is a value with at most one const payload that compares by declaration and
// payload. It lives in the TValue: `extra[0]` holds the declaration's id and the payload's type tag, and `value` holds the
// payload's value. A payload that's a GC object makes the tag a LUA_TGCTAG, so the GC traces it like the payload
// itself; any other payload, or none, makes it a LUA_TTAG.
//
// The encoding is in lobject.h (`tagid`, `tagpayloadtt`).

// What a declaration registered: its name for tostring/typeof, the field its values hold, and the class holding a
// `tag class`'s methods or the traits another tag implements. A freed entry has no name.
struct LuwuTagInfo
{
    TString* name;
    TString* field;           // `count` for `tag Wins(count: number)`, NULL for `tag Continue`
    struct LuauClass* lclass; // the class of a `tag class`, else NULL
    // The traits a tag without a class implements, NULL when it has none. The tag runs the traits' functions themselves.
    // The runs of one declaration share the table while the traits' fields keep the recorded values. One write reaches a
    // finished table: a nil slot gets the trait's value when an enum around the tag declares the field below it
    // (luaR_givetagfield). It holds:
    // - 1 and up: the traits, the listed ones first and then the ones they need
    // - 0: how many of them the declaration lists
    // - -1 and down: the traits with an `__implemented` hook, needed traits first
    // - a trait: `true`, or a table from the member offsets (plus 1) of its fields on the class value to the values the
    //   fields had when the tag implemented the trait
    struct LuaTable* traits;
    int nextfree;             // once freed, the next freed id, or -1
    bool pinned;              // declared by the embedder or a builtin library, so the GC never frees it
    bool privatefield;        // only the code of the tag class or the `with` body may read `field`
    bool privateconstructor;  // only the code of the `with` body may call the constructor
    bool hookspending;        // the traits' `__implemented` hooks haven't run for this tag yet
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the class or trait a tag is declared in. NULL at the top
    // level, and for a tag class, whose LuauClass::outerclass says it.
    struct LuauClass* outerclass;
    // Gives the field its value when a call on the constructor passes nil. NULL for a field without a default, and when
    // every call was compiled with the default in place.
    struct Closure* fielddefault;
};

// Whether code names the declaration by a tag, not by a class
inline bool luaY_namedbytag(const LuwuTagInfo* info)
{
    return !info->lclass;
}

// The tag class `sym` is a value of, or NULL
inline struct LuauClass* luaY_classof(global_State* g, const TValue* sym)
{
    return g->tags.infos[tagid(sym)].lclass;
}

// The traits of the tag `sym` (LuwuTagInfo::traits), or NULL. A constructor (`Some`) isn't one of the values it makes. It
// stands for the class value where code expects one, as in `Some.make()` for a trait's `function make(Self)`.
inline const struct LuaTable* luaY_traitsof(global_State* g, const TValue* sym)
{
    return g->tags.infos[tagid(sym)].traits;
}

// The class of an object or of a tag class's value, NULL for anything else
inline struct LuauClass* luaY_instanceclass(global_State* g, const TValue* o)
{
    if (ttisobject(o))
        return objectvalue(o)->lclass;

    return ttistag(o) ? luaY_classof(g, o) : NULL;
}

// The id of the builtin `kind` when it's a tag, and otherwise -1. Only `Some` and `Ok` can be tags.
inline int luaY_builtinid(const global_State* g, LuwuBuiltinClass kind)
{
    return kind == LUWU_BUILTIN_SOME ? g->tags.some : kind == LUWU_BUILTIN_OK ? g->tags.ok : -1;
}

// Whether `Some(...)`, `Ok(...)`, or the builtin class `kind` made `value`. A constructor isn't one of the tags it makes.
LUAU_FORCEINLINE bool luaY_isbuiltin(const global_State* g, const TValue* value, LuwuBuiltinClass kind)
{
    if (ttistag(value))
        return !ttistagconstructor(value) && tagid(value) == luaY_builtinid(g, kind);

    return ttisobject(value) && objectvalue(value)->lclass == g->builtinclasses[kind];
}

// Whether `value` is a tag of the tag class `classdef`. A constructor (`Some`) isn't one of the tags it makes.
LUAU_FORCEINLINE bool luaY_istagof(const TValue* value, const LuauClass* classdef)
{
    return ttistag(value) && !ttistagconstructor(value) && tagid(value) == classdef->tagid;
}

// Registers a declaration and returns its id, reusing a freed one first. Raises when every id is taken. A pinned
// declaration is never freed; any other lasts while the GC reaches a value of it, its class or a constant holding it.
LUAI_FUNC int luaY_register(lua_State* L, TString* name, TString* field, struct LuauClass* lclass, bool pinned);
LUAI_FUNC const LuwuTagInfo* luaY_info(global_State* g, int id);
// Frees the ids of unreachable declarations with a full collection when every id is taken. The collection can move
// the stack.
LUAI_FUNC void luaY_reserveid(lua_State* L);
// DECLARETAG. With `like`, declares a new tag that has its name and field and writes the tag to `ra`. Without it, `ra`
// already holds the tag. `fielddefault` is the function that computes the tag's default. Can run the collector.
LUAI_FUNC void luaY_declare(lua_State* L, StkId ra, const TValue* like, const TValue* fielddefault);
// Gives the tag `id` the traits it implements (LuwuTagInfo::traits)
LUAI_FUNC void luaY_settraits(lua_State* L, int id, struct LuaTable* traits);
// Whether the tag or constructor `sym` implements `trait`, listed or implied through `needs`
LUAI_FUNC bool luaY_implements(global_State* g, const TValue* sym, const struct LuauClass* trait);
// Says that the tag `id` is declared in the body of `outerclass`. The tag isn't a tag class.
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
    const LuwuTagInfo& info = g->tags.infos[tagid(sym)];
    if (tagpayloadtt(sym) >= LUAY_PAYLOAD_BOXED || key != info.field || info.privatefield)
        return false;

    luaY_unboxedpayload(sym, out);
    return true;
}

// Writes the tag with declaration `id` and `payload` to `out`. A NULL payload builds the value naming the declaration: the
// tag `Continue` itself, or the constructor `Wins` when it has a field.
LUAI_FUNC void luaY_settag(lua_State* L, TValue* out, int id, const TValue* payload);

// Writes the payload of `sym` to `out` and returns 1, or returns 0 when it has none.
LUAI_FUNC int luaY_getpayload(const TValue* sym, TValue* out);

// What a call on the tag `func` runs: the function that builds a tag for a constructor, and otherwise the `__call` of the
// tag's class or traits. Raises for a tag that holds nothing.
LUAI_FUNC const TValue* luaY_gettmcall(lua_State* L, const TValue* func);

// NEWTAG's slow path: writes the tag of `classdef` holding `value` to `out`, which may be `value` itself. A nil value
// takes the field's default, and a payload that's boxed allocates.
LUAI_FUNC void luaY_newtag(lua_State* L, struct LuauClass* classdef, TValue* out, const TValue* value);

// NEWOBJECT for a tag class: writes the tag its FIELDS or DEFAULT `form` builds from the `aux` values above
// `ra` to `ra`, or the TAG form builds from the object `__init` filled in. A missing or nil field takes the field's
// default.
LUAI_FUNC void luaY_newclasstag(lua_State* L, struct LuauClass* classdef, StkId ra, int form, uint32_t aux);

// `sym[key]`: the payload for the field's name. Any other name reads a member that objects of the tag class, or of a class
// with the tag's traits, could read.
// Raises for any other key, and for a private member `accessor` can't read.
LUAI_FUNC void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor);

// Whether `type` names a kind of tag: a tag class, a constructor (`Wins`), or a tag that holds nothing (`Continue`)
LUAI_FUNC bool luaY_istype(global_State* g, const TValue* type);
// `class.isinstance(value, type)` for a tag `type` (luaY_istype). `Continue` matches itself, and a constructor only the
// tags it makes.
LUAI_FUNC bool luaY_isinstance(global_State* g, const TValue* value, const TValue* type);
// Writes the value naming declaration `id` to `out`: its tag class, its constructor, or the tag itself when it holds nothing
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
