// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lclass.h"
#include "linteger.h"
#include "lfunc.h"
#include "lvm.h"

#include "lstate.h"
#include "ltag.h"
#include "lbytecode.h"
#include "lstring.h"
#include "ltable.h"
#include "lvector.h"
#include "lgc.h"
#include "ldo.h"
#include "lnumutils.h"

#include <string.h>

// limit for table tag-method chains (to avoid loops)
#define MAXTAGLOOP 100

LUAU_FASTFLAG(LuwuClasses)

const TValue* luaV_tonumber(const TValue* obj, TValue* n)
{
    double num;
    if (ttisnumber(obj))
        return obj;
    if (ttisstring(obj) && luaO_str2d(svalue(obj), &num))
    {
        setnvalue(n, num);
        return n;
    }
    else
        return NULL;
}

int luaV_tostring(lua_State* L, StkId obj)
{
    if (!ttisnumber(obj))
        return 0;
    else
    {
        char s[LUAI_MAXNUM2STR];
        double n = nvalue(obj);
        char* e = luai_num2str(s, n);
        LUAU_ASSERT(e < s + sizeof(s));
        setsvalue(L, obj, luaS_newlstr(L, s, e - s));
        return 1;
    }
}

const LUA_VECTOR_TYPE* luaV_tovector(const TValue* obj)
{
    if (ttisvector(obj))
        return vvalue(obj);

    return nullptr;
}

static StkId callTMres(lua_State* L, StkId res, const TValue* f, const TValue* p1, const TValue* p2)
{
    ptrdiff_t result = savestack(L, res);
    // using stack room beyond top is technically safe here, but for very complicated reasons:
    // * The stack guarantees EXTRA_STACK room beyond stack_last (see luaD_reallocstack) will be allocated
    // * we cannot move luaD_checkstack above because the arguments are *sometimes* pointers to the lua
    // stack and checkstack may invalidate those pointers
    // * we cannot use savestack/restorestack because the arguments are sometimes on the C++ stack
    // * during stack reallocation all of the allocated stack is copied (even beyond stack_last) so these
    // values will be preserved even if they go past stack_last
    LUAU_ASSERT((L->top + 3) < (L->stack + L->stacksize));
    setobj2s(L, L->top, f);      // push function
    setobj2s(L, L->top + 1, p1); // 1st argument
    setobj2s(L, L->top + 2, p2); // 2nd argument
    luaD_checkstack(L, 3);
    L->top += 3;
    luaD_call(L, L->top - 3, 1);
    res = restorestack(L, result);
    L->top--;
    setobj2s(L, res, L->top);
    return res;
}

static void callTM(lua_State* L, const TValue* f, const TValue* p1, const TValue* p2, const TValue* p3)
{
    // using stack room beyond top is technically safe here, but for very complicated reasons:
    // * The stack guarantees EXTRA_STACK room beyond stack_last (see luaD_reallocstack) will be allocated
    // * we cannot move luaD_checkstack above because the arguments are *sometimes* pointers to the lua
    // stack and checkstack may invalidate those pointers
    // * we cannot use savestack/restorestack because the arguments are sometimes on the C++ stack
    // * during stack reallocation all of the allocated stack is copied (even beyond stack_last) so these
    // values will be preserved even if they go past stack_last
    LUAU_ASSERT((L->top + 4) < (L->stack + L->stacksize));
    setobj2s(L, L->top, f);      // push function
    setobj2s(L, L->top + 1, p1); // 1st argument
    setobj2s(L, L->top + 2, p2); // 2nd argument
    setobj2s(L, L->top + 3, p3); // 3th argument
    luaD_checkstack(L, 4);
    L->top += 4;
    luaD_call(L, L->top - 4, 0);
}

void luaV_gettable(lua_State* L, const TValue* t, TValue* key, StkId val)
{
    luaV_gettablefor(L, t, key, val, isLua(L->ci) ? clvalue(L->ci->func) : luaR_accessor(L));
}

void luaV_gettablefor(lua_State* L, const TValue* t, TValue* key, StkId val, const Closure* accessor)
{
    int loop;
    for (loop = 0; loop < MAXTAGLOOP; loop++)
    {
        const TValue* tm;
        if (ttistable(t))
        { // `t' is a table?
            LuaTable* h = hvalue(t);

            const TValue* res = luaH_get(h, key); // do a primitive get

            if (res != luaO_nilobject)
                L->cachedslot = gval2slot(h, res); // remember slot to accelerate future lookups

            if (!ttisnil(res) // result is no nil?
                || (tm = fasttm(L, h->metatable, TM_INDEX)) == NULL)
            { // or no TM?
                setobj2s(L, val, res);
                return;
            }
            // t isn't a table, so see if it has an INDEX meta-method to look up the key with
        }
        else if (LUAU_UNLIKELY(FFlag::LuwuClasses && ttisobject(t)))
        {
            Object* inst = objectvalue(t);

            // Luwu bundles: `b[n]` reads a position; a string still finds a method
            if (luaR_isbundle(inst) && !ttisstring(key))
            {
                luaR_getbundleposition(L, inst, key, val);
                return;
            }

            const TValue* offsettval = luaH_get(inst->lclass->offsetsbyname, key);

            // Objects throw if you try to access a member that is not
            // present. Luwu Traits (rfcs/classes/traits.md): a member only the class value reads is missing too.
            if (ttisnil(offsettval) || uint32_t(nvalue(offsettval)) >= inst->lclass->objectmembercount)
            {
                setobj2s(L, val, luaR_objectmiss(L, t, key, accessor));
                return;
            }

            const uint32_t offset = uint32_t(nvalue(offsettval));
            luaR_checkobjectreadfast(L, key, inst, accessor, offset);
            setobj2s(L, val, luaR_lookupmemberatoffset(inst, offset));
            return;
        }
        // Luwu Tags (rfcs/tags.md): a tag's field reads its payload
        else if (LUAU_UNLIKELY(ttistag(t)))
        {
            luaY_index(L, t, key, val, accessor);
            return;
        }
        else if (LUAU_UNLIKELY(FFlag::LuwuClasses && ttisclass(t)))
        {
            Class* lco = classvalue(t);
            uint32_t offset = luaR_classvalueoffset(lco, key);

            // Luwu Traits (rfcs/classes/traits.md): a trait's copies of the `inherit(traits)` members of the traits it needs.
            // Resolving them may run code, which may move the stack.
            if (offset == LUAR_NOMEMBER && lco->istrait)
            {
                ptrdiff_t valslot = savestack(L, val);
                const TValue* copy = luaR_traitcopy(L, luaR_astrait(lco), key, accessor);
                setobj2s(L, restorestack(L, valslot), copy);
                return;
            }

            // Class objects throw if you try to access a member that is not
            // present.
            if (offset == LUAR_NOMEMBER)
                luaG_missingmembererror(L, t, key);

            LUAU_ASSERT(offset < lco->membercount);

            // This is the case where we try to access an instance member on a
            // class object, for example:
            //
            //  class Box
            //      public item
            //      function print(self) print(self.item) end
            //  end
            //
            //  local _ = Box.item
            //
            if (offset < lco->fieldcount)
                luaG_instancefieldonclasserror(L, t, key);

            luaR_checkclassvalueaccessfast(L, key, lco, accessor, offset);

            setobj2s(L, val, &lco->slots[offset - lco->fieldcount]);
            return;
        }
        else if (ttisnil(tm = luaT_gettmbyobj(L, t, TM_INDEX)))
            luaG_indexerror(L, t, key);
        if (ttisfunction(tm))
        {
            callTMres(L, val, tm, t, key);
            return;
        }
        t = tm; // else repeat with `tm'
    }
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_OVERFLOW, t, luaG_errortext(L, "'__index' chain too long; possible loop"));
}

