#include "lapi.h"
#include "lbytecode.h"
#include "lclass.h"
#include "ldebug.h"
#include "lobject.h"
#include "lstring.h"
#include "lua.h"
#include "lualib.h"
#include "lstate.h"
#include "ldo.h"
#include "lgc.h"
#include "ltable.h"

#include <string.h>
#include "ltag.h"

#include "Luau/ClassMemberWords.h"
#include "Luau/Common.h"
#include "Luau/LuwuFlags.h"

LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)

static int class_isinstance(lua_State* L)
{
    luaL_checkany(L, 1);
    const TValue* inst = luaA_toobject(L, 1);
    const TValue* obj = luaA_toobject(L, 2);

    // Luwu Tags (rfcs/tags.md): a constructor and a tag that holds nothing are types too
    if (obj && luaY_istype(obj))
    {
        lua_pushboolean(L, luaY_isinstance(inst, obj));
        return 1;
    }

    luaL_checktype(L, 2, LUA_TCLASS);
    const Class* lclass = classvalue(obj);
    lua_pushboolean(L, ttisobject(inst) && objectvalue(inst)->lclass == lclass);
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
    Class* trait = classvalue(luaA_toobject(L, 2));

    if (!trait->istrait)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDTYPE, "trait", "trait", L->base + 1,
            luaG_errortext(L, "class.implements expects a trait, but '%s' is a class; use class.isinstance", getstr(trait->name))
        );

    lua_pushboolean(L, luaR_anyimplements(L, value, trait));
    return 1;
}

static int class_of(lua_State* L)
{
    luaL_checkany(L, 1);

    // Luwu Tags (rfcs/tags.md): the constructor that made the tag, or the tag itself when it holds nothing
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
    const Object* ci = objectvalue(inst);
    luaA_pushclass(L, ci->lclass);
    return 1;
}

// Luwu opaque values: raises when `cls` is opaque, which nothing can reflect on. `what` is what the caller tried, as in
// "list the fields".
static void checkreflectable(lua_State* L, const Class* cls, const char* what)
{
    if (cls->isopaque)
        luaG_raiseclassdenied(
            L, cls,
            luaG_errortext(L, "can't %s of class '%s': it's opaque", what, getstr(cls->name))
        );

    // Luwu Traits (rfcs/classes/traits.md): implementing the traits moves the members, so a class.Member made before
    // then would read another member's slot
    if (cls->stage == ClassStage::AwaitingTraits)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDSTATE, cls,
            luaG_errortext(L, "can't %s of class '%s' before it implements its traits", what, getstr(cls->name))
        );
}

