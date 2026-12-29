#include "lapi.h"
#include "lbytecode.h"
#include "lclass.h"
#include "lobject.h"
#include "lstring.h"
#include "lua.h"
#include "lualib.h"
#include "lstate.h"
#include "ltag.h"

#include "Luau/Common.h"

LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)

static int class_isinstance(lua_State* L)
{
    luaL_checkany(L, 1);
    const TValue* inst = luaA_toobject(L, 1);
    const TValue* obj = luaA_toobject(L, 2);

    // Luwu Tags (rfcs/tags.md): a bodyless tag's declaration value is a type too
    if (obj && ttistag(obj) && luaY_istype(L->global, obj))
    {
        lua_pushboolean(L, luaY_isinstance(L->global, inst, obj));
        return 1;
    }

    luaL_checktype(L, 2, LUA_TCLASS);
    const LuauClass* lclass = classvalue(obj);
    bool isInstance = (ttisobject(inst) && objectvalue(inst)->lclass == lclass) || luaY_isinstance(L->global, inst, obj);
    lua_pushboolean(L, isInstance);
    return 1;
}

// Luwu Traits (rfcs/classes/traits.md): class.implements(value, trait) -> value is an object whose class implements the
// trait, listed or implied through `needs`, or a class or trait value that has everything the trait gives
// (luaR_valueimplements)
static int class_implements(lua_State* L)
{
    luaL_checkany(L, 1);
    luaL_checktype(L, 2, LUA_TCLASS);
    const TValue* value = luaA_toobject(L, 1);
    LuauClass* trait = classvalue(luaA_toobject(L, 2));

    if (!trait->istrait)
        luaL_error(L, "class.implements expects a trait, but '%s' is a class; use class.isinstance", getstr(trait->name));

    // Luwu Tags (rfcs/tags.md): a tag class's values implement its traits
    LuauClass* instanceclass = luaY_instanceclass(L->global, value);
    LuauClass* valueclass = ttisclass(value) ? classvalue(value) : luaY_constructorclass(L->global, value);
    // luaR_valueimplements can move the stack that `value` points into
    bool implements = luaR_isnoneof(L, value, trait);
    if (instanceclass)
        implements = implements || luaR_implements(instanceclass, trait);
    else if (valueclass)
        implements = implements || luaR_valueimplements(L, valueclass, trait);
    lua_pushboolean(L, implements);
    return 1;
}

static int class_of(lua_State* L)
{
    luaL_checkany(L, 1);

    // Luwu Tags (rfcs/tags.md): a tag's class, or its declaration value without a class
    if (lua_istag(L, 1))
    {
        luaY_pushdeclaration(L, luaA_toobject(L, 1));
        return 1;
    }

    if (!lua_isobject(L, 1))
    {
        lua_pushnil(L);
        return 1;
    }
    const TValue* inst = luaA_toobject(L, 1);
    const LuauObject* ci = objectvalue(inst);
    luaA_pushclass(L, ci->lclass);
    return 1;
}

static int class_fields(lua_State* L)
{
    luaL_checkany(L, 1);

    const LuauClass* lclass;
    LuauObject* object = NULL;
    if (lua_isclass(L, 1))
    {
        lclass = classvalue(luaA_toobject(L, 1));
    }
    else if (lua_isobject(L, 1))
    {
        object = objectvalue(luaA_toobject(L, 1));
        lclass = object->lclass;
    }
    else
    {
        luaL_argerror(L, 1, "class or object expected");
    }

    // Luwu opaque values: an opaque class doesn't list its members
    if (lclass->isopaque)
        luaL_error(L, "can't list the fields of class '%s': it's opaque", getstr(lclass->name));

    lua_createtable(L, 0, lclass->numberofinstancemembers);

    if (object)
        luaR_writeerrorigin(L, object);

    bool complete = true;
    for (uint32_t offset = 0; offset < lclass->numberofinstancemembers; offset++)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait's per-object scoped field has no name, and is no field of the class
        if (!lclass->offsettomember[offset])
            continue;

        if (lclass->memberflags[offset] & LBC_CLASSMEMBER_PRIVATE)
        {
            complete = false;
            continue;
        }

        lua_pushstring(L, getstr(lclass->offsettomember[offset]));

        const TValue* value = object ? &luaR_members(object)[offset] : NULL;
        if (value && !ttisnil(value))
            luaA_pushvalue(L, value);
        else if (FFlag::LuwuNonePrimitive)
            lua_pushsymnone(L);
        else
            lua_pushnil(L);

        lua_rawset(L, -3);
    }

    lua_pushboolean(L, complete);
    return 2;
}