// Writes the member at `offsetnum` of the object `t`. `key` is the member's name.
static LUAU_FORCEINLINE void setobjectmember(lua_State* L, const TValue* t, const TValue* key, uint32_t offsetnum, StkId val)
{
    Object* inst = objectvalue(t);
    LUAU_ASSERT(offsetnum < inst->lclass->membercount);
    if (offsetnum >= inst->lclass->fieldcount && (inst->lclass->members[offsetnum].flags & LBC_CLASSMEMBER_FIELD))
        luaR_sharedfieldwriteerror(L, inst, key);
    if (offsetnum >= inst->lclass->fieldcount)
        luaG_indexerror(L, t, key);
    if (LUAU_UNLIKELY((inst->lclass->hasprivatemembers || inst->lclass->hasconstmembers)))
    {
        // Only `__init` running in L->ci writes its object's const fields, so a builtin writing one fails
        const Closure* running = isLua(L->ci) ? clvalue(L->ci->func) : nullptr;
        if (inst->lclass->hasprivatemembers)
            luaR_checkprivateaccessfast(L, key, inst->lclass, running ? running : luaR_accessor(L), offsetnum);
        if (inst->lclass->hasconstmembers)
            luaR_checkconstassignfast(L, key, inst, running, offsetnum);
    }
    setobj2class(L, &luaR_members(inst)[offsetnum], val);
    luaC_barrier(L, inst, val);
}

// Luwu Destructuring (rfcs/destructuring.md): raises a NotIndexable about the value `t`, which has no position `written`
static l_noret notpositional(lua_State* L, const TValue* t, int written, TString* message)
{
    // a NotIndexable has the name of what was indexed, the kind of name, the value and the key
    TValue fields[4];
    setnilvalue(&fields[0]);
    setnilvalue(&fields[1]);
    setobj(L, &fields[2], t);
    setnvalue(&fields[3], written);
    luaG_raisewithvalues(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_NOTINDEXABLE, LUWU_NAME_NONE, fields, 4, message);
}

// Luwu Destructuring (rfcs/destructuring.md): raises that `t` isn't a kind of value that has positions
static l_noret nopositions(lua_State* L, const TValue* t, int position)
{
    TString* message = luaG_errortext(
        L,
        "value of type %s does not have a constant positional member at offset %d; did you mean to use runtime indexing syntax [%d] instead?",
        luaT_objtypename(L, t),
        position + 1,
        position + 1
    );
    notpositional(L, t, position + 1, message);
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): reads the member at `offset` of a
// trait value by its name. A trait can have two members with one name. The lookup by name picks the right one.
static LUAU_NOINLINE void gettraitpositional(lua_State* L, const TValue* t, uint32_t offset, StkId val)
{
    TValue key;
    setsvalue(L, &key, classvalue(t)->members[offset].name);
    luaV_gettable(L, t, &key, val);
}

void luaV_getpositional(lua_State* L, const TValue* t, int position, StkId val)
{
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): reading a position of a
    // class or trait value runs the same access checks as reading that member by name
    if (LUAU_UNLIKELY(FFlag::LuwuClasses && ttisclass(t)))
    {
        Class* lco = classvalue(t);
        // a gap the class's traits fill once it implements them
        bool missing = position >= lco->valuepositioncount || lco->valuepositions[position] == UINT32_MAX;
        if (missing)
            luaG_positionalerror(L, lco, position, /* onvalue= */ true);

        uint32_t offset = lco->valuepositions[position];
        if (lco->istrait)
        {
            gettraitpositional(L, t, offset, val);
            return;
        }

        // the class value reads every member in `valuepositions`. Only private access is left to check.
        LUAU_ASSERT(luaR_classvalueoffset(lco, lco->members[offset].name) == offset);
        if (LUAU_UNLIKELY(luaR_needsaccesscheck(lco, offset)))
            luaR_checkprivateaccessat(L, lco, offset);
        setobj2s(L, val, &lco->slots[offset - lco->fieldcount]);
        return;
    }

    int written = position == LBC_POSITION_ZERO ? 0 : position + 1;

    // Luwu Tags (rfcs/tags.md): `.0` and the first position read a tag's field, privacy included
    if (ttistag(t))
    {
        TString* field = luaY_field(L->global, tagid(t));
        if (!field)
        {
            const char* name = getstr(luaY_name(L->global, tagid(t)));
            notpositional(L, t, written, luaG_errortext(L, "Tag '%s' has no positions: it has no field", name));
        }

        if (written > 1)
            luaG_raisemember(
                L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, t, luaG_errortext(L, "%d", written),
                luaG_errortext(L, "Tags only have position '.0'; did you mean '.0' instead?")
            );

        TValue key;
        setsvalue(L, &key, field);
        luaV_gettable(L, t, &key, val);
        return;
    }

    if (written == 0 && ttisobject(t))
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, objectvalue(t)->lclass, luaS_newliteral(L, "0"),
            luaG_errortext(L, "Attempt to access a tag-only field on an object; did you mean position '.1' instead?")
        );
    if (written == 0)
        notpositional(L, t, written, luaG_errortext(L, "Can't read '.0' of a %s; only a tag has a '.0'", luaT_objtypename(L, t)));

    if (LUAU_UNLIKELY(FFlag::LuwuClasses && ttisobject(t)))
    {
        Object* inst = objectvalue(t);
        Class* lco = inst->lclass;

        // Luwu bundles: a bundle's positions are its values
        if (luaR_isbundle(inst))
        {
            TValue key;
            setnvalue(&key, double(position + 1));
            luaR_getbundleposition(L, inst, &key, val);
            return;
        }

        // a class without a primary constructor or positions has -1
        if (position >= lco->objectpositioncount)
            luaG_positionalerror(L, lco, position, /* onvalue= */ false);

        // every object's class has implemented its traits, which fill the gaps a class's positions can have before then
        uint32_t offset = lco->objectpositions[position];
        LUAU_ASSERT(offset != UINT32_MAX);
        if (LUAU_UNLIKELY(luaR_needsaccesscheck(lco, offset)))
        {
            TValue key;
            setsvalue(L, &key, lco->members[offset].name);
            luaR_checkobjectread(L, &key, inst, isLua(L->ci) ? clvalue(L->ci->func) : luaR_accessor(L), offset);
        }
        setobj2s(L, val, luaR_lookupmemberatoffset(inst, offset));
        return;
    }

    // only objects have positions: a table's numbers are keys
    nopositions(L, t, position);
}