static int class_fields(lua_State* L)
{
    luaL_checkany(L, 1);

    const Class* lclass;
    Object* object = NULL;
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

    checkreflectable(L, lclass, "list the fields");

    lua_createtable(L, 0, lclass->fieldcount);

    if (object)
        luaR_writeerrorigin(L, object);

    bool complete = true;
    for (uint32_t offset = 0; offset < lclass->fieldcount; offset++)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait's per-object scoped field has no name, and is no field of the class
        if (!lclass->members[offset].name)
            continue;

        if (lclass->members[offset].flags & LBC_CLASSMEMBER_PRIVATE)
        {
            complete = false;
            continue;
        }

        lua_pushstring(L, getstr(lclass->members[offset].name));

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

// Luwu class reflection (rfcs/classes): `class.Member`, one member of a class as `class.member` and `class.fields` give it.
// `owner` and `offset` are private: `get` and `__tostring` read by them. A bundle's position has no offset, and `get`
// reads it by `position`. Only the VM constructs one: its constructor is private, so `class.of(member)` can't make another.
enum ClassMemberField
{
    kMemberName,
    kMemberValue,
    kMemberVisibility,
    kMemberPlacement,
    kMemberPosition,
    kMemberKind,
    kMemberOwner,
    kMemberOffset,
};

static int classmember_init(lua_State* L)
{
    luaG_raiseabout(
        L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_UNSUPPORTED, NULL,
        luaG_errortext(L, "class.Member can't be constructed; get one from class.member, class.members or class.fields")
    );
}

static Class* classmemberclass(lua_State* L)
{
    return L->global->builtinclasses[LUWU_BUILTIN_CLASSMEMBER];
}

// Whether the class.Member `member` describes a field (or a bundle's position) rather than a function
static bool memberisfield(const Object* member)
{
    return strcmp(svalue(&luaR_members(member)[kMemberKind]), "field") == 0;
}

// member:get(object): the member's value in `object`, which must be an object of the member's class
static int classmember_get(lua_State* L)
{
    const TValue* fields = luaR_members(luaR_checknativeself(L, classmemberclass(L), "get"));
    const TValue* object = luaA_toobject(L, 2);

    // Luwu Tags (rfcs/tags.md): the field of a tag, read from a tag of the same declaration
    if (ttistag(&fields[kMemberOwner]))
    {
        int id = tagid(&fields[kMemberOwner]);
        TValue payload;
        bool holdsfield = object && ttistag(object) && tagid(object) == id && luaY_getpayload(object, &payload);
        if (!holdsfield)
            luaL_typeerror(L, 2, getstr(luaY_name(L->global, id)));

        luaA_pushvalue(L, &payload);
        return 1;
    }

    const Class* owner = classvalue(&fields[kMemberOwner]);

    // Luwu Tags (rfcs/tags.md): a member that a tag gets from its `with` body or another of its traits. A constructor isn't
    // one of the tags it makes.
    const LuaTable* traits = object && ttistag(object) && !ttistagconstructor(object) ? luaY_traitsof(L->global, object) : NULL;
    if (traits && ttisnumber(&fields[kMemberOffset]) && luaR_tagtraitentry(traits, owner))
    {
        // the constructor reads the trait's static members too. A trait can also have members that no tag reads.
        uint32_t offset = uint32_t(nvalue(&fields[kMemberOffset]));
        TValue constructor;
        luaY_settag(L, &constructor, tagid(object), NULL);
        if (luaR_tagreadsmember(&constructor, owner, offset))
        {
            luaA_pushvalue(L, luaR_tagmembervalue(traits, owner, offset));
            return 1;
        }
    }

    bool ofOwner = object && ttisobject(object) && objectvalue(object)->lclass == owner;
    if (!ofOwner)
        luaL_typeerror(L, 2, getstr(owner->name));

    // a member of BigBundle can be given a smaller bundle, which raises here
    if (!ttisnumber(&fields[kMemberOffset]))
    {
        // growing the stack moves `object`, so the bundle is read from it first
        Object* bundle = objectvalue(object);
        lua_checkstack(L, 1);
        luaR_getbundleposition(L, bundle, &fields[kMemberPosition], L->top);
        incr_top(L);
        return 1;
    }

    uint32_t offset = uint32_t(nvalue(&fields[kMemberOffset]));
    if (offset < owner->fieldcount)
    {
        // The `module` and `traceback` of an `Err` hold raw stack frames until this call turns them into text.
        luaR_writeerrorigin(L, objectvalue(object));
        luaA_pushvalue(L, &luaR_members(objectvalue(object))[offset]);
    }
    else
    {
        luaA_pushvalue(L, &owner->slots[offset - owner->fieldcount]);
    }
    return 1;
}

// The placement of the member at `offset` of `owner`, as its declaration means it
static Luau::Placement placementof(const Class* owner, uint32_t offset)
{
    if (offset < owner->fieldcount)
        return Luau::PlacementWord::Objects;
    return luaR_placement(owner->members[offset].flags).in(owner->istrait);
}

// Luwu Tags (rfcs/tags.md): `placement` as reflection names it. A tag reads a member as an object does, so `tags` is only
// named for a member that no object reads.
static Luau::Placement reportedplacement(Luau::Placement placement)
{
    return placement.isPlacedOn(Luau::PlacementWord::Objects) ? placement.without(Luau::PlacementWord::Tags) : placement;
}

// Pushes the placement of the member at `offset` of `owner`: `own`, `static`, or `shared`. Any other placement is pushed as
// its `inherit(...)` pattern. A field stored in each object is `inherit(objects)`.
static void pushplacement(lua_State* L, const Class* owner, uint32_t offset)
{
    Luau::Placement placement = placementof(owner, offset);
    LUAU_ASSERT(!placement.empty());
    // Luwu Tags (rfcs/tags.md): the compiler leaves `tags` out of a trait's `shared` member when tags are off
    if (reportedplacement(placement) == reportedplacement(Luau::kSharedPlacement))
        placement = Luau::kSharedPlacement;
    // a class's member that only its value reads is `static`, and `in` gives it both `own` and `classes`
    if (const char* keyword = Luau::toString(Luau::keywordOf(placement)))
        lua_pushstring(L, keyword);
    else
        lua_pushstring(L, Luau::toString(reportedplacement(placement)).c_str());
}

// The flags (LBC_CLASSMEMBER_*) of the member that the class.Member `member` describes. A bundle's position is a const field
// of each object.
static uint32_t describedflags(const Object* member)
{
    const TValue* fields = luaR_members(member);
    if (!ttisnumber(&fields[kMemberOffset]))
        return LBC_CLASSMEMBER_FIELD | LBC_CLASSMEMBER_CONST;

    return classvalue(&fields[kMemberOwner])->members[uint32_t(nvalue(&fields[kMemberOffset]))].flags;
}

// Whether the class.Member `member` describes a field that can't be reassigned
static bool memberisconst(const Object* member)
{
    return memberisfield(member) && (describedflags(member) & LBC_CLASSMEMBER_CONST) != 0;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): whether the class.Member `member` describes a variant of the enum
// or trait it's declared in
static bool memberisvariant(lua_State* L, const Object* member)
{
    if (!(describedflags(member) & LBC_CLASSMEMBER_NESTED))
        return false;

    const TValue* fields = luaR_members(member);
    const Class* owner = classvalue(&fields[kMemberOwner]);
    const TValue* nested = &owner->slots[uint32_t(nvalue(&fields[kMemberOffset])) - owner->fieldcount];
    if (ttistag(nested))
        return luaY_isvariant(L->global, nested);

    // `Option.None` is a primitive without a class to mark as a variant
    return ttissymnone(nested) || (ttisclass(nested) && classvalue(nested)->isvariant);
}

// Whether the class.Member `member` has the placement `asked`. In a class `own` and `classes` both name the class value, and
// either one matches the other.
static bool memberhasplacement(const Object* member, Luau::Placement asked)
{
    const TValue* fields = luaR_members(member);
    if (!ttisnumber(&fields[kMemberOffset]))
        return reportedplacement(asked) == Luau::PlacementWord::Objects;

    const Class* owner = classvalue(&fields[kMemberOwner]);
    Luau::Placement placement = placementof(owner, uint32_t(nvalue(&fields[kMemberOffset])));
    return reportedplacement(placement) == reportedplacement(asked.in(owner->istrait));
}

// Whether the class.Member `member` describes one that its trait expects, and `target` may provide it: a
// LuauClassExpectTarget, or 0 for a member that anyone may provide
static bool memberisexpected(const Object* member, uint8_t target)
{
    if (!(describedflags(member) & LBC_CLASSMEMBER_EXPECTED))
        return false;

    const TValue* fields = luaR_members(member);
    return luaR_expecttarget(classvalue(&fields[kMemberOwner]), uint32_t(nvalue(&fields[kMemberOffset]))) == target;
}

// Whether `word`, argument `arg` of member:is, is true of the class.Member `member`. Raises for a word `is` doesn't know.
static bool memberis(lua_State* L, const Object* member, int arg, const char* word)
{
    const TValue* fields = luaR_members(member);
    auto asks = [word](const char* known)
    {
        return strcmp(word, known) == 0;
    };

    if (asks("public") || asks("private"))
        return strcmp(word, svalue(&fields[kMemberVisibility])) == 0;
    Luau::Placement placement = Luau::parsePlacement(word);
    if (!placement.empty())
        return memberhasplacement(member, placement);
    if (asks("field") || asks("function"))
        return strcmp(word, svalue(&fields[kMemberKind])) == 0;
    if (asks("const"))
        return memberisconst(member);
    if (asks("final"))
        return (describedflags(member) & LBC_CLASSMEMBER_FINAL) != 0;
    if (asks("nested"))
        return (describedflags(member) & LBC_CLASSMEMBER_NESTED) != 0;
    if (asks("variant"))
        return memberisvariant(L, member);
    if (asks("associated"))
        return (describedflags(member) & LBC_CLASSMEMBER_NESTED) != 0 && !memberisvariant(L, member);
    if (asks("scoped"))
        return (describedflags(member) & LBC_CLASSMEMBER_SCOPED) != 0;
    if (asks("expect"))
        return memberisexpected(member, 0);
    if (asks("class to implement"))
        return memberisexpected(member, LBC_EXPECTTARGET_CLASS);
    if (asks("trait to implement"))
        return memberisexpected(member, LBC_EXPECTTARGET_TRAIT);

    // `own` is a keyword too, and was found above
    if (Luau::findPlacementWord(word))
    {
        lua_pushfstring(L, "'%s' says who can read a member; use member:on(\"%s\")", word, word);
        luaL_argerror(L, arg, lua_tostring(L, -1));
    }

    lua_pushfstring(
        L,
        "'%s' doesn't describe a member; use 'public', 'private', 'own', 'static', 'shared', 'inherit(...)', 'field', 'function', 'const', 'final', "
        "'nested', 'variant', 'associated', 'scoped', 'expect', 'class to implement', or 'trait to implement'",
        word
    );
    luaL_argerror(L, arg, lua_tostring(L, -1));
}

// Argument `arg` as a word of member:is or member:on. Raises for a word with a zero byte: comparing it with a known word
// would stop at that byte.
static const char* checkmemberword(lua_State* L, int arg)
{
    size_t length = 0;
    const char* word = luaL_checklstring(L, arg, &length);
    if (strlen(word) != length)
        luaL_argerror(L, arg, "a word with a zero byte doesn't describe a member");
    return word;
}

// member:is(...): whether every word given is true of the member. `member:is("public", "static", "const")` asks for one
// declared `public static const`.
static int classmember_is(lua_State* L)
{
    const Object* member = luaR_checknativeself(L, classmemberclass(L), "is");
    int count = lua_gettop(L);
    luaL_checkstring(L, 2);

    // every word is looked up, and a misspelled one raises even after a word that's false
    bool all = true;
    for (int arg = 2; arg <= count; arg++)
    {
        const char* word = checkmemberword(L, arg);
        bool described = memberis(L, member, arg, word);
        all = all && described;

        for (int earlier = 2; earlier < arg; earlier++)
        {
            const char* other = lua_tostring(L, earlier);
            if (!Luau::classMemberWordsContradict(other, word))
                continue;

            lua_pushfstring(L, "no member is both '%s' and '%s'", other, word);
            luaL_argerror(L, arg, lua_tostring(L, -1));
        }
    }

    lua_pushboolean(L, all);
    return 1;
}

// member:on(...): whether every reader given can read the member. The readers are `objects`, `classes` (the values of classes),
// and `traits` (the traits that need this one). Others may read it too: `member:on("objects")` is true for a `shared` member.
static int classmember_on(lua_State* L)
{
    const Object* member = luaR_checknativeself(L, classmemberclass(L), "on");
    const TValue* fields = luaR_members(member);
    Luau::Placement placement = Luau::PlacementWord::Objects;
    if (ttisnumber(&fields[kMemberOffset]))
        placement = placementof(classvalue(&fields[kMemberOwner]), uint32_t(nvalue(&fields[kMemberOffset])));

    int count = lua_gettop(L);
    luaL_checkstring(L, 2);

    bool all = true;
    for (int arg = 2; arg <= count; arg++)
    {
        const char* text = checkmemberword(L, arg);
        const Luau::PlacementWord* reader = Luau::findPlacementWord(text);
        // member:is asks for `own`, a word a member is declared with
        if (reader && *reader != Luau::PlacementWord::Own)
        {
            all = all && placement.isPlacedOn(*reader);
            continue;
        }

        if (!Luau::parsePlacement(text).empty())
            lua_pushfstring(L, "'%s' is a word a member is declared with; use member:is(\"%s\")", text, text);
        else
            lua_pushfstring(L, "'%s' doesn't name who can read a member; use 'objects', 'classes', or 'traits'", text);
        luaL_argerror(L, arg, lua_tostring(L, -1));
    }

    lua_pushboolean(L, all);
    return 1;
}

// tostring(member): the member as a class body declares it, without its type: `public const x = 1`, `public x`,
// `public final function f`. A bundle's position prints as `public const 1 = 5`.
static int classmember_tostring(lua_State* L)
{
    Object* member = luaR_checknativeself(L, classmemberclass(L), "__tostring");
    const TValue* fields = luaR_members(member);
    bool isfield = memberisfield(member);
    lua_settop(L, 1);

    // A field read through an object has a value; `none` is the empty option. Its text goes at index 2 before the buffer
    // starts, because a buffer that grows keeps its storage on top of the stack.
    bool hasvalue = isfield && !ttissymnone(&fields[kMemberValue]);
    bool quoted = false;
    if (hasvalue)
    {
        luaA_pushvalue(L, &fields[kMemberValue]);
        lua_getpayload(L, -1);
        quoted = lua_type(L, -1) == LUA_TSTRING;
        if (!quoted)
            luaL_tolstring(L, -1, nullptr);
        lua_replace(L, 2);
        lua_settop(L, 2);
    }

    luaL_Strbuf buffer;
    luaL_buffinit(L, &buffer);
    luaL_addstring(&buffer, svalue(&fields[kMemberVisibility]));
    luaL_addchar(&buffer, ' ');
    if (memberisexpected(member, 0))
        luaL_addstring(&buffer, "expect ");
    else if (memberisexpected(member, LBC_EXPECTTARGET_CLASS))
        luaL_addstring(&buffer, "expect class to implement ");
    else if (memberisexpected(member, LBC_EXPECTTARGET_TRAIT))
        luaL_addstring(&buffer, "expect trait to implement ");
    if (describedflags(member) & LBC_CLASSMEMBER_SCOPED)
        luaL_addstring(&buffer, "scoped ");
    // a field is `inherit(objects)` by default and declarations leave that out
    const char* placement = svalue(&fields[kMemberPlacement]);
    if (!isfield || strcmp(placement, "inherit(objects)") != 0)
    {
        luaL_addstring(&buffer, placement);
        luaL_addchar(&buffer, ' ');
    }
    if (describedflags(member) & LBC_CLASSMEMBER_FINAL)
        luaL_addstring(&buffer, "final ");
    if (memberisconst(member))
        luaL_addstring(&buffer, "const ");
    if (!isfield)
        luaL_addstring(&buffer, "function ");
    luaL_addstring(&buffer, svalue(&fields[kMemberName]));

    if (hasvalue)
    {
        size_t length = 0;
        const char* text = lua_tolstring(L, 2, &length);
        luaL_addstring(&buffer, " = ");
        if (quoted)
            luaL_addchar(&buffer, '"');
        luaL_addlstring(&buffer, text, length);
        if (quoted)
            luaL_addchar(&buffer, '"');
    }

    luaL_pushresult(&buffer);
    return 1;
}

static const luaR_NativeMember kClassMemberMembers[] = {
    {"name", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"value", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"visibility", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"placement", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"position", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"kind", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"owner", nullptr, LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_CONST, nullptr},
    {"offset", nullptr, LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_CONST, nullptr},
    {"get", classmember_get, 0, nullptr},
    {"is", classmember_is, 0, nullptr},
    {"on", classmember_on, 0, nullptr},
    {"__tostring", classmember_tostring, 0, nullptr},
};

// The number of positions class reflection lists for `cls`, read through `object` when it's set, or -1 when `cls` isn't
// a bundle class. Through the class only the fixed sizes have positions: a BigBundle's size is its object's.
static int bundlepositions(lua_State* L, const Class* cls, const Object* object)
{
    if (object)
        return luaR_isbundle(object) ? int(object->numberofmembers) : -1;

    for (int size = 0; size <= LUWU_BUNDLE_FIXED_MAX; size++)
        if (L->global->builtinclasses[LUWU_BUILTIN_BUNDLE0 + size] == cls)
            return size;

    return L->global->builtinclasses[LUWU_BUILTIN_BIGBUNDLE] == cls ? 0 : -1;
}

// What a new class.Member says about its member
struct MemberInfo
{
    TString* name = nullptr;
    bool isprivate = false;
    bool isfunction = false;
    // from 1 for a primary constructor's parameter or a bundle's position, 0 for any other member
    int position = 0;
    // a bundle's position has none
    bool hasoffset = true;
    uint32_t offset = 0;
    // the value for `Some(value)`, or null for `none`
    const TValue* value = nullptr;
    // Luwu Tags (rfcs/tags.md): the tag's constructor when the member is a tag's field, which has no class
    const TValue* tag = nullptr;
};

// Sets field `field` of the new `member`. A new object is white, but filling it allocates, so each store has a barrier.
static void setmemberfield(lua_State* L, Object* member, ClassMemberField field, const TValue* value)
{
    setobj2class(L, &luaR_members(member)[field], value);
    luaC_barrier(L, member, value);
}

// Pushes a new class.Member of `cls`, or of `info.tag` when that's set, saying `info`. The strings are the class's own and
// interned literals, so the member itself and a `Some` are all that's allocated.
static void pushnewmember(lua_State* L, Class* cls, const MemberInfo& info)
{
    Class* membercls = classmemberclass(L);
    LUAU_ASSERT(membercls);

    lua_checkstack(L, 3);
    Object* member = luaR_newobjectuninit(L, membercls);
    TValue* fields = luaR_members(member);
    for (uint32_t i = 0; i < member->numberofmembers; i++)
        setnilvalue(&fields[i]);
    setobjectvalue(L, L->top, member);
    incr_top(L);

    TValue value;
    setsvalue(L, &value, info.name);
    setmemberfield(L, member, kMemberName, &value);

    if (info.position > 0)
    {
        setnvalue(&value, double(info.position));
        setmemberfield(L, member, kMemberPosition, &value);
    }

    setsvalue(L, &value, info.isprivate ? luaS_newliteral(L, "private") : luaS_newliteral(L, "public"));
    setmemberfield(L, member, kMemberVisibility, &value);
    setsvalue(L, &value, info.isfunction ? luaS_newliteral(L, "function") : luaS_newliteral(L, "field"));
    setmemberfield(L, member, kMemberKind, &value);

    if (info.hasoffset)
        pushplacement(L, cls, info.offset);
    else
        lua_pushliteral(L, "inherit(objects)");
    setmemberfield(L, member, kMemberPlacement, L->top - 1);
    L->top--;

    if (info.tag)
    {
        setobj(L, &value, info.tag);
    }
    else
    {
        setclassvalue(L, &value, cls);
    }
    setmemberfield(L, member, kMemberOwner, &value);
    if (info.hasoffset)
    {
        setnvalue(&value, double(info.offset));
        setmemberfield(L, member, kMemberOffset, &value);
    }

    if (!info.value)
    {
        setsymnonevalue(&value);
        setmemberfield(L, member, kMemberValue, &value);
        return;
    }

    luaA_pushvalue(L, info.value);
    lua_pushsome(L, -1);
    setmemberfield(L, member, kMemberValue, L->top - 1);
    L->top -= 2;
}

// What a new class.Member says about the member at `offset` of `cls`, apart from its value
static MemberInfo describemember(const Class* cls, uint32_t offset)
{
    uint32_t flags = cls->members[offset].flags;
    bool isfield = offset < cls->fieldcount;
    // Luwu Traits (rfcs/classes/traits.md): a `shared` or `static` field is const only when it says so, like an object's
    bool isclassfield = !isfield && (flags & LBC_CLASSMEMBER_FIELD) != 0;

    MemberInfo info;
    info.name = cls->members[offset].name;
    info.isprivate = (flags & LBC_CLASSMEMBER_PRIVATE) != 0;
    info.isfunction = !isfield && !isclassfield;
    info.position = isfield ? cls->members[offset].position : 0;
    info.offset = offset;
    return info;
}

// Pushes a new class.Member for the member at `offset` of `cls`. Through an object its value is `Some(value)`; a field
// read through the class has none.
static void pushnewclassmember(lua_State* L, Class* cls, uint32_t offset, Object* object)
{
    MemberInfo info = describemember(cls, offset);
    bool isfield = offset < cls->fieldcount;
    // Luwu Traits (rfcs/classes/traits.md): an expected member has no value in its trait
    if (cls->members[offset].flags & LBC_CLASSMEMBER_EXPECTED)
        info.value = nullptr;
    else if (!isfield)
        info.value = &cls->slots[offset - cls->fieldcount];
    else if (object)
    {
        // The `module` and `traceback` of an `Err` hold raw stack frames until this call turns them into text.
        luaR_writeerrorigin(L, object);
        info.value = &luaR_members(object)[offset];
    }

    pushnewmember(L, cls, info);
}

// Pushes a new class.Member for `position` of the bundle class `cls`: a public const field named after the position.
// Through a bundle its value is `Some(value)`; through the class it has none.
static void pushnewbundleposition(lua_State* L, Class* cls, int position, const Object* object)
{
    // the name stays on the stack until the member holds it, so allocating the member can't collect it
    lua_checkstack(L, 1);
    lua_pushfstring(L, "%d", position);

    MemberInfo info;
    info.name = tsvalue(L->top - 1);
    info.position = position;
    info.hasoffset = false;
    if (object)
        info.value = &luaR_members(object)[position - 1];

    pushnewmember(L, cls, info);
    lua_remove(L, -2);
}

// Pushes the table that caches what the class library returns for the class `cls` (Class::reflectioncache). The first call
// creates the table. It holds the class.Member of each member under the member's offset. It also holds the lists returned
// by class.fields, class.members, and class.traits.
static void pushreflection(lua_State* L, Class* cls)
{
    if (!cls->reflectioncache)
    {
        cls->reflectioncache = luaH_new(L, 0, 2);
        luaC_objbarrier(L, cls, cls->reflectioncache);
    }

    lua_checkstack(L, 1);
    sethvalue(L, L->top, cls->reflectioncache);
    incr_top(L);
}

// Pushes the class.Member `cls`'s reflection cache holds at `key`, after `pushnew` creates it the first time
template<typename PushNew>
static void pushcachedmember(lua_State* L, Class* cls, int key, PushNew pushnew)
{
    pushreflection(L, cls);
    if (lua_rawgeti(L, -1, key) == LUA_TNIL)
    {
        lua_pop(L, 1);
        pushnew();
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, key);
    }
    lua_remove(L, -2);
}

