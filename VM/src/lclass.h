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

// Luwu bundles: a bundle's allocation, its values followed by its key (LuauBundleKey)
inline size_t luaR_bundleallocsize(uint32_t size)
{
    return luaR_objectsize(size) + sizeof(LuauBundleKey);
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the allocation of an object with native data, its members followed by
// a LuauNativeData header and `nativedatasize` bytes
inline size_t luaR_nativeallocsize(uint32_t nummembers, uint32_t nativedatasize)
{
    return luaR_objectsize(nummembers) + sizeof(LuauNativeData) + nativedatasize;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the header of the native data that follows `object`'s members, or NULL
// when it has none
inline LuauNativeData* luaR_nativedata(Object* object)
{
    if (object->storagekind != LUAR_STORAGE_NATIVE)
        return NULL;
    return reinterpret_cast<LuauNativeData*>(luaR_members(object) + object->numberofmembers);
}

inline const LuauNativeData* luaR_nativedata(const Object* object)
{
    return luaR_nativedata(const_cast<Object*>(object));
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the embedder's bytes in `object`, or NULL when it has no native data
inline void* luaR_objectdata(Object* object)
{
    LuauNativeData* native = luaR_nativedata(object);
    return native ? native + 1 : NULL;
}

// The size of `object`'s allocation, which a bundle's key or native data makes larger than its members need
inline size_t luaR_objectallocsize(const Object* object)
{
    if (object->storagekind == LUAR_STORAGE_BUNDLE)
        return luaR_bundleallocsize(object->numberofmembers);
    if (const LuauNativeData* native = luaR_nativedata(object))
        return luaR_nativeallocsize(object->numberofmembers, native->size);
    return luaR_objectsize(object->numberofmembers);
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
 * @param declaration The class constant this class is a run of (luaR_newclassfor). Both use one `offsetsbyname`. NULL for
 * any other class.
 */
/**
 * Creates the class of one run of a class statement: a copy of the class constant `declaration`, whose members the statement
 * then fills in.
 */
LUAI_FUNC Class* luaR_newclassfor(lua_State* L, Class* declaration);

LUAI_FUNC Class* luaR_newclass(
    lua_State* L,
    TString* name,
    uint32_t fieldcount,
    uint32_t numberofstaticmembers,
    bool hasmemberdefaults,
    bool istrait,
    const Class* declaration
);

/**
 * Finishes a class the loader has filled in (see luaR_newclass): derives the summary bits from
 * the members' flags, blocks reading `__init` by name, and makes `offsetsbyname` read-only.
 */
LUAI_FUNC void luaR_sealclassshape(lua_State* L, Class* classdef);

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): gives the member at `offset`
// position `position` (from 1), for a builder before luaR_buildpositions
LUAI_FUNC void luaR_setmemberposition(Class* classdef, uint32_t offset, int position);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): builds `objectpositions` and
// `valuepositions` from the members' positions by each member's placement. A class with a primary constructor can be
// destructured positionally even without positions. Raises when two members of a class take one position.
LUAI_FUNC void luaR_buildpositions(lua_State* L, Class* classdef, bool hasprimaryconstructor);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): raises when two members of a
// class that one value reads take one position, or a position before the last has none
LUAI_FUNC void luaR_checkclasspositions(lua_State* L, const Class* classdef);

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
// `__traitinit`, `__needs`, the trait initializer runner and a native class's `__init`). lua_getinfo never hands one out:
// their code trusts that construction called them on a new object of their class.
LUAI_FUNC bool luaR_isvminternalfunction(lua_State* L, const Closure* cl);

// The class whose code `cl` is, or NULL. When a class statement runs again it makes another class, and the code of one run
// doesn't own the classes of the others.
LUAI_FUNC const Class* luaR_ownerof(const Closure* cl);

// Whether two different classes come from two runs of one class statement
LUAI_FUNC bool luaR_isfromanotherrun(const Class* a, const Class* b);

/**
 * Returns true if `cl` is one of `classdef`'s own method closures (including `__init`), or a
 * closure lexically nested anywhere inside one -- ie code that is lexically part of the class's
 * own definition block. Used to authorize private-member access and private constructors.
 *
 * The check reads `cl`'s class (luaR_ownerof) rather than anything about the call. A class's method
 * protos, and every proto nested inside them, are stamped with the owning class exactly once, when
 * the class statement runs (see luaR_addclassmember and luaR_stampownerclass). Calling a method with
 * `.` syntax and a mismatched `self` (`SomeClass.method(notAnInstance)`) can't spoof it: the field
 * access still runs inside the same proto, whatever `self` is.
 *
 * This doesn't cover code written in a trait. luaR_checkprivateaccess lets that use the trait's private members on
 * any value implementing it (Proto::trait).
 */
LUAI_FUNC bool luaR_closureownsprivateaccess(const Class* classdef, const Closure* cl);

// Luwu Traits (rfcs/classes/traits.md): whether the private member at `offset` of `classdef` is one that the trait `cl` was written in
// declares. A trait's functions may use its private members on any value implementing it. A member that a class declares itself is
// still private to the class.
LUAI_FUNC bool luaR_traitownsprivateaccess(const Class* classdef, const Closure* cl, uint32_t offset);

/**
 * The closure whose rights a member access made now has. That is the running Lua function, or the running C function
 * when an embedder pushed it with the C API. A builtin (Closure::isbuiltin) acts on behalf of the frame below it, and a coroutine on
 * behalf of the thread that resumed it. When only builtins are running the result is one of them, which may access
 * nothing private. NULL means native code is using the C API with no function running.
 */
LUAI_FUNC const Closure* luaR_accessor(lua_State* L);

// Whether `cl`, a result of luaR_accessor, is native code: an embedder may read any member (see luaR_checkprivateaccess)
LUAI_FUNC bool luaR_isnativeaccessor(const Closure* cl);

// Whether a trait's member at `off` is scoped to the trait (`scoped function name`, `scoped name = value`). Implementing
// classes don't get a scoped member.
LUAI_FUNC bool luaR_isscoped(const Class* trait, uint32_t off);

// Luwu Traits (rfcs/classes/traits.md): who may provide a trait's expected member at `off`, a LuauClassExpectTarget, or 0
// when anyone may
LUAI_FUNC uint8_t luaR_expecttarget(const Class* trait, uint32_t off);

// Luwu opaque values: the metafield that marks a table or userdata opaque when its value is truthy. The name isn't
// final, so nothing else spells it.
#define LUWU_OPAQUE_MARK "__opaque"

// Luwu opaque values: whether `value` is opaque, a class or object of a class marked with lua_setclassopaque, or a table
// or userdata whose metatable has a truthy LUWU_OPAQUE_MARK. An opaque value hides what it holds from error records and
// reflection. Only error paths call this: it looks the metafield up by name.
LUAI_FUNC bool luaR_isopaque(lua_State* L, const TValue* value);

// Luwu Enums (rfcs/nested-declarations.md): what messages call a class value: "class", "trait" or "enum"
inline const char* luaR_kindname(const Class* cls)
{
    if (!cls->istrait)
        return "class";

    return luaR_astrait(cls)->isenum ? "enum" : "trait";
}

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

// Whether reading or writing the member at `offset` has to pass luaR_checkprivateaccess
LUAU_FORCEINLINE bool luaR_needsaccesscheck(const Class* classdef, uint32_t offset)
{
    return (classdef->members[offset].flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_UNREADABLE)) != 0;
}

