// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lbytecode.h"
#include "ltable.h"

#include "Luau/Placement.h"

// An instance's members are allocated inline, immediately after the Object header, so a
// construction costs one GC allocation rather than two. Everything that allocates, frees or
// GC-accounts for an object must agree on this size.
inline size_t luaR_objectsize(uint32_t nummembers)
{
    return sizeof(Object) + size_t(nummembers) * sizeof(TValue);
}

// Luwu Traits (rfcs/classes/traits.md): Trait::resolvestate
#define LUAR_TRAITCOPIES_PENDING 0
#define LUAR_TRAITCOPIES_RESOLVING 1
#define LUAR_TRAITCOPIES_RESOLVED 2

// Luwu Traits (rfcs/classes/traits.md): the Trait of a class value that is one (Class::istrait)
inline Trait* luaR_astrait(Class* classdef)
{
    LUAU_ASSERT(classdef->istrait);
    return static_cast<Trait*>(classdef);
}

inline const Trait* luaR_astrait(const Class* classdef)
{
    LUAU_ASSERT(classdef->istrait);
    return static_cast<const Trait*>(classdef);
}

// Luwu Traits (rfcs/classes/traits.md): who reads a member with these flags. Members only the class value reads
// (Placement::isValueOnly) take the last static slots.
inline Luau::Placement luaR_placement(uint32_t flags)
{
    return Luau::Placement::fromMemberFlags(flags);
}


/**
 * Allocate and return a new class value with room for its members, for the loader to fill in. The
 * buffers start out as:
 *  - `members`: every member without a name or flags.
 *  - `offsetsbyname`: empty.
 *  - `fielddefaults`: every entry nil when `hasmemberdefaults`, otherwise NULL.
 *  - `slots`: every entry nil.
 * Call luaR_sealclassshape once they are filled.
 *
 * The class owns every buffer from the moment it is registered with the GC, so an allocation failure
 * anywhere in the loader leaves nothing to leak.
 * @param name The name of this class. This does not have to be unique within a program.
 * @param fieldcount The number of instance members (fields) this class has.
 * @param numberofstaticmembers The number of static members (methods, including `__init`) this class has.
 * @param istrait Whether to create a Trait.
 */
LUAI_FUNC Class* luaR_newclass(
    lua_State* L,
    TString* name,
    uint32_t fieldcount,
    uint32_t numberofstaticmembers,
    bool hasmemberdefaults,
    bool istrait
);

/**
 * Finishes a class the loader has filled in (see luaR_newclass): derives the summary bits from
 * the members' flags, blocks reading `__init` by name, and makes `offsetsbyname` read-only.
 */
LUAI_FUNC void luaR_sealclassshape(lua_State* L, Class* classdef);

/**
 * Luwu Destructuring (rfcs/destructuring.md): makes objects of `classdef` destructurable positionally with `count`
 * positions, for a builder to fill in `positionalmembers` before luaR_sealclassshape. Called once, for a class with a
 * primary constructor.
 */
LUAI_FUNC void luaR_newpositionalmembers(lua_State* L, LuauClass* classdef, int count);

// The number of bytes `classdef` owns outside its members-to-offset table, for GC accounting.
LUAI_FUNC size_t luaR_classsize(const Class* classdef);

/**
 * Allocates an instance of `classdef` with every member set to its constant default (or nil), ready
 * for a constructor to apply arguments to. Does not run `__init` and does not check the GC threshold.
 */
LUAI_FUNC Object* luaR_newobject(lua_State* L, Class* classdef);

// Allocates an instance without initializing its members, for a caller that is about to write every
// one of them with nothing in between that could collect. See luaR_newobjectuninit's definition.
LUAI_FUNC Object* luaR_newobjectuninit(lua_State* L, Class* classdef);

/**
 * Copies fields named by `classdef`'s instance members out of the table `arg` into `object`, leaving
 * a member absent from the table (or explicitly nil) at whatever it already holds. This is the POD
 * constructor's table-of-fields form, `ClassName { field = value }`.
 */