// Whether the member at `offset` of `cls` is a field on the class value that can be reassigned
static bool isreassignable(const Class* cls, uint32_t offset)
{
    uint32_t flags = cls->members[offset].flags;
    return offset >= cls->fieldcount && (flags & LBC_CLASSMEMBER_FIELD) && !(flags & LBC_CLASSMEMBER_CONST);
}

// Pushes the class.Member of the member at `offset` of `cls`: through the class it's created once and kept, unless it's a
// field on the class value that can be reassigned. That one is created each time so its value is the current one.
static void pushclassmember(lua_State* L, Class* cls, uint32_t offset, Object* object)
{
    if (object || isreassignable(cls, offset))
        return pushnewclassmember(L, cls, offset, object);

    pushcachedmember(L, cls, int(offset) + 1, [&]{ pushnewclassmember(L, cls, offset, NULL); });
}

// Pushes the class.Member of `position` of the bundle class `cls`. Through the class it's kept like pushclassmember's,
// under the negative position.
static void pushbundleposition(lua_State* L, Class* cls, int position, const Object* object)
{
    if (object)
        return pushnewbundleposition(L, cls, position, object);

    pushcachedmember(L, cls, -position, [&]{ pushnewbundleposition(L, cls, position, NULL); });
}

// The position `name` names in a bundle of `size` positions, or 0 when it names none: `1` to `size`, without a sign or
// leading zeros, like `b.1`
static int parseposition(const char* name, int size)
{
    if (name[0] < '1' || name[0] > '9')
        return 0;

    int position = 0;
    for (const char* digit = name; *digit; digit++)
    {
        if (*digit < '0' || *digit > '9')
            return 0;
        position = position * 10 + (*digit - '0');
        if (position > size)
            return 0;
    }
    return position;
}