// luaR_checkprivateaccess for code that knows the member's offset but not its name, like a read by position. Loads the name
// for the error. Call it only when luaR_needsaccesscheck is true.
LUAI_FUNC void luaR_checkprivateaccessat(lua_State* L, const Class* classdef, uint32_t offset);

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
    if (LUAU_UNLIKELY(luaR_needsaccesscheck(classdef, offset)))
    {
        if (pc)
            L->ci->savedpc = pc;
        luaR_checkprivateaccess(L, key, classdef, cl, offset);
    }
}

// luaR_checkprivateaccess for a read of `object`'s member at `offset`. Luwu try expressions: reading where an `Err`'s error
// was raised writes those fields first (luaR_writeerrorigin).
LUAI_FUNC void luaR_checkobjectread(lua_State* L, const TValue* key, Object* object, const Closure* cl, uint32_t offset);

// luaR_checkprivateaccessfast for a read of `object`'s member at `offset`. Read the member after it, not before.
LUAU_FORCEINLINE void luaR_checkobjectreadfast(
    lua_State* L,
    const TValue* key,
    Object* object,
    const Closure* cl,
    uint32_t offset,
    const Instruction* pc = NULL
)
{
    if (LUAU_UNLIKELY((object->lclass->members[offset].flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_UNREADABLE)) != 0))
    {
        if (pc)
            L->ci->savedpc = pc;
        luaR_checkobjectread(L, key, object, cl, offset);
    }
}

/**
 * Luwu Traits (rfcs/classes/traits.md): gives `trait` its copies of the `inherit(traits)` members of every trait it needs,
 * directly or through others: a function copied for `trait`, and any other value as it is (Trait::copiesfromneeded). Runs
 * the traits' `__needs`, so it may run any code. Does nothing once the trait is resolved, or while it is resolving.
 */
LUAI_FUNC void luaR_resolvetraitcopies(lua_State* L, Trait* trait);

/**
 * Luwu Traits (rfcs/classes/traits.md): the number of traits that the class `cls` implements or the trait `cls` needs. The
 * traits written in its declaration come first, followed by the traits they need. Resolves a trait first
 * (luaR_resolvetraitcopies) and raises while its `needs` list is being read.
 */
LUAI_FUNC int luaR_counttraits(lua_State* L, Class* cls);

// Luwu Traits (rfcs/classes/traits.md): the trait at `index` of the traits that luaR_counttraits counted for `cls`, from 1
LUAI_FUNC Class* luaR_traitat(lua_State* L, const Class* cls, int index);

// Luwu class reflection (rfcs/classes/reflection.md): whether `name` names a function that only the VM calls, such as
// `__defaults`. Reflection doesn't list those.
LUAI_FUNC bool luaR_isvminternalname(TString* name);

// Luwu class reflection (rfcs/classes/reflection.md): the function that the trait's function member at `offset` was declared
// with. Reading a method through the trait gives a function that calls the receiver's version instead.
LUAI_FUNC const TValue* luaR_traitownfunction(const Class* trait, uint32_t offset);

/*
 * Luwu Traits (rfcs/classes/traits.md): runs the `__implemented` hooks that implementing the traits left pending for the
 * class or tag `target` (LBC_NEWCLASSMEMBER_IMPLEMENTED), which they're given. May run any code.
 */
LUAI_FUNC void luaR_runimplementedhooks(lua_State* L, const TValue* target);

/**
 * Luwu Traits (rfcs/classes/traits.md): luaR_implementtraits for the class or tag `target` (LBC_NEWCLASSMEMBER_IMPLEMENTS).
 * Luwu Tags (rfcs/tags.md): the traits of a tag go in LuwuTagInfo::traits. Nothing is allocated when that table already has
 * the same traits and field values. `tagflags` holds LBC_IMPLEMENTS_TAG* flags.
 */
LUAI_FUNC void luaR_implementlisted(
    lua_State* L,
    const TValue* target,
    StkId listed,
    uint32_t n,
    uint32_t tagflags
);

/**
 * Luwu Tags (rfcs/tags.md): the member `name` that the tag `sym` gets from one of its `traits` (LuwuTagInfo::traits), as an
 * offset in `*provider`, or LUAR_NOMEMBER. A constructor reads what a class value would first. A tag that holds nothing reads
 * those members last.
 * When several traits provide the member, it's the one of the trait that needs the others.
 */
LUAI_FUNC uint32_t luaR_tagmember(const TValue* sym, const LuaTable* traits, TString* name, Class** provider);

/**
 * Luwu Tags (rfcs/tags.md): sets `val` to the member `name` that the tag or constructor `sym` gets from its traits. Returns
 * false when it has none, and raises for a private one `accessor` can't read.
 */
// Luwu Tags (rfcs/tags.md): whether `cl` may use the private field and constructor of the tag that implements `traits`. Only
// native code and the tag's `with` body may.
LUAI_FUNC bool luaR_ownstag(const LuaTable* traits, const Closure* cl);
// Luwu Tags (rfcs/tags.md): whether `cl` may use the private members of the traits in `traits` (LuwuTagInfo::traits). Native
// code and the code of those traits may.
LUAI_FUNC bool luaR_ownstagtraits(const LuaTable* traits, const Closure* cl);
// Luwu Tags (rfcs/tags.md): the `__wrap` of the `with` body in `traits`, or NULL
LUAI_FUNC const TValue* luaR_tagwrap(lua_State* L, const LuaTable* traits);
LUAI_FUNC bool luaR_readtagmember(lua_State* L, const TValue* sym, TString* name, const Closure* accessor, StkId val);