LUAI_FUNC void luaR_applyobjectfields(lua_State* L, Class* classdef, Object* object, LuaTable* arg);

/**
 * As luaR_applyobjectfields, for an argument that is not a plain table: each field is read with the
 * generic indexing path, so an __index metamethod is honored, and a private field of an object is
 * read with the access rights of the running Lua frame. A nil argument applies nothing. May call back
 * into Lua. `object` must be anchored where the collector can see it.
 */
LUAI_FUNC void luaR_applyobjectfieldsslow(lua_State* L, Class* classdef, Object* object, const TValue* arg);

// Luwu Classes (rfcs/classes): stores the fields `arg`, the POD constructor's argument, names into `object`. May run an
// `__index` metamethod, so callers protect it like a call.
LUAI_FUNC void luaR_applyobjectargument(lua_State* L, Class* classdef, Object* object, const TValue* arg);

/**
 * The POD constructor for lua_newobject and luaR_createobject. Nothing it calls may yield. It runs `classdef`'s
 * `__implements` (its trait fields) and `__defaults` if it has them, then applies the fields of
 * `args[0]` (see luaR_applyobjectfields). `nargs` is the number of constructor arguments at `args`; 0,
 * or 1 that is nil, applies nothing, and more than 1 raises. Private fields of an object argument are
 * read with the access rights of `accessor`, the Lua closure constructing (NULL for native code).
 * `object` must be anchored where the collector can see it; it gets every write barrier it needs.
 */
LUAI_FUNC void luaR_initpodobject(lua_State* L, Class* classdef, Object* object, StkId args, int nargs, const Closure* accessor);

/**
 * Returns true if `cl` is `classdef`'s own `__init` closure specifically (stricter than
 * luaR_closureownsprivateaccess, which accepts any method of the class), or one of its trait initializers
 * (luaR_closureistraitinit).
 */
LUAI_FUNC bool luaR_closureisinit(const Class* classdef, const Closure* cl);

// Luwu Traits (rfcs/classes/traits.md): true if `cl` is one of `classdef`'s copies of its traits' `__traitinit`, the only
// closures that may write a final field (luaR_closureisinit accepts them too, for const fields)
LUAI_FUNC bool luaR_closureistraitinit(const Class* classdef, const Closure* cl);

// Luwu Classes (rfcs/classes): true if `cl` is a function only the VM calls during construction (`__defaults`, `__implements`,
// `__traitinit`, `__needs` and the trait initializer runner). lua_getinfo never hands one out: their code trusts that
// construction is what called them, with an object of their class.
LUAI_FUNC bool luaR_isvminternalfunction(lua_State* L, const Closure* cl);

/**
 * Returns true if `cl` is one of `classdef`'s own method closures (including `__init`), or a
 * closure lexically nested anywhere inside one -- ie code that is lexically part of the class's
 * own definition block. Used to authorize private-member access and private constructors.
 *
 * The check reads `cl`'s Proto::ownerclass rather than anything about the call. A class's method
 * protos, and every proto nested inside them, are stamped with the owning class exactly once, when
 * the class statement runs (see luaR_addclassmember and luaR_stampownerclass). Calling a method with
 * `.` syntax and a mismatched `self` (`SomeClass.method(notAnInstance)`) can't spoof it: the field
 * access still runs inside the same proto, whatever `self` is.
 *
 * This doesn't cover code written in a trait. luaR_checkprivateaccess lets that use the trait's private members on
 * any value implementing it (Proto::trait).
 */
LUAI_FUNC bool luaR_closureownsprivateaccess(const Class* classdef, const Closure* cl);

// Luwu Enums (rfcs/nested-declarations.md): what messages call a class value: "class", "trait" or "enum"
inline const char* luaR_kindname(const Class* cls)
{
    if (!cls->istrait)
        return "class";

    return luaR_astrait(cls)->isenum ? "enum" : "trait";
}

// Luwu Classes (rfcs/classes): the closure of the Luwu code a VM-internal C function acts for, or NULL
LUAI_FUNC const Closure* luaR_callinglua(lua_State* L);


