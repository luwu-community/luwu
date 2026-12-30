// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lstate.h"

// Luwu Tags (rfcs/tags.md): a tag is a value with at most one const payload that compares by declaration and
// payload. It lives in the TValue: `extra[0]` holds the declaration's id and the payload's type tag, and `value` holds the
// payload's value. A payload that's a GC object makes the tag a LUA_TGCTAG, so the GC traces it like the payload
// itself; any other payload, or none, makes it a LUA_TTAG.
//
// The encoding is in lobject.h (`tagid`, `tagpayloadtt`).

// The declaration of a plain tag (LUAY_PLAIN_ID): `tag Continue`
struct LuwuPlainTagInfo
{
    TString* name; // NULL once freed
    int nextfree;  // once freed, the next freed entry, or -1
};
static_assert(sizeof(void*) != 8 || sizeof(LuwuPlainTagInfo) == 16, "a plain tag's declaration is no bigger than a value");

// The declaration of any other tag
struct LuwuTagInfo
{
    TString* name;            // NULL once freed
    TString* field;           // `count` for `tag Wins(count: number)`, NULL for `tag Continue`
    // The traits the tag implements, NULL when it has none. The tag runs the traits' functions themselves.
    // The runs of one declaration share the table while the traits' fields keep the recorded values. One write reaches a
    // finished table: a nil slot gets the trait's value when an enum around the tag declares the field below it
    // (luaR_givetagfield). It holds:
    // - 1 and up: the traits, the listed ones first and then the ones they need
    // - 0: how many of them the declaration lists
    // - -1 and down: the traits with an `__implemented` hook, needed traits first
    // - a trait: `true`, or a table from the member offsets (plus 1) of its fields on the class value to the values the
    //   fields had when the tag implemented the trait
    // - the boolean true: the `with` body, an anonymous trait that several tags can share (luaR_tagbody)
    // - the boolean false: what the entry of the `with` body would hold. The body has no entry.
    // The constant of a tag whose body is made each run keeps a copy of the first run's table. The copy holds the body's
    // class constant in place of the body (luaR_keeptagtraits).
    struct LuaTable* traits;
    int nextfree;             // once freed, the next freed entry, or -1
    bool pinned;              // declared by the embedder or a builtin library, so the GC never frees it
    bool privatefield;        // only the code of the `with` body may read `field`
    bool privateconstructor;  // only the code of the `with` body may call the constructor
    bool hookspending : 1;    // the traits' `__implemented` hooks haven't run for this tag yet
    bool isvariant : 1;       // a variant of the enum or trait it's declared in
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the class or trait a tag is declared in. NULL at the top
    // level.
    struct Class* outerclass;
    // Gives the field its value when a call on the constructor passes nil. NULL for a field without a default, and when
    // every call was compiled with the default in place.
    struct Closure* fielddefault;
};
static_assert(sizeof(void*) != 8 || sizeof(LuwuTagInfo) == 48, "a tag's declaration should stay small");

inline bool luaY_isplain(int id)
{
    return (id & LUAY_PLAIN_ID) != 0;
}

// Whether `id` names a declaration that hasn't been freed
inline bool luaY_isregistered(const global_State* g, int id)
{
    return luaY_isplain(id) ? g->tags.plain.has(id & ~LUAY_PLAIN_ID) : g->tags.full.has(id);
}

// The declaration of a tag that isn't plain. Registering a tag can move it.
inline LuwuTagInfo* luaY_info(global_State* g, int id)
{
    LUAU_ASSERT(!luaY_isplain(id) && luaY_isregistered(g, id));
    return &g->tags.full.infos[id];
}

inline TString* luaY_name(global_State* g, int id)
{
    LUAU_ASSERT(luaY_isregistered(g, id));
    return luaY_isplain(id) ? g->tags.plain.infos[id & ~LUAY_PLAIN_ID].name : g->tags.full.infos[id].name;
}

// The name of the field that the tag's values hold, or NULL
inline TString* luaY_field(global_State* g, int id)
{
    return luaY_isplain(id) ? NULL : luaY_info(g, id)->field;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): whether the tag is a variant of the enum or trait it's declared in
inline bool luaY_isvariant(global_State* g, const TValue* sym)
{
    return !luaY_isplain(tagid(sym)) && luaY_info(g, tagid(sym))->isvariant;
}