void luaV_setpositional(lua_State* L, const TValue* t, int position, StkId val)
{
    // Luwu bundles: a bundle has positions, but none can be assigned
    if (LUAU_UNLIKELY(ttisobject(t) && luaR_isbundle(objectvalue(t))))
    {
        TValue key;
        setnvalue(&key, double(position + 1));
        luaR_bundleassignerror(L, objectvalue(t), &key);
    }

    bool onvalue = ttisclass(t);
    if (LUAU_UNLIKELY(FFlag::LuwuClasses && (onvalue || ttisobject(t))))
    {
        Class* lco = onvalue ? classvalue(t) : objectvalue(t)->lclass;
        int count = onvalue ? lco->valuepositioncount : lco->objectpositioncount;
        uint32_t offset = position < count ? (onvalue ? lco->valuepositions[position] : lco->objectpositions[position]) : UINT32_MAX;
        if (offset == UINT32_MAX)
            luaG_positionalerror(L, lco, position, onvalue);

        // the class holds the name, so it stays alive
        TValue key;
        setsvalue(L, &key, lco->members[offset].name);
        // a trait can have two members with one name. The lookup by name picks the right one.
        if (lco->istrait)
        {
            luaV_settable(L, t, &key, val);
            return;
        }

        LUAU_ASSERT((onvalue ? luaR_classvalueoffset(lco, &key) : luaR_memberoffset(lco, &key)) == offset);
        if (onvalue)
            luaR_setclassfield(L, lco, &key, isLua(L->ci) ? clvalue(L->ci->func) : nullptr, offset, val);
        else
            setobjectmember(L, t, &key, offset, val);
        return;
    }

    nopositions(L, t, position);
}

// Luwu bundles: whether `.(...)` can build a bundle; when it can't, building one raises
static bool bundlesopen(lua_State* L)
{
    return L->global->builtinclasses[LUWU_BUILTIN_BUNDLE0] != NULL;
}

// Luwu bundles: whether the running function's `bundle.pack` is the builtin one. Like a fastcall, the key opcodes only
// assume it while the environment is safe: `getfenv` or `setfenv` can replace `bundle`.
static bool builtinbundlekeys(lua_State* L)
{
    return bundlesopen(L) && clvalue(L->ci->func)->env->safeenv;
}

// Luwu bundles: pushes the environment's `bundle.pack(...)` of the `n` values at `values`, for a key opcode whose
// environment isn't safe. It reads `bundle.pack` like GETIMPORT does when the environment isn't safe.
static void pushenvbundlekey(lua_State* L, StkId values, int n)
{
    ptrdiff_t valuesslot = savestack(L, values);

    // the stack always has EXTRA_STACK slots past the top
    StkId func = L->top;
    setnilvalue(func);
    L->top++;

    TValue env;
    sethvalue(L, &env, clvalue(L->ci->func)->env);
    TValue name;
    setsvalue(L, &name, luaS_newliteral(L, "bundle"));
    luaV_gettable(L, &env, &name, func);

    func = L->top - 1;
    setsvalue(L, &name, luaS_newliteral(L, "pack"));
    luaV_gettable(L, func, &name, func);

    luaD_checkstack(L, n);
    values = restorestack(L, valuesslot);
    for (int i = 0; i < n; i++)
        setobj2s(L, L->top + i, values + i);
    L->top += n;

    luaD_call(L, L->top - n - 1, 1);
}

// Luwu bundles: runs `op` with a new bundle of the `n` values at `values` as its key, anchored on the stack. For the
// lookups that need the key itself: a metamethod, a table that isn't plain, a key to insert, or an environment whose
// `bundle.pack` builds the key.
template<typename Op>
static void withbundlekey(lua_State* L, StkId values, int n, Op op)
{
    if (!clvalue(L->ci->func)->env->safeenv)
    {
        pushenvbundlekey(L, values, n);
        op(L->top - 1);
        L->top--;
        return;
    }

    // a new object is white, so filling it needs no barrier
    Object* bundle = luaR_newbundleuninit(L, n, "bundle.pack");
    for (int i = 0; i < n; i++)
        setobj(L, &luaR_members(bundle)[i], values + i);
    luaR_sealbundle(bundle);

    // the stack always has EXTRA_STACK slots past the top
    StkId key = L->top;
    setobjectvalue(L, key, bundle);
    L->top++;

    op(key);

    L->top--;
}

void luaV_gettablebundle(lua_State* L, StkId t, StkId values, int n, StkId val)
{
    // A plain table answers without the bundle. So does a hit in any table, since `__index` only runs on a miss.
    if (builtinbundlekeys(L) && ttistable(t))
    {
        LuaTable* h = hvalue(t);
        const TValue* res = luaH_getbundle(h, values, n);
        if (!ttisnil(res) || !fasttm(L, h->metatable, TM_INDEX))
        {
            setobj2s(L, val, res);
            return;
        }
    }

    ptrdiff_t tslot = savestack(L, t);
    ptrdiff_t valslot = savestack(L, val);
    withbundlekey(
        L,
        values,
        n,
        [&](StkId key)
        {
            luaV_gettable(L, restorestack(L, tslot), key, restorestack(L, valslot));
        }
    );
}

void luaV_settablebundle(lua_State* L, StkId t, StkId values, int n, StkId val)
{
    // an existing key is assigned in place, as luaV_settable does without consulting `__newindex`
    if (builtinbundlekeys(L) && ttistable(t) && !hvalue(t)->readonly)
    {
        LuaTable* h = hvalue(t);
        TValue* slot = const_cast<TValue*>(luaH_getbundle(h, values, n));
        if (!ttisnil(slot))
        {
            setobj2t(L, slot, val);
            luaC_barriert(L, h, val);
            return;
        }
    }

    ptrdiff_t tslot = savestack(L, t);
    ptrdiff_t valslot = savestack(L, val);
    withbundlekey(
        L,
        values,
        n,
        [&](StkId key)
        {
            luaV_settable(L, restorestack(L, tslot), key, restorestack(L, valslot));
        }
    );
}