// Luwu Tags (rfcs/tags.md): the metamethod `name` that the tag `sym` gets from its traits, or nil
LUAI_FUNC const TValue* luaR_tagmetamethod(lua_State* L, const TValue* sym, TString* name);

// Luwu Tags (rfcs/tags.md): the `with` body in a tag's `traits` (LuwuTagInfo::traits), or NULL
LUAI_FUNC Class* luaR_tagbody(const LuaTable* traits);
// Luwu Tags (rfcs/tags.md): the trait at `index` (from 1) in a tag's `traits` (LuwuTagInfo::traits), or NULL past the last
LUAI_FUNC Trait* luaR_tagtraitat(const LuaTable* traits, int index);
// Luwu Tags (rfcs/tags.md): luaR_tagmember for reflection. Through a constructor it also finds what only the constructor's
// tags read.
LUAI_FUNC uint32_t luaR_declaredtagmember(const TValue* sym, const LuaTable* traits, TString* name, Class** provider);
// Luwu Tags (rfcs/tags.md): whether `trait` gives its member at `off` to the tag `sym`. A constructor counts for the tags
// it makes too.
LUAI_FUNC bool luaR_tagreadsmember(const TValue* sym, const Class* trait, uint32_t off);
// Luwu Tags (rfcs/tags.md): what a tag with `traits` (LuwuTagInfo::traits) reads from the member at `off` of its trait
// `provider`. It's nil for an optional function that nothing defines.
LUAI_FUNC const TValue* luaR_tagmembervalue(const LuaTable* traits, const Class* provider, uint32_t off);
// Luwu Tags (rfcs/tags.md): whether `trait` is one of a tag's `traits` (LuwuTagInfo::traits)
LUAI_FUNC bool luaR_tagtraitentry(const LuaTable* traits, const Class* trait);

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
 * Luwu Traits (rfcs/classes/traits.md): whether the value of `classdef` can't read the member at `offset`: an object field,
 * or a static member without `own` or `classes` (`inherit(objects) function f(self)`). A member only the class value reads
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
 * its `nextnamesake` leads to the second. When objects read another member of its name, nothing leads to a trait's member
 * for tags alone (luaR_instanceoffset finds it). A trait's scoped member goes in `*scopedoffsetsbyname` instead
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

// Luwu Tags (rfcs/tags.md): the offset of `classdef`'s member `name` that objects read, or with `Tags` as `instances`, the
// one tags read. It's -1 when no member has the name. A trait can have one of each (luaR_mapmembername). When there's no
// member for `instances`, the result is another member of that name.
LUAI_FUNC uint32_t luaR_instanceoffset(const Class* classdef, TString* name, Luau::PlacementWord instances);

// Luwu Traits (rfcs/classes/traits.md): which member of a name LOP_NEWCLASSMEMBER gives a value, when several share it
enum LuauNewMemberLookup
{
    // the one the class value reads (luaR_classvalueoffset)
    LUAR_NEWMEMBER_CLASSVALUE,
    // the one only objects read (LBC_NEWCLASSMEMBER_OBJECTS, LBC_NEWCLASSMEMBER_OBJECTSFIELD)
    LUAR_NEWMEMBER_OBJECTS,
    // Luwu Tags (rfcs/tags.md): the one tags read (LBC_NEWCLASSMEMBER_TAGS, LBC_NEWCLASSMEMBER_TAGSFIELD)
    LUAR_NEWMEMBER_TAGS,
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
    if (form == LBC_NEWCLASSMEMBER_TAGS || form == LBC_NEWCLASSMEMBER_TAGSFIELD)
        return LUAR_NEWMEMBER_TAGS;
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
// with the class. A Lua function is the class's code, for its `Self` check and private access. `flags` are the LBC_CLASSMEMBER_*
// flags for its record in `valuemetamethods`.
LUAI_FUNC void luaR_addvaluemetamethod(lua_State* L, Class* classdef, TString* name, const TValue* fn, uint32_t flags);

// Luwu Classes (rfcs/classes): whether `tostring` leaves out `value`'s `__tostring` because it's private and the Luwu code
// asking is outside its class. That code then gets the default text.
LUAI_FUNC bool luaR_hidesprivatetostring(lua_State* L, const TValue* value);
// Luwu Tags (rfcs/tags.md): whether `tostring` hides the private field of the tag `sym` from the code asking
LUAI_FUNC bool luaR_hidestagfield(lua_State* L, const TValue* sym);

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

// Luwu builtin classes: a member of a class built in C++. A field has no `method` and no `isfunction`; `flags` are LBC_CLASSMEMBER_* bits, which
// place a member the way a class body's modifiers do. A name the language gives a meaning follows its entry in
// Luau/ClassMemberNames.h: a metamethod goes on the objects, or with LBC_CLASSMEMBER_ONVALUE alone on the class value when the
// registry allows it there (`__tostring`).
struct luaR_NativeMember
{
    const char* name;
    lua_CFunction method;
    uint32_t flags;
    // A method's frameless version for the interpreter, or NULL
    luaR_FastMethod fast;
    // Set for a function without a `method`: a trait's expected function (LBC_CLASSMEMBER_EXPECTED), or one the
    // embedder passes on the stack (lua_newclass)
    bool isfunction;
};

/**
 * Luwu builtin classes: builds a class from C++, the way the loader builds one from bytecode, and leaves it on the
 * stack. `members` lists the fields first, in the order of their offsets, then the methods and metamethods, and the
 * static methods (LBC_CLASSMEMBER_ONVALUE without LBC_CLASSMEMBER_OBJECTS) last. A member without placement bits is
 * placed by default: a field on each object, a function as a method. `init` is the class's `__init`, called with the new object and the
 * constructor's arguments; without one, the class constructs like a class without `__init`. Names must outlive the
 * state: methods use them as their debug names.
 */
LUAI_FUNC Class* luaR_newbuiltinclass(lua_State* L, const char* name, const luaR_NativeMember* members, int count, lua_CFunction init);

// Luwu builtin classes: builds a trait from C++ the way luaR_newbuiltinclass builds a class, and leaves it on the stack.
// Classes implement it like a trait written in Luwu.
LUAI_FUNC Trait* luaR_newbuiltintrait(lua_State* L, const char* name, const luaR_NativeMember* members, int count);

/**
 * Luwu collections: builds a class whose objects are VecDeques with every VecDeque method, plus the `extra` members, and
 * leaves it on the stack. `init` is its `__init`, VecDeque's when NULL. An object can be made without entries and with its
 * storage kind left LUAR_STORAGE_NONE: the first method call, loop or `#` on it then calls `fill` to build them, and the
 * fast paths, which only take containers that have a storage kind, leave it to the C methods until then.
 */
LUAI_FUNC Class* luaR_newdequeclass(
    lua_State* L,
    const char* name,
    const char* typeofname,
    const luaR_NativeMember* extra,
    int extracount,
    lua_CFunction init,
    luaR_ContainerFill fill
);

// Luwu collections: makes `dq`, an object of a class luaR_newdequeclass built, an empty VecDeque. With `elementclass`, a
// class or trait, only its objects go in, and it has room for `size` of them.
LUAI_FUNC void luaR_dequeinit(lua_State* L, Object* dq, Class* elementclass, uint32_t size);

// Luwu collections: adds `value` at the back of `dq`, raising when it doesn't have the element type
LUAI_FUNC void luaR_dequepushback(lua_State* L, Object* dq, const TValue* value);

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): luaR_newbuiltinclass or luaR_newbuiltintrait for lua_newclass and lua_newtrait.
// Each function member without a `method` that isn't expected takes the next function on the stack from `functions` up.
LUAI_FUNC Class* luaR_newnativewith(
    lua_State* L,
    const char* name,
    const luaR_NativeMember* members,
    int count,
    bool istrait,
    StkId functions
);