/**
 * Errors when code in `cl` can't read the member at `offset` of `classdef`. `key` is only used for the error message.
 * - A private member can be read by the methods of `classdef` and by the functions of a trait that declares it. Anything
 *   else gets luaG_privateaccesserror.
 * - `__init` (LBC_CLASSMEMBER_UNREADABLE) can't be read by any code (luaG_blockedinitaccesserror).
 * Readers call it through luaR_checkprivateaccessfast.
 */
LUAI_FUNC void luaR_checkprivateaccess(lua_State* L, const TValue* key, const Class* classdef, const Closure* cl, uint32_t offset);

// Errors if the member at `offset` is private and `cl` is not one of `classdef`'s methods. Unlike luaR_checkprivateaccess
// it ignores LBC_CLASSMEMBER_UNREADABLE: an object reading a trait's forwarded field (luaR_objectmiss) isn't reading the trait.
LUAI_FUNC void luaR_checkprivatemember(lua_State* L, const TValue* key, const Class* classdef, const Closure* cl, uint32_t offset);

// Whether `classdef` declares an `__init`, itself or through a primary constructor
LUAU_FORCEINLINE bool luaR_hasinit(const Class* classdef)
{
    return classdef->initoffset != LUAR_NOMEMBER;
}

// True when constructing `classdef` has to pass luaR_checkprivateconstructor.
LUAU_FORCEINLINE bool luaR_hasprivateconstructor(const Class* classdef)
{
    return luaR_hasinit(classdef) && (classdef->members[classdef->initoffset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
}

/**
 * Errors when code in `cl` can't construct `classdef`, a class whose `__init` is private. Its methods can, and so can the
 * functions of a trait it implements. LBC_CLASSMEMBER_UNREADABLE doesn't matter here: it only stops code from reading
 * `__init`. Callers test luaR_hasprivateconstructor first.
 */
LUAI_FUNC void luaR_checkprivateconstructor(lua_State* L, const Class* classdef, const Closure* cl);

// Luwu Classes (rfcs/classes): makes `fn`, a function the compiler built from the class declaration, what a call on the
// class runs (Class::constructor)
LUAI_FUNC void luaR_setconstructor(lua_State* L, Class* classdef, const TValue* fn);

// Luwu Classes (rfcs/classes): prepares a call on the class in `func`, with its arguments up to `argtop`, to run the
// class's constructor in its place. Raises for a private constructor called from outside the class, and for a class
// without `__init` given more than one argument. Returns false for a class without a constructor.
LUAI_FUNC bool luaR_prepareclasscall(lua_State* L, StkId func, StkId argtop);

/**
 * Errors if the member at `offset` of `object` is const, unless the writer is the object's class's
 * own `__init` (`cl`, the closure of the running frame L->ci) writing the object it is constructing,
 * its `self` parameter. `key` is only used for the error message.
 *
 * Callers should only call this when the class's `hasconstmembers` is set.
 */
LUAI_FUNC void luaR_checkconstassign(lua_State* L, const TValue* key, const Object* object, const Closure* cl, uint32_t offset);

// Every member read that resolved its offset by name runs this. So does a read from a cached slot on a
// class with `hasprivatemembers`. It tests the member's own flag bits first, so the out-of-line
// authorization call only happens for members that are actually private, or for `__init`. `__init` is
// only ever resolved by name; see luaR_sealclassshape. Worth ~1.3ns per access, interpreted.
// The interpreter passes `pc`, which is saved before a check that can raise, so the error points at the instruction
// being run (and a `try` around it catches it). Other callers have saved it already.
LUAU_FORCEINLINE void luaR_checkprivateaccessfast(
    lua_State* L,
    const TValue* key,
    const Class* classdef,
    const Closure* cl,
    uint32_t offset,
    const Instruction* pc = NULL
)
{
    if (LUAU_UNLIKELY((classdef->members[offset].flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_UNREADABLE)) != 0))
    {
        if (pc)
            L->ci->savedpc = pc;
        luaR_checkprivateaccess(L, key, classdef, cl, offset);
    }
}

/**
 * Luwu Traits (rfcs/classes/traits.md): gives `trait` its copies of the `inherit(traits)` members of every trait it needs,
 * directly or through others: a function copied for `trait`, and any other value as it is (Trait::copiesfromneeded). Runs
 * the traits' `__needs`, so it may run any code. Does nothing once the trait is resolved, or while it is resolving.
 */
LUAI_FUNC void luaR_resolvetraitcopies(lua_State* L, Trait* trait);

/*
 * Luwu Traits (rfcs/classes/traits.md): runs the `__implemented` hooks luaR_implementtraits left pending, given the
 * finished class (LBC_NEWCLASSMEMBER_IMPLEMENTED). May run any code.
 */
LUAI_FUNC void luaR_runimplementedhooks(lua_State* L, Class* classdef);

/**
 * Luwu Traits (rfcs/classes/traits.md): a read through the trait value `trait` of a name it has no member of: its copy of a
 * needed trait's `inherit(traits)` member, resolving the copies first. Checks access against `cl`, and raises the
 * missing member error for any other name. May run any code (luaR_resolvetraitcopies).
 */
LUAI_FUNC const TValue* luaR_traitcopy(lua_State* L, Trait* trait, const TValue* key, const Closure* cl);

/**
 * Luwu Traits (rfcs/classes/traits.md): an object's read of a name its class's layout doesn't have. A field of one of the
 * class's traits that objects read on the trait (`inherit(own & objects)`) is returned from the trait, checking access
 * against `cl`; anything else raises the missing member error.
 */
LUAI_FUNC const TValue* luaR_objectmiss(lua_State* L, const TValue* object, const TValue* key, const Closure* cl);

/**
 * Luwu Traits (rfcs/classes/traits.md): luaR_checkprivateaccess for a read through a class value, which also raises on a
 * static member its placement doesn't give the class value: neither `own` nor `classes` (`inherit(objects)`). The VM's own
 * members have no placement either, and they're private or unreadable. Readers call it through
 * luaR_checkclassvalueaccessfast.
 */
LUAI_FUNC void luaR_checkclassvalueaccess(lua_State* L, const TValue* key, const Class* classdef, const Closure* cl, uint32_t offset);

LUAU_FORCEINLINE void luaR_checkclassvalueaccessfast(
    lua_State* L,
    const TValue* key,
    const Class* classdef,
    const Closure* cl,
    uint32_t offset,
    const Instruction* pc = NULL
)
{
    uint32_t flags = classdef->members[offset].flags;
    bool restricted = (flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_UNREADABLE)) != 0 || !luaR_placement(flags).isOnValue();
    if (LUAU_UNLIKELY(restricted))
    {
        if (pc)
            L->ci->savedpc = pc;
        luaR_checkclassvalueaccess(L, key, classdef, cl, offset);
    }
}