// The class and object at argument 1, a class or an object of it
static Class* checkclassorobject(lua_State* L, Object** object)
{
    const TValue* value = luaA_toobject(L, 1);
    *object = NULL;

    if (value && ttisclass(value))
        return classvalue(value);
    if (value && ttisobject(value))
    {
        *object = objectvalue(value);
        return (*object)->lclass;
    }

    // allow(repeated-message): the message names the argument and its function, and the C API's check has neither
    luaL_typeerror(L, 1, "class or object");
}

// Whether the code calling into the class library may read `cls`'s private members: the class's methods, and the copies
// of trait defaults the class runs
static bool callerreadsprivate(lua_State* L, const Class* cls)
{
    const Closure* caller = luaR_accessor(L);
    return caller && luaR_closureownsprivateaccess(cls, caller);
}

// Luwu Tags (rfcs/tags.md): pushes a new class.Member for the field that `tag` is declared with. It has a value unless `tag`
// is a constructor.
static void pushtagfield(lua_State* L, const TValue* tag)
{
    int id = tagid(tag);
    TValue constructor;
    luaY_settag(L, &constructor, id, NULL);

    MemberInfo info;
    info.name = luaY_field(L->global, id);
    info.isprivate = luaY_info(L->global, id)->privatefield;
    info.position = 1;
    info.hasoffset = false;
    info.tag = &constructor;
    TValue payload;
    if (luaY_getpayload(tag, &payload))
        info.value = &payload;

    pushnewmember(L, NULL, info);
}