// Luwu builtin classes: gives the field `name` of a class or trait from luaR_newbuiltinclass or luaR_newbuiltintrait the
// constant default `value`, before anything constructs or implements it
LUAI_FUNC void luaR_setnativedefault(lua_State* L, Class* classdef, const char* name, const TValue* value);

// Luwu builtin classes: a member listed with this as its method is the value `false` on every object instead of a
// method. Luwu ok operators: `Err` gives `__ok` this way, and testing one calls nothing.
LUAI_FUNC int luaR_falsemember(lua_State* L);

// Luwu builtin classes: prints a builtin class, trait, or enum value by kind and name, like "builtin class Vec". A
// builtin class needs it as a static `__tostring` member (luaR_NativeMember). luaR_newbuiltintrait adds it to every trait.
LUAI_FUNC int luaR_builtinclasstostring(lua_State* L);

/**
 * Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): gives every object of `classdef` constructed from now on `size` bytes of
 * native data, zeroed, and `dtor` as their destructor (or none). The destructor runs once, when the object is freed,
 * whether or not its construction finished.
 */
LUAI_FUNC void luaR_setclassnativedata(Class* classdef, uint32_t size, lua_Destructor dtor);

/**
 * Luwu builtin classes: the object a C method of `classdef` was called on, its first argument. Raises the error a
 * Luwu method's prologue raises (luaG_selfclasserror) when that isn't an object of `classdef`.
 */
LUAI_FUNC Object* luaR_checknativeself(lua_State* L, const Class* classdef, const char* method);

// Luwu Traits (rfcs/classes/traits.md): the slot of `object` that holds the per-object scoped field `name` of `trait`, or
// NULL when the object's class doesn't implement the trait
LUAI_FUNC TValue* luaR_scopedobjectfield(lua_State* L, Object* object, const Class* trait, TString* name);

// Luwu builtin classes: an `__init` that fills the object's fields from its arguments in order. A field with no
// argument for it stays nil.
LUAI_FUNC int luaR_fieldsinit(lua_State* L);

// Luwu try expressions: writes a new `Some`, `Ok` or `Err` (`kind`) holding `value` to `out`, which may be `value`, for
// the C API and `try`. Luwu Tags (rfcs/tags.md): a `Some` or `Ok` is a tag when the library made them tags. Raises if the
// library isn't open.
LUAI_FUNC void luaR_setpayload(lua_State* L, TValue* out, LuwuBuiltinClass kind, const TValue* value);

// Luwu try expressions: makes the `Err` for `error` while the top `levels` frames are raising it. The `Err` keeps the
// function and line of each frame until luaR_writeerrorigin turns those into its text fields. An error raised again gets the
// module, line, and traceback of the `Err` it was first caught in. The traceback has the `numnotes` notes for each `try`
// that the error passed (luaG_savepassedtries). `catcher` is the function that caught the error, or LUWU_CATCHER_NONE for a
// `try`. Gives NULL when the result library isn't open. Doesn't run the collector.
LUAI_FUNC Object* luaR_newcaughterr(
    lua_State* L,
    const TValue* error,
    int levels,
    const TValue* notes,
    int numnotes,
    LuwuCatcher catcher
);

// Luwu try expressions: whether the error being raised is a failure. A `try` without arms catches only those. That goes by the
// blame of an `Error`. Any other value is a failure. An error that implements `Error.Uncatchable` never is.
LUAI_FUNC bool luaR_raisedfailure(lua_State* L, const TValue* error);

// Luwu try expressions: the trace an `Err` holds. It's `text` once the `Err` has a traceback string, and the saved frames
// and notes until then.
struct LuwuFirstTrace
{
    const TString* text;
    const TValue* frames;
    // the depth of the stack that `frames` was saved from (luaG_saveframes)
    int levels;
    const TValue* notes;
    int numnotes;
    // the last frame, or NULL when the `Err` doesn't know it
    const TValue* last;
    const TValue* error;
};
LUAI_FUNC LuwuFirstTrace luaR_firsttrace(const Object* err);

// Luwu try expressions: the function that caught the error of `err`, or LUWU_CATCHER_NONE for a `try`
LUAI_FUNC LuwuCatcher luaR_catcher(const Object* err);