LUAU_FORCEINLINE void luaR_checkconstassignfast(
    lua_State* L,
    const TValue* key,
    const Object* object,
    const Closure* cl,
    uint32_t offset,
    const Instruction* pc = NULL
)
{
    if (LUAU_UNLIKELY((object->lclass->members[offset].flags & LBC_CLASSMEMBER_CONST) != 0))
    {
        if (pc)
            L->ci->savedpc = pc;
        luaR_checkconstassign(L, key, object, cl, offset);
    }
}

// The lookup luaR_classvalueoffset makes for each kind of key
inline const TValue* luaR_membermapget(LuaTable* map, const TValue* key)
{
    return luaH_get(map, key);
}

inline const TValue* luaR_membermapget(LuaTable* map, TString* key)
{
    return luaH_getstr(map, key);
}

/**
 * Luwu Traits (rfcs/classes/traits.md): whether only objects read `classdef`'s member at `offset`: an object field, or a
 * static member without `own` or `classes` (`inherit(objects) function f(self)`). A member only the class value reads
 * may share its name (Member::nextnamesake).
 */
inline bool luaR_isobjectsonlyat(const Class* classdef, uint32_t offset)
{
    return offset < classdef->fieldcount || !luaR_placement(classdef->members[offset].flags).isOnValue();
}