// Luwu Tags (rfcs/tags.md): pushes a new class.Member for the member at `offset` of `provider`, one of a tag's `traits`
static void pushtagmember(lua_State* L, const LuaTable* traits, Class* provider, uint32_t offset)
{
    MemberInfo info = describemember(provider, offset);
    if (!(provider->members[offset].flags & LBC_CLASSMEMBER_EXPECTED))
        info.value = luaR_tagmembervalue(traits, provider, offset);
    pushnewmember(L, provider, info);
}

// Luwu Tags (rfcs/tags.md): class.member for the tag at argument 1: its field, or a member it gets from its `with` body or
// another of its traits
static int tagmember(lua_State* L)
{
    // the tag is copied because pushing can move the stack it's on
    TValue tag;
    setobj(L, &tag, luaA_toobject(L, 1));
    int id = tagid(&tag);
    const LuaTable* traits = luaY_traitsof(L->global, &tag);
    const char* text = luaL_checkstring(L, 2);
    TString* name = tsvalue(luaA_toobject(L, 2));

    bool isfield = luaY_field(L->global, id) == name;
    Class* provider = NULL;
    uint32_t offset = isfield || !traits ? LUAR_NOMEMBER : luaR_declaredtagmember(&tag, traits, name, &provider);
    if (!isfield && offset == LUAR_NOMEMBER)
        luaG_raisenotfoundmember(
            L, &tag, name,
            luaG_errortext(L, "tag '%s' has no member '%s'", getstr(luaY_name(L->global, id)), text)
        );

    const Closure* caller = luaR_accessor(L);
    bool hidden = isfield ? luaR_hidestagfield(L, &tag)
                          : (provider->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) && !luaR_ownstagtraits(traits, caller);
    if (hidden)
        luaG_raisedenied(
            L, &tag,
            luaG_errortext(L, "'%s' is private to tag '%s'", text, getstr(luaY_name(L->global, id)))
        );

    if (isfield)
        pushtagfield(L, &tag);
    else
        pushtagmember(L, traits, provider, offset);
    return 1;
}

// class.member(x, name): the member `name` of the class, trait, object, or tag `x`, as a class.Member. Raises when the class has no such
// member, or it's private and the caller isn't the class's code. A bundle's positions are members `"1"` to `"n"`.
static int class_member(lua_State* L)
{
    if (lua_istag(L, 1))
        return tagmember(L);

    Object* object = NULL;
    Class* cls = checkclassorobject(L, &object);
    const char* name = luaL_checkstring(L, 2);
    checkreflectable(L, cls, "read the members");

    if (int position = parseposition(name, bundlepositions(L, cls, object)))
    {
        pushbundleposition(L, cls, position, object);
        return 1;
    }

    const TValue* offset = luaH_getstr(cls->offsetsbyname, luaS_new(L, name));
    bool member = !ttisnil(offset) && strcmp(name, "__init") != 0;
    if (!member)
    {
        TValue target;
        setclassvalue(L, &target, cls);
        luaG_raisenotfoundmember(
            L, &target, luaS_new(L, name),
            luaG_errortext(L, "class '%s' has no member '%s'", getstr(cls->name), name)
        );
    }

    uint32_t off = uint32_t(nvalue(offset));
    // Luwu Traits (rfcs/classes/traits.md): a trait's code may read the members the trait declares private
    const Closure* caller = luaR_accessor(L);
    bool mayread = callerreadsprivate(L, cls) || (caller && luaR_traitownsprivateaccess(cls, caller, off));
    if ((cls->members[off].flags & LBC_CLASSMEMBER_PRIVATE) && !mayread)
        luaG_raiseclassdenied(
            L, cls,
            luaG_errortext(L, "'%s' is private to class '%s'", name, getstr(cls->name))
        );

    pushclassmember(L, cls, off, object);
    return 1;
}