// The traits of the tag `sym` (LuwuTagInfo::traits), or NULL. A constructor (`Some`) isn't one of the values it makes. It
// stands for the class value where code expects one, as in `Some.make()` for a trait's `function make(Self)`.
inline const struct LuaTable* luaY_traitsof(global_State* g, const TValue* sym)
{
    return luaY_isplain(tagid(sym)) ? NULL : luaY_info(g, tagid(sym))->traits;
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

// Registers a declaration that can have a field, traits, and an outer class. Returns the id and reuses a freed one first.
// Raises when every id is taken. A pinned declaration is never freed. Any other lasts while the GC reaches one of the tags or
// a constant that is one.
LUAI_FUNC int luaY_register(lua_State* L, TString* name, TString* field, bool pinned);
// The same for a plain tag. It can't get a field or traits later because its id says that it's plain.
LUAI_FUNC int luaY_registerplain(lua_State* L, TString* name);
// Frees the ids of unreachable declarations with a full collection when every id is taken. The collection can move
// the stack.
LUAI_FUNC void luaY_reserveid(lua_State* L);
// DECLARETAG. With `like`, declares a new tag that has its name and field and writes the tag to `ra`. Without it, `ra`
// already holds the tag. `fielddefault` is the function that computes the tag's default. Can run the collector.
LUAI_FUNC void luaY_declare(lua_State* L, StkId ra, const TValue* like, const TValue* fielddefault);
// Gives the tag `id` the traits it implements (LuwuTagInfo::traits)
LUAI_FUNC void luaY_settraits(lua_State* L, int id, struct LuaTable* traits);
// Whether the tag or constructor `sym` implements `trait`, listed or implied through `needs`
LUAI_FUNC bool luaY_implements(global_State* g, const TValue* sym, const struct Class* trait);
// Says that the tag `id` is declared in the body of `outerclass`.
LUAI_FUNC void luaY_setouterclass(lua_State* L, int id, struct Class* outerclass);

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
    // the id of a tag that holds a payload is the index: such a tag is never plain
    const LuwuTagInfo* infos = g->tags.full.infos;
    int id = tagid(sym);
    if (tagpayloadtt(sym) >= LUAY_PAYLOAD_BOXED || key != infos[id].field || infos[id].privatefield)
        return false;

    luaY_unboxedpayload(sym, out);
    return true;
}

// Reads the one field of `sym` into `out`, which may be `sym`. Gives false when the field is private, or the payload is
// absent or boxed.
LUAU_FORCEINLINE bool luaY_readpublicposition(global_State* g, const TValue* sym, TValue* out)
{
    if (tagpayloadtt(sym) >= LUAY_PAYLOAD_BOXED || luaY_info(g, tagid(sym))->privatefield)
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
// tag's traits. Raises for a tag that holds nothing.
LUAI_FUNC const TValue* luaY_gettmcall(lua_State* L, const TValue* func);

// `sym[key]`: the payload for the field's name. Any other name reads a member the tag gets from its traits.
// Raises for any other key, and for a private member `accessor` can't read.
LUAI_FUNC void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor);

// Whether `type` names a kind of tag: a constructor (`Wins`) or a tag that holds nothing (`Continue`)
LUAI_FUNC bool luaY_istype(const TValue* type);
// Whether a trait's function can have the tag `sym` as its receiver. With `classmethod`, the receiver is `Self`: a
// constructor or a tag that holds nothing. Otherwise it's `self`: any tag except a constructor.
LUAI_FUNC bool luaY_canreceive(const TValue* sym, bool classmethod);
// `class.isinstance(value, type)` for a tag `type` (luaY_istype). `Continue` matches itself, and a constructor only the
// tags it makes.
LUAI_FUNC bool luaY_isinstance(const TValue* value, const TValue* type);
// `class.of(sym)`: pushes the constructor that made `sym`, or the tag itself when it holds nothing
LUAI_FUNC void luaY_pushdeclaration(lua_State* L, const TValue* sym);

// Two tags are equal when they come from the same declaration and their payloads are raw-equal
LUAI_FUNC int luaY_rawequal(const TValue* t1, const TValue* t2);
// Whether the payload at the end of `sym`'s chain of nested tags is NaN or a vector with a NaN component. Such a
// tag never equals itself, so it can't be a table key.
LUAI_FUNC bool luaY_hasnan(const TValue* sym);
LUAI_FUNC unsigned luaY_hash(const TValue* sym);

LUAI_FUNC void luaY_free(lua_State* L);