/**
 * Luwu Traits (rfcs/classes/traits.md): whether a read through the class value can't take the cached `slot`: an object
 * read at the same call site cached a member only objects read, and a static of the same name shadows it. Such a class
 * always has hasprivatemembers set (luaR_noteaccessflags), so other classes pay one byte load.
 */
inline bool luaR_readsshadowedslot(const Class* classdef, uint32_t slot)
{
    return LUAU_UNLIKELY(classdef->hasprivatemembers) && classdef->members[slot].nextnamesake != 0 && luaR_isobjectsonlyat(classdef, slot);
}

// The offset of `classdef`'s member `key` as its objects read it, or LUAR_NOMEMBER. Members that only the class value reads
// are found too, unless objects read another member of the same name.
template<typename Key>
LUAU_FORCEINLINE uint32_t luaR_memberoffset(const Class* classdef, Key key)
{
    const TValue* offset = luaR_membermapget(classdef->offsetsbyname, key);
    return ttisnil(offset) ? LUAR_NOMEMBER : uint32_t(nvalue(offset));
}

/**
 * Luwu Traits (rfcs/classes/traits.md): the offset of the member `key` that a read through the class value of `classdef`
 * finds, or LUAR_NOMEMBER. A member only objects read is skipped for the static member of the same name.
 */
template<typename Key>
LUAU_FORCEINLINE uint32_t luaR_classvalueoffset(const Class* classdef, Key key)
{
    uint32_t offset = luaR_memberoffset(classdef, key);
    if (offset == LUAR_NOMEMBER)
        return offset;

    uint16_t namesake = classdef->members[offset].nextnamesake;
    return LUAU_UNLIKELY(namesake != 0) && luaR_isobjectsonlyat(classdef, offset) ? namesake - 1u : offset;
}

/**
 * Luwu Traits (rfcs/classes/traits.md): the offset of trait `trait`'s member `name` as a qualified read
 * (`obj:Trait.name`) finds it, or LUAR_NOMEMBER: its scoped member of that name (Trait::scopedoffsetsbyname), and
 * otherwise what the trait value reads.
 */
template<typename Key>
LUAU_FORCEINLINE uint32_t luaR_qualifiedoffset(const Class* trait, Key key)
{
    LuaTable* scopedoffsets = luaR_astrait(trait)->scopedoffsetsbyname;
    if (LUAU_UNLIKELY(scopedoffsets != NULL))
    {
        const TValue* scoped = luaR_membermapget(scopedoffsets, key);
        if (!ttisnil(scoped))
            return uint32_t(nvalue(scoped));
    }

    return luaR_classvalueoffset(trait, key);
}

/**
 * Luwu Traits (rfcs/classes/traits.md): maps the member `name` to `offset` in `map`, a members-to-offset table being
 * filled for `members`. When a member objects read and one they don't share a name, the map has the first and
 * its `nextnamesake` leads to the second. A trait's scoped member goes in `*scopedoffsetsbyname` instead
 * (Trait::scopedoffsetsbyname). The first scoped member creates that table. A class has
 * no scoped members and passes NULL.
 */
LUAI_FUNC void luaR_mapmembername(
    lua_State* L,
    LuaTable* map,
    LuaTable** scopedoffsetsbyname,
    TString* name,
    uint32_t offset,
    Member* members,
    uint32_t fieldcount
);

// Luwu Traits (rfcs/classes/traits.md): which member of a name LOP_NEWCLASSMEMBER gives a value, when several share it
enum LuauNewMemberLookup
{
    // the one the class value reads (luaR_classvalueoffset)
    LUAR_NEWMEMBER_CLASSVALUE,
    // the one only objects read (LBC_NEWCLASSMEMBER_OBJECTS, LBC_NEWCLASSMEMBER_OBJECTSFIELD)
    LUAR_NEWMEMBER_OBJECTS,
    // a trait's scoped one (LBC_NEWCLASSMEMBER_SCOPED, LBC_NEWCLASSMEMBER_SCOPEDFIELD)
    LUAR_NEWMEMBER_SCOPED,
};

