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

// How many declarations one LuwuTagArray holds
static const int kMaxDeclarations = LUAY_PLAIN_ID;

// The index of an unused entry. Can move the array.
template<typename Info>
static int newentry(lua_State* L, LuwuTagArray<Info>& tags)
{
    if (tags.firstfree >= 0)
    {
        int index = tags.firstfree;
        tags.firstfree = tags.infos[index].nextfree;
        return index;
    }

    if (tags.count >= kMaxDeclarations)
        luaG_raisetoolarge(
            L, LUWU_ERRORAT_RUNNING, double(tags.count) + 1, luaG_errortext(L, "Too many tag declarations; the limit is %d", kMaxDeclarations)
        );

    if (tags.count == tags.capacity)
    {
        int newcapacity = tags.capacity ? tags.capacity * 2 : 16;

        // each size is updated right after its array: the other allocation can raise
        int newwords = (newcapacity + 31) / 32;
        if (newwords > tags.markwords)
        {
            luaM_reallocarray(L, tags.marks, tags.markwords, newwords, uint32_t, 0);
            memset(tags.marks + tags.markwords, 0, (newwords - tags.markwords) * sizeof(uint32_t));
            tags.markwords = newwords;
        }

        luaM_reallocarray(L, tags.infos, tags.capacity, newcapacity, Info, 0);
        tags.capacity = newcapacity;
    }

    return tags.count++;
}

int luaY_register(lua_State* L, TString* name, TString* field, bool pinned)
{
    global_State* g = L->global;
    int id = newentry(L, g->tags.full);

    LuwuTagInfo& info = g->tags.full.infos[id];
    info = {};
    info.name = name;
    info.field = field;
    info.nextfree = -1;
    info.pinned = pinned;

    // marking may have passed the code declaring it already, so this cycle keeps it
    luaC_marktag(g, id);
    return id;
}

int luaY_registerplain(lua_State* L, TString* name)
{
    global_State* g = L->global;
    int index = newentry(L, g->tags.plain);
    g->tags.plain.infos[index] = {name, -1};

    int id = index | LUAY_PLAIN_ID;
    luaC_marktag(g, id);
    return id;
}

static int registerlike(lua_State* L, int source)
{
    global_State* g = L->global;
    bool plain = luaY_isplain(source);

    // Registering allocates only when the registry grows. Garbage declarations could use up the ids before the heap's size
    // starts a collection. Each declaration brings the next collection closer by the size of its entry, plus enough that a
    // large heap is collected about once per million declarations. A stopped collector (SIZE_MAX) stays stopped.
    size_t debt = (plain ? sizeof(LuwuPlainTagInfo) : sizeof(LuwuTagInfo)) + (g->totalbytes >> 20);
    if (g->GCthreshold != SIZE_MAX)
        g->GCthreshold -= g->GCthreshold > debt ? debt : g->GCthreshold;

    if (plain)
        return luaY_registerplain(L, luaY_name(g, source));

    // copied because registering can move the registry
    LuwuTagInfo info = *luaY_info(g, source);
    int id = luaY_register(L, info.name, info.field, /* pinned= */ false);
    // only a tag with a `with` body has private parts
    if (LUAU_UNLIKELY(info.privatefield || info.privateconstructor))
    {
        LuwuTagInfo* made = luaY_info(g, id);
        made->privatefield = info.privatefield;
        made->privateconstructor = info.privateconstructor;
    }
    if (info.traits)
        luaY_settraits(L, id, info.traits);
    return id;
}

template<typename Info>
static bool isfull(const LuwuTagArray<Info>& tags)
{
    return tags.firstfree < 0 && tags.count >= kMaxDeclarations;
}

void luaY_reserveid(lua_State* L)
{
    global_State* g = L->global;
    bool outofids = isfull(g->tags.plain) || isfull(g->tags.full);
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
        LuwuTagInfo* info = luaY_info(g, id);
        LUAU_ASSERT(info->field);
        info->fielddefault = clvalue(fielddefault);
        luaC_tagbarrier(g, id, obj2gco(clvalue(fielddefault)));
    }

    luaC_checkGC(L);
}

void luaY_settraits(lua_State* L, int id, LuaTable* traits)
{
    LuwuTagInfo& info = *luaY_info(L->global, id);
    info.traits = traits;
    info.hookspending = !ttisnil(luaH_getnum(traits, -1));
    luaC_tagbarrier(L->global, id, obj2gco(traits));
}