// The notes that a traceback has for a `try` (ldebug.h)
enum LuwuTryNote : uint8_t;
// Luwu try expressions: the LuwuTryNote for a `try` that `error` passes, and for a frame that raises `error` again. A string
// has the blame `stringblame`.
LUAI_FUNC LuwuTryNote luaR_passednote(lua_State* L, const TValue* error, LuwuErrorBlame stringblame);
LUAI_FUNC LuwuTryNote luaR_raisednote(lua_State* L, const TValue* error);

// Luwu structured runtime errors: the blame that an error of `variant` starts with
LUAI_FUNC LuwuErrorBlame luaR_variantblame(LuwuBuiltinClass variant);

// Luwu try expressions: whether `error` is an `Error`. Only those remember the `Err` they were caught in.
LUAI_FUNC bool luaR_rememberserr(lua_State* L, const TValue* error);

// Luwu try expressions: the `Err` with the first raise of `error` when the frame `ci` raises it again, or NULL for the first
// raise. `error` can be NULL when it isn't known. Allocates nothing for an unknown error.
LUAI_FUNC Object* luaR_firsterr(lua_State* L, CallInfo* ci, const TValue* error);

// Luwu try expressions: whether the frame `ci` raises an error again for a `try` that didn't catch it
LUAI_FUNC bool luaR_raisedbytry(CallInfo* ci);

// Luwu try expressions: when a `try` raised the error on top of the stack again and `pcall` gives that error as a string,
// records the error as it was recorded for the first raise and replaces it with the record's sentinel
LUAI_FUNC void luaR_recordagain(lua_State* L);

// Luwu try expressions: whether an arm of a `try` tried to catch the `Error.Uncatchable` at `value`
LUAI_FUNC bool luaR_wascatchattempted(lua_State* L, const TValue* value);

// Luwu try expressions: replaces the message on top of the stack of the `Error.Uncatchable` at index `idx` with one that
// also says why it can't be caught
LUAI_FUNC void luaR_adduncatchable(lua_State* L, int idx);

// Luwu structured runtime errors: call it when the running code is about to raise `value`. Writes that place to the scoped
// `Error.module` and `Error.line` of an `Error` raised for the first time. Does nothing for an `Error` raised before or any
// other value. Doesn't run the collector.
LUAI_FUNC void luaR_writefirstraise(lua_State* L, const TValue* value);

// Luwu try expressions: writes the `module` and `traceback` of an `Err` from its saved frames, unless they're written
// already. Does nothing for any other object. Call it before reading those fields. Doesn't run the collector.
LUAI_FUNC void luaR_writeerrorigin(lua_State* L, Object* object);

// Luwu try expressions: LOP_WRAPRESULT in the form `form` (LuauWrapResultForm). Doesn't run the collector.
LUAI_FUNC void luaR_wrapresult(lua_State* L, StkId ra, int form);

// Luwu try expressions: writes the value a `Some`, `Ok` or `Err` holds to `out` and returns true, or returns false for
// any other value
LUAI_FUNC bool luaR_getpayload(lua_State* L, const TValue* value, TValue* out);

// Luwu structured runtime errors: writes the `kind` positions of `record`, an `Error.Runtime`'s and an
// `Error.NotIndexable`'s, from its `subkind` as the strings the variants hold. Call it while the record is a GC root.
LUAI_FUNC void luaR_fillerrorsubkind(lua_State* L, LuwuErrorRecord& record);

// Luwu structured runtime errors: adds the message of a recorded error to `b`, without its position.
// luaR_fillerrorsubkind must have filled it.
LUAI_FUNC void luaR_adderrorrecord(struct luaL_Strbuf* b, const LuwuErrorRecord& record);

// Luwu structured runtime errors: a new object of the recorded error's variant, `Error.NotIndexable(...)` and the
// others, or NULL when the result library (luaopen_result) isn't open. The record stays as it is.
LUAI_FUNC Object* luaR_newerrorvariant(lua_State* L);

// Luwu structured runtime errors: names the function that failed in the context of the error variant at stack `idx`, for
// `error(err, level)`. Level 1 names the function that called `error`. A higher level blames a call, and the name is the
// function that call ran. It changes nothing when the context has a name or the value is not a variant.
LUAI_FUNC void luaR_nameerror(lua_State* L, int idx, int level);

// Luwu structured runtime errors: the level that the value at stack `idx` is raised with when the code doesn't give one.
// It's 2 for an error whose blame is Misuse, which points it at the call that misused the function. Any other value gets 1.
LUAI_FUNC int luaR_errorlevel(lua_State* L, int idx);

// Luwu structured runtime errors: raises error variant `kind` at the nearest Luwu code. The variant has to take an
// `Error.Context`. The context holds the argument position `argument` and the value at stack index `value` (0 for either
// leaves it out), and the `nargs` values on top of the stack are the variant's other positions.
LUAI_FUNC l_noret luaR_raisevariant(
    lua_State* L,
    LuwuBuiltinClass kind,
    int argument,
    int value,
    int nargs
);

// luaR_raisevariant for a variant without other positions, raised as a failure whatever blame the variant starts with.
// `try` catches it.
LUAI_FUNC l_noret luaR_raisefailure(
    lua_State* L,
    LuwuBuiltinClass kind,
    int argument,
    int value
);

// Luwu structured runtime errors: raises error variant `kind` at the code that called the running C function. The context
// names the function `functionname` and the argument `argument`, and holds `value`. The last two can be NULL. `text` is the
// variant's first position that the context doesn't have.
LUAI_FUNC l_noret luaR_raisewithtext(
    lua_State* L,
    LuwuBuiltinClass kind,
    const char* functionname,
    const char* argument,
    const TValue* value,
    const char* text
);

// Luwu structured runtime errors: the class that lua_pusherror builds an object of. Raises an error that names
// `functionname` when the result library isn't open or the variant's constructor takes fewer than `nargs` values.
LUAI_FUNC Class* luaR_errorvariantclass(
    lua_State* L,
    const char* functionname,
    lua_ErrorVariant variant,
    int nargs
);

// Luwu structured runtime errors: sets `field` in the context of `error` to `value`, and the position of the variant that
// holds the same value. Raises an error that names `functionname` when `error` isn't a variant or `field` can't be `value`.
// Doesn't run the collector.
LUAI_FUNC void luaR_seterrorcontext(
    lua_State* L,
    const char* functionname,
    const TValue* error,
    LuwuContextField field,
    const TValue* value
);