// Luwu Traits (rfcs/classes/traits.md): the LuauNewMemberLookup of operand B of LOP_NEWCLASSMEMBER, for a function, a
// compiled trait copy or a field on the class value
inline LuauNewMemberLookup luaR_newmemberlookup(int form)
{
    if (form == LBC_NEWCLASSMEMBER_SCOPED || form == LBC_NEWCLASSMEMBER_SCOPEDTRAITCOPY || form == LBC_NEWCLASSMEMBER_SCOPEDFIELD)
        return LUAR_NEWMEMBER_SCOPED;
    if (form == LBC_NEWCLASSMEMBER_OBJECTS || form == LBC_NEWCLASSMEMBER_OBJECTSTRAITCOPY || form == LBC_NEWCLASSMEMBER_OBJECTSFIELD)
        return LUAR_NEWMEMBER_OBJECTS;
    return LUAR_NEWMEMBER_CLASSVALUE;
}

/**
 * Add a new class member to `classdef` named `name` and with value `method`. As the naming implies
 * we only support methods today. `lookup` says which member of that name it is.
 */
LUAI_FUNC void luaR_addclassmember(lua_State* L, Class* classdef, TString* name, TValue* method, LuauNewMemberLookup lookup);

// Luwu Traits (rfcs/classes/traits.md): gives the field `name` on the class value (LBC_CLASSMEMBER_FIELD) its value, as
// the class statement runs (LBC_NEWCLASSMEMBER_ISFIELD). `lookup` says which member of that name it is.
LUAI_FUNC void luaR_addclassfield(lua_State* L, Class* classdef, TString* name, const TValue* value, LuauNewMemberLookup lookup);

// Luwu Traits (rfcs/classes/traits.md): adds the metamethod `name` of the class or trait value itself to its metatable, as
// the class statement runs (LBC_NEWCLASSMEMBER_VALUEMETAMETHOD): `tostring(Cat)` calls a class's `function __tostring(Self)`
// with the class. The function is the class's code, for its `Self` check and private access. `flags` are the LBC_CLASSMEMBER_*
// flags for its record in `valuemetamethods`.
LUAI_FUNC void luaR_addvaluemetamethod(lua_State* L, Class* classdef, TString* name, const TValue* fn, uint32_t flags);

// Luwu Classes (rfcs/classes): whether `tostring` leaves out `value`'s `__tostring` because it's private and the Luwu code
// asking is outside its class. That code then gets the default text.
LUAI_FUNC bool luaR_hidesprivatetostring(lua_State* L, const TValue* value);

/**
 * Luwu Traits (rfcs/classes/traits.md): writes the field at `offset` of the class value `classdef`, `Cat.species = v`.
 * Raises unless it's a field on the class value (LBC_CLASSMEMBER_FIELD) that isn't const, and checks private
 * access against `cl`. `key` is the field's name, for messages.
 */
LUAI_FUNC void luaR_setclassfield(lua_State* L, Class* classdef, const TValue* key, const Closure* cl, uint32_t offset, const TValue* value);

// Luwu Traits (rfcs/classes/traits.md): raised by a write through an object to a field on its class value
LUAI_FUNC l_noret luaR_sharedfieldwriteerror(lua_State* L, const Object* object, const TValue* key);

// Luwu Traits (rfcs/classes/traits.md): "function" or "field" when `name` is a public member of `classdef` that only the
// class value can read (`static`, or a function without `self`), and NULL otherwise
LUAI_FUNC const char* luaR_staticmemberkind(const Class* classdef, TString* name);

LUAI_FUNC void luaR_freeclass(lua_State* L, Class* classdef, lua_Page* page);