// Pushes a new frozen list of the fields of `cls` as ClassMembers: a primary constructor's parameters in the order it takes
// them, then the others in declaration order. Private ones only with `withprivate`. A bundle lists its positions.
static void pushfieldlist(lua_State* L, Class* cls, Object* object, bool withprivate)
{
    int positions = bundlepositions(L, cls, object);
    if (positions >= 0)
    {
        lua_createtable(L, positions, 0);
        for (int position = 1; position <= positions; position++)
        {
            pushbundleposition(L, cls, position, object);
            lua_rawseti(L, -2, position);
        }
        lua_setreadonly(L, -1, true);
        return;
    }

    lua_createtable(L, int(cls->fieldcount), 0);
    int list = lua_gettop(L);
    int count = 0;

    auto add = [&](uint32_t offset)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait's per-object scoped field has no name, and is no field of the class
        if (!cls->members[offset].name)
            return;

        if ((cls->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) && !withprivate)
            return;

        pushclassmember(L, cls, offset, object);
        lua_rawseti(L, list, ++count);
    };

    // the object fields with positions first, in order; a `shared` one isn't in each object, and a trait's gaps are empty
    for (int i = 0; i < cls->objectpositioncount; i++)
    {
        if (cls->objectpositions[i] < cls->fieldcount)
            add(cls->objectpositions[i]);
    }

    for (uint32_t offset = 0; offset < cls->fieldcount; offset++)
    {
        if (cls->members[offset].position == 0)
            add(offset);
    }

    lua_setreadonly(L, list, true);
}

// Whether a listing of `cls` includes its private members: the optional boolean at `arg`. Only the class's code may pass
// true, and anywhere else it raises, so a listing never depends on who calls it.
static bool checkincludeprivate(lua_State* L, const Class* cls, int arg, const char* what)
{
    bool includeprivate = luaL_optboolean(L, arg, false);
    if (includeprivate && !callerreadsprivate(L, cls))
        luaG_raiseclassdenied(
            L, cls,
            luaG_errortext(L, "only code inside '%s' can list its private %s", getstr(cls->name), what)
        );

    return includeprivate;
}

// Luwu Tags (rfcs/tags.md): class.fields and class.members for the tag at argument 1. Pushes a new frozen list of the field
// the tag is declared with, then `withbody` the members of its `with` body. Private ones are listed when argument 2 is
// true, which only the tag's code may pass.
static int listtagmembers(lua_State* L, bool withbody)
{
    // the tag is copied because pushing can move the stack it's on
    TValue tag;
    setobj(L, &tag, luaA_toobject(L, 1));
    int id = tagid(&tag);
    const LuaTable* traits = luaY_traitsof(L->global, &tag);

    bool withprivate = luaL_optboolean(L, 2, false);
    if (withprivate && !luaR_ownstag(traits, luaR_accessor(L)))
        luaG_raisedenied(
            L, &tag,
            luaG_errortext(
                L, "only code inside '%s' can list its private %s", getstr(luaY_name(L->global, id)), withbody ? "members" : "fields"
            )
        );

    lua_checkstack(L, 2);
    lua_createtable(L, 0, 0);
    int count = 0;

    bool hasfield = luaY_field(L->global, id) != NULL;
    if (hasfield && (withprivate || !luaY_info(L->global, id)->privatefield))
    {
        pushtagfield(L, &tag);
        lua_rawseti(L, -2, ++count);
    }

    Class* body = withbody && traits ? luaR_tagbody(traits) : NULL;
    for (uint32_t offset = body ? body->fieldcount : 0; body && offset < body->membercount; offset++)
    {
        bool isprivate = (body->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
        if ((isprivate && !withprivate) || !luaR_tagreadsmember(&tag, body, offset))
            continue;

        pushtagmember(L, traits, body, offset);
        lua_rawseti(L, -2, ++count);
    }

    lua_setreadonly(L, -1, true);
    return 1;
}

// class.fields(x, private): the fields of the class, trait, object, or tag `x` as ClassMembers (pushfieldlist). Private ones
// only when `private` is true (checkincludeprivate). Through the class, the list and its members are the same every call.
static int class_memberfields(lua_State* L)
{
    if (lua_istag(L, 1))
        return listtagmembers(L, /* withbody= */ false);

    Object* object = NULL;
    Class* cls = checkclassorobject(L, &object);
    checkreflectable(L, cls, "list the fields");
    bool withprivate = checkincludeprivate(L, cls, 2, "fields");

    if (object)
    {
        pushfieldlist(L, cls, object, withprivate);
        return 1;
    }

    const char* key = withprivate ? "all" : "public";
    pushreflection(L, cls);
    if (lua_rawgetfield(L, -1, key) == LUA_TNIL)
    {
        lua_pop(L, 1);
        pushfieldlist(L, cls, NULL, withprivate);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, -3, key);
    }
    return 1;
}

// Whether class.members lists the member at static `offset` of `cls`: one with a name that's public unless `withprivate`.
// Through an object only the members objects read are listed.
static bool listsstaticmember(const Class* cls, uint32_t offset, bool throughobject, bool withprivate)
{
    uint32_t flags = cls->members[offset].flags;
    if (!cls->members[offset].name)
        return false;

    if ((flags & LBC_CLASSMEMBER_PRIVATE) && !withprivate)
        return false;

    if (throughobject)
        return offset < cls->objectmembercount && (flags & LBC_CLASSMEMBER_OBJECTS) != 0;

    return true;
}

// Pushes a new frozen list of the members of `cls` as ClassMembers: its fields as pushfieldlist orders them, then its
// functions and the fields on the class value (nested classes and traits among them) by offset. Private ones only with
// `withprivate`.
static void pushmemberlist(lua_State* L, Class* cls, Object* object, bool withprivate)
{
    pushfieldlist(L, cls, object, withprivate);
    int list = lua_gettop(L);
    int count = lua_objlen(L, list);
    lua_setreadonly(L, list, false);

    for (uint32_t offset = cls->fieldcount; offset < cls->membercount; offset++)
    {
        if (!listsstaticmember(cls, offset, object != NULL, withprivate))
            continue;

        pushclassmember(L, cls, offset, object);
        lua_rawseti(L, list, ++count);
    }

    lua_setreadonly(L, list, true);
}

// Whether class.members(cls) lists a field that can be reassigned. A cached list would hold the field's old value.
static bool listsreassignable(const Class* cls, bool withprivate)
{
    for (uint32_t offset = cls->fieldcount; offset < cls->membercount; offset++)
    {
        if (isreassignable(cls, offset) && listsstaticmember(cls, offset, /* throughobject */ false, withprivate))
            return true;
    }
    return false;
}