void luaV_settable(lua_State* L, const TValue* t, TValue* key, StkId val)
{
    int loop;
    TValue temp;
    for (loop = 0; loop < MAXTAGLOOP; loop++)
    {
        const TValue* tm;
        if (ttistable(t))
        { // `t' is a table?
            LuaTable* h = hvalue(t);

            const TValue* oldval = luaH_get(h, key);

            // should we assign the key? (if key is valid or __newindex is not set)
            if (!ttisnil(oldval) || (tm = fasttm(L, h->metatable, TM_NEWINDEX)) == NULL)
            {
                if (h->readonly)
                    luaG_readonlyerror(L, t);

                // luaH_set would work but would repeat the lookup so we use luaH_setslot that can reuse oldval if it's safe
                TValue* newval = luaH_setslot(L, h, oldval, key);

                L->cachedslot = gval2slot(h, newval); // remember slot to accelerate future lookups

                setobj2t(L, newval, val);
                luaC_barriert(L, h, val);
                return;
            }

            // fallthrough to metamethod
        }
        // Luwu Tags (rfcs/tags.md): a tag can't be changed
        else if (LUAU_UNLIKELY(ttistag(t)))
        {
            luaG_constassignerror(L, t, key);
        }
        else if (LUAU_UNLIKELY(FFlag::LuwuClasses && ttisobject(t)))
        {
            Object* inst = objectvalue(t);
            // Luwu bundles: `b[n] = v` names `with`; a string is a missing field like on any object
            if (luaR_isbundle(inst) && !ttisstring(key))
                luaR_bundleassignerror(L, inst, key);

            const TValue* offset = luaH_get(inst->lclass->offsetsbyname, key);
            if (ttisnil(offset) || uint32_t(nvalue(offset)) >= inst->lclass->objectmembercount)
                luaG_missingmembererror(L, t, key);
            const uint32_t offsetnum = uint32_t(nvalue(offset));
            setobjectmember(L, t, key, offsetnum, val);
            return;
        }
        else if (LUAU_UNLIKELY(FFlag::LuwuClasses && ttisclass(t)))
        {
            // Luwu Traits (rfcs/classes/traits.md): `Cat.species = v` writes a field on the class value. Writing any other
            // member, or a name the class doesn't have, raises as it always has.
            Class* lco = classvalue(t);
            uint32_t offset = luaR_classvalueoffset(lco, key);
            bool onvalue = offset != LUAR_NOMEMBER && offset >= lco->fieldcount;
            bool classfield = onvalue && (lco->members[offset].flags & LBC_CLASSMEMBER_FIELD);
            if (classfield)
            {
                Closure* cl = isLua(L->ci) ? clvalue(L->ci->func) : nullptr;
                luaR_setclassfield(L, lco, key, cl, offset, val);
                return;
            }

            luaG_indexerror(L, t, key);
        }
        else if (ttisnil(tm = luaT_gettmbyobj(L, t, TM_NEWINDEX)))
            luaG_indexerror(L, t, key);

        if (ttisfunction(tm))
        {
            callTM(L, tm, t, key, val);
            return;
        }
        // else repeat with `tm'
        setobj(L, &temp, tm); // avoid pointing inside table (may rehash)
        t = &temp;
    }
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_OVERFLOW, t, luaG_errortext(L, "'__newindex' chain too long; possible loop"));
}

// Luwu Classes (rfcs/classes): the reflected operator of `event`, like TM_RMUL for TM_MUL, or TM_N when it has none
static TMS reflectedTM(TMS event)
{
    switch (event)
    {
    case TM_ADD:
        return TM_RADD;
    case TM_SUB:
        return TM_RSUB;
    case TM_MUL:
        return TM_RMUL;
    case TM_DIV:
        return TM_RDIV;
    case TM_IDIV:
        return TM_RIDIV;
    case TM_MOD:
        return TM_RMOD;
    case TM_POW:
        return TM_RPOW;
    case TM_CONCAT:
        return TM_RCONCAT;
    default:
        return TM_N;
    }
}

static int call_binTM(lua_State* L, const TValue* p1, const TValue* p2, StkId res, TMS event)
{
    const TValue* tm = luaT_gettmbyobj(L, p1, event); // try first operand

    // Luwu Classes (rfcs/classes): an object on the right gets its reflected operator as a method, `p2:__rmul(p1)`.
    // Lua and upstream Luau call the right operand's `__mul(p1, p2)` instead. A method with `self` can't take that call.
    // It still comes next for an object without a reflected operator.
    TMS reflectedEvent = reflectedTM(event);
    // Luwu Traits (rfcs/classes/traits.md): a class or trait value's own reflected operator too (`static function __rmul(Self, n)`)
    // Luwu Tags (rfcs/tags.md): and a tag's, from its traits
    bool rightMayReflect = ttisnil(tm) && (ttisobject(p2) || ttisclass(p2) || ttistag(p2)) && reflectedEvent != TM_N;
    if (rightMayReflect)
    {
        const TValue* reflected = luaT_gettmbyobj(L, p2, reflectedEvent);
        if (!ttisnil(reflected))
        {
            callTMres(L, res, reflected, p2, p1);
            return 1;
        }
    }

    if (ttisnil(tm))
    {
        tm = luaT_gettmbyobj(L, p2, event); // try second operand

        // Luwu Classes (rfcs/classes): a method with `self` would raise about `p1` as `self`. What's missing is the
        // reflected operator.
        if (rightMayReflect && luaR_methodchecksself(tm))
            luaG_noreflectederror(L, p1, p2, event);
    }
    if (ttisnil(tm))
        return 0;
    callTMres(L, res, tm, p1, p2);
    return 1;
}

// Luwu Traits (rfcs/classes/traits.md): whether two metamethods are one function, or two classes' copies of one trait
// function. Each implementing class runs its own copy, so `a < b` between objects of two classes of a trait
// still finds the one `__lt` the trait gives them.
static bool samemetamethod(const TValue* tm1, const TValue* tm2)
{
    if (luaO_rawequalObj(tm1, tm2))
        return true;

    if (!ttisfunction(tm1) || !ttisfunction(tm2) || clvalue(tm1)->isC || clvalue(tm2)->isC)
        return false;

    // two closures of one ordinary function stay different metamethods, as in Luau
    const Proto* p1 = clvalue(tm1)->l.p;
    const Proto* p2 = clvalue(tm2)->l.p;
    if (!p1->traitorigin && !p2->traitorigin)
        return false;

    const Proto* origin1 = p1->traitorigin ? p1->traitorigin : p1;
    const Proto* origin2 = p2->traitorigin ? p2->traitorigin : p2;
    return origin1 == origin2;
}

static const TValue* get_compTM(lua_State* L, LuaTable* mt1, LuaTable* mt2, TMS event)
{
    const TValue* tm1 = fasttm(L, mt1, event);
    const TValue* tm2;
    if (tm1 == NULL)
        return NULL; // no metamethod
    if (mt1 == mt2)
        return tm1; // same metatables => same metamethods
    tm2 = fasttm(L, mt2, event);
    if (tm2 == NULL)
        return NULL;                       // no metamethod
    if (samemetamethod(tm1, tm2)) // same metamethods?
        return tm1;
    return NULL;
}

static int call_orderTM(lua_State* L, const TValue* p1, const TValue* p2, TMS event, bool error = false)
{
    const TValue* tm1 = luaT_gettmbyobj(L, p1, event);
    const TValue* tm2;
    if (ttisnil(tm1))
    {
        if (error)
            luaG_ordererror(L, p1, p2, event);
        return -1; // no metamethod?
    }
    tm2 = luaT_gettmbyobj(L, p2, event);
    if (!samemetamethod(tm1, tm2)) // different metamethods?
    {
        if (error)
            luaG_ordererror(L, p1, p2, event);
        return -1;
    }
    callTMres(L, L->top, tm1, p1, p2);
    return !l_isfalse(L->top);
}