bool luaY_implements(global_State* g, const TValue* sym, const LuauClass* trait)
{
    const LuaTable* traits = luaY_traitsof(g, sym);
    return traits && luaR_tagtraitentry(traits, trait);
}

void luaY_setouterclass(lua_State* L, int id, LuauClass* outerclass)
{
    luaY_info(L->global, id)->outerclass = outerclass;
    luaC_tagbarrier(L->global, id, obj2gco(outerclass));
}

void luaY_settag(lua_State* L, TValue* out, int id, const TValue* payload)
{
    LUAU_ASSERT(luaY_isregistered(L->global, id));
    int header = int(unsigned(id) << LUAY_ID_SHIFT);

    if (!payload)
    {
        out->value.gc = NULL;
        out->extra[0] = header | (luaY_field(L->global, id) ? LUAY_PAYLOAD_CONSTRUCTOR : LUAY_PAYLOAD_ABSENT);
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
        luaG_privateconstructorerror(L, L->base, info->name, luaR_ownerof(luaR_callinglua(L)));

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
    TValue* fn = &L->global->tags.construct;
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

    const TValue* call = luaT_gettmbyobj(L, func, TM_CALL);

    // a tag singleton that isn't a constructor gets a `__call` only from a trait
    if (ttisnil(call) && !luaY_field(L->global, tagid(func)))
    {
        const char* name = getstr(luaY_name(L->global, tagid(func)));
        // a NotCallable has the name of what was called, the kind of name, and the value
        TValue fields[3];
        setnilvalue(&fields[0]);
        setnilvalue(&fields[1]);
        setobj(L, &fields[2], func);
        luaG_raisewithvalues(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_NOTCALLABLE, LUWU_NAME_NONE, fields, 3,
            luaG_errortext(L, "Can't call tag '%s': it's a value, so write '%s' without parentheses", name, name)
        );
    }

    return call;
}

void luaY_index(lua_State* L, const TValue* sym, const TValue* key, StkId val, const Closure* accessor)
{
    if (ttisstring(key) && luaY_readpublicfield(L->global, sym, tsvalue(key), val))
        return;

    if (!ttisstring(key))
    {
        TValue fields[2];
        setobj(L, &fields[0], sym);
        setobj(L, &fields[1], key);
        luaG_raisewithvalues(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDKEY, 0, fields, 2,
            luaG_errortext(
                L,
                "Can't index tag '%s' with a %s: its field is read by name",
                getstr(luaY_name(L->global, tagid(sym))),
                luaT_objtypename(L, key)
            )
        );
    }

    if (luaY_isplain(tagid(sym)))
        luaG_missingmembererror(L, sym, key);

    const LuwuTagInfo* info = luaY_info(L->global, tagid(sym));
    if (info->traits && luaR_readtagmember(L, sym, tsvalue(key), accessor, val))
        return;

    TValue payload;
    if (tsvalue(key) == info->field && luaY_getpayload(sym, &payload))
    {
        if (info->privatefield && !luaR_ownstag(info->traits, accessor))
            luaG_privatetagaccesserror(L, key, sym, accessor);

        setobj2s(L, val, &payload);
        return;
    }

    luaG_missingmembererror(L, sym, key);
}

bool luaY_istype(const TValue* type)
{
    return ttistag(type) && !taghaspayload(type);
}

bool luaY_canreceive(const TValue* sym, bool classmethod)
{
    return classmethod ? luaY_istype(sym) : !ttistagconstructor(sym);
}

bool luaY_isinstance(const TValue* value, const TValue* type)
{
    // `Some` only makes tags: it isn't an instance
    if (!ttistag(value) || ttistagconstructor(value))
        return false;

    LUAU_ASSERT(luaY_istype(type));
    return tagid(type) == tagid(value);
}

void luaY_pushdeclaration(lua_State* L, const TValue* sym)
{
    luaY_settag(L, L->top, tagid(sym), NULL);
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
    luaM_freearray(L, g->tags.plain.infos, g->tags.plain.capacity, LuwuPlainTagInfo, 0);
    luaM_freearray(L, g->tags.plain.marks, g->tags.plain.markwords, uint32_t, 0);
    luaM_freearray(L, g->tags.full.infos, g->tags.full.capacity, LuwuTagInfo, 0);
    luaM_freearray(L, g->tags.full.marks, g->tags.full.markwords, uint32_t, 0);
}