// Luwu structured runtime errors: sets the blame of `error`. Returns false when its class doesn't implement `Error`.
LUAI_FUNC bool luaR_seterrorblame(lua_State* L, const TValue* error, LuwuErrorBlame blame);

/**
 * Luwu Classes (rfcs/classes): whether `fn` is a method whose prologue checks that `self` is an object of its class.
 * An operator written without `self` (`function __sub(lhs, rhs)`) doesn't check. Neither does a C function.
 */
LUAI_FUNC bool luaR_methodchecksself(const TValue* fn);

// Luwu Classes (rfcs/classes): luaR_methodchecksself for a function's proto
LUAI_FUNC bool luaR_protochecksself(const Proto* p);

// Luwu Traits (rfcs/classes/traits.md): whether `p` is a class method (`function f(Self)`), whose prologue checks that it was
// passed its class
LUAI_FUNC bool luaR_protochecksclass(const Proto* p);

/**
 * Luwu collections: sets up a generic for loop over the object at `ra` when it's a builtin container, and returns
 * false otherwise. The loop calls neither `__iter` nor anything per step: `ra` becomes a boolean, which FORGLOOP hands
 * to luaR_collectionnext, and `ra + 1` the container. `ra + 2` is the loop's state:
 *  - a `Vec` or `VecDeque` gets `ra` = true and the number of entries visited, as light userdata like a table loop's
 *    index (luaR_storagenext). `ra`'s extra field is the group size, 1 except for `v:groups(n)`, and negative for
 *    `v:groups(n, true)`. A `groups` loop raises here when its container doesn't split into whole groups;
 *  - an `OrderedMap` gets `ra` = false and the previous key, nil at the start. `ra`'s extra field keeps that key's
 *    position, so a step only looks the key up when the entry there changed.
 */
LUAI_FUNC bool luaR_collectionprep(lua_State* L, StkId ra);

/**
 * Luwu collections: one step of a loop luaR_collectionprep set up. Writes the next key and values to the loop's `aux`
 * variables from `ra + 3` on, nil past what it has, and updates the state in `ra + 2`, or returns false at the end. It
 * visits what `__iter` would, and raises the same errors.
 */
LUAI_FUNC bool luaR_collectionnext(lua_State* L, StkId ra, int aux);

// Luwu Text: adds the `n` values at `pieces` to the end of `text` in place, for `text .. a .. b`, and returns whether it
// could: every value must be a string of valid UTF-8 or another Text. Anything else is left to `__concat`.
LUAI_FUNC bool luaR_textappend(lua_State* L, Object* text, StkId pieces, int n);

/**
 * Luwu collections: runs the builtin `bfid` (LBF_VEC_PUSH to LBF_COLLECTION_BACK) for a method call on `arg0`. The other
 * parameters are the ones every builtin takes. When `arg0` is an object of a builtin class that has the method, this runs
 * the fast method. For anything else it returns -1, and the caller looks the method up and calls it. An `OrderedMap` has
 * `get`, `set`, and `at`. The caller saves the pc first because adding a key allocates.
 */
LUAI_FUNC int luaR_collectionfastcall(lua_State* L, int bfid, StkId res, TValue* arg0, int nresults, StkId args, int nparams);

// Luwu builtin classes: pops the value on top of the stack and adds it to `b` the way a constructor call in `__tostring`
// shows it: strings quoted, everything else as `tostring` gives it
LUAI_FUNC void luaR_addshowntop(struct luaL_Strbuf* b);

// Luwu collections: adds how an error names the type of `value` to `b`: "number", "nil", "nothing" for `none`, "a
// bundle of 2 values", "a Vec of strings"
LUAI_FUNC void luaR_addvaluetype(struct luaL_Strbuf* b, const TValue* value);
// Adds "a" or "an" and the type name `name`, which may start with a quote: "an 'Account' object", "a u8 integer", "an 'Ok'
// tag"
LUAI_FUNC void luaR_addarticle(struct luaL_Strbuf* b, const char* name);

// Luwu collections: the storage block of a `Vec` or `VecDeque`, or NULL before its first value. Its `__init` sets the
// object's storage kind and leaves the storage member nil, and `presized` may put a size there. Native code reads light
// userdata there as a block.
LUAU_FORCEINLINE LuauStorage* luaR_storage(Object* object)
{
    if ((object->storagekind & LUAR_STORAGE_BLOCK) == 0)
        return NULL;

    const TValue* member = &luaR_members(object)[LUAR_STORAGE_MEMBER];
    return ttislightuserdata(member) ? static_cast<LuauStorage*>(pvalue(member)) : NULL;
}

LUAU_FORCEINLINE const LuauStorage* luaR_storage(const Object* object)
{
    return luaR_storage(const_cast<Object*>(object));
}

// Luwu collections: builds the entries of `container` when its class builds them on first use (Class::fill) and it
// hasn't yet
LUAU_FORCEINLINE void luaR_readycontainer(lua_State* L, Object* container)
{
    if (container->storagekind == LUAR_STORAGE_NONE && container->lclass->fill)
        container->lclass->fill(L, container);
}

// Luwu collections: the size of a storage block with `capacity` slots of 1 << `slotshift` bytes
LUAU_FORCEINLINE size_t luaR_storagesize(uint32_t capacity, uint8_t slotshift)
{
    return offsetof(LuauStorage, items) + (size_t(capacity) << slotshift);
}

// Luwu collections: the storage block of an `OrderedMap`, or NULL before its first entry and for any other object
LUAU_FORCEINLINE LuauMapStorage* luaR_mapstorage(const Object* object)
{
    if (object->storagekind != LUAR_STORAGE_MAP)
        return NULL;

    const TValue* member = &luaR_members(object)[LUAR_STORAGE_MEMBER];
    return ttislightuserdata(member) ? static_cast<LuauMapStorage*>(pvalue(member)) : NULL;
}

// Luwu collections: the number of cells in the index of an `OrderedMap` with `capacity` slots
LUAU_FORCEINLINE uint32_t luaR_mapindexcells(uint32_t capacity)
{
    return capacity <= LUAR_MAP_SCANNED ? 0 : capacity * 2;
}