int luaV_strcmp(const TString* ls, const TString* rs)
{
    if (ls == rs)
        return 0;

    const char* l = getstr(ls);
    const char* r = getstr(rs);

    // always safe to read one character because even empty strings are nul terminated
    if (*l != *r)
        return uint8_t(*l) - uint8_t(*r);

    size_t ll = ls->len;
    size_t lr = rs->len;
    size_t lmin = ll < lr ? ll : lr;

    int res = memcmp(l, r, lmin);
    if (res != 0)
        return res;

    return ll == lr ? 0 : ll < lr ? -1 : 1;
}

int luaV_lessthan(lua_State* L, const TValue* l, const TValue* r)
{
    // Luwu Integers (rfcs/integers.md): an inline integer and a bigint have different tags but compare by value, and
    // an integer compared to anything but an integer of its mode raises Error.InvalidComparison
    if (LUAU_UNLIKELY(ttype(l) != ttype(r)))
    {
        if (ttisinteger(l) || ttisinteger(r))
            return luaZ_lessthan(L, l, r);
        luaG_ordererror(L, l, r, TM_LT);
    }
    else if (LUAU_LIKELY(ttisnumber(l)))
        return luai_numlt(nvalue(l), nvalue(r));
    else if (ttisinteger(l))
        return luaZ_lessthan(L, l, r);
    else if (ttisstring(l))
        return luaV_strcmp(tsvalue(l), tsvalue(r)) < 0;
    else
        return call_orderTM(L, l, r, TM_LT, /* error= */ true);
}

int luaV_lessequal(lua_State* L, const TValue* l, const TValue* r)
{
    int res;
    if (ttype(l) != ttype(r))
    {
        // Luwu Integers (rfcs/integers.md): see luaV_lessthan
        if (ttisinteger(l) || ttisinteger(r))
            return luaZ_lessequal(L, l, r);
        luaG_ordererror(L, l, r, TM_LE);
    }
    else if (ttisnumber(l))
        return luai_numle(nvalue(l), nvalue(r));
    else if (ttisinteger(l))
        return luaZ_lessequal(L, l, r);
    else if (ttisstring(l))
        return luaV_strcmp(tsvalue(l), tsvalue(r)) <= 0;
    else if ((res = call_orderTM(L, l, r, TM_LE)) != -1) // first try `le'
        return res;
    else if ((res = call_orderTM(L, r, l, TM_LT)) == -1) // error if not `lt'
        luaG_ordererror(L, l, r, TM_LE);
    return !res;
}

int luaV_equalval(lua_State* L, const TValue* t1, const TValue* t2)
{
    const TValue* tm;
    LUAU_ASSERT(ttype(t1) == ttype(t2));
    switch (ttype(t1))
    {
    case LUA_TNIL:
    case LUA_TSYMNONE:
        return 1;
    case LUA_TNUMBER:
        return luai_numeq(nvalue(t1), nvalue(t2));
    case LUA_TINTEGER:
    case LUA_THEAPINTEGER:
        return luaZ_equal(t1, t2);
    // Luwu Tags (rfcs/tags.md): a tag has no `__eq`, so equal tags are raw-equal ones
    case LUA_TTAG:
    case LUA_TGCTAG:
        return luaY_rawequal(t1, t2);
    case LUA_TVECTOR:
        return luai_veceq(vvalue(t1), vvalue(t2));
    case LUA_TBOOLEAN:
        return bvalue(t1) == bvalue(t2); // true must be 1 !!
    case LUA_TLIGHTUSERDATA:
        return pvalue(t1) == pvalue(t2) && lightuserdatatag(t1) == lightuserdatatag(t2);
    case LUA_TUSERDATA:
    {
        tm = get_compTM(L, uvalue(t1)->metatable, uvalue(t2)->metatable, TM_EQ);
        if (!tm)
            return uvalue(t1) == uvalue(t2);
        break; // will try TM
    }
    case LUA_TCLASS:
    {
        // Luwu Traits (rfcs/classes/traits.md): two class or trait values compare with an `__eq` both share
        // (`static function __eq(Self, other)`), like two tables
        if (classvalue(t1) == classvalue(t2))
            return 1;
        tm = get_compTM(L, classvalue(t1)->classmetatable, classvalue(t2)->classmetatable, TM_EQ);
        if (!tm)
            return 0;
        break; // will try TM
    }
    case LUA_TOBJECT:
    {
        // We follow roughly the same rules as metatables, except we require
        // that the two instances have *exactly* the same class object. This
        // is not a strict requirement for comparison metamethods.
        Object* t1inst = objectvalue(t1);
        Object* t2inst = objectvalue(t2);
        // Objects of differing classes are always inequal.
        if (t1inst->lclass != t2inst->lclass)
            return false;
        // Otherwise, check if `__eq` exists and use that
        tm = luaT_gettmbyobj(L, t1, TM_EQ);
        if (ttisnil(tm))
            // If it doesn't, then check physical equality
            return t1inst == t2inst;
        break; // will try TM
    }
    case LUA_TTABLE:
    {
        tm = get_compTM(L, hvalue(t1)->metatable, hvalue(t2)->metatable, TM_EQ);
        if (!tm)
            return hvalue(t1) == hvalue(t2);
        break; // will try TM
    }
    default:
        return gcvalue(t1) == gcvalue(t2);
    }
    callTMres(L, L->top, tm, t1, t2); // call TM
    return !l_isfalse(L->top);
}

void luaV_concat(lua_State* L, int total, int last)
{
    // Luwu Text: `text .. a .. b` adds the operands to the Text in place without joining them into a string first. The
    // Text is already where the result goes.
    StkId first = L->base + last - total + 1;
    if (ttisobject(first) && objectvalue(first)->storagekind == LUAR_STORAGE_TEXT && luaR_textappend(L, objectvalue(first), first + 1, total - 1))
        return;

    do
    {
        StkId top = L->base + last + 1;
        int n = 2; // number of elements handled in this pass (at least 2)
        if (!(ttisstring(top - 2) || ttisnumber(top - 2)) || !tostring(L, top - 1))
        {
            if (!call_binTM(L, top - 2, top - 1, top - 2, TM_CONCAT))
                luaG_concaterror(L, top - 2, top - 1);
        }
        else if (tsvalue(top - 1)->len == 0) // second op is empty?
            (void)tostring(L, top - 2);      // result is first op (as string)
        else
        {
            // at least two string values; get as many as possible
            size_t tl = tsvalue(top - 1)->len;
            char* buffer;
            int i;
            // collect total length
            for (n = 1; n < total && tostring(L, top - n - 1); n++)
            {
                size_t l = tsvalue(top - n - 1)->len;
                if (l > MAXSSIZE - tl)
                    luaG_raisetoolarge(L, LUWU_ERRORAT_RUNNING, double(tl) + double(l), luaG_errortext(L, "string length overflow"));
                tl += l;
            }

            char buf[LUA_BUFFERSIZE];
            TString* ts = nullptr;

            if (tl < LUA_BUFFERSIZE)
            {
                buffer = buf;
            }
            else
            {
                ts = luaS_bufstart(L, tl);
                buffer = ts->data;
            }

            tl = 0;
            for (i = n; i > 0; i--)
            { // concat all strings
                size_t l = tsvalue(top - i)->len;
                memcpy(buffer + tl, svalue(top - i), l);
                tl += l;
            }

            if (tl < LUA_BUFFERSIZE)
            {
                setsvalue(L, top - n, luaS_newlstr(L, buffer, tl));
            }
            else
            {
                setsvalue(L, top - n, luaS_buffinish(L, ts));
            }
        }
        total -= n - 1; // got `n' strings to create 1 new
        last -= n - 1;
    } while (total > 1); // repeat until only 1 result left
}