/**
 * The `__call` metamethod of every class, which constructs a class without a compiled constructor (one built from C)
 * and calls a trait's `__create`. A class with a constructor never reaches it (luaR_prepareclasscall). This is
 * written as a Lua API function and expects the stack to be:
 *
 *  [ BASE ]
 *  - A class value
 *  - The constructor arguments (for the POD constructor, an optional indexable value)
 *
 * This function checks a private constructor, allocates a new object, and then either calls a custom `__init` with the
 * arguments or stores the argument's fields (luaR_initpodobject). A trait's `__create` and a custom `__init` may yield.
 * The object is the single result.
 */
LUAI_FUNC int luaR_createobject(lua_State* L);

LUAI_FUNC void luaR_freeobject(lua_State* L, Object* object, lua_Page* page);

// Luwu Traits (rfcs/classes/traits.md): raises when `classdef` hasn't finished implementing its traits (ClassStage::AwaitingTraits).
// Every construction path checks it.
LUAI_FUNC void luaR_checktraitsimplemented(lua_State* L, const Class* classdef);

// Luwu Traits (rfcs/classes/traits.md): raised by every attempt to construct a trait.
LUAI_FUNC l_noret luaR_traitconstructionerror(lua_State* L, const Class* trait);

// Luwu Traits (rfcs/classes/traits.md): the `__create` that calling `trait` calls; raises when it has none.
LUAI_FUNC const TValue* luaR_traitcreate(lua_State* L, const Class* trait);

/**
 * Luwu Traits (rfcs/classes/traits.md): makes `classdef` implement the `n` traits at `listed`, which are followed on the
 * stack by how many trait arguments each `implements` entry passes (LBC_NEWCLASSMEMBER_IMPLEMENTS). Runs once, when
 * the class statement finishes, before any object of the class exists:
 *  - attaches the listed traits and every trait without parameters their `needs` lists imply;
 *  - appends the traits' provided fields after the class's own and gives the class a copy of every trait function it
 *    doesn't define (luaR_addclassmember stamps the copy as the class's method). The copy is the compiler's when it
 *    made one (luaR_addcompiledtraitcopy);
 *  - raises when a member is provided twice, a final function is redefined, or an expectation isn't met by the
 *    finished class (presence, field or function, access specifier, `const`);
 *  - copies the traits' constant field defaults into the class's, and gives the class a copy of each trait's
 *    `__traitinit` for the fields that have to be computed per construction (luaR_nexttraitinit).
 * May call the traits' `__needs` functions.
 */
LUAI_FUNC void luaR_implementtraits(lua_State* L, Class* classdef, StkId listed, uint32_t n);

/**
 * Luwu Traits (rfcs/classes/traits.md): records `copy` as `classdef`'s copy of `trait`'s function `name`
 * (LBC_NEWCLASSMEMBER_TRAITCOPY). `lookup` says which of the trait's functions of that name it copies: a scoped one
 * (LBC_NEWCLASSMEMBER_SCOPEDTRAITCOPY) or one only objects read (LBC_NEWCLASSMEMBER_OBJECTSTRAITCOPY). The compiler made it from the trait's source, which is in the same file, so
 * luaR_implementtraits uses it instead of copying the trait's function at runtime. Ignored once the class has
 * implemented its traits.
 */
LUAI_FUNC void luaR_addcompiledtraitcopy(
    lua_State* L,
    Class* classdef,
    const Class* trait,
    TString* name,
    const TValue* copy,
    LuauNewMemberLookup lookup
);

/**
 * Luwu Traits (rfcs/classes/traits.md): one run of LOP_INITTRAITS, which computes the fields an object gets from its
 * class's traits that don't have a constant default (those are already in place, see luaR_newobject). `state` holds how
 * many initializers have run, then the object and the class's `nargs` `implements` arguments. Lays out the call of the
 * class's copy of the next trait's `__traitinit` at `frame` and returns true, or, once every initializer has run, puts
 * back the overridden constant fields and returns false.
 */