// Luwu collections: how many ids the order of an `OrderedMap` with `capacity` slots has room for. An order that can be cut
// into chunks has room for half as many ids again because the chunks aren't all full.
LUAU_FORCEINLINE uint32_t luaR_maporderslots(uint32_t capacity)
{
    return capacity <= LUAR_MAP_CHUNK ? capacity : capacity + capacity / 2;
}

// Luwu collections: the most chunks the order of an `OrderedMap` with `capacity` slots can have, or 0 when it stays whole
LUAU_FORCEINLINE uint32_t luaR_mapchunks(uint32_t capacity)
{
    return capacity <= LUAR_MAP_CHUNK ? 0 : luaR_maporderslots(capacity) / LUAR_MAP_CHUNK;
}

// Luwu collections: the size of an `OrderedMap`'s storage block with `capacity` slots
LUAU_FORCEINLINE size_t luaR_mapstoragesize(uint32_t capacity)
{
    size_t chunks = luaR_mapchunks(capacity);
    size_t numbers = size_t(luaR_mapindexcells(capacity)) + luaR_maporderslots(capacity) + capacity + (chunks > 0 ? 1 + 4 * chunks : 0);
    return offsetof(LuauMapStorage, entries) + size_t(capacity) * sizeof(LuauMapEntry) + numbers * sizeof(uint32_t);
}

// The memory `object` holds: the object's allocation and any storage block
LUAU_FORCEINLINE size_t luaR_objectmemory(const Object* object)
{
    if (const LuauMapStorage* map = luaR_mapstorage(object))
        return luaR_objectallocsize(object) + luaR_mapstoragesize(map->capacity);

    const LuauStorage* storage = luaR_storage(object);
    return luaR_objectallocsize(object) + (storage ? luaR_storagesize(storage->capacity, storage->slotshift) : 0);
}

// Luwu bundles: whether `object` is a bundle
LUAU_FORCEINLINE bool luaR_isbundle(const Object* object)
{
    return object->storagekind == LUAR_STORAGE_BUNDLE;
}

// Luwu bundles: the key that follows a bundle's values
LUAU_FORCEINLINE LuauBundleKey* luaR_bundlekey(Object* object)
{
    LUAU_ASSERT(luaR_isbundle(object));
    return reinterpret_cast<LuauBundleKey*>(luaR_members(object) + object->numberofmembers);
}

LUAU_FORCEINLINE const LuauBundleKey* luaR_bundlekey(const Object* object)
{
    return luaR_bundlekey(const_cast<Object*>(object));
}

// Luwu collections: the address of slot `slot` (not an entry's position: see luaR_storageslot)
LUAU_FORCEINLINE char* luaR_slotaddress(LuauStorage* storage, uint32_t slot)
{
    return reinterpret_cast<char*>(storage->items) + (size_t(slot) << storage->slotshift);
}

// Luwu collections: the slot of the entry `offset` places from the front of a `Vec` or `VecDeque`, which may be past the
// last entry
LUAU_FORCEINLINE uint32_t luaR_storageslot(const LuauStorage* storage, uint32_t offset)
{
    LUAU_ASSERT(offset < storage->capacity);
    return (storage->head + offset) & (storage->capacity - 1);
}

// Luwu collections: copies the entry `offset` places from the front to `out`. A payload gets the block's element tag.
// Luwu Integers (rfcs/integers.md): an unboxed integer becomes an inline integer of the element mode.
LUAU_FORCEINLINE void luaR_storageread(LuauStorage* storage, uint32_t offset, TValue* out)
{
    LUAU_ASSERT(offset < storage->count);
    const char* slot = luaR_slotaddress(storage, luaR_storageslot(storage, offset));
    IntegerMode mode = IntegerMode(storage->elementenum);
    switch (storage->slotshift)
    {
    case 0:
        setintegersmi(out, wrapIntegerToMode(*reinterpret_cast<const uint8_t*>(slot), mode), mode);
        break;
    case 1:
        setintegersmi(out, wrapIntegerToMode(*reinterpret_cast<const uint16_t*>(slot), mode), mode);
        break;
    case 2:
        setintegersmi(out, wrapIntegerToMode(*reinterpret_cast<const uint32_t*>(slot), mode), mode);
        break;
    case LUAR_SLOT_PAYLOAD:
        // Luwu Integers (rfcs/integers.md): an i64 or u64 is 8 bytes too, and it needs its mode
        memcpy(&out->value, slot, sizeof(out->value.gc));
        out->tt = storage->elementtag == LUAR_STORAGE_INTEGER ? LUA_TINTEGER : storage->elementtag;
        if (storage->elementtag == LUAR_STORAGE_INTEGER)
            out->extra[0] = mode;
        break;
    default:
        LUAU_ASSERT(storage->slotshift == LUAR_SLOT_TVALUE);
        // note: a plain copy, since setobj needs lgc.h
        *out = *reinterpret_cast<const TValue*>(slot);
        break;
    }
}

// Luwu collections: stores `value`, which has the element type, in slot `slot`. The caller runs the GC barrier.
LUAU_FORCEINLINE void luaR_storagewrite(LuauStorage* storage, uint32_t slot, const TValue* value)
{
    char* address = luaR_slotaddress(storage, slot);
    switch (storage->slotshift)
    {
    case 0:
        *reinterpret_cast<uint8_t*>(address) = uint8_t(value->value.l);
        break;
    case 1:
        *reinterpret_cast<uint16_t*>(address) = uint16_t(value->value.l);
        break;
    case 2:
        *reinterpret_cast<uint32_t*>(address) = uint32_t(value->value.l);
        break;
    case LUAR_SLOT_PAYLOAD:
        // a payload, or an i64 or u64
        memcpy(address, &value->value, sizeof(value->value.gc));
        break;
    default:
        LUAU_ASSERT(storage->slotshift == LUAR_SLOT_TVALUE);
        *reinterpret_cast<TValue*>(address) = *value;
        break;
    }
}

// Luwu collections: the string in the payload slot `slot` of a block of strings
LUAU_FORCEINLINE TString* luaR_slotstring(LuauStorage* storage, uint32_t slot)
{
    LUAU_ASSERT(storage->slotshift == LUAR_SLOT_PAYLOAD && storage->elementtag == LUA_TSTRING);
    TString* string;
    memcpy(&string, luaR_slotaddress(storage, slot), sizeof(string));
    return string;
}