template<TMS op>
void luaV_doarithimpl(lua_State* L, StkId ra, const TValue* rb, const TValue* rc)
{
    TValue tempb, tempc;
    const TValue *b, *c;

    // vector operations that we support:
    // v+v  v-v  -v    (add/sub/neg)
    // v*v  s*v  v*s   (mul)
    // v/v  s/v  v/s   (div)
    // v//v s//v v//s  (floor div)
    const LUA_VECTOR_TYPE* vb = ttisvector(rb) ? vvalue(rb) : nullptr;
    const LUA_VECTOR_TYPE* vc = ttisvector(rc) ? vvalue(rc) : nullptr;

    if (vb && vc)
    {
        switch (op)
        {
        case TM_ADD:
            setvvalue(L, ra, vb[0] + vc[0], vb[1] + vc[1], vb[2] + vc[2], vb[3] + vc[3]);
            return;
        case TM_SUB:
            setvvalue(L, ra, vb[0] - vc[0], vb[1] - vc[1], vb[2] - vc[2], vb[3] - vc[3]);
            return;
        case TM_MUL:
            setvvalue(L, ra, vb[0] * vc[0], vb[1] * vc[1], vb[2] * vc[2], vb[3] * vc[3]);
            return;
        case TM_DIV:
            setvvalue(L, ra, vb[0] / vc[0], vb[1] / vc[1], vb[2] / vc[2], vb[3] / vc[3]);
            return;
        case TM_IDIV:
            setvvalue(
                L,
                ra,
                LUA_VECTOR_TYPE(luai_numidiv(vb[0], vc[0])),
                LUA_VECTOR_TYPE(luai_numidiv(vb[1], vc[1])),
                LUA_VECTOR_TYPE(luai_numidiv(vb[2], vc[2])),
                LUA_VECTOR_TYPE(luai_numidiv(vb[3], vc[3]))
            );
            return;
        case TM_UNM:
            setvvalue(L, ra, -vb[0], -vb[1], -vb[2], -vb[3]);
            return;
        default:
            break;
        }
    }
    else if (vb)
    {
        c = ttisnumber(rc) ? rc : luaV_tonumber(rc, &tempc);

        if (c)
        {
            LUA_VECTOR_TYPE nc = cast_to(LUA_VECTOR_TYPE, nvalue(c));

            switch (op)
            {
            case TM_MUL:
                setvvalue(L, ra, vb[0] * nc, vb[1] * nc, vb[2] * nc, vb[3] * nc);
                return;
            case TM_DIV:
                setvvalue(L, ra, vb[0] / nc, vb[1] / nc, vb[2] / nc, vb[3] / nc);
                return;
            case TM_IDIV:
                setvvalue(
                    L,
                    ra,
                    LUA_VECTOR_TYPE(luai_numidiv(vb[0], nc)),
                    LUA_VECTOR_TYPE(luai_numidiv(vb[1], nc)),
                    LUA_VECTOR_TYPE(luai_numidiv(vb[2], nc)),
                    LUA_VECTOR_TYPE(luai_numidiv(vb[3], nc))
                );
                return;
            default:
                break;
            }
        }
    }
    else if (vc)
    {
        b = ttisnumber(rb) ? rb : luaV_tonumber(rb, &tempb);

        if (b)
        {
            LUA_VECTOR_TYPE nb = cast_to(LUA_VECTOR_TYPE, nvalue(b));

            switch (op)
            {
            case TM_MUL:
                setvvalue(L, ra, nb * vc[0], nb * vc[1], nb * vc[2], nb * vc[3]);
                return;
            case TM_DIV:
                setvvalue(L, ra, nb / vc[0], nb / vc[1], nb / vc[2], nb / vc[3]);
                return;
            case TM_IDIV:
                setvvalue(
                    L,
                    ra,
                    LUA_VECTOR_TYPE(luai_numidiv(nb, vc[0])),
                    LUA_VECTOR_TYPE(luai_numidiv(nb, vc[1])),
                    LUA_VECTOR_TYPE(luai_numidiv(nb, vc[2])),
                    LUA_VECTOR_TYPE(luai_numidiv(nb, vc[3]))
                );
                return;
            default:
                break;
            }
        }
    }

    // Luwu Integers (rfcs/integers.md): integers of one mode give an integer; luaZ_arith raises for different modes
    if (ttisinteger(rb) && ttisinteger(rc))
    {
        luaZ_arith(L, ra, rb, rc, op);
        return;
    }

    if ((b = luaV_tonumber(rb, &tempb)) != NULL && (c = luaV_tonumber(rc, &tempc)) != NULL)
    {
        double nb = nvalue(b), nc = nvalue(c);

        switch (op)
        {
        case TM_ADD:
            setnvalue(ra, luai_numadd(nb, nc));
            break;
        case TM_SUB:
            setnvalue(ra, luai_numsub(nb, nc));
            break;
        case TM_MUL:
            setnvalue(ra, luai_nummul(nb, nc));
            break;
        case TM_DIV:
            setnvalue(ra, luai_numdiv(nb, nc));
            break;
        case TM_IDIV:
            setnvalue(ra, luai_numidiv(nb, nc));
            break;
        case TM_MOD:
            setnvalue(ra, luai_nummod(nb, nc));
            break;
        case TM_POW:
            setnvalue(ra, luai_numpow(nb, nc));
            break;
        case TM_UNM:
            setnvalue(ra, luai_numunm(nb));
            break;
        default:
            LUAU_ASSERT(0);
            break;
        }
    }
    else
    {
        if (!call_binTM(L, rb, rc, ra, op))
        {
            luaG_aritherror(L, rb, rc, op);
        }
    }
}

// instantiate private template implementation for external callers
template void luaV_doarithimpl<TM_ADD>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_SUB>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_MUL>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_DIV>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_IDIV>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_MOD>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_POW>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);
template void luaV_doarithimpl<TM_UNM>(lua_State* L, StkId ra, const TValue* rb, const TValue* rc);