static int class_name(lua_State* L)
{
    // Luwu Tags (rfcs/tags.md): a bodyless tag has a name but no class
    const char* name = lua_istag(L, 1) ? lua_gettagname(L, 1) : lua_getclassname(L, 1);
    luaL_argexpected(L, name, 1, "class or object");
    lua_pushstring(L, name);
    return 1;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): class.parent(C) -> the class or trait C is declared in, or nil.
// Luwu try expressions: class.parent(None) -> Option, although `None` is a primitive.
static int class_parent(lua_State* L)
{
    luaL_checkany(L, 1);
    const TValue* declared = luaA_toobject(L, 1);
    LuauClass* outerclass;
    LuauClass* option = L->global->builtinclasses[LUWU_BUILTIN_OPTION];

    // Luwu Tags (rfcs/tags.md): a bodyless tag is its own declaration, unlike a tag class's value
    if (ttistag(declared) && luaY_istype(L->global, declared))
    {
        outerclass = luaY_info(L->global, tagid(declared))->outerclass;
    }
    else if (option && ttissymnone(declared))
    {
        outerclass = option;
    }
    else
    {
        luaL_checktype(L, 1, LUA_TCLASS);
        outerclass = classvalue(declared)->outerclass;
    }

    if (outerclass)
        luaA_pushclass(L, outerclass);
    else
        lua_pushnil(L);
    return 1;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): class.children(C, include_private) -> the classes and traits
// declared in C's body, in declaration order. Private ones are left out unless include_private is true, which only C's
// code may pass: a private class is as hidden from reflection as a private field.
static int class_children(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TCLASS);
    const LuauClass* lclass = classvalue(luaA_toobject(L, 1));
    bool includeprivate = luaL_optboolean(L, 2, false);

    if (includeprivate)
    {
        const Closure* caller = luaR_callinglua(L);
        bool readsprivate = !caller || luaR_closureownsprivateaccess(lclass, caller);
        if (!readsprivate)
            luaL_error(L, "only code inside '%s' can list its private classes and traits", getstr(lclass->name));
    }

    lua_createtable(L, 0, 0);

    int count = 0;
    for (uint32_t offset = lclass->numberofinstancemembers; offset < lclass->numberofallmembers; offset++)
    {
        uint32_t flags = lclass->memberflags[offset];
        if (!(flags & LBC_CLASSMEMBER_NESTED))
            continue;

        if ((flags & LBC_CLASSMEMBER_PRIVATE) && !includeprivate)
            continue;

        const TValue* nested = &lclass->staticmembers[offset - lclass->numberofinstancemembers];
        // nil until the outer class statement gives the member its value
        if (!ttisclass(nested) && !ttistag(nested))
            continue;

        luaA_pushvalue(L, nested);
        lua_rawseti(L, -2, ++count);
    }

    return 1;
}

static const luaL_Reg classlib[] = {
    {"isinstance", class_isinstance},
    {"implements", class_implements},
    {"of", class_of},
    {"name", class_name},
    {"fields", class_fields},
    {nullptr, nullptr},
};

// Luwu opaque values: `class.Opaque`, the builtin trait a class implements to be opaque (luaR_isopaque). It's the same as
//
//     trait Opaque
//         private final __opaque = true
//     end
//
// and the trait is opaque itself, which is how luaR_implements knows it.
static const luaR_NativeMember kOpaqueMembers[] = {
    {LUWU_OPAQUE_MARK, NULL, LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_FINAL, NULL},
};

static void pushopaquetrait(lua_State* L)
{
    LuauClass* trait = luaR_newnativetrait(L, "Opaque", kOpaqueMembers, int(sizeof(kOpaqueMembers) / sizeof(kOpaqueMembers[0])));

    TValue mark;
    setbvalue(&mark, true);
    luaR_setnativedefault(L, trait, LUWU_OPAQUE_MARK, &mark);
    trait->isopaque = true;
}

/*
** Open class library
*/
int luaopen_class(lua_State* L)
{
    luaL_register(L, LUA_CLASSLIBNAME, classlib);

    pushopaquetrait(L);
    lua_setfield(L, -2, "Opaque");

    if (FFlag::DebugLuwuNestedDeclarations)
    {
        lua_pushcfunction(L, class_parent, "parent");
        lua_setfield(L, -2, "parent");
        lua_pushcfunction(L, class_children, "children");
        lua_setfield(L, -2, "children");
    }

    return 1;
}