// Luwu collections: one step of a plain loop over a `Vec` or `VecDeque`, the case of luaR_collectionnext that FORGLOOP
// runs inline: `ra`'s extra field is 1 (`v:groups(n)` loops step in luaR_collectionnext). The loop's `aux` variables
// get the position and the entry, and nil past them.
LUAU_FORCEINLINE bool luaR_storagenext(lua_State* L, Object* container, StkId ra, int aux)
{
    LUAU_ASSERT(ra->extra[0] == 1);
    LuauStorage* storage = luaR_storage(container);
    uint32_t visited = uint32_t(reinterpret_cast<uintptr_t>(pvalue(ra + 2)));
    if (!storage || visited >= storage->count)
        return false;

    // Like a table loop's index, so native code can update only the low 32 bits
    setpvalue(ra + 2, reinterpret_cast<void*>(uintptr_t(visited + 1)), LU_TAG_ITERATOR);
    setnvalue(ra + 3, double(visited + 1));
    luaR_storageread(storage, visited, ra + 4);
    for (int i = 2; i < aux; ++i)
        setnilvalue(ra + 3 + i);
    return true;
}

// Luwu collections: the length `#` gives `object` without calling `__len`, or -1 when its class has no such length. The
// length of a builtin container is the count in the container's storage block.
LUAU_FORCEINLINE double luaR_objectlength(const Object* object)
{
    if (object->storagekind & LUAR_STORAGE_CONTAINER)
    {
        const LuauStorage* storage = luaR_storage(object);
        return storage ? double(storage->count) : 0;
    }
    if (luaR_isbundle(object))
        return double(object->numberofmembers);

    if (object->storagekind == LUAR_STORAGE_MAP)
    {
        const LuauMapStorage* storage = luaR_mapstorage(object);
        return storage ? double(storage->count) : 0;
    }
    return -1;
}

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

// Luwu try expressions: whether `value` is `None` and `trait` is the builtin enum `Option`
LUAI_FUNC bool luaR_isnoneof(lua_State* L, const TValue* value, const Class* trait);

// Luwu Traits (rfcs/classes/traits.md): whether the class or trait value `classdef` implements `trait`. A class value does
// when the class implements the trait and every member the trait and the traits it needs give implementing classes is on
// the class value without taking `self`. A trait value does when the trait needs `trait` and every member `trait` and the
// traits it needs give is copied onto needing traits' values (`inherit(traits)`), again without taking `self`. Runs the
// traits' `__needs` functions if they haven't run yet (luaR_resolvetraitcopies).
LUAI_FUNC bool luaR_valueimplements(lua_State* L, Class* classdef, Class* trait);

// Luwu Traits (rfcs/classes/traits.md): `class.implements(value, trait)`: whether `value` is an object, a tag, or `None` whose
// declaration implements `trait`. For a class value, trait value, or constructor, see luaR_valueimplements.
// Can move the stack: don't use a stack address passed as `value` after this call.
LUAI_FUNC bool luaR_anyimplements(lua_State* L, const TValue* value, Class* trait);

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pops the `n` traits on top of the stack and records them as the
// traits that the native trait `trait` needs. A native trait has no `__needs` function to run. The caller checks that they're traits.
LUAI_FUNC void luaR_setneeds(lua_State* L, Trait* trait, int n);

// Luwu bundles: a bundle is a table key by its values. luaR_keyhash gives equal bundles equal hashes, and luaR_keyequal
// compares their values raw (no `__eq`), nested bundles by their values too.
LUAI_FUNC unsigned int luaR_keyhash(const Object* bundle);
// A value's hash: raw-equal values hash the same (see the definition for what that drops)
LUAI_FUNC unsigned int luaR_valuehash(const TValue* value);
LUAI_FUNC bool luaR_keyequal(const Object* a, const Object* b);

// Luwu bundles: whether comparing `bundle` by value could take too long, past a weight limit. Such a bundle is only equal
// to itself.
LUAI_FUNC bool luaR_bundletooheavy(const Object* bundle);

/**
 * Luwu bundles: a new bundle of `size` values, of the class for its size. Its values are unset: fill all of them, with
 * nothing in between that could run the collector, then call luaR_sealbundle. Raises when `size` is past
 * LUWU_BUNDLE_LIMIT or the bundle library isn't open. `what` names the operation in that error.
 */
LUAI_FUNC Object* luaR_newbundleuninit(lua_State* L, int size, const char* what);
// Luwu bundles: computes the key of a bundle luaR_newbundleuninit made, once its values are set
LUAI_FUNC void luaR_sealbundle(Object* bundle);
// Luwu bundles: the hash a bundle holding the `n` values at `values` would get, for a lookup that doesn't build it. False
// when that bundle would be too heavy to compare by value, so it would equal no key.
LUAI_FUNC bool luaR_bundlekeyprobe(const TValue* values, uint32_t n, unsigned int* hash);
// Luwu bundles: whether `bundle`, a table key, equals a bundle holding the `n` values at `values` whose hash is `hash`
LUAI_FUNC bool luaR_bundlekeyequals(const Object* bundle, unsigned int hash, const TValue* values, uint32_t n);

// Luwu bundles: the number of values in the bundle `value`, or -1 when it isn't a bundle
LUAI_FUNC int luaR_bundlesize(const TValue* value);
// Luwu bundles: `bundle[key]` into `val`, a position by number. Raises for any other key or a position out of range.
LUAI_FUNC void luaR_getbundleposition(lua_State* L, const Object* bundle, const TValue* key, StkId val);
// Luwu bundles: raises for an assignment to a bundle, naming `with` for a position
LUAI_FUNC l_noret luaR_bundleassignerror(lua_State* L, const Object* bundle, const TValue* key);

// A member's offset is cached in its instruction's 8-bit C operand (the slot the fast paths check). A
// larger offset doesn't fit: it is never cached, and that member is looked up by name every time.
#define LUAR_MAX_CACHED_MEMBER_SLOT 0xff

#define luaR_checkoffsetinbounds(object, offset) (offset < (object)->lclass->membercount)

#define luaR_lookupmemberatoffset(object, offset) \
    (LUAU_ASSERT(luaR_checkoffsetinbounds(object, offset)), \
     offset < (object)->lclass->fieldcount ? &luaR_members(object)[offset] \
                                                      : &(object)->lclass->slots[offset - object->lclass->fieldcount])