void luaV_dolen(lua_State* L, StkId ra, const TValue* rb)
{
    const TValue* tm = NULL;
    switch (ttype(rb))
    {
    case LUA_TTABLE:
    {
        LuaTable* h = hvalue(rb);
        if ((tm = fasttm(L, h->metatable, TM_LEN)) == NULL)
        {
            setnvalue(ra, cast_num(luaH_getn(h)));
            return;
        }
        break;
    }
    case LUA_TSTRING:
    {
        TString* ts = tsvalue(rb);
        setnvalue(ra, cast_num(ts->len));
        return;
    }
    case LUA_TOBJECT:
    {
        // Luwu collections: builtin containers know their length without `__len`
        double length = luaR_objectlength(objectvalue(rb));
        if (length >= 0)
        {
            setnvalue(ra, length);
            return;
        }
        tm = luaT_gettmbyobj(L, rb, TM_LEN);
        break;
    }
    default:
        tm = luaT_gettmbyobj(L, rb, TM_LEN);
    }

    if (ttisnil(tm))
        luaG_typeerror(L, rb, "get length of");

    StkId res = callTMres(L, ra, tm, rb, luaO_nilobject);
    if (!ttisnumber(res))
        // note, we can't access rb since stack may have been reallocated
        luaG_raiseexpected(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the result of '__len'", "number", res, luaG_errortext(L, "'__len' must return a number"));
}

LUAU_NOINLINE void luaV_prepareFORN(lua_State* L, StkId plimit, StkId pstep, StkId pinit)
{
    if (!ttisnumber(pinit) && !luaV_tonumber(pinit, pinit))
        luaG_forerror(L, pinit, "initial value");
    if (!ttisnumber(plimit) && !luaV_tonumber(plimit, plimit))
        luaG_forerror(L, plimit, "limit");
    if (!ttisnumber(pstep) && !luaV_tonumber(pstep, pstep))
        luaG_forerror(L, pstep, "step");
}

// calls a C function f with no yielding support; optionally save one resulting value to the res register
// the function and arguments have to already be pushed to L->top
LUAU_NOINLINE void luaV_callTM(lua_State* L, int nparams, int res)
{
    ++L->nCcalls;

    if (L->nCcalls >= LUAI_MAXCCALLS)
        luaD_checkCstack(L);

    luaD_checkstack(L, LUA_MINSTACK);

    StkId top = L->top;
    StkId fun = top - nparams - 1;

    CallInfo* ci = incr_ci(L);
    ci->func = fun;
    ci->p = nullptr;
    ci->base = fun + 1;
    ci->top = top + LUA_MINSTACK;
    ci->savedpc = NULL;
    ci->flags = 0;
    ci->nresults = (res >= 0);
    LUAU_ASSERT(ci->top <= L->stack_last);

    LUAU_ASSERT(ttisfunction(ci->func));
    LUAU_ASSERT(clvalue(ci->func)->isC);

    L->base = fun + 1;
    LUAU_ASSERT(L->top == L->base + nparams);

    lua_CFunction func = clvalue(fun)->c.f;
    int n = func(L);

    // the instruction can't stop halfway
    if (LUAU_UNLIKELY(n == C_CALL_RAISE))
        luaD_throw(L, LUA_ERRRUN);

    LUAU_ASSERT(n >= 0); // yields should have been blocked by nCcalls

    // ci is our callinfo, cip is our parent
    // note that we read L->ci again since it may have been reallocated by the call
    CallInfo* cip = L->ci - 1;

    // copy return value into parent stack
    if (res >= 0)
    {
        if (n > 0)
        {
            setobj2s(L, &cip->base[res], L->top - n);
        }
        else
        {
            setnilvalue(&cip->base[res]);
        }
    }

    L->ci = cip;
    L->base = cip->base;
    L->top = cip->top;

    --L->nCcalls;
}

LUAU_NOINLINE int luaV_tryfuncTM(lua_State* L, StkId func, StkId argtop)
{
    // Luwu Classes (rfcs/classes): a call on a class runs its constructor in the class's place, with the arguments where
    // they are
    if (ttisclass(func) && luaR_prepareclasscall(L, func, argtop))
        return 0;

    // Luwu Tags (rfcs/tags.md): a tag gets a `__call` from its traits, and a constructor makes a tag
    const TValue* tm = ttistag(func) ? luaY_gettmcall(L, func) : luaT_gettmbyobj(L, func, TM_CALL);
    if (!ttisfunction(tm))
        luaG_typeerror(L, func, "call");
    for (StkId p = L->top; p > func; p--) // open space for metamethod
        setobj2s(L, p, p - 1);
    L->top++;              // stack space pre-allocated by the caller
    setobj2s(L, func, tm); // tag method is the new function to be called
    return 1;
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): how many elements a table iterated by a generic for can
// produce at most, read in O(1): its array part plus its hash part. A table with __iter can produce anything, which only
// makes the size a worse guess.
static int iterationcapacity(const TValue* generator)
{
    const TValue* source = ttistable(generator) ? generator : ttistable(generator + 1) ? generator + 1 : NULL;

    if (!source)
        return 0;

    const LuaTable* h = hvalue(source);
    int hashcapacity = h->node == &luaH_dummynode ? 0 : sizenode(h);
    return h->sizearray + hashcapacity;
}

// The trip count of a numeric for whose limit, step and index are in `limit` onwards, capped at LBC_PRESIZE_RANGE_LIMIT.
static int rangetripcount(const TValue* limit)
{
    const TValue* step = limit + 1;
    const TValue* index = limit + 2;

    if (!ttisnumber(limit) || !ttisnumber(step) || !ttisnumber(index))
        return 0;

    double l = nvalue(limit);
    double s = nvalue(step);
    double i = nvalue(index);

    // comparisons with NaN are false, so a NaN anywhere gives 0
    bool runs = (s > 0 && i <= l) || (s < 0 && i >= l);
    if (!runs)
        return 0;

    double trips = floor((l - i) / s) + 1;
    return trips < LBC_PRESIZE_RANGE_LIMIT ? int(trips) : LBC_PRESIZE_RANGE_LIMIT;
}

void luaV_presizetable(lua_State* L, LuaTable* t, const TValue* rb, int form)
{
    switch (form)
    {
    case LBC_PRESIZE_ITER_ARRAY:
        if (int n = iterationcapacity(rb))
            luaH_resizearray(L, t, n);
        break;
    case LBC_PRESIZE_ITER_HASH:
        if (int n = iterationcapacity(rb))
            luaH_resizehash(L, t, n);
        break;
    case LBC_PRESIZE_RANGE_ARRAY:
        if (int n = rangetripcount(rb))
            luaH_resizearray(L, t, n);
        break;
    case LBC_PRESIZE_RANGE_HASH:
        if (int n = rangetripcount(rb))
            luaH_resizehash(L, t, n);
        break;
    case LBC_PRESIZE_TRIM:
    {
        LUAU_ASSERT(ttisnumber(rb));
        int used = int(nvalue(rb));
        if (used < t->sizearray / 2)
            luaH_resizearray(L, t, used);
        break;
    }
    default:
        LUAU_ASSERT(!"Unknown PRESIZETABLE form");
    }
}
void luaV_push(lua_State* L, StkId container, StkId values, int count)
{
    const TValue* tm = luaT_gettmbyobj(L, container, TM_PUSH);
    if (!ttisnil(tm))
    {
        int pushed = 0;
        for (int i = 0; i < count; i++)
        {
            if (!ttisnil(values + i))
                pushed++;
        }

        // every value nil: nothing to push, so __push isn't called
        if (pushed == 0)
            return;

        // __push, the container, then the non-nil values, above everything the frame and the values use
        ptrdiff_t containeroffset = savestack(L, container);
        ptrdiff_t valuesoffset = savestack(L, values);
        luaD_checkstack(L, pushed + 2);
        container = restorestack(L, containeroffset);
        values = restorestack(L, valuesoffset);

        StkId func = L->top;
        setobj2s(L, func, tm);
        setobj2s(L, func + 1, container);

        StkId arg = func + 2;
        for (int i = 0; i < count; i++)
        {
            if (!ttisnil(values + i))
                setobj2s(L, arg++, values + i);
        }

        L->top = arg;
        luaD_call(L, func, 0);
        return;
    }

    if (!ttistable(container))
        luaG_typeerror(L, container, "push to");

    // table.insert's semantics: each value goes at the raw length + 1, with a raw set
    LuaTable* h = hvalue(container);
    int n = luaH_getn(h);
    for (int i = 0; i < count; i++)
    {
        const TValue* value = values + i;
        if (ttisnil(value))
            continue;

        if (h->readonly)
            luaG_readonlyerror(L);

        TValue* slot = luaH_setnum(L, h, ++n);
        setobj2t(L, slot, value);
        luaC_barriert(L, h, value);
    }
}

void luaV_pop(lua_State* L, StkId ra, StkId container)
{
    const TValue* tm = luaT_gettmbyobj(L, container, TM_POP);
    if (!ttisnil(tm))
    {
        // __pop(container), truncated to its first result
        ptrdiff_t raoffset = savestack(L, ra);
        ptrdiff_t containeroffset = savestack(L, container);
        luaD_checkstack(L, 2);
        container = restorestack(L, containeroffset);

        StkId func = L->top;
        setobj2s(L, func, tm);
        setobj2s(L, func + 1, container);
        L->top = func + 2;
        luaD_call(L, func, 1);

        ra = restorestack(L, raoffset);
        L->top--;
        setobj2s(L, ra, L->top);
        return;
    }

    if (!ttistable(container))
        luaG_typeerror(L, container, "pop from");

    // table.remove's semantics: the element at the raw length, read and cleared raw; an empty table pops nil
    LuaTable* h = hvalue(container);
    int n = luaH_getn(h);
    if (n == 0)
    {
        setnilvalue(ra);
        return;
    }

    if (h->readonly)
        luaG_readonlyerror(L);

    // `ra` can be the container's own register, so `h` is read before it's overwritten
    setobj2s(L, ra, luaH_getnum(h, n));
    setnilvalue(luaH_setnum(L, h, n));
}


// Luwu ok operators: the `__ok` that `?` reads from an object or class value, or nil. A `private __ok` counts. An object
// reads its field or method, and a class value its static member.
// Luwu ok operators: whether a class or trait value tests its `__ok` with these member flags. A field counts when its
// placement puts it on the value (`onvalue`). A function counts only when objects can't read it: one they can tests
// objects, and gets an object as `self`.
static bool valuereadsok(uint32_t flags, uint32_t onvalue)
{
    if (flags & LBC_CLASSMEMBER_FIELD)
        return (flags & onvalue) != 0;
    return (flags & onvalue) && !(flags & LBC_CLASSMEMBER_OBJECTS);
}

// Luwu ok operators: a trait's copy of the `__ok` a trait it needs gives the traits needing it (`inherit(traits)`), or nil.
// Resolving the trait's copies may run its `__needs`.
static const TValue* findtraitcopyok(lua_State* L, Trait* trait, TString* name)
{
    luaR_resolvetraitcopies(L, trait);
    if (!trait->copiesfromneeded)
        return luaO_nilobject;

    const TValue* provider = luaH_getstr(trait->copyowners, name);
    if (!ttisclass(provider))
        return luaO_nilobject;

    // the copy is the trait's own (`own`), from a member the needed trait gives traits
    Class* needed = classvalue(provider);
    uint32_t offset = luaR_classvalueoffset(needed, name);
    bool reads = offset != LUAR_NOMEMBER && valuereadsok(needed->members[offset].flags, LBC_CLASSMEMBER_TRAITS);
    return reads ? luaH_getstr(trait->copiesfromneeded, name) : luaO_nilobject;
}

static const TValue* findclassok(lua_State* L, const TValue* v)
{
    TString* name = L->global->tmname[TM_OK];

    if (ttisobject(v))
    {
        Object* object = objectvalue(v);
        const TValue* offset = luaR_membermapget(object->lclass->offsetsbyname, name);
        if (ttisnil(offset) || uint32_t(nvalue(offset)) >= object->lclass->objectmembercount)
            return luaO_nilobject;

        return luaR_lookupmemberatoffset(object, uint32_t(nvalue(offset)));
    }

    // A class or trait value tests the `__ok` its placement puts on it: `own` on a trait, `own` or `classes` on a class, and
    // on a trait a copy from a trait it needs (`inherit(traits)`)
    Class* classdef = classvalue(v);
    uint32_t memberoffset = luaR_classvalueoffset(classdef, name);
    if (memberoffset == LUAR_NOMEMBER)
        return classdef->istrait ? findtraitcopyok(L, luaR_astrait(classdef), name) : luaO_nilobject;

    uint32_t flags = classdef->members[memberoffset].flags;
    uint32_t onvalue = classdef->istrait ? LBC_CLASSMEMBER_OWN : LBC_CLASSMEMBER_ONVALUE;
    bool readsvalue = memberoffset >= classdef->fieldcount && valuereadsok(flags, onvalue);
    if (!readsvalue)
        return luaO_nilobject;

    return &classdef->slots[memberoffset - classdef->fieldcount];
}

// An int, not a bool, so native code reads the whole result register
int luaV_isok(lua_State* L, const TValue* v)
{
    if (ttisnil(v) || ttissymnone(v))
        return false;

    // Finding a trait's `__ok` may run code that moves `v`, which is usually a register
    TValue value;
    setobj(L, &value, v);
    v = &value;

    // A table or a userdata reads its metatable's `__ok`
    const TValue* ok = luaO_nilobject;
    if (FFlag::LuwuClasses && (ttisobject(v) || ttisclass(v)))
        ok = findclassok(L, v);
    else if (ttisuserdata(v) || ttistable(v))
        ok = luaT_gettmbyobj(L, v, TM_OK);

    if (ttisnil(ok))
        return true;

    if (ttisboolean(ok))
        return bvalue(ok) != 0;

    if (!ttisfunction(ok))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "__ok", "boolean or function", ok,
            luaG_errortext(L, "'__ok' must be a boolean or a function, got %s", luaT_objtypename(L, ok))
        );

    TValue fn;
    TValue self;
    setobj(L, &fn, ok);
    setobj(L, &self, v);
    luaD_checkstack(L, 2);
    setobj2s(L, L->top, &fn);
    setobj2s(L, L->top + 1, &self);
    L->top += 2;

    // Only the first result is read. A second one is reserved for a fallback value.
    luaD_call(L, L->top - 2, 1);
    L->top--;

    const TValue* result = L->top;
    if (!ttisboolean(result))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the result of '__ok'", "boolean", result,
            luaG_errortext(L, "'__ok' must return a boolean, got %s", luaT_objtypename(L, result))
        );

    return bvalue(result) != 0;
}