// class.members(x, private): the members of the class, trait, object, or tag `x` as ClassMembers (pushmemberlist).
// Private ones only when `private` is true (checkincludeprivate). Through the class, the list is the same every call unless
// the class has a field that can be reassigned (listsreassignable).
static int class_members(lua_State* L)
{
    if (lua_istag(L, 1))
        return listtagmembers(L, /* withbody= */ true);

    Object* object = NULL;
    Class* cls = checkclassorobject(L, &object);
    checkreflectable(L, cls, "list the members");
    bool withprivate = checkincludeprivate(L, cls, 2, "members");

    if (object || listsreassignable(cls, withprivate))
    {
        pushmemberlist(L, cls, object, withprivate);
        return 1;
    }

    const char* key = withprivate ? "allmembers" : "members";
    pushreflection(L, cls);
    if (lua_rawgetfield(L, -1, key) == LUA_TNIL)
    {
        lua_pop(L, 1);
        pushmemberlist(L, cls, NULL, withprivate);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, -3, key);
    }
    return 1;
}

// Luwu Traits (rfcs/classes/traits.md): pushes a new frozen list of the traits a class implements or a trait needs. The
// traits written in the declaration of `cls` come first, followed by the traits they need. No trait is repeated.
static void pushtraitlist(lua_State* L, Class* cls)
{
    int count = luaR_counttraits(L, cls);
    lua_checkstack(L, 2);
    lua_createtable(L, count, 0);
    for (int i = 1; i <= count; i++)
    {
        luaA_pushclass(L, luaR_traitat(L, cls, i));
        lua_rawseti(L, -2, i);
    }
    lua_setreadonly(L, -1, true);
}

// Pushes a new frozen list of the traits that `tag` implements: the listed ones first, then the ones they need. Its `with` body
// is a trait without a name, and is left out.
static void pushtagtraitlist(lua_State* L, const TValue* tag)
{
    // pushing can move the stack that `tag` is on
    const LuaTable* traits = luaY_traitsof(L->global, tag);
    lua_checkstack(L, 2);
    lua_createtable(L, 0, 0);

    const Class* body = traits ? luaR_tagbody(traits) : NULL;
    const Class* trait;
    int count = 0;
    for (int i = 1; traits && (trait = luaR_tagtraitat(traits, i)) != NULL; i++)
    {
        if (trait == body)
            continue;

        luaA_pushclass(L, const_cast<Class*>(trait));
        lua_rawseti(L, -2, ++count);
    }
    lua_setreadonly(L, -1, true);
}

// class.traits(x): the traits of the class, trait, object, or tag `x` (pushtraitlist). A class and an object of it give the same
// cached list. For a class these are the traits implemented by objects of the class. class.implements(x, trait) can still
// be false because it asks about the class value.
static int class_traits(lua_State* L)
{
    // Luwu Tags (rfcs/tags.md): a tag, its constructor and the values it makes list the tag's traits
    if (lua_istag(L, 1))
    {
        pushtagtraitlist(L, luaA_toobject(L, 1));
        return 1;
    }

    Object* object = NULL;
    Class* cls = checkclassorobject(L, &object);

    checkreflectable(L, cls, "list the traits");

    pushreflection(L, cls);
    if (lua_rawgetfield(L, -1, "traits") == LUA_TNIL)
    {
        lua_pop(L, 1);
        pushtraitlist(L, cls);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, -3, "traits");
    }
    return 1;
}