LUAI_FUNC bool luaR_nexttraitinit(lua_State* L, StkId state, StkId frame, int nargs);

/**
 * Luwu Traits (rfcs/classes/traits.md): records `value` as `classdef`'s qualified implementation of the member `name` of
 * the trait `trait`. `form` is the LOP_NEWCLASSMEMBER form that says what `value` is: a function (`function Json.name`,
 * LBC_NEWCLASSMEMBER_QUALIFIED), the class's object slot for each object's value of a scoped field (`Animal.items = {}`,
 * LBC_NEWCLASSMEMBER_QUALIFIEDFIELD), or the value of a scoped field on the class (`shared Animal.kind = "cat"`,
 * LBC_NEWCLASSMEMBER_QUALIFIEDSHARED, and LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC). Raises when the trait's member is the other
 * kind or has another placement; luaR_implementtraits checks the rest. Ignored once the class has implemented its traits,
 * except LBC_NEWCLASSMEMBER_QUALIFIEDVALUE, which writes the class's value of a scoped field on the class.
 */
LUAI_FUNC void luaR_addqualified(lua_State* L, Class* classdef, const TValue* trait, TString* name, const TValue* value, int form);

/**
 * Luwu Traits (rfcs/classes/traits.md): sets `ra` to the class's version of the member `name` of `trait`, for
 * `obj:Trait:name()` and `Class:Trait.name` (LOP_GETQUALIFIED). `receiver` is an object or a class. Raises when it
 * doesn't implement the trait, or the trait has no such function.
 */
LUAI_FUNC void luaR_getqualified(lua_State* L, StkId ra, const TValue* receiver, const TValue* trait, TString* name);

/**
 * Luwu Traits (rfcs/classes/traits.md): writes `value` to the scoped field `name` of the trait `trait`, for
 * `obj:Trait.name = value` (LOP_SETQUALIFIED). A per-object field is written through an object, and a `scoped shared` or
 * `scoped static` one through the class. Raises when `receiver` doesn't implement the trait, the field is const, or it's
 * written through the wrong receiver.
 */
LUAI_FUNC void luaR_setqualified(lua_State* L, const TValue* receiver, const TValue* trait, TString* name, const TValue* value);

// Luwu Traits (rfcs/classes/traits.md): whether `classdef` implements `trait`, listed or implied through `needs`.
LUAI_FUNC bool luaR_implements(const Class* classdef, const Class* trait);

// Luwu Traits (rfcs/classes/traits.md): whether the class or trait value `classdef` implements `trait`. A class value does
// when the class implements the trait and every member the trait and the traits it needs give implementing classes is on
// the class value without taking `self`. A trait value does when the trait needs `trait` and every member `trait` and the
// traits it needs give is copied onto needing traits' values (`inherit(traits)`), again without taking `self`. Runs the
// traits' `__needs` functions if they haven't run yet (luaR_resolvetraitcopies).
LUAI_FUNC bool luaR_valueimplements(lua_State* L, Class* classdef, Class* trait);

// Luwu Traits (rfcs/classes/traits.md): `class.implements(value, trait)`: whether `value` is an object whose class implements
// `trait`. For a class or trait value, see luaR_valueimplements. Can move the stack: don't use a stack address passed as
// `value` after this call.
LUAI_FUNC bool luaR_anyimplements(lua_State* L, const TValue* value, Class* trait);

// A member's offset is cached in its instruction's 8-bit C operand (the slot the fast paths check). A
// larger offset doesn't fit: it is never cached, and that member is looked up by name every time.
#define LUAR_MAX_CACHED_MEMBER_SLOT 0xff

#define luaR_checkoffsetinbounds(object, offset) (offset < (object)->lclass->membercount)

#define luaR_lookupmemberatoffset(object, offset) \
    (LUAU_ASSERT(luaR_checkoffsetinbounds(object, offset)), \
     offset < (object)->lclass->fieldcount ? &luaR_members(object)[offset] \
                                                      : &(object)->lclass->slots[offset - object->lclass->fieldcount])