static int class_name(lua_State* L)
{
    // Luwu Tags (rfcs/tags.md): a bodyless tag has a name but no class
    const char* name = lua_istag(L, 1) ? lua_gettagname(L, 1) : lua_getclassname(L, 1);
    luaL_argexpected(L, name, 1, "class or object");
    lua_pushstring(L, name);
    return 1;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `class.Path`, how code reaches a class: the classes from the
// outermost to it, and the names code uses for them (the outermost class's name, then each member name). `tostring` joins
// the names (`Foo.List.Node`). Only class.path constructs one.
enum ClassPathField
{
    kPathClasses,
    kPathNames,
};

static int classpath_init(lua_State* L)
{
    luaG_raiseabout(
        L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_UNSUPPORTED, NULL,
        luaG_errortext(L, "class.Path can't be constructed; get one from class.path")
    );
}

static Class* classpathclass(lua_State* L)
{
    return L->global->builtinclasses[LUWU_BUILTIN_CLASSPATH];
}

// tostring(path): the names joined with `.`, `Foo.List.Node`
static int classpath_tostring(lua_State* L)
{
    Object* path = luaR_checknativeself(L, classpathclass(L), "__tostring");
    lua_settop(L, 1);
    luaA_pushvalue(L, &luaR_members(path)[kPathNames]);
    int count = lua_objlen(L, 2);

    luaL_Strbuf buffer;
    luaL_buffinit(L, &buffer);
    for (int i = 1; i <= count; i++)
    {
        if (i > 1)
            luaL_addchar(&buffer, '.');
        lua_rawgeti(L, 2, i);
        luaL_addvalue(&buffer);
    }
    luaL_pushresult(&buffer);
    return 1;
}

static const luaR_NativeMember kClassPathMembers[] = {
    {"classes", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"names", nullptr, LBC_CLASSMEMBER_CONST, nullptr},
    {"__tostring", classpath_tostring, 0, nullptr},
};

// Luwu Tags (rfcs/tags.md): the name that reaches the tag `id` from the class or trait it's declared in. It's the tag's name
// unless the member has another one (`own const Entry = tag MenuEntry`).
static TString* tagnameinouter(lua_State* L, const Class* outerclass, int id)
{
    for (uint32_t offset = outerclass->fieldcount; offset < outerclass->membercount; offset++)
    {
        const TValue* nested = &outerclass->slots[offset - outerclass->fieldcount];
        bool isdeclaration = (outerclass->members[offset].flags & LBC_CLASSMEMBER_NESTED) && ttistag(nested);
        if (isdeclaration && tagid(nested) == id)
            return outerclass->members[offset].name;
    }
    return luaY_name(L->global, id);
}

// class.path(C) -> a class.Path to the class, trait, or tag C from the outermost class or trait it's nested in
static int class_path(lua_State* L)
{
    // Luwu Tags (rfcs/tags.md): a constructor and a tag that holds nothing are declarations, unlike a tag with a value
    TValue tag;
    setnilvalue(&tag);
    Class* lclass;
    if (lua_istag(L, 1))
    {
        setobj(L, &tag, luaA_toobject(L, 1));
        if (!luaY_istype(&tag))
            luaL_argerror(L, 1, "a tag that holds a value has no path; pass the tag's constructor");
        lclass = luaY_isplain(tagid(&tag)) ? NULL : luaY_info(L->global, tagid(&tag))->outerclass;
    }
    else
    {
        luaL_checktype(L, 1, LUA_TCLASS);
        lclass = classvalue(luaA_toobject(L, 1));
    }
    // the two lists go in slots 2 and 3, where extra arguments would be
    lua_settop(L, 1);
    lua_checkstack(L, 4);

    // a class's outer class is set once, by the class it's declared in, so the chain has no cycles
    int depth = 0;
    for (const Class* c = lclass; c; c = c->outerclass)
        depth++;
    if (ttistag(&tag))
        depth++;

    lua_createtable(L, depth, 0);
    lua_createtable(L, depth, 0);
    int index = depth;
    if (ttistag(&tag))
    {
        TString* name = lclass ? tagnameinouter(L, lclass, tagid(&tag)) : luaY_name(L->global, tagid(&tag));
        luaA_pushvalue(L, &tag);
        lua_rawseti(L, 2, index);
        lua_pushlstring(L, getstr(name), name->len);
        lua_rawseti(L, 3, index);
        index--;
    }
    for (Class* c = lclass; c; c = c->outerclass, index--)
    {
        luaA_pushclass(L, c);
        lua_rawseti(L, 2, index);

        // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class is reached by its member name, which
        // `own const Argument = class InvalidArgument` makes differ from its name
        LUAU_ASSERT(!c->outerclass || c->nameinouter);
        TString* name = c->outerclass ? c->nameinouter : c->name;
        lua_pushlstring(L, getstr(name), name->len);
        lua_rawseti(L, 3, index);
    }
    lua_setreadonly(L, 2, true);
    lua_setreadonly(L, 3, true);

    Object* path = luaR_newobjectuninit(L, classpathclass(L));
    TValue* fields = luaR_members(path);
    for (uint32_t i = 0; i < path->numberofmembers; i++)
        setnilvalue(&fields[i]);
    setobjectvalue(L, L->top, path);
    incr_top(L);

    setobj2class(L, &fields[kPathClasses], luaA_toobject(L, 2));
    luaC_barrier(L, path, luaA_toobject(L, 2));
    setobj2class(L, &fields[kPathNames], luaA_toobject(L, 3));
    luaC_barrier(L, path, luaA_toobject(L, 3));
    return 1;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): class.parent(C) -> the class or trait C is declared in, or nil.
// Luwu try expressions: class.parent(None) -> Option, although `None` is a primitive.
static int class_parent(lua_State* L)
{
    luaL_checkany(L, 1);
    const TValue* declared = luaA_toobject(L, 1);
    Class* outerclass;
    Class* option = L->global->builtinclasses[LUWU_BUILTIN_OPTION];

    // Luwu Tags (rfcs/tags.md): a constructor and a tag that holds nothing are declarations, unlike a tag with a value
    if (luaY_istype(declared))
    {
        int id = tagid(declared);
        outerclass = luaY_isplain(id) ? NULL : luaY_info(L->global, id)->outerclass;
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

// Luwu Nested Declarations (rfcs/nested-declarations.md): class.children(C, private) -> the classes and traits
// declared in C's body, in declaration order. Private ones are left out unless `private` is true, which only C's
// code may pass: a private class is as hidden from reflection as a private field.
static int class_children(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TCLASS);
    const Class* lclass = classvalue(luaA_toobject(L, 1));
    bool includeprivate = luaL_optboolean(L, 2, false);

    if (includeprivate)
    {
        const Closure* caller = luaR_accessor(L);
        bool readsprivate = luaR_isnativeaccessor(caller) || luaR_closureownsprivateaccess(lclass, caller);
        if (!readsprivate)
            luaG_raisedenied(
                L, L->base,
                luaG_errortext(L, "only code inside '%s' can list its private classes and traits", getstr(lclass->name))
            );
    }

    lua_createtable(L, 0, 0);

    int count = 0;
    for (uint32_t offset = lclass->fieldcount; offset < lclass->membercount; offset++)
    {
        uint32_t flags = lclass->members[offset].flags;
        if (!(flags & LBC_CLASSMEMBER_NESTED))
            continue;

        if ((flags & LBC_CLASSMEMBER_PRIVATE) && !includeprivate)
            continue;

        const TValue* nested = &lclass->slots[offset - lclass->fieldcount];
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
    Class* trait = luaR_newbuiltintrait(L, "Opaque", kOpaqueMembers, int(sizeof(kOpaqueMembers) / sizeof(kOpaqueMembers[0])));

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
    LuaOpeningBuiltins opening(L);

    luaL_register(L, LUA_CLASSLIBNAME, classlib);

    // Luwu: upstream Luau's name for `class.of`, for Luau modules with class compat. One library serves every module in
    // the state, so Luwu modules can reach it too; the type checker keeps each module to its own language's names.
    if (Luau::luauClassCompat())
    {
        lua_pushcfunction(L, class_of, "classof");
        lua_setfield(L, -2, "classof");
    }

    // Luwu class reflection (rfcs/classes) needs both flags because class.Member's `value` is an Option and these
    // functions raise Error variants. The class is named ClassMember, and class.Member is where users find the class.
    if (FFlag::DebugLuwuTryExpressions && FFlag::LuwuNonePrimitive)
    {
        Class* classmember =
            luaR_newbuiltinclass(L, "ClassMember", kClassMemberMembers, int(sizeof(kClassMemberMembers) / sizeof(kClassMemberMembers[0])), classmember_init);
        classmember->members[classmember->initoffset].flags |= LBC_CLASSMEMBER_PRIVATE;
        classmember->hasprivatemembers = true;
        L->global->builtinclasses[LUWU_BUILTIN_CLASSMEMBER] = classmember;
        lua_setfield(L, -2, "Member");

        lua_pushcfunction(L, class_member, "member");
        lua_setfield(L, -2, "member");
        lua_pushcfunction(L, class_memberfields, "fields");
        lua_setfield(L, -2, "fields");
        lua_pushcfunction(L, class_members, "members");
        lua_setfield(L, -2, "members");
        lua_pushcfunction(L, class_traits, "traits");
        lua_setfield(L, -2, "traits");
    }

    pushopaquetrait(L);
    lua_setfield(L, -2, "Opaque");

    if (FFlag::DebugLuwuNestedDeclarations)
    {
        lua_pushcfunction(L, class_parent, "parent");
        lua_setfield(L, -2, "parent");
        lua_pushcfunction(L, class_children, "children");
        lua_setfield(L, -2, "children");

        Class* classpath =
            luaR_newbuiltinclass(L, "ClassPath", kClassPathMembers, int(sizeof(kClassPathMembers) / sizeof(kClassPathMembers[0])), classpath_init);
        classpath->members[classpath->initoffset].flags |= LBC_CLASSMEMBER_PRIVATE;
        classpath->hasprivatemembers = true;
        L->global->builtinclasses[LUWU_BUILTIN_CLASSPATH] = classpath;
        lua_setfield(L, -2, "Path");
        lua_pushcfunction(L, class_path, "path");
        lua_setfield(L, -2, "path");
    }

    return 1;
}
