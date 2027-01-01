// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details

#include "lclass.h"

#include "ldebug.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "linteger.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltag.h"
#include "ltable.h"
#include "ltm.h"
#include "lualib.h"
#include "lvm.h"
#include "lbytecode.h"

#include "Luau/ClassMemberNames.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

LUAU_FASTFLAG(LuauCIProto)

using Luau::Placement;
using Luau::PlacementKeyword;
using Luau::PlacementWord;

// The members the compiler synthesizes for the VM to call. Users can't declare them: names starting with `__` are reserved.
// Every name the VM reserves for class and trait internals starts with `__`. Checked per member, so ordinary names
// skip looking the reserved ones up.
static bool luaR_hasreservedprefix(TString* name)
{
    return name->len >= 2 && getstr(name)[0] == '_' && getstr(name)[1] == '_';
}

bool luaR_isvminternalname(TString* name)
{
    if (!luaR_hasreservedprefix(name))
        return false;

    const Luau::ClassMemberName* special = Luau::findClassMemberName(getstr(name));
    return special && special->kind == Luau::ClassMemberNameKind::Internal;
}

// Members of a trait that implementing classes don't get: the functions the VM calls itself (the trait's `__init` slot
// has no name at all, see luaR_sealclassshape).
static bool luaR_istraitinternal(TString* name)
{
    if (!luaR_hasreservedprefix(name))
        return false;

    const Luau::ClassMemberName* special = Luau::findClassMemberName(getstr(name));
    return special && special->kind == Luau::ClassMemberNameKind::Internal && special->traitAlone;
}

// Continuation for luaR_createobject: runs after a custom __init returns (possibly across a yield),
// leaving the freshly-constructed object as the constructor's single result. See luaR_createobject.
static int luaR_createobjectcont(lua_State* L, int status);

// Whether the class value of `classdef` has a metamethod its members define (LBC_CLASSMEMBER_VALUEMETAMETHOD)
static bool luaR_hasvaluemetamethods(const Class* classdef)
{
    for (uint32_t off = classdef->fieldcount; off < classdef->membercount; off++)
        if (classdef->members[off].flags & LBC_CLASSMEMBER_VALUEMETAMETHOD)
            return true;

    return false;
}

Class* luaR_newclass(
    lua_State* L,
    TString* name,
    uint32_t fieldcount,
    uint32_t numberofstaticmembers,
    bool hasmemberdefaults,
    bool istrait,
    const Class* declaration
)
{
    LUAU_ASSERT(L->global->GCthreshold == SIZE_MAX && "GC must be paused");
    Class* classdef = luaM_newgco(L, Class, istrait ? sizeof(Trait) : sizeof(Class), L->activememcat);
    luaC_init(L, classdef, LUA_TCLASS);

    // Every allocation below can raise LUA_ERRMEM, and the half-built class is still swept afterwards
    // (luaR_freeclass). So every field luaR_freeclass frees is given a valid value here, before the
    // first allocation.
    classdef->name = name;
    classdef->slots = NULL;
    classdef->offsetsbyname = NULL;
    classdef->members = NULL;
    classdef->classmetatable = NULL;
    classdef->valuemetamethods = ValueMetamethods();
    classdef->objectmetatable = NULL;
    classdef->constructor = NULL;
    classdef->fieldcount = fieldcount;
    classdef->membercount = fieldcount + numberofstaticmembers;
    classdef->objectmembercount = classdef->membercount;
    classdef->initoffset = LUAR_NOMEMBER;
    classdef->hasprivatemembers = false;
    classdef->hasconstmembers = false;
    classdef->poddefaultsoffset = LUAR_NOMEMBER;
    classdef->podimplementsoffset = LUAR_NOMEMBER;
    classdef->fielddefaults = NULL;
    classdef->istrait = istrait;
    classdef->isvariant = false;
    classdef->stage = ClassStage::Ready;
    classdef->traits = NULL;
    classdef->traitcount = 0;
    classdef->constantoverrides = NULL;
    classdef->constantoverridecount = 0;
    classdef->overriddendefaults = NULL;
    classdef->compiledcopies = NULL;
    classdef->fastmethods = NULL;
    classdef->versionsbytrait = NULL;
    classdef->reflectioncache = NULL;
    classdef->objectpositions = NULL;
    classdef->objectpositioncount = -1;
    classdef->parameterfields = NULL;
    classdef->parametercount = -1;
    classdef->valuepositions = NULL;
    classdef->valuepositioncount = -1;
    classdef->typeofname = NULL;
    classdef->fill = NULL;
    classdef->nativedatasize = 0;
    classdef->nativedestructor = NULL;
    classdef->hostnamespace = NULL;
    classdef->madeby = MadeBy::User;
    classdef->isopaque = false;
    classdef->outerclass = NULL;
    classdef->nameinouter = NULL;
    classdef->origin = {};

    if (istrait)
    {
        Trait* trait = luaR_astrait(classdef);
        trait->scopedoffsetsbyname = NULL;
        trait->neededtraits = NULL;
        trait->copiesfromneeded = NULL;
        trait->copyowners = NULL;
        trait->nativeneeds = NULL;
        trait->isenum = false;
        trait->resolvestate = LUAR_TRAITCOPIES_PENDING;
        trait->needsobject = false;
        trait->hasnontraitmembers = false;
    }

    classdef->members = luaM_newarray(L, classdef->membercount, Member, classdef->memcat);
    for (uint32_t i = 0; i < classdef->membercount; i++)
        classdef->members[i] = Member();

    classdef->slots = luaM_newarray(L, numberofstaticmembers, TValue, classdef->memcat);
    // Initialize static members to nil, otherwise we may read uninitialized memory.
    for (uint32_t i = 0; i < numberofstaticmembers; i++)
        setnilvalue(&classdef->slots[i]);

    if (hasmemberdefaults)
    {
        classdef->fielddefaults = luaM_newarray(L, fieldcount, TValue, classdef->memcat);
        for (uint32_t i = 0; i < fieldcount; i++)
            setnilvalue(&classdef->fielddefaults[i]);
    }

    // readonly once the shape is sealed: implementing a trait gives the class a new one
    classdef->offsetsbyname = declaration ? declaration->offsetsbyname : luaH_new(L, 0, classdef->membercount);

    // Luwu Tags (rfcs/tags.md): no code can name a `with` body to call it. The runs share the metatable that says so.
    if (declaration && declaration->origin.istagbody && !luaR_hasvaluemetamethods(declaration))
    {
        classdef->classmetatable = declaration->classmetatable;
        return classdef;
    }

    // Initialize the metatable of the _class value_, which for now only
    // contains an __call entry for the class constructor.
    classdef->classmetatable = luaH_new(L, 0, 1);

    // The constructor can outlive the class (`debug.info` hands it out from inside `__init`), so its
    // debug name is a string it holds as an upvalue rather than memory owned by the class.
    static const char kCtorSuffix[] = "() constructor";
    TString* debugnamestr = luaS_bufstart(L, name->len + sizeof(kCtorSuffix) - 1);
    memcpy(debugnamestr->data, getstr(name), name->len);
    memcpy(debugnamestr->data + name->len, kCtorSuffix, sizeof(kCtorSuffix) - 1);
    debugnamestr = luaS_buffinish(L, debugnamestr);

    // We should probably pass an empty table here rather than the global
    // environment. (The constructor itself reads no globals.)
    Closure* constructor = luaF_newCclosure(L, 1, L->gt);
    setsvalue(L, &constructor->c.upvals[0], debugnamestr);
    constructor->c.f = luaR_createobject;
    // points into upvalue 1: an embedder replacing that upvalue with lua_setupvalue leaves this dangling
    constructor->c.debugname = getstr(debugnamestr);
    // a continuation makes construction yieldable: a custom __init may call coroutine.yield (or a
    // yielding C function), suspending mid-construction and resuming into luaR_createobjectcont
    constructor->c.cont = luaR_createobjectcont;
    TValue* dest = luaH_setstr(L, classdef->classmetatable, L->global->tmname[TM_CALL]);
    LUAU_ASSERT(ttisnil(dest));
    setclvalue(L, dest, constructor);
    classdef->classmetatable->readonly = true;

    return classdef;
}

// Luwu Traits (rfcs/classes/traits.md): the first static slot only the class value can read. Those members take the
// last slots (Placement::isValueOnly).
static uint32_t luaR_firstclassonlyslot(const Class* classdef)
{
    uint32_t first = classdef->membercount;
    while (first > classdef->fieldcount && luaR_placement(classdef->members[first - 1].flags).isValueOnly())
        first--;

    for (uint32_t i = classdef->fieldcount; i < first; i++)
        LUAU_ASSERT(!luaR_placement(classdef->members[i].flags).isValueOnly());

    return first;
}

// The class-wide access bits the member at `off` adds. Luwu Traits (rfcs/classes/traits.md): a static member the class value
// doesn't read (`inherit(objects)`) makes reads through the class value check access, like a private member does. A trait
// blocks every member without `own` instead (luaR_sealclassshape).
static void luaR_noteaccessflags(Class* classdef, uint32_t off)
{
    uint32_t flags = classdef->members[off].flags;
    bool notonvalue = off >= classdef->fieldcount && luaR_placement(flags).isInstancesOnly();

    classdef->hasprivatemembers |= (flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_UNREADABLE)) != 0 || notonvalue;
    classdef->hasconstmembers |= (flags & LBC_CLASSMEMBER_CONST) != 0;
}

// The offset of the slot every class has for `__init`. The slot stays empty when the class declares none, and
// Class::initoffset is LUAR_NOMEMBER.
static uint32_t luaR_initslot(lua_State* L, const Class* classdef)
{
    uint32_t offset = luaR_memberoffset(classdef, luaS_newliteral(L, "__init"));
    LUAU_ASSERT(offset != LUAR_NOMEMBER);
    LUAU_ASSERT(offset >= classdef->fieldcount && offset < classdef->membercount);
    return offset;
}

void luaR_sealclassshape(lua_State* L, Class* classdef)
{
    for (uint32_t i = 0; i < classdef->membercount; i++)
    {
        // Luwu Traits (rfcs/classes/traits.md): only the slot for a class's value of a trait's per-object scoped field has no name
        LUAU_ASSERT(classdef->members[i].name || (i < classdef->fieldcount && (classdef->members[i].flags & LBC_CLASSMEMBER_SCOPED)));
        luaR_noteaccessflags(classdef, i);
    }

    classdef->objectmembercount = luaR_firstclassonlyslot(classdef);

    // `__init` is never readable by name, from anywhere: calling it on a constructed object would
    // re-run construction on it, which may reassign its `const` fields. Construction reads it by
    // offset, so it is unaffected. Every class has an `__init` member: a custom or primary one from the
    // shape, or the one the loader reserves.
    //
    // The ban costs other members nothing. The fast paths with a cached slot compare the key
    // against the member's name, and `__init` has none. A read by name looks `__init` up in `offsetsbyname`.
    // luaR_checkprivateaccessfast then raises because the member has LBC_CLASSMEMBER_UNREADABLE.
    uint32_t initslot = luaR_initslot(L, classdef);
    // Its placement is empty: nothing reads it.
    uint32_t& initflags = classdef->members[initslot].flags;
    initflags = (initflags & ~LBC_CLASSMEMBER_PLACEMENT) | LBC_CLASSMEMBER_UNREADABLE;
    classdef->members[initslot].name = NULL;

    // Luwu Traits (rfcs/classes/traits.md): only the trait's static members whose placement has `own` can be read through
    // it (see luaR_addclassmember). Its object fields only exist in the objects of implementing classes, an expected
    // function only in those classes, a member without `own` only on implementing classes or their objects, and
    // `__traitinit`/`__needs` are the VM's. Blocking a member sends every read of it to luaR_checkprivateaccess, the same
    // way `__init` is blocked, which raises the trait's error. A scoped member is read through qualified access, which
    // doesn't look at this bit.
    if (classdef->istrait)
    {
        for (uint32_t i = 0; i < classdef->membercount; i++)
        {
            TString* name = classdef->members[i].name;
            uint32_t flags = classdef->members[i].flags;
            bool isstatic = i >= classdef->fieldcount;
            bool ownorscoped = luaR_placement(flags).isPlacedOn(PlacementWord::Own) || (flags & LBC_CLASSMEMBER_SCOPED);
            bool readable = isstatic && ownorscoped && name && !luaR_istraitinternal(name) && !(flags & LBC_CLASSMEMBER_EXPECTED);

            if (!readable)
                classdef->members[i].flags |= LBC_CLASSMEMBER_UNREADABLE;
        }

        classdef->hasprivatemembers = true;
    }

    // a trait's object positions may skip until its classes fill them, and so may a class's until it implements its traits
    for (int i = 0; i < classdef->objectpositioncount; i++)
        LUAU_ASSERT(
            classdef->objectpositions[i] < classdef->membercount ||
            ((classdef->istrait || classdef->stage == ClassStage::AwaitingTraits) && classdef->objectpositions[i] == UINT32_MAX)
        );

    classdef->offsetsbyname->readonly = true;
    if (classdef->istrait && luaR_astrait(classdef)->scopedoffsetsbyname)
        luaR_astrait(classdef)->scopedoffsetsbyname->readonly = true;
}

void luaR_mapmembername(
    lua_State* L,
    LuaTable* map,
    LuaTable** scopedoffsetsbyname,
    TString* name,
    uint32_t offset,
    Member* members,
    uint32_t fieldcount
)
{
    bool scoped = offset >= fieldcount && (members[offset].flags & LBC_CLASSMEMBER_SCOPED) != 0;
    if (scoped)
    {
        LUAU_ASSERT(scopedoffsetsbyname);
        if (!*scopedoffsetsbyname)
            *scopedoffsetsbyname = luaH_new(L, 0, 1);

        setnvalue(luaH_setstr(L, *scopedoffsetsbyname, name), double(offset));
        return;
    }

    TValue* slot = luaH_setstr(L, map, name);
    if (ttisnil(slot))
    {
        setnvalue(slot, double(offset));
        return;
    }

    // the name maps to the member objects read, or without one to the member tags read, whichever was mapped first
    auto rankof = [&](uint32_t off)
    {
        Placement placement = luaR_placement(members[off].flags);
        bool onobjects = off < fieldcount || placement.isPlacedOn(PlacementWord::Objects);
        return onobjects ? 2 : placement.isPlacedOn(PlacementWord::Tags) ? 1 : 0;
    };

    uint32_t existing = uint32_t(nvalue(slot));
    LUAU_ASSERT(rankof(offset) != rankof(existing));
    bool replaces = rankof(offset) > rankof(existing);
    uint32_t shadow = replaces ? existing : offset;

    if (replaces)
        setnvalue(slot, double(offset));

    // Luwu Tags (rfcs/tags.md): the value of the class or trait doesn't read a member for tags alone (luaR_instanceoffset
    // finds it), so the mapped member leads past it to the one the value reads
    bool fortagsalone = luaR_placement(members[shadow].flags) == PlacementWord::Tags;
    uint16_t namesake = fortagsalone ? members[shadow].nextnamesake : uint16_t(shadow + 1);
    members[shadow].nextnamesake = 0;

    // the compiler and luaR_implementtraits keep a class's offsets below LBC_CLASS_MEMBER_LIMIT
    LUAU_ASSERT(shadow < LBC_CLASS_MEMBER_LIMIT);
    if (namesake != 0)
        members[replaces ? offset : existing].nextnamesake = namesake;
}

void luaR_setmemberposition(Class* classdef, uint32_t offset, int position)
{
    LUAU_ASSERT(offset < classdef->membercount && position >= 1 && position <= 255);

    classdef->members[offset].position = uint8_t(position);
}

// Whether objects read the position of the member at `offset`
static bool luaR_positiononobjects(const Class* classdef, uint32_t offset)
{
    return offset < classdef->fieldcount || (classdef->members[offset].flags & LBC_CLASSMEMBER_OBJECTS) != 0;
}

// Whether the class or trait value reads the position of the member at `offset`. A trait's value reads its own members;
// the ones it gives classes (`classes`) or expects of them are theirs.
static bool luaR_positiononvalue(const Class* classdef, uint32_t offset)
{
    uint32_t flags = classdef->members[offset].flags;
    if (offset < classdef->fieldcount)
        return false;
    if (classdef->istrait)
        return (flags & LBC_CLASSMEMBER_OWN) && !(flags & LBC_CLASSMEMBER_EXPECTED);
    return (flags & LBC_CLASSMEMBER_ONVALUE) != 0;
}

typedef bool (*luaR_PositionReader)(const Class* classdef, uint32_t offset);

// The largest position the members `reads` takes have
static int luaR_largestposition(const Class* classdef, luaR_PositionReader reads)
{
    int largest = 0;
    for (uint32_t off = 0; off < classdef->membercount; off++)
    {
        if (classdef->members[off].position > largest && reads(classdef, off))
            largest = classdef->members[off].position;
    }
    return largest;
}

// Raises when two members one value reads take one position, or a position before the last has no member. Positions
// are 1 to 255, so it needs no allocation, and raising from it leaks nothing.
class luaR_PositionChecker
{
public:
    luaR_PositionChecker(lua_State* L, const Class* classdef)
        : L(L)
        , classdef(classdef)
    {
        for (int i = 0; i < 256; i++)
            objects[i] = values[i] = NULL;
    }

    void claim(TString* name, int position, bool onobjects, bool onvalue)
    {
        if (onobjects)
            claimin(objects, objectslargest, name, position);
        if (onvalue)
            claimin(values, valueslargest, name, position);
    }

    void finish()
    {
        finishin(objects, objectslargest);
        finishin(values, valueslargest);
    }

private:
    lua_State* L;
    const Class* classdef;
    TString* objects[256];
    TString* values[256];
    int objectslargest = 0;
    int valueslargest = 0;

    void claimin(TString** taken, int& largest, TString* name, int position)
    {
        if (taken[position])
            luaG_contracterror(
                L, classdef,
                luaG_errortext(
                    L,
                    "field '%s' can't have position %d in class '%s': field '%s' already has it",
                    getstr(name),
                    position,
                    getstr(classdef->name),
                    getstr(taken[position])
                )
            );
        taken[position] = name;
        if (position > largest)
            largest = position;
    }

    void finishin(TString** taken, int largest)
    {
        for (int position = 1; position < largest; position++)
        {
            if (taken[position])
                continue;

            int next = position + 1;
            while (!taken[next])
                next++;

            luaG_contracterror(
                L, classdef,
                luaG_errortext(
                    L,
                    "class '%s' skips position %d: '%s' is at position %d, so every position before it needs a field",
                    getstr(classdef->name),
                    position,
                    getstr(taken[next]),
                    next
                )
            );
        }
    }
};

// Claims the positions of `classdef`'s members in `checker`
static void luaR_claimpositions(luaR_PositionChecker& checker, const Class* classdef)
{
    for (uint32_t off = 0; off < classdef->membercount; off++)
    {
        if (classdef->members[off].position)
            checker.claim(classdef->members[off].name, classdef->members[off].position, luaR_positiononobjects(classdef, off), luaR_positiononvalue(classdef, off));
    }
}

void luaR_checkclasspositions(lua_State* L, const Class* classdef)
{
    if (classdef->istrait)
        return;

    luaR_PositionChecker checker(L, classdef);
    luaR_claimpositions(checker, classdef);
    checker.finish();
}

// The offsets of the members `reads` takes, at their positions, into `*members` and `*count`. `count` stays -1 when no
// member has a position, unless `always`.
static void luaR_fillpositions(lua_State* L, Class* classdef, uint32_t** members, int* count, bool always, luaR_PositionReader reads)
{
    int largest = luaR_largestposition(classdef, reads);

    if (largest == 0)
    {
        *count = always ? 0 : -1;
        return;
    }

    // `*count` must only be set once `*members` holds an array of that length, since readers index up to it
    *members = luaM_newarray(L, largest, uint32_t, classdef->memcat);
    *count = largest;
    for (int i = 0; i < largest; i++)
        (*members)[i] = UINT32_MAX;

    for (uint32_t off = 0; off < classdef->membercount; off++)
    {
        int position = classdef->members[off].position;
        if (position && reads(classdef, off) && (*members)[position - 1] == UINT32_MAX)
            (*members)[position - 1] = off;
    }
}

static void luaR_clearpositions(
    lua_State* L,
    Class* classdef,
    uint32_t** members,
    int* count
)
{
    if (*members)
        luaM_freearray(L, *members, *count, uint32_t, classdef->memcat);
    *members = NULL;
    *count = -1;
}

void luaR_buildpositions(lua_State* L, Class* classdef, bool hasprimaryconstructor)
{
    // Both tables are emptied first: an allocation that raises must leave no offsets from the previous member layout
    luaR_clearpositions(L, classdef, &classdef->objectpositions, &classdef->objectpositioncount);
    luaR_clearpositions(L, classdef, &classdef->valuepositions, &classdef->valuepositioncount);

    luaR_fillpositions(
        L, classdef, &classdef->objectpositions, &classdef->objectpositioncount, hasprimaryconstructor, luaR_positiononobjects
    );
    luaR_fillpositions(
        L, classdef, &classdef->valuepositions, &classdef->valuepositioncount, /* always= */ false, luaR_positiononvalue
    );
}

Class* luaR_newclassfor(lua_State* L, Class* declaration)
{
    const ScopedSetGCThreshold pauseGC{L->global, SIZE_MAX};

    LUAU_ASSERT(!declaration->origin.declaration && !declaration->traits && !declaration->constructor);
    uint32_t objectfields = declaration->fieldcount;
    uint32_t members = declaration->membercount;
    Class* classdef = luaR_newclass(
        L, declaration->name, objectfields, members - objectfields, declaration->fielddefaults != NULL, declaration->istrait, declaration
    );
    classdef->origin = declaration->origin;
    classdef->origin.declaration = declaration;

    memcpy(classdef->members, declaration->members, members * sizeof(Member));
    if (declaration->fielddefaults)
        memcpy(classdef->fielddefaults, declaration->fielddefaults, objectfields * sizeof(TValue));

    classdef->objectmembercount = declaration->objectmembercount;
    classdef->initoffset = declaration->initoffset;
    classdef->hasprivatemembers = declaration->hasprivatemembers;
    classdef->hasconstmembers = declaration->hasconstmembers;
    classdef->isvariant = declaration->isvariant;
    classdef->stage = declaration->stage;

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the fields the primary
    // constructor's parameters fill, and the positions read from `members`
    if (declaration->parameterfields)
    {
        classdef->parameterfields = luaM_newarray(L, declaration->parametercount, uint32_t, classdef->memcat);
        memcpy(classdef->parameterfields, declaration->parameterfields, declaration->parametercount * sizeof(uint32_t));
    }
    classdef->parametercount = declaration->parametercount;
    luaR_buildpositions(L, classdef, classdef->parametercount >= 0);

    if (declaration->istrait)
    {
        Trait* trait = luaR_astrait(classdef);
        const Trait* declaredtrait = luaR_astrait(declaration);
        // readonly like `offsetsbyname`
        trait->scopedoffsetsbyname = declaredtrait->scopedoffsetsbyname;
        trait->isenum = declaredtrait->isenum;
    }
    return classdef;
}

// allow(similar-code): aux_upvalue finds an upvalue and its name for the debug API, by an index it has to check
const Class* luaR_ownerof(const Closure* cl)
{
    if (cl->isC)
        return NULL;

    const Proto* p = cl->l.p;
    if (!(p->flags & LPF_CLASS_UPVALUE))
        return p->ownerclass;

    // The runs of a class statement share this proto and differ in upvalue 0
    LUAU_ASSERT(cl->nupvalues > 0);
    const TValue* up = &cl->l.uprefs[0];
    const TValue* value = ttisupval(up) ? upvalue(up)->v : up;
    LUAU_ASSERT(ttisclass(value));
    return classvalue(value);
}

bool luaR_isfromanotherrun(const Class* a, const Class* b)
{
    return a != b && a->origin.declaration && a->origin.declaration == b->origin.declaration;
}

size_t luaR_classsize(const Class* classdef)
{
    uint32_t numberofstaticmembers = classdef->membercount - classdef->fieldcount;

    // The "object" itself ...
    return (classdef->istrait ? sizeof(Trait) : sizeof(Class)) +
           // ... plus the method closures, each a `TValue` wide ...
           (numberofstaticmembers * sizeof(TValue)) +
           // ... plus a string pointer and flags for each method or property ...
           (classdef->membercount * sizeof(Member)) +
           // ... plus the same for each metamethod of the class value ...
           (classdef->valuemetamethods.count * sizeof(Member)) +
           // ... plus the constant field defaults, when the class carries them ...
           (classdef->fielddefaults ? classdef->fieldcount * sizeof(TValue) : 0) +
           // ... plus what it keeps about the traits it implements ...
           (classdef->traitcount * sizeof(ImplementedTrait)) + (classdef->constantoverridecount * sizeof(uint32_t)) +
           // ... plus the offsets of its positional members ...
           (classdef->objectpositions ? classdef->objectpositioncount * sizeof(uint32_t) : 0) +
           (classdef->parameterfields ? classdef->parametercount * sizeof(uint32_t) : 0) +
           (classdef->valuepositions ? classdef->valuepositioncount * sizeof(uint32_t) : 0) +
           // ... plus a builtin class's fast methods.
           (classdef->fastmethods ? classdef->membercount * sizeof(luaR_FastMethod) : 0);
}

bool luaR_closureisinit(const Class* classdef, const Closure* cl)
{
    if (cl->isC)
        return false;

    if (luaR_hasinit(classdef))
    {
        const TValue* v = &classdef->slots[classdef->initoffset - classdef->fieldcount];
        if (ttisfunction(v) && clvalue(v) == cl)
            return true;
    }

    return luaR_closureistraitinit(classdef, cl);
}

bool luaR_closureistraitinit(const Class* classdef, const Closure* cl)
{
    // The class's copies of its traits' `__traitinit` initialize the trait fields, const and final ones included
    for (uint32_t i = 0; i < classdef->traitcount; i++)
    {
        const TValue* initializer = &classdef->traits[i].initializer;
        if (ttisfunction(initializer) && clvalue(initializer) == cl)
            return true;
    }

    return false;
}

bool luaR_isvminternalfunction(lua_State* L, const Closure* cl)
{
    return cl->isC ? cl->isnativeinit != 0 : (cl->l.p->flags & LPF_VM_INTERNAL) != 0;
}

bool luaR_closureownsprivateaccess(const Class* classdef, const Closure* cl)
{
    // deviaze: Since we're eating the expense of a prop on every proto to keep track of class ownership
    // for ncg lowering let's just use that prop.

    // Covers all closures lexically scoped inside a private access owning closure
    // as well (luaR_stampownerclass stamps every proto nested in a method).
    return luaR_ownerof(cl) == classdef;
}

// Luwu Traits (rfcs/classes/traits.md): the trait `cl` was written in, whichever class it runs for, or NULL
static Class* luaR_traitof(const Closure* cl)
{
    if (cl->isC)
        return NULL;

    Class* trait = cl->l.p->trait;
    if (!trait || !(cl->l.p->flags & LPF_CLASS_UPVALUE))
        return trait;

    // The runs of a trait statement share protos, and a proto has the trait's constant. The trait of this run is the class
    // that `cl` is code of, or a trait which that class implements.
    Class* owner = const_cast<Class*>(luaR_ownerof(cl));
    if (owner->origin.declaration == trait)
        return owner;

    for (uint32_t i = 0; i < owner->traitcount; i++)
        if (owner->traits[i].trait->origin.declaration == trait)
            return owner->traits[i].trait;

    return trait;
}

static bool luaR_iswrittenin(const Closure* cl, const Class* trait)
{
    return !cl->isC && luaR_traitof(cl) == trait;
}

bool luaR_traitownsprivateaccess(const Class* classdef, const Closure* cl, uint32_t offset)
{
    const Class* trait = luaR_traitof(cl);
    if (!trait)
        return false;

    if (classdef == trait)
        return true;

    TString* name = classdef->members[offset].name;
    if (!name || !luaR_implements(classdef, trait))
        return false;

    // The trait's member has to be on the same side: an object member and a static one may share a name
    bool onobjects = offset < classdef->fieldcount || luaR_placement(classdef->members[offset].flags).isPlacedOn(PlacementWord::Objects);
    uint32_t found = onobjects ? luaR_memberoffset(trait, name) : luaR_classvalueoffset(trait, name);
    if (found == LUAR_NOMEMBER)
        return false;

    uint32_t flags = trait->members[found].flags;
    bool sameside = !onobjects || luaR_placement(flags).isPlacedOn(PlacementWord::Objects);
    return sameside && (flags & LBC_CLASSMEMBER_PRIVATE) != 0;
}

// The closure whose rights a member access made now has, searching L's frames from `from` (see luaR_accessor)
static const Closure* luaR_accessorfrom(lua_State* L, CallInfo* from)
{
    const Closure* builtin = NULL;

    // A coroutine acts on behalf of the thread that resumed it, so the search goes on in the resumer's frames
    for (lua_State* thread = L; thread; thread = thread->resumer)
    {
        // a frame below the sandbox boundary isn't authority for a sandboxed call
        for (CallInfo* ci = thread == L ? from : thread->ci; ci > thread->base_ci + thread->sandboxboundary; ci--)
        {
            const Closure* cl = clvalue(ci->func);
            if (!cl->isC || !cl->isbuiltin)
                return cl;

            builtin = cl;
        }

        // and neither is the thread that resumed it
        if (thread->sandboxboundary > 0)
            break;
    }

    return builtin;
}

const Closure* luaR_accessor(lua_State* L)
{
    return luaR_accessorfrom(L, L->ci);
}

bool luaR_isnativeaccessor(const Closure* cl)
{
    return !cl || (cl->isC && !cl->isbuiltin);
}

// The name that `key` reads or writes, or NULL when it isn't a string
static TString* membername(const TValue* key)
{
    return ttisstring(key) ? tsvalue(key) : NULL;
}

// Luwu Traits (rfcs/classes/traits.md): code other than its trait's initializer sets the final field `name` of `object`
static l_noret luaR_finalfieldwriteerror(lua_State* L, const Object* object, TString* name)
{
    TValue target;
    setobjectvalue(L, &target, const_cast<Object*>(object));
    luaG_raisemember(
        L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, &target, name,
        luaG_errortext(L, "'%s' is a final field of '%s' and can't be assigned", name ? getstr(name) : "?", getstr(object->lclass->name))
    );
}

void luaR_checkprivateaccess(lua_State* L, const TValue* key, const Class* classdef, const Closure* cl, uint32_t offset)
{
    // deviaze: unlike upstream, we reject all user code calls to __init. We may relax this if a usecase appears later.
    // (.__init reinits open huge cans of soundness holes around const and private ownership laundering)
    // The fields of an `Err` have the bit too, and anything may read them (luaR_checkobjectread).
    bool unreadable = (classdef->members[offset].flags & LBC_CLASSMEMBER_UNREADABLE) != 0;
    if (LUAU_UNLIKELY(unreadable))
    {
        // Luwu Traits (rfcs/classes/traits.md): the members of a trait that can't be read through it (see luaR_sealclassshape)
        if (classdef->istrait)
        {
            const char* name = ttisstring(key) ? svalue(key) : "?";

            if (offset < classdef->fieldcount && ttisstring(key))
            {
                TValue trait;
                setclassvalue(L, &trait, const_cast<Class*>(classdef));
                luaG_instancefieldonclasserror(L, &trait, key);
            }

            if (classdef->members[offset].flags & LBC_CLASSMEMBER_EXPECTED)
                luaG_raiseclassmember(
                    L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, membername(key),
                    luaG_errortext(L, "cannot read '%s' of trait '%s': it is expected, not defined", name, getstr(classdef->name))
                );

            // a static slot without a name is the one reserved for `__init`
            if (!classdef->members[offset].name)
                luaG_raiseclassmember(
                    L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, membername(key),
                    luaG_errortext(L, "trait '%s' has no '__init'", getstr(classdef->name))
                );

            // a member without `own` is only on the classes implementing the trait, or their objects
            uint32_t flags = classdef->members[offset].flags;
            Placement placement = luaR_placement(flags);
            bool notown = !placement.isPlacedOn(PlacementWord::Own) && !(flags & LBC_CLASSMEMBER_SCOPED);
            if (notown && !placement.isTraitAlone() && ttisstring(key) && !luaR_istraitinternal(tsvalue(key)))
                luaG_raiseclassmember(
                    L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, membername(key),
                    luaG_errortext(
                        L,
                        "'%s' is a member of %s implementing trait '%s', not of '%s' itself",
                        name,
                        placement.isPlacedOn(PlacementWord::Classes)   ? "classes" : placement.isPlacedOn(PlacementWord::Objects) ? "objects of classes" : "tags",
                        getstr(classdef->name),
                        getstr(classdef->name)
                    )
                );

            // `inherit(traits)`: only the traits that need this one have it
            if (notown && placement.isPlacedOn(PlacementWord::Traits) && ttisstring(key))
                luaG_raiseclassmember(
                    L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, membername(key),
                    luaG_errortext(L, "'%s' is a member of traits that need trait '%s', not of '%s' itself", name, getstr(classdef->name), getstr(classdef->name))
                );

            // the functions only the VM calls (see luaR_sealclassshape)
            luaG_raiseaboutclass(
                L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, classdef,
                luaG_errortext(L, "cannot read '%s' of trait '%s'", name, getstr(classdef->name))
            );
        }

        // Only the slot of `__init` is static and has no name. A class without an `__init` has the slot too.
        bool isinit = offset >= classdef->fieldcount && !classdef->members[offset].name;
        if (isinit)
            luaG_blockedinitaccesserror(L, classdef);
    }

    luaR_checkprivatemember(L, key, classdef, cl, offset);
}

void luaR_checkprivateaccessat(lua_State* L, const Class* classdef, uint32_t offset)
{
    TValue key;
    setsvalue(L, &key, classdef->members[offset].name);
    luaR_checkprivateaccess(L, &key, classdef, isLua(L->ci) ? clvalue(L->ci->func) : NULL, offset);
}

void luaR_checkobjectread(lua_State* L, const TValue* key, Object* object, const Closure* cl, uint32_t offset)
{
    luaR_checkprivateaccess(L, key, object->lclass, cl, offset);
    luaR_writeerrorigin(L, object);
}

static bool luaR_isdeclaredin(const Class* classdef, const Class* outer);

void luaR_checkprivatemember(lua_State* L, const TValue* key, const Class* classdef, const Closure* cl, uint32_t offset)
{
    if ((classdef->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) == 0)
        return;

    // deviaze: critically, embedders using C api (native code) should be allowed to bypass private field restrictions;
    // if they choose to expose unchecked apis (that don't check lua_getmemberaccess) to luwu code that bypasses private access
    // that's up to them. if a runtime allows users in luwu to load arbitrary C/Rust/whatever code that can access the luwu C API
    // all bets are off (atp private access is the least of their worries): they shouldn't assume any private access is sandboxed from users.
    // for embedder provided code written in luwu, embedders could try to use debug apis to see
    // if any suspicious luwu/c stack frames exist and reject suspicious ones via runtime error from within truly private code.
    
    // A builtin doesn't count as native code here: Luwu code reaching a member through one (pcall, string.gsub, a coroutine
    // whose body is a builtin) is still checked (see luaR_accessor).
    //
    // Luwu builtin classes: no code but the VM's may use a builtin class's private fields. They hold pointers and sizes that
    // the VM trusts, like the storage block of a container. Luwu code can also get here without a Lua frame: a coroutine
    // that starts in `pcall` has none.
    if (classdef->madeby == MadeBy::Builtin && offset < classdef->fieldcount)
    {
        if (classdef->isopaque && ttisstring(key))
            luaG_classmembererror(L, classdef, /* isobject= */ true, tsvalue(key));
        luaG_privateaccesserror(L, key, classdef, /* accessor= */ NULL);
    }

    if (luaR_isnativeaccessor(cl))
        return;

    if (luaR_closureownsprivateaccess(classdef, cl) || luaR_traitownsprivateaccess(classdef, cl, offset))
        return;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a private nested class can be used by all code in the body
    // it's declared in, so by the classes nested there too
    if ((classdef->members[offset].flags & LBC_CLASSMEMBER_NESTED) && luaR_isdeclaredin(luaR_ownerof(cl), classdef))
        return;

    // Luwu opaque values: an opaque class doesn't confirm that a private member exists. A private field can only be
    // reached through an object, and a private static member is reported as read through the class.
    if (classdef->isopaque && ttisstring(key))
        luaG_classmembererror(L, classdef, offset < classdef->fieldcount, tsvalue(key));

    luaG_privateaccesserror(L, key, classdef, luaR_ownerof(cl));
}

bool luaR_isopaque(lua_State* L, const TValue* value)
{
    if (ttisclass(value))
        return classvalue(value)->isopaque;
    if (ttisobject(value))
        return objectvalue(value)->lclass->isopaque;

    LuaTable* metatable = NULL;
    if (ttistable(value))
        metatable = hvalue(value)->metatable;
    else if (ttisuserdata(value))
        metatable = uvalue(value)->metatable;

    return metatable && !l_isfalse(luaH_getstr(metatable, luaS_new(L, LUWU_OPAQUE_MARK)));
}

// defined with the trait helpers below
static bool luaR_isforwardedfield(const Class* trait, uint32_t off);

const TValue* luaR_objectmiss(lua_State* L, const TValue* object, const TValue* key, const Closure* cl)
{
    const Class* classdef = objectvalue(object)->lclass;

    for (uint32_t i = 0; i < classdef->traitcount && ttisstring(key); i++)
    {
        const Class* trait = classdef->traits[i].trait;
        uint32_t off = luaR_memberoffset(trait, tsvalue(key));
        if (off == LUAR_NOMEMBER || !luaR_isforwardedfield(trait, off))
            continue;

        // A forwarded field without `own` can't be read through the trait (LBC_CLASSMEMBER_UNREADABLE), but objects read it
        luaR_checkprivatemember(L, key, trait, cl, off);
        return &trait->slots[off - trait->fieldcount];
    }

    luaG_missingmembererror(L, object, key);
}

void luaR_checkclassvalueaccess(lua_State* L, const TValue* key, const Class* classdef, const Closure* cl, uint32_t offset)
{
    uint32_t flags = classdef->members[offset].flags;
    bool instancesonly = !classdef->istrait && luaR_placement(flags).isInstancesOnly();

    if (LUAU_UNLIKELY(instancesonly))
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, classdef, membername(key),
            luaG_errortext(
                L,
                "%s '%s' is a member of objects of '%s' but not the '%s' class itself",
                (flags & LBC_CLASSMEMBER_FIELD) ? "Field" : "Function",
                ttisstring(key) ? svalue(key) : "?",
                getstr(classdef->name),
                getstr(classdef->name)
            )
        );

    luaR_checkprivateaccess(L, key, classdef, cl, offset);
}

// Whether the member at `offset` is private and the code asking may not see it. `offset` is LUAR_NOMEMBER when the
// class has no such member. See luaR_checkprivateaccess for why native code is trusted.
static bool luaR_hidesmember(lua_State* L, const Class* classdef, uint32_t offset)
{
    bool isprivate = offset != LUAR_NOMEMBER && (classdef->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
    if (!isprivate)
        return false;

    const Closure* cl = luaR_accessor(L);
    return !luaR_isnativeaccessor(cl) && !luaR_closureownsprivateaccess(classdef, cl) && !luaR_traitownsprivateaccess(classdef, cl, offset);
}

// The record of the metamethod `name` that the class or trait value uses, or NULL when it has none by that name
static Member* luaR_findvaluemetamethod(const Class* classdef, const TString* name)
{
    for (uint32_t i = 0; i < classdef->valuemetamethods.count; i++)
        if (classdef->valuemetamethods.records[i].name == name)
            return &classdef->valuemetamethods.records[i];

    return NULL;
}

// Whether the metamethod `name` of a class or trait value is private and `cl` may not use it
static bool luaR_hidesvaluemetamethod(const Class* classdef, TString* name, const Closure* cl)
{
    const Member* metamethod = luaR_findvaluemetamethod(classdef, name);
    if (!metamethod || !(metamethod->flags & LBC_CLASSMEMBER_PRIVATE))
        return false;

    if (luaR_isnativeaccessor(cl) || luaR_closureownsprivateaccess(classdef, cl))
        return false;

    const TValue* fn = luaH_getstr(classdef->classmetatable, name);
    LUAU_ASSERT(ttisfunction(fn) && !clvalue(fn)->isC);
    const Class* trait = luaR_traitof(clvalue(fn));
    return !trait || !luaR_iswrittenin(cl, trait);
}

bool luaR_ownstagtraits(const LuaTable* traits, const Closure* cl)
{
    if (luaR_isnativeaccessor(cl))
        return true;

    // a class's copy of a trait's function runs for the class, and is still the trait's code
    const Class* owner = luaR_ownerof(cl);
    const Class* trait = luaR_traitof(cl);
    return (owner && luaR_tagtraitentry(traits, owner)) || (trait && luaR_tagtraitentry(traits, trait));
}

bool luaR_ownstag(const LuaTable* traits, const Closure* cl)
{
    if (luaR_isnativeaccessor(cl))
        return true;

    const Class* owner = luaR_ownerof(cl);
    return owner && traits && owner == luaR_tagbody(traits);
}

static uint32_t luaR_tagmetamethodoffset(const TValue* sym, const LuaTable* traits, TString* name, Class** provider);

// Luwu Tags (rfcs/tags.md): whether the metamethod `name` of `sym` is private to its traits and the running code isn't theirs
static bool luaR_hidestagmetamethod(lua_State* L, const TValue* sym, const LuaTable* traits, TString* name)
{
    Class* provider;
    uint32_t offset = luaR_tagmetamethodoffset(sym, traits, name, &provider);
    bool isprivate = offset != LUAR_NOMEMBER && (provider->members[offset].flags & LBC_CLASSMEMBER_PRIVATE);
    return isprivate && !luaR_ownstagtraits(traits, luaR_accessor(L));
}

bool luaR_hidesprivatetostring(lua_State* L, const TValue* value)
{
    if (!ttisobject(value) && !ttisclass(value) && !ttistag(value))
        return false;

    // Luwu Tags (rfcs/tags.md): a tag hides a private `__tostring` of its traits from other code
    TString* name = luaS_newliteral(L, "__tostring");
    if (ttistag(value))
    {
        const LuaTable* tagtraits = luaY_traitsof(L->global, value);
        return tagtraits && luaR_hidestagmetamethod(L, value, tagtraits, name);
    }

    if (ttisclass(value))
        return luaR_hidesvaluemetamethod(classvalue(value), name, luaR_accessor(L));

    const Class* classdef = objectvalue(value)->lclass;
    return classdef->hasprivatemembers && luaR_hidesmember(L, classdef, luaR_memberoffset(classdef, name));
}

bool luaR_hidestagfield(lua_State* L, const TValue* sym)
{
    // a plain tag has no field
    if (luaY_isplain(tagid(sym)))
        return false;

    const LuwuTagInfo* info = luaY_info(L->global, tagid(sym));
    return info->privatefield && !luaR_ownstag(info->traits, luaR_accessor(L));
}

void luaR_checkprivateconstructor(lua_State* L, const Class* classdef, const Closure* cl)
{
    LUAU_ASSERT(luaR_hasprivateconstructor(classdef));

    // See luaR_checkprivateaccess for why native code is trusted.
    if (luaR_isnativeaccessor(cl) || luaR_closureownsprivateaccess(classdef, cl))
        return;

    // Luwu Traits (rfcs/classes/traits.md): a trait's functions may construct the classes that implement it. A trait can be
    // the only way to make its classes.
    const Class* trait = luaR_traitof(cl);
    if (trait && luaR_implements(classdef, trait))
        return;

    TValue owner;
    setclassvalue(L, &owner, const_cast<Class*>(classdef));
    luaG_privateconstructorerror(L, &owner, classdef->name, luaR_ownerof(cl));
}

void luaR_checkconstassign(lua_State* L, const TValue* key, const Object* object, const Closure* cl, uint32_t offset)
{
    const Class* classdef = object->lclass;

    if ((classdef->members[offset].flags & LBC_CLASSMEMBER_CONST) == 0)
        return;

    // Luwu Traits (rfcs/classes/traits.md): a final field belongs to its trait, so only the trait's initializer writes it,
    // not the class's `__init`
    bool isfinal = (classdef->members[offset].flags & LBC_CLASSMEMBER_FINAL) != 0;
    if (isfinal && (!cl || !luaR_closureistraitinit(classdef, cl)))
        luaR_finalfieldwriteerror(L, object, membername(key));

    // deviaze: embedder code isn't allowed to bypass `const` access (unlike private access) because
    // allowing such could lead to UB in future const optimizations.
    // also if you're using `const` just to have embedder-only-assignable fields please just use userdata
    TValue target;
    setobjectvalue(L, &target, const_cast<Object*>(object));
    if (!cl || (!isfinal && !luaR_closureisinit(classdef, cl)))
        luaG_constassignerror(L, &target, key);

    // `__init` constructs the object in its `self` parameter, which is register 0 of its frame. This
    // holds for a vararg `__init` too: its fixed parameters are moved up, and its frame base moves with
    // them. Any other object of the class is already constructed.
    LUAU_ASSERT(isLua(L->ci) && clvalue(L->ci->func) == cl);
    const TValue* self = L->ci->base;
    bool writesownself = ttisobject(self) && objectvalue(self) == object;

    if (!writesownself)
        luaG_constassignnotselferror(L, &target, key);
}

// Stamps `ownerclass` recursively on function proto `p` and every function proto lexically nested
// within it, with `trait` as the trait they were written in. `shared` is for protos that every run of a class statement
// shares (LPF_CLASS_UPVALUE). Their owner is the class constant. No object has that class: the comparison in native code
// fails and the VM checks the access with luaR_ownerof.
static void luaR_stampproto(
    lua_State* L,
    Proto* p,
    Class* owner,
    Class* trait,
    bool shared
)
{
    const Class* previous = p->ownerclass;
    if (shared)
        p->flags |= LPF_CLASS_UPVALUE;

    p->ownerclass = owner;
    luaC_objbarrier(L, p, owner);

    p->trait = trait;
    if (trait)
        luaC_objbarrier(L, p, trait);

    for (int i = 0; i < p->sizep; i++)
    {
        // a class declared in this function stamps its own functions, which an earlier run did already
        Proto* nested = p->p[i];
        if (!nested->ownerclass || nested->ownerclass == previous)
            luaR_stampproto(L, nested, owner, trait, shared);
    }
}

// luaR_stampproto for a function of `classdef`. A copy of a trait's function made at runtime belongs to one run's class.
static void luaR_stampownerclass(lua_State* L, Proto* p, Class* classdef)
{
    bool shared = classdef->origin.declaration && (!p->traitorigin || (p->flags & LPF_CLASS_UPVALUE));
    Class* owner = shared ? classdef->origin.declaration : classdef;

    // a copy of a function already has the trait the original was written in, which can be a trait this one needs
    Class* trait = p->traitorigin ? p->trait : classdef->istrait ? owner : NULL;
    luaR_stampproto(L, p, owner, trait, shared);
}

static l_noret luaR_podargumentcounterror(lua_State* L, const Class* classdef, int nargs);

void luaR_setconstructor(lua_State* L, Class* classdef, const TValue* fn)
{
    LUAU_ASSERT(ttisfunction(fn) && !clvalue(fn)->isC && !classdef->istrait);

    Closure* constructor = clvalue(fn);

    // the constructor stores private and const fields, and only the VM calls it: debug.info never hands it out
    luaR_stampownerclass(L, constructor->l.p, classdef);
    constructor->l.p->flags |= LPF_VM_INTERNAL;

    classdef->constructor = constructor;
    luaC_objbarrier(L, classdef, constructor);
}

bool luaR_prepareclasscall(lua_State* L, StkId func, StkId argtop)
{
    Class* classdef = classvalue(func);

    if (!classdef->constructor)
        return false;

    // The constructor belongs to the class, so the private-constructor check uses the code that called the class:
    // the nearest Lua frame, which is the caller itself unless a builtin like pcall made the call
    if (luaR_hasprivateconstructor(classdef))
        luaR_checkprivateconstructor(L, classdef, luaR_accessor(L));

    bool podconstructor = !luaR_hasinit(classdef);
    if (podconstructor && argtop - func > 2)
        luaR_podargumentcounterror(L, classdef, int(argtop - func) - 1);

    setclvalue(L, func, classdef->constructor);
    return true;
}

bool luaR_isscoped(const Class* trait, uint32_t off)
{
    return off >= trait->fieldcount && (trait->members[off].flags & LBC_CLASSMEMBER_SCOPED) != 0;
}

uint8_t luaR_expecttarget(const Class* trait, uint32_t off)
{
    return trait->members[off].expectedfrom;
}

// Luwu Traits (rfcs/classes/traits.md): whether a trait's field at `off` is one value on the trait that objects of implementing
// classes read (`inherit(own & objects)`, or a nested class placed `inherit(objects)`). The classes get no slot for it: an
// object's read finds it on the trait (luaR_objectmiss).
static bool luaR_isforwardedfield(const Class* trait, uint32_t off)
{
    uint32_t flags = trait->members[off].flags;
    bool onTrait = off >= trait->fieldcount && (flags & LBC_CLASSMEMBER_FIELD) && !(flags & LBC_CLASSMEMBER_SCOPED);
    return onTrait && luaR_placement(flags).copiedToClass(PlacementWord::Objects) == PlacementWord::Objects;
}

// Luwu Tags (rfcs/tags.md): the flags of `trait`'s member at `off` for a class that makes `instances` (objects or tags).
// The word for the other kind is left out. A field of each object isn't changed. A tag can't have
// one (luaR_tagtraitfielderror).
static uint32_t luaR_classsideflags(const Class* trait, uint32_t off, PlacementWord instances)
{
    uint32_t flags = trait->members[off].flags;
    if (off < trait->fieldcount)
        return flags;

    return (flags & ~LBC_CLASSMEMBER_PLACEMENT) | luaR_placement(flags).forClassOf(instances).memberFlags();
}

// Luwu Traits (rfcs/classes/traits.md): whether a trait's member at `off` is a field scoped to the trait (`scoped name = value`)
static bool luaR_isscopedfield(const Class* trait, uint32_t off)
{
    return luaR_isscoped(trait, off) && (trait->members[off].flags & LBC_CLASSMEMBER_FIELD) != 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether a trait's scoped field has a value in each object (`scoped species`), which
// implementing classes keep in an unnamed object slot, rather than one on the class (`scoped shared`, `scoped static`)
static bool luaR_isscopedobjectfield(const Class* trait, uint32_t off)
{
    return luaR_isscopedfield(trait, off) && !luaR_placement(trait->members[off].flags).isOnValue();
}

// Raises unless the running code may read the trait's private member `name`: the trait's own code, or the class's
static void luaR_checkscopedaccess(lua_State* L, const Class* trait, const Class* cls, uint32_t traitoffset, TString* name)
{
    if (!(trait->members[traitoffset].flags & LBC_CLASSMEMBER_PRIVATE))
        return;

    const Closure* caller = luaR_accessor(L);
    bool owner = caller && !caller->isC && (luaR_iswrittenin(caller, trait) || luaR_closureownsprivateaccess(cls, caller));
    if (!owner)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_PERMISSIONDENIED, trait,
            luaG_errortext(L, "'%s.%s' is private to '%s' and the classes implementing it", getstr(trait->name), getstr(name), getstr(trait->name))
        );
}

// Calls `fn` with the dispatcher's arguments, for luaR_traitmethod
static int luaR_calltraitmethod(lua_State* L, const TValue* fn, int nargs)
{
    luaL_checkstack(L, 1, "trait method call");
    luaC_threadbarrier(L);

    for (StkId arg = L->top; arg > L->base; arg--)
        setobj2s(L, arg, arg - 1);
    setobj2s(L, L->base, fn);
    L->top++;

    return luaL_callyieldable(L, nargs, LUA_MULTRET);
}

// Luwu Traits (rfcs/classes/traits.md): names a trait method's wrong receiver for an error: "trait 'Other'", "class 'Cat'",
// "a value of tag 'Wins'", a type name, or "no value"
static const char* luaR_receivername(lua_State* L, const TValue* receiver, char* buffer, size_t size)
{
    if (!receiver)
        return "no value";

    if (ttisclass(receiver))
    {
        const Class* cls = classvalue(receiver);
        snprintf(buffer, size, "%s '%s'", luaR_kindname(cls), getstr(cls->name));
        return buffer;
    }

    // Luwu Tags (rfcs/tags.md): `Wins` of `tag Wins(count: number)` isn't one of its values
    if (ttistag(receiver))
    {
        bool isvalue = luaY_field(L->global, tagid(receiver)) && !ttistagconstructor(receiver);
        const char* name = getstr(luaY_name(L->global, tagid(receiver)));
        snprintf(buffer, size, "%stag '%s'%s", isvalue ? "a value of " : "", name, ttistagconstructor(receiver) ? " itself" : "");
        return buffer;
    }

    return luaT_objtypename(L, receiver);
}

// Luwu Traits (rfcs/classes/traits.md): the function `Trait.method` reads as. Its upvalues are the trait, the method's name and the trait's
// own closure (which luaR_implementtraits copies into implementing classes). It calls the receiver's class's copy of
// the trait's method, even when the class overrides it: `Trait.method(obj)` is how an override reaches the default.
static int luaR_traitmethod(lua_State* L)
{
    Closure* dispatcher = clvalue(L->ci->func);
    const Class* trait = classvalue(&dispatcher->c.upvals[0]);
    TString* name = tsvalue(&dispatcher->c.upvals[1]);
    int nargs = lua_gettop(L);

    uint32_t traitoffset = uint32_t(nvalue(&dispatcher->c.upvals[3]));

    // a class method's receiver is the class itself (`function f(Self)`)
    bool classmethod = (trait->members[traitoffset].flags & LBC_CLASSMEMBER_TAKESCLASS) != 0;
    const TValue* receiver = nargs > 0 ? L->base : NULL;

    char receivername[160];

    // an `own` class method is the trait value's alone, so the trait is its receiver
    if (classmethod && luaR_placement(trait->members[traitoffset].flags).isTraitAlone())
    {
        bool istrait = receiver && ttisclass(receiver) && classvalue(receiver) == trait;
        if (!istrait)
            luaG_raiseexpected(
                L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDTYPE, getstr(name), getstr(trait->name), receiver,
                luaG_errortext(L, "'%s.%s' expects trait '%s', got %s", getstr(trait->name), getstr(name), getstr(trait->name), luaR_receivername(L, receiver, receivername, sizeof(receivername)))
            );
        return luaR_calltraitmethod(L, &dispatcher->c.upvals[2], nargs);
    }

    // Luwu Tags (rfcs/tags.md): a tag runs the function the trait wrote. A constructor stands for the class value.
    const LuaTable* tagtraits = receiver && ttistag(receiver) ? luaY_traitsof(L->global, receiver) : NULL;
    if (tagtraits && luaY_canreceive(receiver, classmethod) && luaR_tagtraitentry(tagtraits, trait))
    {
        bool isprivate = (trait->members[traitoffset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
        if (isprivate && !luaR_ownstagtraits(tagtraits, luaR_accessor(L)))
        {
            TValue key;
            setsvalue(L, &key, name);
            luaG_privateaccesserror(L, &key, trait, luaR_ownerof(luaR_accessor(L)));
        }
        return luaR_calltraitmethod(L, &dispatcher->c.upvals[2], nargs);
    }

    const Class* cls = NULL;
    if (receiver && classmethod && ttisclass(receiver) && !classvalue(receiver)->istrait)
        cls = classvalue(receiver);
    else if (receiver && !classmethod && ttisobject(receiver))
        cls = objectvalue(receiver)->lclass;

    if (!cls || !luaR_implements(cls, trait))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDTYPE, getstr(name), getstr(trait->name), receiver,
            luaG_errortext(L, "'%s.%s' expects %s implementing '%s', got %s", getstr(trait->name), getstr(name), classmethod ? "a class" : "an object", getstr(trait->name), luaR_receivername(L, receiver, receivername, sizeof(receivername)))
        );

    // a `own` method isn't the class's: it runs as the trait wrote it
    if (luaR_placement(trait->members[traitoffset].flags).isTraitAlone())
        return luaR_calltraitmethod(L, &dispatcher->c.upvals[2], nargs);

    // `Trait:Self.name` of a scoped default runs the class's copy of it: the class's version when the class doesn't
    // implement its own, and otherwise the copy in overriddendefaults
    if (luaR_isscoped(trait, traitoffset))
    {
        luaR_checkscopedaccess(L, trait, cls, traitoffset, name);

        const TValue* fn = cls->overriddendefaults ? luaH_get(cls->overriddendefaults, &dispatcher->c.upvals[2]) : luaO_nilobject;
        if (ttisnil(fn))
        {
            TValue key;
            setclassvalue(L, &key, const_cast<Class*>(trait));
            fn = luaH_getstr(hvalue(luaH_get(cls->versionsbytrait, &key)), name);
        }

        return luaR_calltraitmethod(L, fn, nargs);
    }

    // The class implements the trait, so it has a function of this name: its own, or its copy of the trait's
    // (luaR_implementtraits refuses a class field that clashes with it).
    uint32_t memberoffset = luaR_classvalueoffset(cls, name);
    LUAU_ASSERT(memberoffset != LUAR_NOMEMBER && memberoffset >= cls->fieldcount);

    // The call reads the class's member on behalf of the Luwu code calling through the trait: a class may define the
    // method as private, and calling through the trait doesn't launder that. The trait's own code is the exception, as
    // for private constructors (luaR_checkprivateconstructor): the method is the trait's, whoever defines it.
    const Closure* caller = luaR_accessor(L);
    bool traitsowncode = caller && luaR_iswrittenin(caller, trait);
    if (!traitsowncode)
    {
        TValue key;
        setsvalue(L, &key, name);
        luaR_checkprivateaccess(L, &key, cls, caller, memberoffset);
    }

    // The class's slot holds its copy of the default, unless the class overrides it: then the copy is in overriddendefaults
    const TValue* fn = &cls->slots[memberoffset - cls->fieldcount];
    if (cls->overriddendefaults)
    {
        const TValue* overridden = luaH_get(cls->overriddendefaults, &dispatcher->c.upvals[2]);
        if (!ttisnil(overridden))
            fn = overridden;
    }

    return luaR_calltraitmethod(L, fn, nargs);
}

static int luaR_traitmethodcont(lua_State* L, int status)
{
    // the callee's results replaced it and its arguments, from the bottom of this frame
    return lua_gettop(L);
}

// Luwu Traits (rfcs/classes/traits.md): whether `fn` is a trait method's dispatcher (luaR_traitmethod) rather than a function
// the trait defines, which may be a C function too
static bool luaR_istraitdispatcher(const TValue* fn)
{
    return ttisfunction(fn) && clvalue(fn)->isC && clvalue(fn)->c.f == luaR_traitmethod;
}

// Luwu Traits (rfcs/classes/traits.md): gives a class's copy of a trait function the class's private access. A shared C
// function has no proto to stamp.
static void luaR_stamptraitcopy(lua_State* L, Closure* copy, Class* classdef)
{
    if (!copy->isC)
        luaR_stampownerclass(L, copy->l.p, classdef);
}

// The metamethod `name` of `classdef`'s objects
static void luaR_addobjectmetamethod(lua_State* L, Class* classdef, TString* name, const TValue* value)
{
    if (!classdef->objectmetatable)
    {
        classdef->objectmetatable = luaH_new(L, 0, 1);
        luaC_objbarrier(L, classdef, classdef->objectmetatable);
    }
    TValue* dest = luaH_setstr(L, classdef->objectmetatable, name);
    setobj2t(L, dest, value);
    luaC_barrier(L, classdef->objectmetatable, value);

    // Nothing outside the VM can reach this table (getmetatable returns nil for objects), but it
    // is the operator path's source of truth, so keep it locked like the class's own metatable.
    // luaH_setstr above ignores `readonly`, so later metamethods of this class still land.
    classdef->objectmetatable->readonly = true;
}

uint32_t luaR_instanceoffset(const Class* classdef, TString* name, PlacementWord instances)
{
    uint32_t found = luaR_memberoffset(classdef, name);
    if (found == LUAR_NOMEMBER)
        return LUAR_NOMEMBER;

    bool matches = instances == PlacementWord::Objects || luaR_placement(classdef->members[found].flags).isPlacedOn(instances);
    if (matches)
        return found;

    for (uint32_t off = classdef->fieldcount; off < classdef->membercount; off++)
    {
        bool namesake = classdef->members[off].name == name && !luaR_isscoped(classdef, off);
        if (namesake && luaR_placement(classdef->members[off].flags).isPlacedOn(instances))
            return off;
    }

    return found;
}

// The offset of the member `name` that `lookup` says gets a value. The class or trait declares it.
static uint32_t luaR_newmemberoffset(const Class* classdef, TString* name, LuauNewMemberLookup lookup)
{
    if (lookup == LUAR_NEWMEMBER_OBJECTS || lookup == LUAR_NEWMEMBER_TAGS)
        return luaR_instanceoffset(classdef, name, lookup == LUAR_NEWMEMBER_TAGS ? PlacementWord::Tags : PlacementWord::Objects);

    uint32_t offset = lookup == LUAR_NEWMEMBER_SCOPED ? luaR_qualifiedoffset(classdef, name) : luaR_classvalueoffset(classdef, name);
    LUAU_ASSERT(offset != LUAR_NOMEMBER);
    return offset;
}

void luaR_addclassmember(lua_State* L, Class* classdef, TString* name, TValue* value, LuauNewMemberLookup lookup)
{
    LUAU_ASSERT(classdef->slots != nullptr);
    const uint32_t offsetint = luaR_newmemberoffset(classdef, name, lookup);
    LUAU_ASSERT(offsetint >= classdef->fieldcount && offsetint < classdef->membercount);
    LUAU_ASSERT(ttisfunction(value) && value->value.gc->gch.tt == LUA_TFUNCTION);
    setobj2class(L, &classdef->slots[offsetint - classdef->fieldcount], value);
    luaC_barrier(L, classdef, value);

    // Stamp this function/method's proto (and any function lexically within it) with info about
    // the owning class so NCG and interpreter can authorize private access from any function lexically
    // scoped within the class.
    Closure* mcl = clvalue(value);
    if (!mcl->isC)
        luaR_stampownerclass(L, mcl->l.p, classdef);

    // Runtime copies of a trait's `__traitinit` copy the proto's flags, so they are internal too (luaR_copyproto)
    if (!mcl->isC && luaR_isvminternalname(name))
        mcl->l.p->flags |= LPF_VM_INTERNAL;

    // Only the metamethods the parser allows reach here (Luau::ClassMemberNameKind::Metamethod). A class's objects use one
    // unless its placement leaves them out. With LBC_CLASSMEMBER_VALUEMETAMETHOD, the trait value (OWN) or the class value
    // (OWN or CLASSES) uses it too.
    const Luau::ClassMemberName* special = luaR_hasreservedprefix(name) ? Luau::findClassMemberName(getstr(name)) : NULL;
    if (special && special->kind == Luau::ClassMemberNameKind::Metamethod)
    {
        uint32_t flags = classdef->members[offsetint].flags;
        bool onvalues = (flags & LBC_CLASSMEMBER_VALUEMETAMETHOD) != 0;
        if (!classdef->istrait && (!onvalues || luaR_placement(flags).isOnInstances()))
            luaR_addobjectmetamethod(L, classdef, name, value);

        if (onvalues && luaR_placement(flags).isOnDeclaringValue(classdef->istrait))
            luaR_addvaluemetamethod(L, classdef, name, value, flags);
    }

    // Luwu Traits (rfcs/classes/traits.md): reading a trait's method through the trait (a scoped one as `Trait:Self.name`) gives a
    // dispatcher to the receiver's class. The dispatcher keeps the closure written in the trait for luaR_implementtraits to
    // copy. A static is read as itself. No code can read a method through a tag's `with` body.
    bool takesreceiver = (classdef->members[offsetint].flags & (LBC_CLASSMEMBER_TAKESSELF | LBC_CLASSMEMBER_TAKESCLASS)) != 0;
    if (classdef->istrait && !classdef->origin.istagbody && takesreceiver)
    {
        Closure* dispatcher = luaF_newCclosure(L, 4, L->gt);
        setclassvalue(L, &dispatcher->c.upvals[0], classdef);
        setsvalue(L, &dispatcher->c.upvals[1], name);
        setobj(L, &dispatcher->c.upvals[2], value);
        // its slot: a scoped member may share its name with an unscoped one
        setnvalue(&dispatcher->c.upvals[3], double(offsetint));
        dispatcher->c.f = luaR_traitmethod;
        dispatcher->c.cont = luaR_traitmethodcont;
        // points into upvalue 2, which the dispatcher holds for its whole life
        dispatcher->c.debugname = getstr(name);

        setclvalue(L, &classdef->slots[offsetint - classdef->fieldcount], dispatcher);
        luaC_objbarrier(L, classdef, dispatcher);
        return;
    }

    if (!luaR_hasreservedprefix(name))
        return;

    if (name == luaS_newlstr(L, "__init", 6))
    {
        LUAU_ASSERT(luaR_initslot(L, classdef) == offsetint);
        classdef->initoffset = offsetint;
        if (mcl->isC)
            mcl->isnativeinit = 1;
    }
    else if (name == luaS_newlstr(L, "__defaults", 10))
    {
        classdef->poddefaultsoffset = offsetint;
    }
    else if (name == luaS_newlstr(L, "__implements", 12))
    {
        classdef->podimplementsoffset = offsetint;
    }
}

void luaR_addvaluemetamethod(lua_State* L, Class* classdef, TString* name, const TValue* fn, uint32_t flags)
{
    // the compiler and luaR_newbuiltinclass only pass the names the registry allows on values (Luau::ClassMemberName::onValues)
    LUAU_ASSERT(ttisfunction(fn));
    LUAU_ASSERT(Luau::findClassMemberName(getstr(name)) && Luau::findClassMemberName(getstr(name))->onValues);

    if (!clvalue(fn)->isC)
        luaR_stampownerclass(L, clvalue(fn)->l.p, classdef);

    // the runs of a `with` body share a metatable (luaR_newclass), and no code can reach the body's value to use it
    const Class* declaration = classdef->origin.declaration;
    if (declaration && classdef->classmetatable == declaration->classmetatable)
        return;

    Member* metamethod = luaR_findvaluemetamethod(classdef, name);
    if (!metamethod)
    {
        uint32_t count = classdef->valuemetamethods.count;
        luaM_reallocarray(L, classdef->valuemetamethods.records, count, count + 1, Member, classdef->memcat);
        metamethod = &classdef->valuemetamethods.records[count];
        *metamethod = Member();
        metamethod->name = name;
        classdef->valuemetamethods.count = count + 1;
        luaC_objbarrier(L, classdef, name);
    }
    metamethod->flags = flags | LBC_CLASSMEMBER_VALUEMETAMETHOD;

    // luaH_setstr ignores `readonly`, which keeps the metatable locked for everything else. The metatable's cache of absent
    // metamethods may have recorded this one's absence.
    TValue* dest = luaH_setstr(L, classdef->classmetatable, name);
    setobj2t(L, dest, fn);
    luaC_barriert(L, classdef->classmetatable, fn);
    invalidateTMcache(classdef->classmetatable);
}

static void luaR_giveclassfield(lua_State* L, const Class* outer, Class* trait, uint32_t offset, const TValue* value);

void luaR_addclassfield(lua_State* L, Class* classdef, TString* name, const TValue* value, LuauNewMemberLookup lookup)
{
    uint32_t offsetint = luaR_newmemberoffset(classdef, name, lookup);
    LUAU_ASSERT(offsetint >= classdef->fieldcount && (classdef->members[offsetint].flags & LBC_CLASSMEMBER_FIELD));

    TValue* slot = &classdef->slots[offsetint - classdef->fieldcount];
    setobj(L, slot, value);
    luaC_barrier(L, classdef, value);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the member holds a class or trait declared in this one's body
    if (!(classdef->members[offsetint].flags & LBC_CLASSMEMBER_NESTED))
    {
        if (classdef->istrait && lookup != LUAR_NEWMEMBER_SCOPED)
            luaR_giveclassfield(L, classdef, classdef, offsetint, value);
        return;
    }

    // Luwu Tags (rfcs/tags.md): or a tag
    if (ttistag(value))
    {
        luaY_setouterclass(L, tagid(value), classdef);
    }
    else if (ttisclass(value))
    {
        Class* nested = classvalue(value);
        // a class is a constant of the chunk that declares it, so running the chunk again gives it the same outer class
        LUAU_ASSERT(!nested->outerclass || nested->outerclass == classdef);
        nested->outerclass = classdef;
        luaC_objbarrier(L, nested, classdef);
        nested->nameinouter = name;
        luaC_objbarrier(L, nested, name);
    }
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): whether `classdef` is `outer` or declared somewhere in its body
static bool luaR_isdeclaredin(const Class* classdef, const Class* outer)
{
    while (classdef && classdef != outer)
        classdef = classdef->outerclass;
    return classdef == outer;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): whether `inner` is declared in the body of `trait` and gives
// `name` another value, which the classes implementing both get
static bool luaR_overridesclassfield(const Class* inner, const Class* trait, TString* name)
{
    if (inner == trait || !luaR_isdeclaredin(inner, trait))
        return false;

    uint32_t offset = luaR_classvalueoffset(inner, name);
    return offset != LUAR_NOMEMBER && !(inner->members[offset].flags & LBC_CLASSMEMBER_EXPECTED);
}

static LuaTable* luaR_tagvalues(const LuaTable* traits, const Class* trait);

// Luwu Tags (rfcs/tags.md): luaR_giveclassfield for a tag. `traits` is its LuwuTagInfo::traits and may be NULL.
static void luaR_givetagfield(lua_State* L, const LuaTable* traits, Class* trait, uint32_t offset, const TValue* value)
{
    if (!traits)
        return;

    LuaTable* values = luaR_tagvalues(traits, trait);
    if (!values)
        return;

    int slot = int(offset) + 1;
    if (!ttisnil(luaH_getnum(values, slot)))
        return;

    setobj2t(L, luaH_setnum(L, values, slot), value);
    luaC_barriert(L, values, value);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a class starts with the value a trait's field has when the class
// implements the trait, and a class nested in the trait does that before the fields below it have values. This gives
// `value` to the classes declared in `outer` that are still missing it. `offset` is the field's in `trait`.
static void luaR_giveclassfield(lua_State* L, const Class* outer, Class* trait, uint32_t offset, const TValue* value)
{
    TString* name = trait->members[offset].name;
    // Luwu Tags (rfcs/tags.md): a class can have a different member with the name of a field for tags
    bool readbyclasses = luaR_placement(trait->members[offset].flags) != PlacementWord::Tags;

    for (uint32_t off = outer->fieldcount; off < outer->membercount; off++)
    {
        const TValue* member = &outer->slots[off - outer->fieldcount];
        if (!(outer->members[off].flags & LBC_CLASSMEMBER_NESTED))
            continue;

        // Luwu Tags (rfcs/tags.md): a tag has no declarations in it
        if (ttistag(member))
        {
            luaR_givetagfield(L, luaY_traitsof(L->global, member), trait, offset, value);
            continue;
        }

        // nil when the declaration hasn't run
        if (!ttisclass(member))
            continue;

        Class* nested = classvalue(member);
        luaR_giveclassfield(L, nested, trait, offset, value);
        if (!readbyclasses)
            continue;

        bool implements = false;
        bool overridden = false;
        for (uint32_t i = 0; i < nested->traitcount; i++)
        {
            implements = implements || nested->traits[i].trait == trait;
            overridden = overridden || luaR_overridesclassfield(nested->traits[i].trait, trait, name);
        }

        uint32_t target = luaR_classvalueoffset(nested, name);
        if (!implements || overridden || target == LUAR_NOMEMBER)
            continue;

        uint32_t flags = nested->members[target].flags;
        // only a field the class declares itself has LBC_CLASSMEMBER_HASDEFAULT (luaR_implementtraits)
        bool fromtrait = target >= nested->fieldcount && (flags & LBC_CLASSMEMBER_FIELD) && !(flags & LBC_CLASSMEMBER_HASDEFAULT);
        if (!fromtrait)
            continue;

        TValue* slot = &nested->slots[target - nested->fieldcount];
        if (!ttisnil(slot))
            continue;

        setobj(L, slot, value);
        luaC_barrier(L, nested, value);
    }
}

void luaR_setclassfield(lua_State* L, Class* classdef, const TValue* key, const Closure* cl, uint32_t offset, const TValue* value)
{
    uint32_t flags = classdef->members[offset].flags;
    bool isfield = offset >= classdef->fieldcount && (flags & LBC_CLASSMEMBER_FIELD);

    if (!isfield)
    {
        TValue classvalue;
        setclassvalue(L, &classvalue, classdef);
        luaG_indexerror(L, &classvalue, key);
    }

    luaR_checkprivateaccessfast(L, key, classdef, cl, offset);

    if (flags & LBC_CLASSMEMBER_CONST)
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, classdef, membername(key),
            luaG_errortext(L, "'%s' is a const field of class '%s' and can't be assigned", getstr(tsvalue(key)), getstr(classdef->name))
        );

    TValue* slot = &classdef->slots[offset - classdef->fieldcount];
    setobj(L, slot, value);
    luaC_barrier(L, classdef, value);
}

// allow(similar-code): Analysis reports the write as a type error and has no lua_State to raise with
l_noret luaR_sharedfieldwriteerror(lua_State* L, const Object* object, const TValue* key)
{
    const char* classname = getstr(object->lclass->name);
    TValue target;
    setobjectvalue(L, &target, const_cast<Object*>(object));
    luaG_raisemember(
        L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, &target, tsvalue(key),
        luaG_errortext(L, "%s.%s is shared between all objects of its class and cannot be mutated through this object; mutate it through class '%s' instead", classname, getstr(tsvalue(key)), classname)
    );
}

// Luwu Traits (rfcs/classes/traits.md): a constructor's table can't set a final field, which only its trait sets
static void luaR_checknotfinal(lua_State* L, const Object* object, uint32_t idx)
{
    const Class* classdef = object->lclass;
    if (classdef->members[idx].flags & LBC_CLASSMEMBER_FINAL)
        luaR_finalfieldwriteerror(L, object, classdef->members[idx].name);
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the value a POD constructor's
// table gives the field at `idx` by its position: an array item or a number key (`[2]`), or a string key spelling the
// position (`["2"]`)
static const TValue* luaR_positionalargument(lua_State* L, const Class* classdef, LuaTable* arg, uint32_t idx)
{
    for (int i = 0; i < classdef->objectpositioncount; i++)
    {
        if (classdef->objectpositions[i] != idx)
            continue;

        const TValue* value = luaH_getnum(arg, i + 1);
        if (!ttisnil(value))
            return value;

        // no allocation here runs the collector, so the key only has to live until the lookup
        char digits[16];
        snprintf(digits, sizeof(digits), "%d", i + 1);
        return luaH_getstr(arg, luaS_new(L, digits));
    }

    return luaO_nilobject;
}

void luaR_applyobjectfields(lua_State* L, Class* classdef, Object* object, LuaTable* arg)
{
    for (uint32_t idx = 0; idx < classdef->fieldcount; idx++)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait's per-object scoped field has no name (luaR_placescopedobjectfield)
        if (!classdef->members[idx].name)
            continue;

        // by going over the expected instance members instead of the passed table we ensure
        // that users can't add arbitrary properties to the object
        const TValue* value = luaH_getstr(arg, classdef->members[idx].name);

        if (ttisnil(value) && classdef->objectpositioncount > 0)
            value = luaR_positionalargument(L, classdef, arg, idx);

        // A field absent from the table (or explicitly nil) keeps whatever's already in
        // luaR_members(object)[idx] -- nil, or that field's default.
        if (!ttisnil(value))
        {
            luaR_checknotfinal(L, object, idx);
            setobj(L, &luaR_members(object)[idx], value);
        }
    }
}

// luaR_applyobjectfieldsslow with the reads made on behalf of `accessor` (NULL: native code).
static void luaR_applyobjectfieldsas(lua_State* L, Class* classdef, Object* object, const TValue* arg, const Closure* accessor)
{
    // `Point(nil)` constructs the same object as `Point()`.
    if (ttisnil(arg))
        return;

    // `arg` may live on the stack, and an __index metamethod can reallocate it, so work off a copy;
    // the original slot keeps the value alive for the GC.
    TValue source = *arg;

    luaL_checkstack(L, 1, "class constructor fields");
    setnilvalue(L->top);
    L->top++;

    for (uint32_t idx = 0; idx < classdef->fieldcount; idx++)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait's per-object scoped field has no name (luaR_placescopedobjectfield)
        if (!classdef->members[idx].name)
            continue;

        TValue key;
        setsvalue(L, &key, classdef->members[idx].name);

        // L->top - 1 is recomputed every iteration because the lookup can move the stack
        luaV_gettablefor(L, &source, &key, L->top - 1, accessor);
        const TValue* value = L->top - 1;

        // A field absent from the argument (or nil) keeps its default.
        if (!ttisnil(value))
        {
            luaR_checknotfinal(L, object, idx);
            setobj(L, &luaR_members(object)[idx], value);
            // An __index call can run the collector, so `object` may already be black. Once the next
            // field's lookup overwrites the stack slot, this member is the value's only reference, so
            // it needs the barrier.
            luaC_barrier(L, object, value);
        }
    }

    L->top--;
}

void luaR_applyobjectfieldsslow(lua_State* L, Class* classdef, Object* object, const TValue* arg)
{
    luaR_applyobjectfieldsas(L, classdef, object, arg, luaR_accessor(L));
}

// Initializes the object with the POD constructor, from the user-provided table at `args` mapping
// expected fields to values. Since classes can have 0 fields that need to be initialized we also allow
// Class() here as well (if class actually had fields they will be nil, or their default).
//
// Field defaults come from one of two places: constant defaults are serialized into the class shape
// and copied by luaR_newobject, while a class with any non-constant default (`= {}`, a call, ...)
// calls its synthesized `__defaults` closure here, since those have to be re-evaluated on every
// construction. Only the latter pays for a `lua_call` here.
static l_noret luaR_podargumentcounterror(lua_State* L, const Class* classdef, int nargs)
{
    luaG_wrongargumentcounterror(
        L, LUWU_ERRORAT_NEARESTLUA, nargs, "zero or one",
        luaG_errortext(L, "the default constructor for constructing a '%s' expected zero or one arguments (table mapping field names to values or nothing if class has 0 fields), got an incorrect number of arguments", getstr(classdef->name))
    );
}

// `__defaults`'s results at `results`: the class's own fields, which come first; the trait fields after them were already
// initialized by `__implements`
static void luaR_storepoddefaults(lua_State* L, Object* object, StkId results, uint32_t nresults)
{
    for (uint32_t idx = 0; idx < nresults; idx++)
        setobj(L, &luaR_members(object)[idx], &results[idx]);

    // `object` can be black by now, and the argument's __index calls after this can run the collector
    luaC_barrierfast(L, object);
}

// The fields of the constructor's argument, over the defaults
static void luaR_applypodargument(lua_State* L, Class* classdef, Object* object, const TValue* arg, const Closure* accessor)
{
    // The argument is a plain field bag in every realistic case, so read it with a direct string
    // lookup; only a table carrying a metatable (or a non-table) needs the generic __index-aware path.
    if (ttistable(arg) && hvalue(arg)->metatable == NULL)
    {
        luaR_applyobjectfields(L, classdef, object, hvalue(arg));
        // Preserve the GC invariant, moving barrier back once after writing multiple objects (similar to SETLIST)
        luaC_barrierfast(L, object);
    }
    else
    {
        luaR_applyobjectfieldsas(L, classdef, object, arg, accessor);
    }
}

static void luaR_initpodobjectny(lua_State* L, Class* classdef, Object* object, StkId args, int nargs, const Closure* accessor)
{
    if (nargs > 1)
        luaR_podargumentcounterror(L, classdef, nargs);

    // `__implements`, `__defaults` and `__index` can reallocate the stack
    ptrdiff_t argsslot = savestack(L, args);

    // Luwu Traits (rfcs/classes/traits.md): the trait fields come before the class's own field defaults
    if (classdef->podimplementsoffset != LUAR_NOMEMBER)
    {
        luaC_threadbarrier(L);
        luaD_checkstack(L, 2);

        StkId fn = L->top;
        setobj2s(L, fn, &classdef->slots[classdef->podimplementsoffset - classdef->fieldcount]);
        setobjectvalue(L, fn + 1, object);
        L->top = fn + 2;
        luaD_callny(L, fn, 0);
    }

    if (classdef->poddefaultsoffset != LUAR_NOMEMBER)
    {
        luaL_checkstack(L, 1, "class field defaults");

        ptrdiff_t resultsslot = savestack(L, L->top);
        setobj2s(L, L->top, &classdef->slots[classdef->poddefaultsoffset - classdef->fieldcount]);
        L->top++;
        lua_call(L, 0, LUA_MULTRET);

        // one value per field the class declares
        StkId results = restorestack(L, resultsslot);
        luaR_storepoddefaults(L, object, results, uint32_t(L->top - results));
        L->top = results;
    }

    // assume class has 0 fields to initialize or user wants all fields to be nil (or their default)
    if (nargs == 0)
        return;

    luaR_applypodargument(L, classdef, object, restorestack(L, argsslot), accessor);
}

// Initializes the object without letting `__implements`, `__defaults`, or an argument's `__index` yield: neither lua_newobject
// nor luaR_createobject has a continuation that finishes the object after one.
//
// A yield doesn't stop the C code that made the call: the call returns, and the C code carries on as if it had finished,
// reading results out of whatever the stack then holds. One C call level more than the thread was resumed with makes
// lua_yield refuse; an error unwinds that level with the rest (luaD_pcall and resume restore nCcalls).
void luaR_initpodobject(lua_State* L, Class* classdef, Object* object, StkId args, int nargs, const Closure* accessor)
{
    L->nCcalls++;
    luaR_initpodobjectny(L, classdef, object, args, nargs, accessor);
    L->nCcalls--;
}

void luaR_applyobjectargument(lua_State* L, Class* classdef, Object* object, const TValue* arg)
{
    // a table carrying a metatable needs the generic, __index-aware path
    if (LUAU_LIKELY(ttistable(arg) && hvalue(arg)->metatable == NULL))
    {
        luaR_applyobjectfields(L, classdef, object, hvalue(arg));
        // NEWOBJECT's APPLY form runs after the site's trait fields and defaults, which can run the collector and
        // leave `object` black while the argument table is still gray
        luaC_barrierfast(L, object);
        return;
    }

    // The argument's private fields are read with the rights of the code constructing the object. In the class's
    // constructor, that's the code that called the class: the nearest Lua frame below the constructor's.
    const Closure* accessor = isLua(L->ci) ? clvalue(L->ci->func) : NULL;
    if (accessor && accessor == classdef->constructor)
        accessor = luaR_accessorfrom(L, L->ci - 1);

    luaR_applyobjectfieldsas(L, classdef, object, arg, accessor);
}

Object* luaR_newobjectuninit(lua_State* L, Class* classdef)
{
    // See luaR_newobject: the same allocation, minus initializing the members. Only for a caller that
    // fills every one of them immediately, with nothing in between that could trigger a GC step --
    // traverseobject reads them all.
    uint32_t nummembers = classdef->fieldcount;
    uint32_t nativedatasize = classdef->nativedatasize;
    size_t size = nativedatasize == 0 ? luaR_objectsize(nummembers) : luaR_nativeallocsize(nummembers, nativedatasize);
    Object* object = luaM_newgco(L, Object, size, L->activememcat);
    luaC_init(L, object, LUA_TOBJECT);
    object->storagekind = nativedatasize == 0 ? LUAR_STORAGE_NONE : LUAR_STORAGE_NATIVE;
    object->lclass = classdef;
    object->numberofmembers = nummembers;
    classdef->stage = ClassStage::Constructed;

    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the data is zeroed, so a destructor can tell what construction
    // never got to
    if (LUAU_UNLIKELY(nativedatasize != 0))
    {
        LuauNativeData* native = luaR_nativedata(object);
        native->size = nativedatasize;
        native->dtor = classdef->nativedestructor;
        memset(native + 1, 0, nativedatasize);
    }
    return object;
}

Object* luaR_newobject(lua_State* L, Class* classdef)
{
    // The members live in the same allocation as the object itself (see luaR_objectsize): one GC
    // object per instance instead of two, which halves both the allocator traffic and the sweep cost
    // of constructing objects. Both the interpreter (luaR_members) and native code
    // (LUAR_OBJECT_MEMBERS_OFFSET) address them from the object pointer.
    Object* object = luaR_newobjectuninit(L, classdef);
    uint32_t nummembers = object->numberofmembers;

    // Initialize every member before anything can trigger a GC step, since traverseobject reads them
    // all. Constant defaults go straight in here, so the common case writes each member exactly once
    // rather than nil-filling and then overwriting.
    if (classdef->fielddefaults)
    {
        for (uint32_t idx = 0; idx < nummembers; idx++)
            setobj(L, &luaR_members(object)[idx], &classdef->fielddefaults[idx]);
    }
    else
    {
        for (uint32_t idx = 0; idx < nummembers; idx++)
            setnilvalue(&luaR_members(object)[idx]);
    }

    return object;
}

int luaR_createobject(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TCLASS);
    Class* classdef = classvalue(L->base);

    luaR_checktraitsimplemented(L, classdef);

    // Luwu Traits (rfcs/classes/traits.md): calling a trait calls its `__create` with the same arguments, and returns its
    // result, whatever it is. The trait stays in the first slot, which is how luaR_createobjectcont tells this path apart.
    if (classdef->istrait)
    {
        const TValue* create = luaR_traitcreate(L, classdef);
        int nargs = lua_gettop(L) - 1;

        luaL_checkstack(L, nargs + 1, "trait factory arguments");
        luaC_threadbarrier(L);

        StkId frame = L->top;
        setobj2s(L, frame, create);
        for (int i = 0; i < nargs; i++)
            setobj2s(L, frame + 1 + i, L->base + 1 + i);
        L->top = frame + 1 + nargs;

        return luaL_callyieldable(L, nargs, 1);
    }

    // Ensure a private constructor is only callable from within its own class.
    //
    // Construction happens on behalf of whoever called the class: for `pcall(SomeClass, ...)` the frame
    // below is `pcall`, and a builtin is not authority for anything (luaR_accessor). That authority
    // decides both whether a private constructor may be called and whether the POD constructor may read
    // an argument's private fields.
    const Closure* constructing = luaR_accessor(L);

    if (luaR_hasprivateconstructor(classdef))
        luaR_checkprivateconstructor(L, classdef, constructing);

    // Only a class without a compiled constructor gets here (luaR_prepareclasscall), and the compiler makes `__defaults`
    // and `__implements` together with that constructor
    if (!luaR_hasinit(classdef))
    {
        LUAU_ASSERT(classdef->poddefaultsoffset == LUAR_NOMEMBER && classdef->podimplementsoffset == LUAR_NOMEMBER);

        int nargs = lua_gettop(L) - 1;
        luaL_checkstack(L, 1, "class constructor");
        Object* object = luaR_newobject(L, classdef);
        setobjectvalue(L, L->top, object);
        L->top++;
        luaR_initpodobject(L, classdef, object, L->base + 1, nargs, constructing);
        lua_settop(L, nargs + 2);
        return 1;
    }

    Object* object = luaR_newobject(L, classdef);
    int numargs = lua_gettop(L);

    // The object goes on the stack first: it anchors it while `__init` runs, and it's the result once `__init` returns
    setobjectvalue(L, L->top, object);
    L->top++;
    int selfidx = lua_gettop(L);

    // Build __init's call frame directly. lua_pushvalue re-checks the index and the GC thread
    // barrier on every single argument, which is most of the cost of constructing an object.
    // __init's offset is fixed when the class is created, so it's read straight out of the class
    // rather than interning "__init" and hash-looking it up on every construction.
    LUAU_ASSERT(classdef->initoffset >= classdef->fieldcount);
    luaL_checkstack(L, numargs + 1, "class constructor arguments");
    luaC_threadbarrier(L);

    // the stack may have moved, so everything below is recomputed from the current base
    StkId frame = L->top;
    setobj2s(L, frame, &classdef->slots[classdef->initoffset - classdef->fieldcount]);
    setobj2s(L, frame + 1, L->base + selfidx - 1);

    for (int i = 1; i < numargs; i++)
        setobj2s(L, frame + 1 + i, L->base + i);

    L->top = frame + 1 + numargs;

    // Yieldable call: __init may suspend the coroutine (via coroutine.yield or a yielding C
    // function). On completion -- immediately or after a resume -- luaR_createobjectcont returns
    // the object. __init takes no results, so 'self' (selfidx) is left on top of the stack.
    return luaL_callyieldable(L, 1 + (numargs - 1), 0);
}

static int luaR_createobjectcont(lua_State* L, int status)
{
    // a call that raised takes this frame with it, so it's never continued after one
    LUAU_ASSERT(status == LUA_OK);

    // The value on top is the result of a trait's `__create`, or the object after a class's `__init`: `__init` is called with
    // zero expected results.
    return 1;
}

void luaR_freeclass(lua_State* L, Class* classdef, lua_Page* page)
{
    // Any of these is NULL when an allocation in luaR_newclass failed before it.
    uint32_t numberofstaticmembers = classdef->membercount - classdef->fieldcount;

    if (classdef->traits)
        luaM_freearray(L, classdef->traits, classdef->traitcount, ImplementedTrait, classdef->memcat);
    if (classdef->constantoverrides)
        luaM_freearray(L, classdef->constantoverrides, classdef->constantoverridecount, uint32_t, classdef->memcat);

    if (classdef->slots)
        luaM_freearray(L, classdef->slots, numberofstaticmembers, TValue, classdef->memcat);
    if (classdef->members)
        luaM_freearray(L, classdef->members, classdef->membercount, Member, classdef->memcat);
    if (classdef->valuemetamethods.records)
        luaM_freearray(L, classdef->valuemetamethods.records, classdef->valuemetamethods.count, Member, classdef->memcat);
    if (classdef->fielddefaults)
        luaM_freearray(L, classdef->fielddefaults, classdef->fieldcount, TValue, classdef->memcat);
    if (classdef->objectpositions)
        luaM_freearray(L, classdef->objectpositions, classdef->objectpositioncount, uint32_t, classdef->memcat);
    if (classdef->fastmethods)
        luaM_freearray(L, classdef->fastmethods, classdef->membercount, luaR_FastMethod, classdef->memcat);
    if (classdef->parameterfields)
        luaM_freearray(L, classdef->parameterfields, classdef->parametercount, uint32_t, classdef->memcat);
    if (classdef->valuepositions)
        luaM_freearray(L, classdef->valuepositions, classdef->valuepositioncount, uint32_t, classdef->memcat);
    luaM_freegco(L, classdef, classdef->istrait ? sizeof(Trait) : sizeof(Class), classdef->memcat, page);
}

void luaR_freeobject(lua_State* L, Object* object, lua_Page* page)
{
    // A block that buffers from `buffer` share goes to them, and the last one frees it
    if (LuauStorage* storage = luaR_storage(object))
    {
        if (storage->views > 0)
            storage->abandoned = 1;
        else
            luaM_free_(L, storage, luaR_storagesize(storage->capacity, storage->slotshift), object->memcat);
    }

    if (LuauMapStorage* storage = luaR_mapstorage(object))
        luaM_free_(L, storage, luaR_mapstoragesize(storage->capacity), object->memcat);

    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): like a userdata's destructor, this runs during the sweep, so it must
    // not run Luwu code or allocate GC objects
    if (LuauNativeData* native = luaR_nativedata(object))
    {
        if (native->dtor)
            native->dtor(L, native + 1);
    }
    luaM_freegco(L, object, luaR_objectallocsize(object), object->memcat, page);
}

// Luwu Traits (rfcs/classes/traits.md)

void luaR_checktraitsimplemented(lua_State* L, const Class* classdef)
{
    if (classdef->stage == ClassStage::AwaitingTraits)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_NEARESTLUA, LUWU_BUILTIN_ERR_INVALIDSTATE, classdef,
            luaG_errortext(L, "class '%s' can't be constructed until its traits are implemented", getstr(classdef->name))
        );
}

l_noret luaR_traitconstructionerror(lua_State* L, const Class* trait)
{
    // a NotCallable has the name of what was called, the kind of name, and the value
    TValue fields[3];
    setnilvalue(&fields[0]);
    setnilvalue(&fields[1]);
    setclassvalue(L, &fields[2], const_cast<Class*>(trait));
    luaG_raisewithvalues(
        L, LUWU_ERRORAT_NEARESTLUA, LUWU_BUILTIN_ERR_NOTCALLABLE, LUWU_NAME_NONE, fields, 3,
        luaG_errortext(L, "%s '%s' can't be called: it has no '__create'", luaR_kindname(trait), getstr(trait->name))
    );
}

// Luwu Traits (rfcs/classes/traits.md): `definer`, a class, trait, or tag, overrides `name`, a final member of `trait`
static l_noret luaR_finalmembererror(
    lua_State* L,
    const TValue* definer,
    const TString* name,
    const Class* trait
)
{
    TString* message = luaG_errortext(L, Luau::kFinalMemberErrorFormat, getstr(name), getstr(trait->name));
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_CONTRACTBROKEN, definer, message);
}

// The static member of `classdef` named `name`, or NULL when it has none.
static const TValue* luaR_findstaticmember(lua_State* L, const Class* classdef, const char* name)
{
    uint32_t offset = luaR_classvalueoffset(classdef, luaS_new(L, name));
    if (offset == LUAR_NOMEMBER || offset < classdef->fieldcount)
        return NULL;

    return &classdef->slots[offset - classdef->fieldcount];
}

const TValue* luaR_traitcreate(lua_State* L, const Class* trait)
{
    const TValue* create = luaR_findstaticmember(L, trait, "__create");
    if (!create || !ttisfunction(create))
        luaR_traitconstructionerror(L, trait);

    return create;
}

// A trait with parameters is never implied by a `needs` list: only the class passes trait arguments, so it has to list
// the trait itself. `__traitinit` takes `self`, then the trait's parameters.
static bool luaR_traithasparameters(lua_State* L, const Class* trait)
{
    const TValue* init = luaR_findstaticmember(L, trait, "__traitinit");
    // a builtin trait has a C `__traitinit` only to take its parameters
    return init && ttisfunction(init) && (clvalue(init)->isC || clvalue(init)->l.p->numparams > 1);
}

// A deep copy of `p` and every proto nested in it. The copy owns its instructions, so the member slot caches in them
// only ever see the one class the copy belongs to. Strings are immutable and shared. The copy is white and nothing
// here runs a GC step, so it survives until the caller anchors it.
static Proto* luaR_copyproto(lua_State* L, Proto* p)
{
    Proto* c = luaF_newproto(L);

    c->nups = p->nups;
    c->numparams = p->numparams;
    c->is_vararg = p->is_vararg;
    c->maxstacksize = p->maxstacksize;
    c->flags = uint8_t(p->flags & ~LPF_CLASS_UPVALUE); // upvalue 0 is the trait, and the copy belongs to a class
    c->source = p->source;
    c->debugname = p->debugname;
    c->userdata = p->userdata;
    c->linegaplog2 = p->linegaplog2;
    c->linedefined = p->linedefined;
    c->bytecodeid = p->bytecodeid;
    // The runtime inliner tells functions apart by funid, and this copy belongs to another class than `p` does
    c->funid = L->global->lastprotoid == 0 ? 0 : L->global->lastprotoid++;
    c->cost = p->cost;

    // Each size is set right after its array exists, so a failed allocation leaves a proto luaF_freeproto can free. An
    // empty array is NULL, which memcpy may not be given even for zero bytes.
    c->code = luaM_newarray(L, p->sizecode, Instruction, c->memcat);
    if (p->sizecode > 0)
        memcpy(c->code, p->code, sizeof(Instruction) * p->sizecode);
    c->sizecode = p->sizecode;
    c->codeentry = c->code;

    // A breakpoint replaces its instruction with LOP_BREAK, which reads the original opcode back from `debuginsn`. The
    // code was copied with any breakpoints in it, so the copy needs the original opcodes too.
    if (p->debuginsn)
    {
        c->debuginsn = luaM_newarray(L, p->sizecode, uint8_t, c->memcat);
        memcpy(c->debuginsn, p->debuginsn, p->sizecode);
    }

    c->k = luaM_newarray(L, p->sizek, TValue, c->memcat);
    for (int i = 0; i < p->sizek; i++)
        setnilvalue(&c->k[i]);
    c->sizek = p->sizek;

    c->p = luaM_newarray(L, p->sizep, Proto*, c->memcat);
    for (int i = 0; i < p->sizep; i++)
        c->p[i] = NULL;
    c->sizep = p->sizep;

    for (int i = 0; i < p->sizep; i++)
        c->p[i] = luaR_copyproto(L, p->p[i]);

    for (int i = 0; i < p->sizek; i++)
    {
        const TValue* k = &p->k[i];

        // DUPCLOSURE's closure constants are closures of this proto's children, which the copy has its own of
        int child = -1;
        if (ttisfunction(k) && !clvalue(k)->isC)
        {
            for (int j = 0; j < p->sizep && child < 0; j++)
                if (p->p[j] == clvalue(k)->l.p)
                    child = j;
        }

        if (child < 0)
        {
            setobj(L, &c->k[i], k);
            continue;
        }

        Closure* original = clvalue(k);
        Closure* copy = luaF_newLclosure(L, original->nupvalues, original->env, c->p[child]);
        for (int u = 0; u < original->nupvalues; u++)
            setobj(L, &copy->l.uprefs[u], &original->l.uprefs[u]);
        copy->preload = original->preload;
        setclvalue(L, &c->k[i], copy);
    }

    if (p->lineinfo)
    {
        c->lineinfo = luaM_newarray(L, p->sizelineinfo, uint8_t, c->memcat);
        memcpy(c->lineinfo, p->lineinfo, p->sizelineinfo);
        c->sizelineinfo = p->sizelineinfo;
        c->abslineinfo = (int*)(c->lineinfo + ((uint8_t*)p->abslineinfo - p->lineinfo));
    }

    c->locvars = luaM_newarray(L, p->sizelocvars, LocVar, c->memcat);
    if (p->sizelocvars > 0)
        memcpy(c->locvars, p->locvars, sizeof(LocVar) * p->sizelocvars);
    c->sizelocvars = p->sizelocvars;

    c->upvalues = luaM_newarray(L, p->sizeupvalues, TString*, c->memcat);
    if (p->sizeupvalues > 0)
        memcpy(c->upvalues, p->upvalues, sizeof(TString*) * p->sizeupvalues);
    c->sizeupvalues = p->sizeupvalues;

    if (p->typeinfo)
    {
        c->typeinfo = luaM_newarray(L, p->sizetypeinfo, uint8_t, c->memcat);
        memcpy(c->typeinfo, p->typeinfo, p->sizetypeinfo);
        c->sizetypeinfo = p->sizetypeinfo;
    }

    if (p->feedbackvec)
    {
        c->feedbackvec = luaM_newarray(L, p->feedbackvecsize, FeedbackVectorSlot, c->memcat);
        memcpy(c->feedbackvec, p->feedbackvec, sizeof(FeedbackVectorSlot) * p->feedbackvecsize);
        c->feedbackvecsize = p->feedbackvecsize;
    }

    return c;
}

// A trait function's copy for one implementing class: a new closure over a copy of its proto, sharing its upvalues.
static Closure* luaR_copytraitfunction(lua_State* L, const Closure* cl)
{
    LUAU_ASSERT(!cl->isC);

    Proto* p = luaR_copyproto(L, cl->l.p);
    p->traitorigin = cl->l.p->traitorigin ? cl->l.p->traitorigin : cl->l.p;
    p->trait = luaR_traitof(cl); // luaR_stamptraitcopy passes it on to the nested functions
    Closure* copy = luaF_newLclosure(L, cl->nupvalues, cl->env, p);
    for (int i = 0; i < cl->nupvalues; i++)
        setobj(L, &copy->l.uprefs[i], &cl->l.uprefs[i]);
    copy->preload = cl->preload;

    // the copy runs natively wherever the function it copies does
    if (L->global->ecb.functioncopied)
        L->global->ecb.functioncopied(L, cl->l.p, p);

    return copy;
}

// The function a trait's function member at `off` holds. A method's slot holds its dispatcher (see luaR_addclassmember),
// which holds the trait's own closure.
const TValue* luaR_traitownfunction(const Class* trait, uint32_t off)
{
    LUAU_ASSERT(off >= trait->fieldcount && off < trait->membercount);

    const TValue* fn = &trait->slots[off - trait->fieldcount];
    LUAU_ASSERT(ttisfunction(fn));
    if (luaR_istraitdispatcher(fn))
        fn = &clvalue(fn)->c.upvals[2];

    LUAU_ASSERT(ttisfunction(fn));
    return fn;
}

// `classdef`'s copy of the trait function `fn`, the trait's own closure: the copy the compiler made when the trait is
// declared in the same file (luaR_addcompiledtraitcopy), and otherwise a copy made now. Either way the caller stamps it
// with the class (luaR_stamptraitcopy). A C function belongs to no class, so every class shares it.
static Closure* luaR_classtraitfunction(lua_State* L, Class* classdef, const TValue* fn)
{
    if (clvalue(fn)->isC)
        return clvalue(fn);

    if (classdef->compiledcopies)
    {
        const TValue* compiled = luaH_get(classdef->compiledcopies, fn);
        if (!ttisnil(compiled))
            return clvalue(compiled);
    }

    return luaR_copytraitfunction(L, clvalue(fn));
}

// Luwu Traits (rfcs/classes/traits.md): whether a read qualified with `trait` reaches its member `name` at `offset` (nil
// when the trait has none): a function, or a scoped field. The VM's internal functions aren't reached.
static bool luaR_isqualifiable(lua_State* L, const Class* trait, uint32_t off, TString* name)
{
    if (off == LUAR_NOMEMBER || luaR_istraitinternal(name))
        return false;

    if (off < trait->fieldcount)
        return false;

    return !(trait->members[off].flags & LBC_CLASSMEMBER_FIELD) || luaR_isscoped(trait, off);
}

static const char* luaR_memberkind(bool isfield)
{
    return isfield ? "field" : "function";
}

static const char* luaR_visibilityname(uint32_t flags)
{
    return (flags & LBC_CLASSMEMBER_PRIVATE) ? "private" : "public";
}

// How deep a chain of `needs` luaR_checkneedscycles follows before giving up, like a C call depth limit
#define LUAR_MAX_NEEDS_DEPTH 200

// The marks luaR_checkneedscycles stores in its `state` table, which holds numbers
static const double LUAR_NEEDS_VISITING = 1;
static const double LUAR_NEEDS_DONE = 2;

// Raises for traits that need each other, naming every trait in the cycle in the order it goes: "traits 'A', 'B' and
// 'C' are codependent. ..." Analysis words its error the same way (codependentTraitsMessage).
static l_noret luaR_codependenterror(lua_State* L, Class* const* cycle, int count)
{
    char names[512] = {0};
    for (int i = 0; i < count; i++)
    {
        size_t used = strlen(names);
        const char* separator = "";
        if (i + 1 == count)
            separator = " and ";
        else if (i > 0)
            separator = ", ";

        snprintf(names + used, sizeof(names) - used, "%s'%s'", separator, getstr(cycle[i]->name));
    }

    luaG_contracterror(
        L, cycle[0],
        luaG_errortext(L, "traits %s are codependent. This is an unhealthy relationship; consider merging these traits or factoring out common members into a new trait", names)
    );
}

// Raises when `trait` is part of a cycle of `needs`. Traits that need each other are always implemented together, so
// they should be one trait. `edges` maps each trait to an array of the traits it needs; `state` marks the traits the
// search is inside of (LUAR_NEEDS_VISITING) and the ones already cleared (LUAR_NEEDS_DONE). `path` holds the traits the
// search is inside of, `trait` at `depth`, so a cycle can be named in full.
static void luaR_checkneedscycles(lua_State* L, LuaTable* edges, LuaTable* state, Class* trait, Class** path, int depth)
{
    if (depth >= LUAR_MAX_NEEDS_DEPTH)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_OVERFLOW, trait,
            luaG_errortext(L, "trait '%s' needs traits nested more than %d deep", getstr(trait->name), LUAR_MAX_NEEDS_DEPTH)
        );

    TValue key;
    setclassvalue(L, &key, trait);

    const TValue* list = luaH_get(edges, &key);
    if (!ttistable(list))
        return;

    path[depth] = trait;
    setnvalue(luaH_set(L, state, &key), LUAR_NEEDS_VISITING);

    for (int i = 1; i <= luaH_getn(hvalue(list)); i++)
    {
        Class* needed = classvalue(luaH_getnum(hvalue(list), i));

        TValue neededkey;
        setclassvalue(L, &neededkey, needed);
        const TValue* neededstate = luaH_get(state, &neededkey);

        if (ttisnumber(neededstate) && nvalue(neededstate) == LUAR_NEEDS_DONE)
            continue;

        if (ttisnumber(neededstate))
        {
            if (needed == trait)
                luaG_contracterror(L, trait, luaG_errortext(L, "trait '%s' needs itself", getstr(trait->name)));

            // `needed` is on the path, since the search is inside of it: the cycle runs from there to here
            int start = depth;
            while (start > 0 && path[start] != needed)
                start--;

            luaR_codependenterror(L, path + start, depth - start + 1);
        }

        luaR_checkneedscycles(L, edges, state, needed, path, depth + 1);
    }

    setnvalue(luaH_set(L, state, &key), LUAR_NEEDS_DONE);
}

// What a value that should be a trait is instead, for an error: "nil", "None", "true", "class 'Foo'", "a table",
// "an object". The single-valued types are named by their value, with no article.
static void luaR_describenontrait(lua_State* L, const TValue* t, char* buf, size_t size)
{
    if (ttisnil(t))
        snprintf(buf, size, "nil");
    else if (ttissymnone(t))
        snprintf(buf, size, "None");
    else if (ttisboolean(t))
        snprintf(buf, size, "%s", bvalue(t) ? "true" : "false");
    else if (ttisclass(t))
        snprintf(buf, size, "class '%s'", getstr(classvalue(t)->name));
    else
    {
        const char* name = luaT_objtypename(L, t);
        // strchr also finds the terminator, so an empty name is checked first
        bool startsWithVowel = name[0] != 0 && strchr("aeiouAEIOU", name[0]) != nullptr;
        snprintf(buf, size, "%s %s", startsWithVowel ? "an" : "a", name);
    }
}

// The name entry `i` of the running class statement's `implements` list was read from ("global 'Item'",
// "global 'mod.Item'", "field 'Item'", and with debug level 2 "upvalue 'Item'" or "local 'Item'"), found in the
// instruction that loaded its register. False when it wasn't read from a name the bytecode keeps. Only called for an
// error.
static bool luaR_implementsentryname(lua_State* L, uint32_t i, char* buf, size_t size)
{
    buf[0] = 0;

    if (!isLua(L->ci))
        return false;

    // the proto the frame is running, which `savedpc` points into: the closure's may have been promoted since it started
    Proto* p = FFlag::LuauCIProto ? L->ci->p : clvalue(L->ci->func)->l.p;
    const Instruction* implements = L->ci->savedpc - 2;

    bool inside = implements >= p->code && implements < p->code + p->sizecode;
    if (!inside || LUAU_INSN_OP(*implements) != LOP_NEWCLASSMEMBER || LUAU_INSN_B(*implements) != LBC_NEWCLASSMEMBER_IMPLEMENTS)
        return false;

    uint32_t reg = LUAU_INSN_C(*implements) + i;

    // the last instruction before the list that names the entry's register in operand A loaded it: the list's
    // expressions are plain names and indexing, with no branches between them
    const Instruction* loader = NULL;
    for (const Instruction* pc = p->code; pc < implements;)
    {
        int op = p->debuginsn ? p->debuginsn[pc - p->code] : LUAU_INSN_OP(*pc);
        if (LUAU_INSN_A(*pc) == reg)
            loader = pc;
        pc += Luau::getOpLength(LuauOpcode(op));
    }

    if (!loader)
        return false;

    int op = p->debuginsn ? p->debuginsn[loader - p->code] : LUAU_INSN_OP(*loader);

    if (op == LOP_GETGLOBAL || op == LOP_GETTABLEKS)
    {
        const TValue* k = &p->k[loader[1]];
        if (ttisstring(k))
            snprintf(buf, size, "%s '%s'", op == LOP_GETGLOBAL ? "global" : "field", svalue(k));
    }
    else if (op == LOP_GETIMPORT)
    {
        // the import path's names, as constant indices packed into the aux word (see BytecodeBuilder::getImportId)
        uint32_t aux = loader[1];
        uint32_t count = aux >> 30;
        uint32_t ids[3] = {(aux >> 20) & 1023, (aux >> 10) & 1023, aux & 1023};

        char path[256] = {0};
        for (uint32_t n = 0; n < count && n < 3; n++)
        {
            const TValue* k = ids[n] < uint32_t(p->sizek) ? &p->k[ids[n]] : NULL;
            if (!k || !ttisstring(k))
                return false;

            size_t used = strlen(path);
            snprintf(path + used, sizeof(path) - used, "%s%s", n > 0 ? "." : "", svalue(k));
        }

        snprintf(buf, size, "global '%s'", path);
    }
    else if (op == LOP_GETUPVAL)
    {
        int up = LUAU_INSN_B(*loader);
        if (up < p->sizeupvalues && p->upvalues[up])
            snprintf(buf, size, "upvalue '%s'", getstr(p->upvalues[up]));
    }
    else if (op == LOP_MOVE)
    {
        uint32_t source = LUAU_INSN_B(*loader);
        int pcindex = int(loader - p->code);

        for (int v = 0; v < p->sizelocvars; v++)
        {
            const LocVar& local = p->locvars[v];
            if (local.reg == source && local.startpc <= pcindex && pcindex < local.endpc)
                snprintf(buf, size, "local '%s'", getstr(local.varname));
        }
    }

    return buf[0] != 0;
}

// Luwu Traits (rfcs/classes/traits.md): who a list of traits is resolved for: a class, a trait (which collects the traits it
// needs), or a tag
struct TraitImplementer
{
    TString* name;
    Class* classdef; // NULL for a tag
    TString* tagfield;   // the field a tag's values hold, or NULL
    bool isvariant;      // a variant of the first trait listed
    TValue value;        // the class, trait, or tag

    bool istag() const
    {
        return !classdef;
    }

    bool istrait() const
    {
        return classdef && classdef->istrait;
    }

    // the placement word for what it makes: objects or tags
    PlacementWord instances() const
    {
        return classdef ? PlacementWord::Objects : PlacementWord::Tags;
    }
};

static TraitImplementer luaR_implementerof(lua_State* L, Class* classdef)
{
    TraitImplementer who = {classdef->name, classdef, NULL, classdef->isvariant, {}};
    setclassvalue(L, &who.value, classdef);
    return who;
}

// luaG_contracterror for a class, trait, or tag
static l_noret luaR_contracterror(lua_State* L, const TraitImplementer& who, TString* message)
{
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_CONTRACTBROKEN, &who.value, message);
}

// Raises for `function Trait.name` in `who` when `trait` has no function of that name
static l_noret luaR_noqualifiedfunctionerror(
    lua_State* L,
    const Class* trait,
    const TString* name,
    const TraitImplementer& who
)
{
    luaR_contracterror(
        L,
        who,
        luaG_errortext(
            L,
            "trait '%s' has no function '%s' for %s '%s' to implement",
            getstr(trait->name),
            getstr(name),
            who.istrait() ? "trait" : "class",
            getstr(who.name)
        )
    );
}

// Luwu Enums (rfcs/nested-declarations.md): raises unless `entry`, the `index`th entry of `user`'s `implements` or
// `needs` list, may be implemented or needed by it. Only an enum's variants may, through their first entry.
static void luaR_checkenumentry(lua_State* L, const TraitImplementer& user, const Trait* entry, int index)
{
    bool allowed = !entry->isenum || (user.isvariant && index == 0);
    if (allowed)
        return;

    luaR_contracterror(
        L, user,
        luaG_errortext(
            L,
            "%s '%s' can't %s %s '%s': only the variants declared in its body can",
            user.istag() ? "class" : luaR_kindname(user.classdef),
            getstr(user.name),
            user.istrait() ? "need" : "implement",
            luaR_kindname(entry),
            getstr(entry->name)
        )
    );
}

// Pushes the traits `who` implements onto the stack, the listed ones first, then the ones their `needs` lists imply,
// each once. Returns how many it pushed. Raises for a cycle of `needs`.
static int luaR_collecttraits(lua_State* L, const TraitImplementer& who, ptrdiff_t listedslot, uint32_t n)
{
    luaD_checkstack(L, int(n) + 3);

    // every trait's `needs`, for luaR_checkneedscycles
    LuaTable* edges = luaH_new(L, 0, int(n));
    sethvalue(L, L->top, edges);
    L->top++;

    LuaTable* seen = luaH_new(L, 0, int(n));
    sethvalue(L, L->top, seen);
    L->top++;

    int first = cast_int(L->top - L->base);

    for (uint32_t i = 0; i < n; i++)
    {
        const TValue* t = restorestack(L, listedslot) + i;

        if (!ttisclass(t) || !classvalue(t)->istrait)
        {
            char what[160];
            luaR_describenontrait(L, t, what, sizeof(what));

            char entry[320];
            if (luaR_implementsentryname(L, i, entry, sizeof(entry)))
                luaR_contracterror(
                    L, who,
                    luaG_errortext(L, "class '%s' implements %s, which is %s, not a trait", getstr(who.name), entry, what)
                );

            luaR_contracterror(
                L, who,
                luaG_errortext(
                    L,
                    "class '%s' can only implement traits, but entry %d of its 'implements' list is %s",
                    getstr(who.name),
                    int(i + 1),
                    what
                )
            );
        }

        if (!ttisnil(luaH_get(seen, t)))
            luaR_contracterror(
                L, who,
                luaG_errortext(L, "class '%s' lists trait '%s' more than once", getstr(who.name), getstr(classvalue(t)->name))
            );

        // collecting from a trait itself lists the trait (luaR_resolvetraitcopies)
        if (classvalue(t) != who.classdef)
            luaR_checkenumentry(L, who, luaR_astrait(classvalue(t)), int(i));

        setbvalue(luaH_set(L, seen, t), 1);
        setobj2s(L, L->top, t);
        L->top++;
    }

    // The queue is the stack itself: each trait's needed traits are appended after the traits already in it.
    for (int cur = first; cur < cast_int(L->top - L->base); cur++)
    {
        Trait* trait = luaR_astrait(classvalue(L->base + cur));
        const TValue* needs = luaR_findstaticmember(L, trait, "__needs");

        if (!needs && !trait->nativeneeds)
            continue;

        int resultsbase = cast_int(L->top - L->base);
        if (needs)
        {
            luaD_checkstack(L, 1);
            setobj2s(L, L->top, needs);
            L->top++;
            luaD_callny(L, L->top - 1, LUA_MULTRET);
        }
        else
        {
            int count = luaH_getn(trait->nativeneeds);
            luaD_checkstack(L, count);
            for (int i = 1; i <= count; i++)
            {
                setobj2s(L, L->top, luaH_getnum(trait->nativeneeds, i));
                L->top++;
            }
        }

        int end = cast_int(L->top - L->base);
        int keep = resultsbase;

        // No allocation below runs a collection step, but the call above may have blackened both tables.
        LuaTable* neededlist = luaH_new(L, end - resultsbase, 0);
        edges = hvalue(L->base + first - 2);
        TValue* edge = luaH_set(L, edges, L->base + cur);
        sethvalue(L, edge, neededlist);
        luaC_barriert(L, edges, L->base + cur);
        luaC_barriert(L, edges, edge);

        for (int r = resultsbase; r < end; r++)
        {
            const TValue* needed = L->base + r;
            seen = hvalue(L->base + first - 1);

            if (ttisclass(needed) && !classvalue(needed)->istrait)
                luaG_contracterror(
                    L, classvalue(L->base + cur),
                    luaG_errortext(L, "trait '%s' can't need class '%s': traits can only need other traits", getstr(classvalue(L->base + cur)->name), getstr(classvalue(needed)->name))
                );

            if (!ttisclass(needed))
            {
                char what[160];
                luaR_describenontrait(L, needed, what, sizeof(what));
                luaG_contracterror(
                    L, classvalue(L->base + cur),
                    luaG_errortext(L, "trait '%s' needs %s, which is not a trait", getstr(classvalue(L->base + cur)->name), what)
                );
            }

            luaR_checkenumentry(L, luaR_implementerof(L, classvalue(L->base + cur)), luaR_astrait(classvalue(needed)), r - resultsbase);

            setobj2t(L, luaH_setnum(L, neededlist, r - resultsbase + 1), needed);

            if (!ttisnil(luaH_get(seen, needed)))
                continue;

            // Only a class can pass a trait's arguments. The implementing class has to name both traits after
            // `implements` when one needs another with parameters.
            if (luaR_traithasparameters(L, classvalue(needed)))
            {
                if (who.istrait())
                    continue;

                luaR_contracterror(
                    L, who,
                    luaG_errortext(
                        L,
                        "class '%s' has to write '%s(...)' after 'implements' to pass the arguments of a trait that '%s' needs",
                        getstr(who.name),
                        getstr(classvalue(needed)->name),
                        getstr(classvalue(L->base + cur)->name)
                    )
                );
            }

            setbvalue(luaH_set(L, seen, needed), 1);
            luaC_barriert(L, seen, needed);
            setobj2s(L, L->base + keep, needed);
            keep++;
        }

        L->top = L->base + keep;
    }

    int numtraits = cast_int(L->top - L->base) - first;
    luaD_checkstack(L, 1);
    LuaTable* state = luaH_new(L, 0, numtraits);
    sethvalue(L, L->top, state);
    L->top++;

    Class* path[LUAR_MAX_NEEDS_DEPTH];
    for (int i = 0; i < numtraits; i++)
        luaR_checkneedscycles(L, hvalue(L->base + first - 2), state, classvalue(L->base + first + i), path, 0);

    L->top--;
    return numtraits;
}

// defined with the other expectation checks below
static void luaR_checkownexpectations(lua_State* L, LuaTable* edges, Class* trait);

// Whether one of `trait`'s members that implementing classes get needs an object: a field of each object, a function
// only objects read, or a method taking `self`. An enum always does: only its variants'
// objects implement it.
static bool luaR_traitneedsobject(const Class* trait)
{
    if (luaR_astrait(trait)->isenum)
        return true;

    for (uint32_t off = 0; off < trait->membercount; off++)
    {
        uint32_t flags = trait->members[off].flags;
        if (!trait->members[off].name || luaR_placement(flags).isTraitAlone())
            continue;

        bool isfield = off < trait->fieldcount || (flags & LBC_CLASSMEMBER_FIELD);
        bool onclassvalue = luaR_placement(flags).isPlacedOn(PlacementWord::Classes);
        bool takesself = !isfield && (flags & LBC_CLASSMEMBER_TAKESSELF);
        if (!onclassvalue || takesself)
            return true;
    }
    return false;
}

// Whether one of `trait`'s members doesn't reach the value of a trait that needs it: a member placed anywhere but
// `inherit(traits)` (`own` members are the trait's alone), or a method taking `self`. The value of a variant trait doesn't
// implement its enum either.
static bool luaR_traitnotontraits(const Class* trait)
{
    if (luaR_astrait(trait)->isenum)
        return true;

    for (uint32_t off = 0; off < trait->membercount; off++)
    {
        uint32_t flags = trait->members[off].flags;
        Placement placement = luaR_placement(flags);
        bool reachesothers = !placement.without(PlacementWord::Own).empty();
        if (!trait->members[off].name || !reachesothers)
            continue;

        bool isfield = off < trait->fieldcount || (flags & LBC_CLASSMEMBER_FIELD);
        bool takesself = !isfield && (flags & LBC_CLASSMEMBER_TAKESSELF);
        if (!placement.isPlacedOn(PlacementWord::Traits) || takesself)
            return true;
    }
    return false;
}

void luaR_resolvetraitcopies(lua_State* L, Trait* trait)
{
    if (trait->resolvestate != LUAR_TRAITCOPIES_PENDING)
        return;

    trait->resolvestate = LUAR_TRAITCOPIES_RESOLVING;
    ptrdiff_t oldtop = savestack(L, L->top);

    // Collecting from the trait itself gathers every trait it needs after it, checked like a class's `implements` list
    luaD_checkstack(L, 1);
    setclassvalue(L, L->top, trait);
    L->top++;
    int numtraits = luaR_collecttraits(L, luaR_implementerof(L, trait), savestack(L, L->top - 1), 1);
    int first = cast_int(L->top - L->base) - numtraits;
    luaR_checkownexpectations(L, hvalue(L->base + first - 2), trait);

    bool needsobject = luaR_traitneedsobject(trait);
    bool notontraits = luaR_traitnotontraits(trait);
    if (numtraits > 1)
    {
        trait->neededtraits = luaH_new(L, 0, numtraits - 1);
        luaC_objbarrier(L, trait, trait->neededtraits);
    }
    for (int i = 1; i < numtraits; i++)
    {
        Class* needed = classvalue(L->base + first + i);
        needsobject = needsobject || luaR_traitneedsobject(needed);
        notontraits = notontraits || luaR_traitnotontraits(needed);
        TValue* slot = luaH_set(L, trait->neededtraits, L->base + first + i);
        setnvalue(slot, i);

        // A static member's value is in its slot. A field of each object (`inherit(objects & traits)`) gives the copy its
        // constant default: the compiler refuses a computed one.
        for (uint32_t off = 0; off < needed->membercount; off++)
        {
            TString* name = needed->members[off].name;
            uint32_t flags = needed->members[off].flags;
            bool isfield = off < needed->fieldcount;
            bool fortraits = name && luaR_placement(flags).isPlacedOn(PlacementWord::Traits) && !(flags & LBC_CLASSMEMBER_EXPECTED);
            if (!fortraits || (isfield && !(flags & LBC_CLASSMEMBER_CONSTDEFAULT)))
                continue;

            // the trait's own member of the name wins
            if (luaR_classvalueoffset(trait, name) != LUAR_NOMEMBER)
                continue;

            if (!trait->copiesfromneeded)
            {
                trait->copiesfromneeded = luaH_new(L, 0, 4);
                luaC_objbarrier(L, trait, trait->copiesfromneeded);
                trait->copyowners = luaH_new(L, 0, 4);
                luaC_objbarrier(L, trait, trait->copyowners);
            }

            const TValue* by = luaH_getstr(trait->copyowners, name);
            if (ttisclass(by))
                luaG_contracterror(
                    L, trait,
                    luaG_errortext(L, "trait '%s' gets '%s' from both '%s' and '%s'; define it in '%s' to choose", getstr(trait->name), getstr(name), getstr(classvalue(by)->name), getstr(needed->name), getstr(trait->name))
                );

            const TValue* value = isfield ? &needed->fielddefaults[off] : &needed->slots[off - needed->fieldcount];
            luaD_checkstack(L, 1);
            setobj2s(L, L->top, value);
            L->top++;

            // A function is copied for the trait, like a class's copy of a trait's function. A method's slot holds the
            // dispatcher to the receiver's class, so the copy is of the trait's own closure.
            // A C function belongs to no trait, so every needing trait shares it.
            bool copied = !isfield && !(flags & LBC_CLASSMEMBER_FIELD) && ttisfunction(value);
            const TValue* own = copied ? luaR_traitownfunction(needed, off) : NULL;
            if (own && clvalue(own)->isC)
            {
                setobj2s(L, L->top - 1, own);
            }
            else if (own)
            {
                Closure* copy = luaR_copytraitfunction(L, clvalue(own));
                setclvalue(L, L->top - 1, copy);
                luaR_stamptraitcopy(L, copy, trait);
            }

            setobj2t(L, luaH_setstr(L, trait->copiesfromneeded, name), L->top - 1);
            luaC_barriert(L, trait->copiesfromneeded, L->top - 1);
            TValue* provider = luaH_setstr(L, trait->copyowners, name);
            setclassvalue(L, provider, needed);
            luaC_barriert(L, trait->copyowners, provider);
            L->top--;
        }
    }

    L->top = restorestack(L, oldtop);
    trait->needsobject = needsobject;
    trait->hasnontraitmembers = notontraits;
    trait->resolvestate = LUAR_TRAITCOPIES_RESOLVED;
}

int luaR_counttraits(lua_State* L, Class* cls)
{
    if (!cls->istrait)
        return int(cls->traitcount);

    Trait* trait = luaR_astrait(cls);
    luaR_resolvetraitcopies(L, trait);
    // code inside a `needs` list can ask for the traits of the trait being declared
    if (trait->resolvestate != LUAR_TRAITCOPIES_RESOLVED)
        luaG_raiseaboutclass(
            L, LUWU_ERRORAT_CALLER, LUWU_BUILTIN_ERR_INVALIDSTATE, cls,
            luaG_errortext(L, "can't list the traits of trait '%s' before its 'needs' list is read", getstr(cls->name))
        );

    int count = 0;
    for (int i = 0; trait->neededtraits && i < sizenode(trait->neededtraits); i++)
        count += ttisnil(gval(gnode(trait->neededtraits, i))) ? 0 : 1;
    return count;
}

Class* luaR_traitat(lua_State* L, const Class* cls, int index)
{
    if (!cls->istrait)
    {
        LUAU_ASSERT(index >= 1 && uint32_t(index) <= cls->traitcount);
        return cls->traits[index - 1].trait;
    }

    // maps each trait to its position
    const LuaTable* needed = luaR_astrait(const_cast<Class*>(cls))->neededtraits;
    for (int i = 0; needed && i < sizenode(needed); i++)
    {
        LuaNode* node = gnode(needed, i);
        if (ttisnil(gval(node)) || int(nvalue(gval(node))) != index)
            continue;

        TValue key;
        getnodekey(L, &key, node);
        return classvalue(&key);
    }

    LUAU_ASSERT(!"the trait needs fewer traits than `index`");
    return NULL;
}

const TValue* luaR_traitcopy(lua_State* L, Trait* trait, const TValue* key, const Closure* cl)
{
    TValue t;
    setclassvalue(L, &t, trait);

    if (!ttisstring(key))
        luaG_missingmembererror(L, &t, key);

    // `key` can be a stack slot, and resolving can run the trait's `__needs`, which can reallocate the stack
    TValue keycopy;
    setobj(L, &keycopy, key);
    TString* name = tsvalue(&keycopy);

    luaR_resolvetraitcopies(L, trait);

    const TValue* copy = trait->copiesfromneeded ? luaH_getstr(trait->copiesfromneeded, name) : luaO_nilobject;
    if (ttisnil(copy))
        luaG_missingmembererror(L, &t, &keycopy);

    // A private copy is read by the trait's code and the declaring trait's
    const Class* provider = classvalue(luaH_getstr(trait->copyowners, name));
    uint32_t offset = luaR_classvalueoffset(provider, name);
    bool isprivate = (provider->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
    bool owns = luaR_isnativeaccessor(cl) || luaR_closureownsprivateaccess(trait, cl) || luaR_iswrittenin(cl, provider);
    if (isprivate && !owns)
        luaG_privateaccesserror(L, &keycopy, trait, luaR_ownerof(cl));

    return copy;
}

// Luwu Traits (rfcs/classes/traits.md): whether the member at `off` is read through the class value only, on a class that
// makes `instances`. `c` is that class, or a trait it implements.
static bool luaR_isstaticat(const Class* c, uint32_t off, PlacementWord instances)
{
    return off >= c->fieldcount && luaR_placement(luaR_classsideflags(c, off, instances)).isValueOnly();
}

const char* luaR_staticmemberkind(const Class* classdef, TString* name)
{
    uint32_t off = luaR_classvalueoffset(classdef, name);
    if (off == LUAR_NOMEMBER)
        return NULL;

    // a private member's name stays out of errors raised outside its class
    bool isstatic = off >= classdef->fieldcount && luaR_placement(classdef->members[off].flags).isValueOnly();
    bool publicstatic = isstatic && (classdef->members[off].flags & LBC_CLASSMEMBER_PRIVATE) == 0;
    if (!publicstatic)
        return NULL;

    return (classdef->members[off].flags & LBC_CLASSMEMBER_FIELD) ? "field" : "function";
}

// The offset of `trait`'s member `name`. It's the one the trait value reads when `classvalue` is set. Otherwise it's the one
// `instances` (objects or tags) read. They differ when a static member and an object field have one name
// (Member::nextnamesake). The trait has a member of that name.
static uint32_t luaR_traitmemberoffset(const Class* trait, TString* name, bool classvalue, PlacementWord instances)
{
    uint32_t offset = classvalue ? luaR_classvalueoffset(trait, name) : luaR_instanceoffset(trait, name, instances);
    LUAU_ASSERT(offset != LUAR_NOMEMBER);
    return offset;
}

// Luwu Traits (rfcs/classes/traits.md): whether the member at `off` is a metamethod that class or trait values use as theirs
static bool luaR_isvaluemetamethodat(const Class* c, uint32_t off)
{
    return (c->members[off].flags & LBC_CLASSMEMBER_VALUEMETAMETHOD) != 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether the member at `off` is a metamethod that only objects or tags use as theirs
static bool luaR_isinstancemetamethodat(const Class* c, uint32_t off)
{
    TString* name = c->members[off].name;
    const Luau::ClassMemberName* special = name && luaR_hasreservedprefix(name) ? Luau::findClassMemberName(getstr(name)) : NULL;
    bool metamethod = special && special->kind == Luau::ClassMemberNameKind::Metamethod;
    return metamethod && !luaR_isvaluemetamethodat(c, off) && luaR_placement(c->members[off].flags).isOnInstances();
}

// Luwu Traits (rfcs/classes/traits.md): whether the member at `off` is a metamethod of objects or tags, next to one of the
// same name that a trait gives the class value. `addedstatics` has the names of the static members the traits add.
static bool luaR_isbesidevaluemetamethod(const Class* c, uint32_t off, LuaTable* addedstatics)
{
    return luaR_isinstancemetamethodat(c, off) && !ttisnil(luaH_getstr(addedstatics, c->members[off].name));
}

// Luwu Traits (rfcs/classes/traits.md): the offset of the member of `who` named `name` that the member at `off` of `trait`
// meets, to override or clash with, or LUAR_NOMEMBER. A static member and a member only objects read of the same name don't meet.
// Luwu Tags (rfcs/tags.md): a tag's only member is the field its values hold, at offset 0.
static uint32_t luaR_counterpart(const TraitImplementer& who, TString* name, const Class* trait, uint32_t off)
{
    const PlacementWord instances = who.instances();
    bool isstatic = luaR_isstaticat(trait, off, instances);
    if (who.istag())
        return !isstatic && who.tagfield == name ? 0 : LUAR_NOMEMBER;

    const Class* classdef = who.classdef;
    uint32_t offset = isstatic ? luaR_classvalueoffset(classdef, name) : luaR_memberoffset(classdef, name);
    if (offset == LUAR_NOMEMBER)
        return offset;

    bool apart = false;
    if (isstatic)
        // the class value reads a metamethod of objects by name, but doesn't use it as an operator
        apart = luaR_isobjectsonlyat(classdef, offset) || (luaR_isvaluemetamethodat(trait, off) && !luaR_isvaluemetamethodat(classdef, offset));
    else
        apart = luaR_isobjectsonlyat(trait, off) && luaR_isstaticat(classdef, offset, instances);

    return apart ? LUAR_NOMEMBER : offset;
}

// Whether `from` needs `to`, directly or through the traits it needs. `edges` maps each trait to an array of the traits
// it needs (luaR_collecttraits, which refused cycles and chains deeper than LUAR_MAX_NEEDS_DEPTH, so this ends at that
// depth). `visited` holds the traits already searched, so a graph with many diamonds is walked once.
static bool luaR_traitneeds(lua_State* L, LuaTable* edges, LuaTable* visited, Class* from, Class* to)
{
    TValue key;
    setclassvalue(L, &key, from);
    setbvalue(luaH_set(L, visited, &key), 1);

    const TValue* list = luaH_get(edges, &key);
    if (!ttistable(list))
        return false;

    for (int i = 1; i <= luaH_getn(hvalue(list)); i++)
    {
        Class* needed = classvalue(luaH_getnum(hvalue(list), i));
        if (needed == to)
            return true;

        TValue neededkey;
        setclassvalue(L, &neededkey, needed);
        if (ttisnil(luaH_get(visited, &neededkey)) && luaR_traitneeds(L, edges, visited, needed, to))
            return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): whether the member at `off` is a field, of each object or on the class value
static bool luaR_isfieldat(const Class* c, uint32_t off)
{
    return off < c->fieldcount || (c->members[off].flags & LBC_CLASSMEMBER_FIELD) != 0;
}

// Luwu Traits (rfcs/classes/traits.md): who reads a static member on a class that makes `instances`. A trait's member is
// placed by the class's copy of it.
static Placement luaR_classsideplacement(const Class* c, uint32_t off, PlacementWord instances)
{
    return luaR_placement(c->members[off].flags).in(c->istrait).copiedToClass(instances);
}

// Luwu Traits (rfcs/classes/traits.md): where a class that makes `instances` has the member at `off`, as messages name it
static const char* luaR_placementname(const Class* c, uint32_t off, PlacementWord instances)
{
    if (off < c->fieldcount)
        return "a field of each object";

    PlacementKeyword keyword = Luau::keywordOf(luaR_classsideplacement(c, off, instances));
    if (keyword != PlacementKeyword::None)
        return Luau::toString(keyword);

    return instances == PlacementWord::Tags ? "'inherit(tags)'" : "'inherit(objects)'";
}

// Luwu Traits (rfcs/classes/traits.md): whether two members are in the same place on a class that makes `instances`. The
// places are each object, and a static slot read by the class value, by objects, or by both.
static bool luaR_sameplacement(
    const Class* a,
    uint32_t aoff,
    const Class* b,
    uint32_t boff,
    PlacementWord instances
)
{
    bool aobject = aoff < a->fieldcount;
    bool bobject = boff < b->fieldcount;
    if (aobject || bobject)
        return aobject == bobject;

    // whether a trait's or class's value reads it by name depends on whether the value has a metamethod of that name
    if (luaR_isinstancemetamethodat(a, aoff) && luaR_isinstancemetamethodat(b, boff))
        return true;

    return luaR_classsideplacement(a, aoff, instances) == luaR_classsideplacement(b, boff, instances);
}

// Luwu Traits (rfcs/classes/traits.md): the member of `who` at `off` (luaR_counterpart), as the traits it implements see it
struct ImplementerMember
{
    uint32_t flags;
    bool isfield;
    bool sameplacement; // it's in the same place as the trait's member it meets
};

// The member of `who` at `off`. It meets the member at `traitoff` of `trait`.
static ImplementerMember luaR_implementermember(const TraitImplementer& who, uint32_t off, const Class* trait, uint32_t traitoff)
{
    // Luwu Tags (rfcs/tags.md): the traits can expect the tag's field. The field is const and always has a value.
    if (who.istag())
        return {
            LBC_CLASSMEMBER_FIELD | LBC_CLASSMEMBER_TAGS | LBC_CLASSMEMBER_HASDEFAULT | LBC_CLASSMEMBER_CONST,
            /* isfield= */ true,
            /* sameplacement= */ traitoff < trait->fieldcount,
        };

    const Class* classdef = who.classdef;
    return {
        classdef->members[off].flags,
        luaR_isfieldat(classdef, off),
        luaR_sameplacement(trait, traitoff, classdef, off, who.instances()),
    };
}

// Of the traits in `providers` (an array, in attachment order) that all provide `name`, the one whose
// member the class gets: the one that needs every other. Raises when there is none, or when the override breaks what the
// overridden trait promised: the member is `final`, a field where the override is a function (or the other way around),
// or public where the override isn't; or a field's constness differs.
static Class* luaR_overridingtrait(
    lua_State* L,
    LuaTable* edges,
    LuaTable* providers,
    const TraitImplementer& who,
    TString* name,
    bool isstatic
)
{
    const PlacementWord instances = who.instances();
    int count = luaH_getn(providers);
    auto providerat = [&](int i)
    {
        return classvalue(luaH_getnum(providers, i));
    };

    // one table of visited traits, emptied for each search
    luaD_checkstack(L, 1);
    LuaTable* visited = luaH_new(L, 0, 0);
    sethvalue(L, L->top, visited);
    L->top++;

    auto needs = [&](Class* from, Class* to)
    {
        luaH_clear(visited);
        return luaR_traitneeds(L, edges, visited, from, to);
    };

    Class* winner = NULL;
    for (int i = 1; i <= count && !winner; i++)
    {
        bool needsall = true;
        for (int j = 1; j <= count && needsall; j++)
            needsall = i == j || needs(providerat(i), providerat(j));

        if (needsall)
            winner = providerat(i);
    }

    // the clash reported names the first two providers neither of which needs the other
    if (!winner)
    {
        for (int i = 1; i <= count; i++)
        {
            for (int j = i + 1; j <= count; j++)
            {
                bool related = needs(providerat(i), providerat(j)) || needs(providerat(j), providerat(i));
                if (related)
                    continue;

                const Class* a = providerat(i);
                const Class* b = providerat(j);

                // defining a final member in the class wouldn't settle the clash
                const Class* clashing[] = {a, b};
                for (const Class* provider : clashing)
                {
                    if (provider->members[luaR_traitmemberoffset(provider, name, isstatic, instances)].flags & LBC_CLASSMEMBER_FINAL)
                        luaR_finalmembererror(L, &who.value, name, provider);
                }

                luaR_contracterror(
                    L, who,
                    luaG_errortext(
                        L,
                        "traits '%s' and '%s' both provide '%s' and neither needs the other; define '%s' in class '%s' to choose",
                        getstr(a->name),
                        getstr(b->name),
                        getstr(name),
                        getstr(name),
                        getstr(who.name)
                    )
                );
            }
        }
    }

    LUAU_ASSERT(winner);
    uint32_t winneroff = luaR_traitmemberoffset(winner, name, isstatic, instances);
    uint32_t winnerflags = winner->members[winneroff].flags;

    for (int i = 1; i <= count; i++)
    {
        const Class* overridden = providerat(i);
        if (overridden == winner)
            continue;

        uint32_t off = luaR_traitmemberoffset(overridden, name, isstatic, instances);
        uint32_t flags = overridden->members[off].flags;
        bool isfield = luaR_isfieldat(overridden, off);
        bool winnerisfield = luaR_isfieldat(winner, winneroff);

        if (flags & LBC_CLASSMEMBER_FINAL)
        {
            TValue definer;
            setclassvalue(L, &definer, const_cast<Class*>(winner));
            luaR_finalmembererror(L, &definer, name, overridden);
        }

        if (isfield != winnerisfield)
            luaG_contracterror(
                L, winner,
                luaG_errortext(L, "trait '%s' can't redefine '%s' as a %s: it is a %s in trait '%s'", getstr(winner->name), getstr(name), luaR_memberkind(winnerisfield), luaR_memberkind(isfield), getstr(overridden->name))
            );

        if (!luaR_sameplacement(overridden, off, winner, winneroff, instances))
            luaG_contracterror(
                L, winner,
                luaG_errortext(
                    L,
                    "'%s' must be %s in trait '%s' to override it from trait '%s'",
                    getstr(name),
                    luaR_placementname(overridden, off, instances),
                    getstr(winner->name),
                    getstr(overridden->name)
                )
            );

        if ((flags ^ winnerflags) & LBC_CLASSMEMBER_PRIVATE)
            luaG_contracterror(
                L, winner,
                luaG_errortext(L, "'%s' must be %s in trait '%s' to override it from trait '%s'", getstr(name), luaR_visibilityname(flags), getstr(winner->name), getstr(overridden->name))
            );

        if (isfield && ((flags ^ winnerflags) & LBC_CLASSMEMBER_CONST))
            luaG_contracterror(
                L, winner,
                luaG_errortext(L, "'%s' must be %s in trait '%s' to override it from trait '%s'", getstr(name), (flags & LBC_CLASSMEMBER_CONST) ? "const" : "non-const", getstr(winner->name), getstr(overridden->name))
            );

        // the parser refuses a trait field without a value, so an overriding one always has one (see the class's own
        // override in luaR_resolvetraits for why it matters)
        LUAU_ASSERT(off >= overridden->fieldcount || (winnerflags & LBC_CLASSMEMBER_HASDEFAULT));
    }

    L->top--;
    return winner;
}

// Luwu Tags (rfcs/tags.md): a tag without a class can't have the fields `trait` gives or expects of its values
static l_noret luaR_bodylesstagfielderror(lua_State* L, const TraitImplementer& who, const Class* trait)
{
    luaR_contracterror(
        L, who,
        luaG_errortext(
            L,
            "'%s' cannot implement '%s' because it cannot have fields; consider making it a class instead",
            getstr(who.name),
            getstr(trait->name)
        )
    );
}

// "missing field 'x' required for 'C' to implement 'T'"; `name` is NULL for a constructor
static l_noret luaR_traitmissingerror(
    lua_State* L,
    const char* kind,
    TString* name,
    const TraitImplementer& who,
    const Class* trait
)
{
    if (!name)
        luaR_contracterror(
            L, who,
            luaG_errortext(L, "missing %s required for '%s' to implement '%s'", kind, getstr(who.name), getstr(trait->name))
        );

    if (strcmp(kind, "field") == 0 && who.istag() && !who.tagfield)
        luaR_bodylesstagfielderror(L, who, trait);

    luaR_contracterror(
        L, who,
        luaG_errortext(L, "missing %s '%s' required for '%s' to implement '%s'", kind, getstr(name), getstr(who.name), getstr(trait->name))
    );
}

// "'x' must be public for 'C' to implement 'T'"
static l_noret luaR_traitrequirementerror(
    lua_State* L,
    TString* name,
    const char* requirement,
    const TraitImplementer& who,
    const Class* trait
)
{
    luaR_contracterror(
        L, who,
        luaG_errortext(L, "'%s' must be %s for '%s' to implement '%s'", getstr(name), requirement, getstr(who.name), getstr(trait->name))
    );
}

// Luwu Traits (rfcs/classes/traits.md): whether `c` defines `name` as a member its value reads, which meets an `expect own`
static bool luaR_definesown(const Class* c, TString* name)
{
    // metamethods of class and trait values are in their metatables and have no member slot
    if (luaR_findvaluemetamethod(c, name))
        return true;

    uint32_t offset = luaR_classvalueoffset(c, name);
    if (offset == LUAR_NOMEMBER || offset < c->fieldcount)
        return false;

    uint32_t flags = c->members[offset].flags;
    return luaR_placement(flags).isOnValue() && !(flags & LBC_CLASSMEMBER_EXPECTED);
}

// Luwu Traits (rfcs/classes/traits.md): raises unless `trait` defines, as its own, each member a trait it needs directly expects
// of the traits needing it (`expect trait to implement own`). `edges` maps each trait to the traits it needs
// (luaR_collecttraits).
static void luaR_checkownexpectations(lua_State* L, LuaTable* edges, Class* trait)
{
    TValue key;
    setclassvalue(L, &key, trait);
    const TValue* list = luaH_get(edges, &key);
    if (!ttistable(list))
        return;

    for (int n = 1; n <= luaH_getn(hvalue(list)); n++)
    {
        const Class* needed = classvalue(luaH_getnum(hvalue(list), n));

        for (uint32_t off = needed->fieldcount; off < needed->membercount; off++)
        {
            TString* name = needed->members[off].name;
            uint32_t flags = needed->members[off].flags;
            Placement placement = luaR_placement(flags);
            bool ownexpected = name && (flags & LBC_CLASSMEMBER_EXPECTED) && placement.isPlacedOn(PlacementWord::Own) && !luaR_istraitinternal(name) &&
                               placement.isTraitAlone() && luaR_expecttarget(needed, off) == LBC_EXPECTTARGET_TRAIT;
            if (!ownexpected)
                continue;

            uint32_t own = luaR_classvalueoffset(trait, name);
            bool hasslot = own != LUAR_NOMEMBER && own >= trait->fieldcount &&
                           luaR_placement(trait->members[own].flags).isPlacedOn(PlacementWord::Own) && !(trait->members[own].flags & LBC_CLASSMEMBER_EXPECTED);
            bool defined = hasslot || luaR_findvaluemetamethod(trait, name);
            if (!defined)
                luaG_contracterror(
                    L, trait,
                    luaG_errortext(L, "Define 'own %s' in trait '%s': every trait that needs '%s' has to", getstr(name), getstr(trait->name), getstr(needed->name))
                );
        }
    }
}

// Luwu Traits (rfcs/classes/traits.md): raises unless `listed`, a trait `classdef` implements directly, has each member a
// trait it needs expects of the traits needing it (`expect inherit(traits)`), directly or through other traits. The
// member is the trait's own or a copy from a trait between them, so a trait in between that gives the member to the traits
// needing it (`inherit(traits)`) meets the expectation for them. `edges` maps each trait to the traits it needs
// (luaR_collecttraits), and `seen` holds the traits already checked.
static void luaR_checkforwardedexpectations(
    lua_State* L,
    LuaTable* edges,
    LuaTable* seen,
    const TraitImplementer& who,
    Class* listed,
    Class* trait
)
{
    TValue key;
    setclassvalue(L, &key, trait);
    const TValue* list = luaH_get(edges, &key);
    if (!ttistable(list))
        return;

    for (int n = 1; n <= luaH_getn(hvalue(list)); n++)
    {
        Class* needed = classvalue(luaH_getnum(hvalue(list), n));
        TValue neededkey;
        setclassvalue(L, &neededkey, needed);
        TValue* mark = luaH_set(L, seen, &neededkey);
        if (!ttisnil(mark))
            continue;
        setbvalue(mark, true);

        for (uint32_t off = 0; off < needed->membercount; off++)
        {
            TString* name = needed->members[off].name;
            uint32_t flags = needed->members[off].flags;
            bool fortraits = name && (flags & LBC_CLASSMEMBER_EXPECTED) && luaR_placement(flags).isPlacedOn(PlacementWord::Traits);
            if (!fortraits)
                continue;

            bool copied = luaR_astrait(listed)->copiesfromneeded && !ttisnil(luaH_getstr(luaR_astrait(listed)->copiesfromneeded, name));
            if (!copied && !luaR_definesown(listed, name))
                luaG_contracterror(
                    L, listed,
                    luaG_errortext(
                        L,
                        "Define 'own %s' in trait '%s' for class '%s': every trait that needs '%s' has to",
                        getstr(name),
                        getstr(listed->name),
                        getstr(who.name),
                        getstr(needed->name)
                    )
                );
        }

        luaR_checkforwardedexpectations(L, edges, seen, who, listed, needed);
    }
}

// Raises unless every expectation of the traits is met by the one implementing them, whoever provides the member: `who`
// itself, or another trait. `added` is ResolvedTraits::added.
static void luaR_checktraitexpectations(lua_State* L, const TraitImplementer& who, StkId traits, int numtraits, LuaTable* const* added)
{
    const PlacementWord instances = who.instances();

    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = classvalue(traits + i);

        // An expected `__init` asks for a constructor: an `__init` function or a primary constructor. The trait's code can
        // then construct the class with the arguments it expects (Analysis checks those). The constructor may be private
        // because code in a trait may call the private constructor of a class implementing it. The loop below skips
        // `__init` because the slot has no name in `members` (see luaR_sealclassshape).
        bool expectsinit = (trait->members[luaR_initslot(L, trait)].flags & LBC_CLASSMEMBER_EXPECTED) != 0;
        bool hasinit = who.classdef && luaR_hasinit(who.classdef);
        if (expectsinit && !hasinit)
            luaR_traitmissingerror(L, "constructor", NULL, who, trait);

        for (uint32_t off = 0; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            uint32_t expected = trait->members[off].flags;

            // a scoped expectation is met by a qualified implementation (luaR_implementqualified), and one only needing
            // traits get by the traits the class implements (luaR_checkforwardedexpectations)
            Placement placement = luaR_placement(luaR_classsideflags(trait, off, instances));
            bool fortraitsonly = placement.isPlacedOn(PlacementWord::Traits) && placement.isTraitAlone();
            if (!name || !(expected & LBC_CLASSMEMBER_EXPECTED) || luaR_isscoped(trait, off) || fortraitsonly)
                continue;

            // Luwu Tags (rfcs/tags.md): `expect inherit(tags)` asks nothing of a class that makes objects, and `expect
            // inherit(objects)` nothing of a tag
            if (placement.empty())
                continue;

            // `expect own`: whoever implements the trait defines the member as its own, the class on its value or a trait
            // needing this one. `expect trait to implement own` is the needing traits' alone (luaR_checkownexpectations).
            if (placement.isTraitAlone())
            {
                uint8_t target = luaR_expecttarget(trait, off);
                if (target == LBC_EXPECTTARGET_TRAIT)
                    continue;

                bool byTrait = false;
                for (int t = 0; t < numtraits && target != LBC_EXPECTTARGET_CLASS; t++)
                    byTrait |= classvalue(traits + t) != trait && luaR_definesown(classvalue(traits + t), name);

                bool byclass = who.classdef && luaR_definesown(who.classdef, name);
                if (!byTrait && !byclass)
                    luaR_traitmissingerror(L, luaR_memberkind(luaR_isfieldat(trait, off)), name, who, trait);
                continue;
            }

            bool isfield = luaR_isfieldat(trait, off);
            bool foundisfield = false;
            bool isplaceholder = false;
            uint32_t flags = 0;
            // the position of a class's or trait's member that meets the expectation, or LUAR_NOMEMBER for a tag's
            uint32_t foundposition = LUAR_NOMEMBER;
            // whether the member that meets the expectation is where the trait wants it
            bool sameplacement = true;

            bool isstatic = luaR_isstaticat(trait, off, instances);
            uint32_t own = luaR_counterpart(who, name, trait, off);
            const TValue* provider = luaH_getstr(added[isstatic], name);
            // a metamethod that the class defines for its class value is a public function and has no member slot to compare
            bool ownmetamethod = isstatic && who.classdef && luaR_findvaluemetamethod(who.classdef, name);

            if (ownmetamethod)
            {
                LUAU_ASSERT(!isfield);
            }
            else if (own != LUAR_NOMEMBER)
            {
                ImplementerMember member = luaR_implementermember(who, own, trait, off);
                foundisfield = member.isfield;
                sameplacement = member.sameplacement;
                flags = member.flags;
                if (who.classdef)
                    foundposition = who.classdef->members[own].position;
            }
            else if (ttisclass(provider))
            {
                // the member as it will be placed: access and constness carry over from the providing trait
                const Class* foundclass = classvalue(provider);
                uint32_t foundoff = luaR_traitmemberoffset(foundclass, name, isstatic, instances);
                foundisfield = luaR_isfieldat(foundclass, foundoff);
                sameplacement = luaR_sameplacement(trait, off, foundclass, foundoff, instances);
                flags = foundclass->members[foundoff].flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_CONST);
                foundposition = foundclass->members[foundoff].position;
            }
            else if (ttisboolean(provider))
            {
                isplaceholder = true;
            }
            else
            {
                luaR_traitmissingerror(L, luaR_memberkind(isfield), name, who, trait);
            }

            // `expect class to implement` and `expect trait to implement` say who may provide the member
            bool classprovides = ownmetamethod || own != LUAR_NOMEMBER;
            if (luaR_expecttarget(trait, off) == LBC_EXPECTTARGET_TRAIT && classprovides)
                luaR_contracterror(
                    L, who,
                    luaG_errortext(
                        L,
                        "class '%s' can't provide '%s': only traits that need '%s' can",
                        getstr(who.name),
                        getstr(name),
                        getstr(trait->name)
                    )
                );

            if (luaR_expecttarget(trait, off) == LBC_EXPECTTARGET_CLASS && !classprovides && ttisclass(provider))
                luaG_contracterror(
                    L, classvalue(provider),
                    luaG_errortext(
                        L,
                        "trait '%s' can't provide '%s': only classes implementing '%s' can",
                        getstr(classvalue(provider)->name),
                        getstr(name),
                        getstr(trait->name)
                    )
                );

            if (foundisfield != isfield)
                luaR_traitrequirementerror(L, name, isfield ? "a field" : "a function", who, trait);

            if (!sameplacement)
                luaR_traitrequirementerror(L, name, luaR_placementname(trait, off, instances), who, trait);

            if (isplaceholder && !(expected & LBC_CLASSMEMBER_OPTIONAL))
                luaR_traitmissingerror(L, "function", name, who, trait);

            if (!isplaceholder && ((flags ^ expected) & LBC_CLASSMEMBER_PRIVATE))
                luaR_traitrequirementerror(L, name, luaR_visibilityname(expected), who, trait);

            if (isfield && ((flags ^ expected) & LBC_CLASSMEMBER_CONST))
                luaR_traitrequirementerror(L, name, (expected & LBC_CLASSMEMBER_CONST) ? "const" : "non-const", who, trait);

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a field the trait
            // expects at a position has it in the class
            int position = isfield ? trait->members[off].position : 0;
            bool misplaced = position > 0 && foundposition != LUAR_NOMEMBER && int(foundposition) != position;
            if (misplaced)
                luaR_contracterror(
                    L, who, luaG_errortext(L, "field '%s' must be at position %d to implement %s", getstr(name), position, getstr(trait->name))
                );
        }
    }
}

// The class's table of its versions of `trait`'s members (Class::versionsbytrait), or NULL when it has none and `create`
// is false
static LuaTable* luaR_qualifiedtable(lua_State* L, Class* classdef, const Class* trait, bool create)
{
    if (!classdef->versionsbytrait)
    {
        if (!create)
            return NULL;

        classdef->versionsbytrait = luaH_new(L, 0, 1);
        luaC_objbarrier(L, classdef, classdef->versionsbytrait);
    }

    TValue key;
    setclassvalue(L, &key, const_cast<Class*>(trait));
    const TValue* entry = luaH_get(classdef->versionsbytrait, &key);
    if (ttistable(entry))
        return hvalue(entry);
    if (!create)
        return NULL;

    LuaTable* names = luaH_new(L, 0, 2);
    sethvalue(L, luaH_set(L, classdef->versionsbytrait, &key), names);
    luaC_barriert(L, classdef->versionsbytrait, &key);
    luaC_objbarrier(L, classdef->versionsbytrait, names);
    return names;
}

// The LOP_NEWCLASSMEMBER form a class writes its value of the scoped field at `off` of `trait` with: the placement the class
// spells out (`Animal.x = v`, `shared Animal.x = v`, `static Animal.x = v`)
static int luaR_scopedfieldform(const Class* trait, uint32_t off)
{
    Placement placement = luaR_placement(trait->members[off].flags).ofScopedField();
    if (placement == PlacementWord::Objects)
        return LBC_NEWCLASSMEMBER_QUALIFIEDFIELD;

    return placement == Luau::kSharedPlacement ? LBC_NEWCLASSMEMBER_QUALIFIEDSHARED : LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC;
}

// Raises because the class wrote its value of a trait's scoped field with another placement than the field's, `form`
static l_noret luaR_scopedplacementerror(lua_State* L, const Class* classdef, const Class* trait, TString* name, int form)
{
    const char* requirement = "a field of each object";
    const char* modifier = "";
    if (form == LBC_NEWCLASSMEMBER_QUALIFIEDSHARED)
    {
        requirement = "shared";
        modifier = "shared ";
    }
    else if (form == LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC)
    {
        requirement = "static";
        modifier = "static ";
    }

    const char* traitname = getstr(trait->name);
    luaG_contracterror(
        L, classdef,
        luaG_errortext(L, "'%s.%s' must be %s for '%s' to implement '%s': write '%s%s.%s = value'", traitname, getstr(name), requirement, getstr(classdef->name), traitname, modifier, traitname, getstr(name))
    );
}

void luaR_addqualified(lua_State* L, Class* classdef, const TValue* trait, TString* name, const TValue* value, int form)
{
    // The class's value of a scoped field on the class replaces the placeholder its IMPLEMENTS form checked. A run of the
    // class statement again writes it again, like a field on the class value.
    if (form == LBC_NEWCLASSMEMBER_QUALIFIEDVALUE)
    {
        LuaTable* names = ttisclass(trait) ? luaR_qualifiedtable(L, classdef, classvalue(trait), false) : NULL;
        if (!names)
            return;

        setobj2t(L, luaH_setstr(L, names, name), value);
        luaC_barriert(L, names, value);
        return;
    }

    bool isfield = form != LBC_NEWCLASSMEMBER_QUALIFIED;
    // an implementation is a function (a C one from lua_setqualified), and a per-object field's value is the class's
    // object slot that holds it
    LUAU_ASSERT(isfield || ttisfunction(value));
    LUAU_ASSERT(form != LBC_NEWCLASSMEMBER_QUALIFIEDFIELD || ttisnumber(value));
    // a trait gives a needed trait's scoped field one value on its classes (the parser refuses one in each object)
    LUAU_ASSERT(!classdef->istrait || form != LBC_NEWCLASSMEMBER_QUALIFIEDFIELD);

    // The chunk that declares the class ran again. The class constant is shared, and already implements its traits. A
    // trait's versions are checked against its `needs` when a class implements it, and a run again replaces them.
    if (!classdef->istrait && classdef->stage != ClassStage::AwaitingTraits)
        return;

    const char* kind = classdef->istrait ? "trait" : "class";
    if (!ttisclass(trait) || !classvalue(trait)->istrait)
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "'%s' in %s '%s' is qualified with a %s instead of a trait", getstr(name), kind, getstr(classdef->name), luaT_objtypename(L, trait))
        );

    // A scoped field gets a value, and a function an implementation
    const Class* traitdef = classvalue(trait);
    uint32_t offset = luaR_qualifiedoffset(traitdef, name);
    bool scopedfield = offset != LUAR_NOMEMBER && luaR_isscopedfield(traitdef, offset);
    if (isfield && !scopedfield)
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "trait '%s' has no scoped field '%s' for %s '%s' to set", getstr(traitdef->name), getstr(name), kind, getstr(classdef->name))
        );
    if (!isfield && scopedfield)
        luaG_contracterror(
            L, classdef,
            luaG_errortext(L, "'%s' is a scoped field of trait '%s': write '%s.%s = value'", getstr(name), getstr(traitdef->name), getstr(traitdef->name), getstr(name))
        );

    if (isfield)
    {
        int fieldform = luaR_scopedfieldform(traitdef, offset);
        if (fieldform != form)
            luaR_scopedplacementerror(L, classdef, traitdef, name, fieldform);
    }
    else
    {
        // a qualified implementation is the class's code, or the trait's until a class copies it
        if (!clvalue(value)->isC)
            luaR_stampownerclass(L, clvalue(value)->l.p, classdef);
    }

    // A trait's version is checked here, since nothing checks it later against the trait's own declaration
    if (classdef->istrait)
    {
        TraitImplementer definer = luaR_implementerof(L, classdef);

        if (!luaR_isqualifiable(L, traitdef, offset, name))
            luaR_noqualifiedfunctionerror(L, traitdef, name, definer);

        if (traitdef->members[offset].flags & LBC_CLASSMEMBER_FINAL)
            luaR_finalmembererror(L, &definer.value, name, traitdef);
    }

    // the compiler gives each per-object value an unnamed slot of the class's own fields
    LUAU_ASSERT(form != LBC_NEWCLASSMEMBER_QUALIFIEDFIELD || (uint32_t(nvalue(value)) < classdef->fieldcount &&
                                                             !classdef->members[uint32_t(nvalue(value))].name));

    LuaTable* names = luaR_qualifiedtable(L, classdef, traitdef, true);
    setobj2t(L, luaH_setstr(L, names, name), value);
    luaC_barriert(L, names, value);
}

// Whether the class gives its own value to the per-object scoped field at `off` of `trait`: its table of `trait`'s members
// holds the class's object slot for it (luaR_addqualified)
static bool luaR_classownsscopedslot(lua_State* L, Class* classdef, const Class* trait, uint32_t off)
{
    LuaTable* names = luaR_qualifiedtable(L, classdef, trait, false);
    return names && !ttisnil(luaH_getstr(names, trait->members[off].name));
}

// Gives the per-object scoped field at `off` of `trait`, which the class leaves to the trait, the unnamed object slot
// `slot`, and the class's table of `trait`'s members records the slot. Each object starts with the trait's constant (nil
// for an expectation nothing met); the trait's `__traitinit` computes the others.
static void luaR_placescopedobjectfield(lua_State* L, Class* classdef, const Class* trait, uint32_t off, uint32_t slot)
{
    LuaTable* names = luaR_qualifiedtable(L, classdef, trait, true);
    TValue* entry = luaH_setstr(L, names, trait->members[off].name);

    bool expected = (trait->members[off].flags & LBC_CLASSMEMBER_EXPECTED) != 0;
    if (!expected)
    {
        TValue* initial = &classdef->fielddefaults[slot];
        setobj(L, initial, &trait->slots[off - trait->fieldcount]);
        luaC_barrier(L, classdef, initial);
    }

    setnvalue(entry, double(slot));
}

void luaR_addcompiledtraitcopy(lua_State* L, Class* classdef, const Class* trait, TString* name, const TValue* copy, LuauNewMemberLookup lookup)
{
    // the compiler only emits copies for a trait it resolved to its declaration, and of that trait's own functions
    LUAU_ASSERT(!classdef->istrait && trait->istrait);
    LUAU_ASSERT(ttisfunction(copy) && !clvalue(copy)->isC);

    // The chunk that declares the class ran again. The class constant is shared, and already implements its traits.
    if (classdef->stage != ClassStage::AwaitingTraits)
        return;

    uint32_t off = lookup == LUAR_NEWMEMBER_SCOPED ? luaR_qualifiedoffset(trait, name)
                                                   : luaR_traitmemberoffset(
                                                         trait, name, /* classvalue= */ lookup == LUAR_NEWMEMBER_CLASSVALUE, PlacementWord::Objects
                                                     );
    LUAU_ASSERT(!(trait->members[off].flags & LBC_CLASSMEMBER_EXPECTED));
    const TValue* fn = luaR_traitownfunction(trait, off);

    if (luaR_isvminternalname(name))
        clvalue(copy)->l.p->flags |= LPF_VM_INTERNAL;

    Proto* original = clvalue(fn)->l.p;
    clvalue(copy)->l.p->traitorigin = original->traitorigin ? original->traitorigin : original;

    // Every run of the class statement shares a copy the compiler made
    if (classdef->origin.declaration)
        clvalue(copy)->l.p->flags |= LPF_CLASS_UPVALUE;

    // luaR_stampownerclass passes it on to the nested functions
    clvalue(copy)->l.p->trait = original->trait;
    luaC_objbarrier(L, clvalue(copy)->l.p, original->trait);

    if (!classdef->compiledcopies)
    {
        classdef->compiledcopies = luaH_new(L, 0, 4);
        luaC_objbarrier(L, classdef, classdef->compiledcopies);
    }

    LuaTable* copies = classdef->compiledcopies;
    setobj2t(L, luaH_set(L, copies, fn), copy);
    luaC_barriert(L, copies, fn);
    luaC_barriert(L, copies, copy);
}

// Pushes `trait` after the traits it needs that haven't been pushed yet, each before the traits that need it: the order
// construction initializes trait fields in, so that a trait overriding a needed trait's field writes it last. `edges`
// maps each trait to the traits it needs (luaR_collecttraits, which refused cycles and chains deeper than
// LUAR_MAX_NEEDS_DEPTH, so the recursion ends at that depth), `implemented` holds every trait the class gets, and
// `done` the ones already visited.
static void luaR_pushtraitinitorder(lua_State* L, LuaTable* edges, LuaTable* done, LuaTable* implemented, Class* trait)
{
    TValue key;
    setclassvalue(L, &key, trait);
    setbvalue(luaH_set(L, done, &key), 1);
    luaC_barriert(L, done, &key);

    const TValue* list = luaH_get(edges, &key);
    if (ttistable(list))
    {
        LuaTable* needed = hvalue(list);

        for (int i = 1; i <= luaH_getn(needed); i++)
        {
            const TValue* next = luaH_getnum(needed, i);

            // a trait doesn't imply the traits with parameters that it needs (see luaR_collecttraits)
            bool pending = !ttisnil(luaH_get(implemented, next)) && ttisnil(luaH_get(done, next));
            if (pending)
                luaR_pushtraitinitorder(L, edges, done, implemented, classvalue(next));
        }
    }

    luaD_checkstack(L, 1);
    setclassvalue(L, L->top, trait);
    L->top++;
}

// Records the class's copy of the default at `off` of `trait`, for `Trait.method(obj)` to run when the class overrides it
// (Class::overriddendefaults)
static void luaR_addtraitdefaultcopy(lua_State* L, Class* classdef, const Class* trait, uint32_t off)
{
    const TValue* traitfn = luaR_traitownfunction(trait, off);

    if (!classdef->overriddendefaults)
    {
        classdef->overriddendefaults = luaH_new(L, 0, 1);
        luaC_objbarrier(L, classdef, classdef->overriddendefaults);
    }

    Closure* copy = luaR_classtraitfunction(L, classdef, traitfn);
    luaD_checkstack(L, 1);
    setclvalue(L, L->top, copy);
    L->top++;
    luaR_stamptraitcopy(L, copy, classdef);

    TValue* slot = luaH_set(L, classdef->overriddendefaults, traitfn);
    setclvalue(L, slot, copy);
    luaC_barriert(L, classdef->overriddendefaults, L->top - 1);
    L->top--;
}

// The version of `trait`'s scoped member `name` that another of the `numtraits` traits from `first` (an index from the
// frame's base) provides (`function Json.detect` in a trait that needs Json), or NULL. Two traits that provide it make the
// class choose by implementing it itself.
static const TValue* luaR_scopedprovidedbytrait(
    lua_State* L,
    const TraitImplementer& who,
    int first,
    int numtraits,
    const Class* trait,
    TString* name
)
{
    const TValue* found = NULL;
    const Class* provider = NULL;
    for (int i = 0; i < numtraits; i++)
    {
        Class* other = classvalue(L->base + first + i);
        LuaTable* names = other == trait ? NULL : luaR_qualifiedtable(L, other, trait, false);
        const TValue* value = names ? luaH_getstr(names, name) : luaO_nilobject;
        if (ttisnil(value))
            continue;

        if (found)
            luaR_contracterror(
                L, who,
                luaG_errortext(
                    L,
                    "class '%s' gets '%s.%s' from both '%s' and '%s'; implement it in the class to choose",
                    getstr(who.name),
                    getstr(trait->name),
                    getstr(name),
                    getstr(provider->name),
                    getstr(other->name)
                )
            );

        found = value;
        provider = other;
    }

    return found;
}

// Raises unless each function `who` implements for a trait (`function Json.name`) belongs to a trait it implements, and each
// scoped member the first `n` traits expect has a value. The stack holds the `numtraits` traits from `first` (an index from
// the frame's base), the `n` listed ones first. `added` is ResolvedTraits::added.
static void luaR_checkqualified(
    lua_State* L,
    const TraitImplementer& who,
    int first,
    int numtraits,
    uint32_t n,
    LuaTable* const* added
)
{
    auto traitat = [&](int i)
    {
        return classvalue(L->base + first + i);
    };

    auto implemented = [&](const Class* trait)
    {
        for (int i = 0; i < numtraits; i++)
            if (traitat(i) == trait)
                return true;

        return false;
    };

    // whether `who` declares an unscoped member `name` or gets one from a trait
    auto hasname = [&](TString* name)
    {
        bool own = who.istag() ? who.tagfield == name : !ttisnil(luaH_getstr(who.classdef->offsetsbyname, name));
        return own || !ttisnil(luaH_getstr(added[0], name)) || !ttisnil(luaH_getstr(added[1], name));
    };

    // Luwu Tags (rfcs/tags.md): a tag can't write a qualified implementation
    LuaTable* qualified = who.classdef ? who.classdef->versionsbytrait : NULL;

    // The qualified implementations: each names a function of a trait the class implements
    for (int i = 0; qualified && i < sizenode(qualified); i++)
    {
        LuaNode* node = gnode(qualified, i);
        if (ttisnil(gval(node)))
            continue;

        TValue key;
        getnodekey(L, &key, node);
        const Class* trait = classvalue(&key);
        LuaTable* names = hvalue(gval(node));

        if (!implemented(trait))
            luaR_contracterror(
                L, who,
                luaG_errortext(
                    L,
                    "class '%s' implements functions of '%s', so it has to implement '%s'",
                    getstr(who.name),
                    getstr(trait->name),
                    getstr(trait->name)
                )
            );

        for (int j = 0; j < sizenode(names); j++)
        {
            LuaNode* entry = gnode(names, j);
            if (ttisnil(gval(entry)))
                continue;

            TValue namekey;
            getnodekey(L, &namekey, entry);
            TString* name = tsvalue(&namekey);

            // luaR_addqualified checked that a function implements a function and a scoped field gets a value
            uint32_t offset = luaR_qualifiedoffset(trait, name);
            if (!luaR_isqualifiable(L, trait, offset, name))
                luaR_noqualifiedfunctionerror(L, trait, name, who);

            if (trait->members[offset].flags & LBC_CLASSMEMBER_FINAL)
                luaR_finalmembererror(L, &who.value, name, trait);
        }
    }

    for (int i = 0; i < numtraits; i++)
    {
        const Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            if (!name || !luaR_isscoped(trait, off))
                continue;

            uint32_t flags = trait->members[off].flags;
            bool expected = (flags & LBC_CLASSMEMBER_EXPECTED) != 0;
            LuaTable* names = who.classdef ? luaR_qualifiedtable(L, who.classdef, trait, false) : NULL;
            bool implementedhere = names && !ttisnil(luaH_getstr(names, name));
            const TValue* provided = implementedhere ? NULL : luaR_scopedprovidedbytrait(L, who, first, numtraits, trait, name);

            if (implementedhere && luaR_expecttarget(trait, off) == LBC_EXPECTTARGET_TRAIT)
                luaR_contracterror(
                    L, who,
                    luaG_errortext(
                        L,
                        "class '%s' can't provide '%s.%s': only traits that need '%s' can",
                        getstr(who.name),
                        getstr(trait->name),
                        getstr(name),
                        getstr(trait->name)
                    )
                );

            bool isfield = luaR_isscopedfield(trait, off);

            // A trait the class reaches through `needs` leaves its scoped expectations to the traits that need it
            bool listed = uint32_t(i) < n;
            bool missing = expected && !implementedhere && !provided && listed && !(flags & LBC_CLASSMEMBER_OPTIONAL);
            if (missing)
            {
                // an unscoped member with the same name is the likely mistake: it doesn't fill the trait's
                const char* spelling = isfield ? "'%s.%s = value'" : "'function %s.%s(...)'";
                char written[256];
                snprintf(written, sizeof(written), spelling, getstr(trait->name), getstr(name));

                if (hasname(name))
                    luaR_contracterror(
                        L, who,
                        luaG_errortext(
                            L,
                            "missing %s '%s.%s' required for '%s' to implement '%s'. The '%s' in '%s' is a separate %s: write %s instead",
                            luaR_memberkind(isfield),
                            getstr(trait->name),
                            getstr(name),
                            getstr(who.name),
                            getstr(trait->name),
                            getstr(name),
                            getstr(who.name),
                            luaR_memberkind(isfield),
                            written
                        )
                    );

                luaR_contracterror(
                    L, who,
                    luaG_errortext(
                        L,
                        "missing %s '%s.%s' required for '%s' to implement '%s'. %s with %s in the class body",
                        luaR_memberkind(isfield),
                        getstr(trait->name),
                        getstr(name),
                        getstr(who.name),
                        getstr(trait->name),
                        isfield ? "Give it a value" : "Implement it",
                        written
                    )
                );
            }
        }
    }
}

// Gives the class a copy of every scoped default it doesn't implement itself. luaR_checkqualified has passed. The stack
// holds the `numtraits` traits from `first` (an index from the frame's base). For a per-object scoped field, the class's
// table of the trait's members records an object slot in place of a value. A field that the class gives a value already has
// a slot. The others get the unnamed slots from `firstscoped` on (luaR_placescopedobjectfield).
static void luaR_implementqualified(lua_State* L, Class* classdef, int first, int numtraits, uint32_t firstscoped)
{
    const TraitImplementer who = luaR_implementerof(L, classdef);
    uint32_t nextscoped = firstscoped;

    // The scoped members: the class's implementation, or else its copy of the default
    for (int i = 0; i < numtraits; i++)
    {
        // the functions this pushes can move the stack
        Class* trait = classvalue(L->base + first + i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            if (!name || !luaR_isscoped(trait, off))
                continue;

            bool expected = (trait->members[off].flags & LBC_CLASSMEMBER_EXPECTED) != 0;
            bool isfield = luaR_isscopedfield(trait, off);
            LuaTable* names = luaR_qualifiedtable(L, classdef, trait, false);
            bool implementedhere = names && !ttisnil(luaH_getstr(names, name));
            const TValue* provided = implementedhere ? NULL : luaR_scopedprovidedbytrait(L, who, first, numtraits, trait, name);

            // a per-object field the class gives a value has the class's slot already
            if (luaR_isscopedobjectfield(trait, off))
            {
                if (!implementedhere)
                    luaR_placescopedobjectfield(L, classdef, trait, off, nextscoped++);
                continue;
            }

            if (implementedhere)
            {
                // A value on the class is nil until LBC_NEWCLASSMEMBER_QUALIFIEDVALUE computes it, after this
                if (isfield)
                    setnilvalue(luaH_setstr(L, names, name));

                // `Trait:Self.name` still runs the default
                if (!expected && !isfield)
                    luaR_addtraitdefaultcopy(L, classdef, trait, off);
                continue;
            }

            // Another trait's version is the class's, stamped with the class like a copy of a default
            if (provided)
            {
                names = luaR_qualifiedtable(L, classdef, trait, true);
                if (isfield)
                {
                    setobj2t(L, luaH_setstr(L, names, name), provided);
                    luaC_barriert(L, names, provided);
                    continue;
                }

                if (!expected)
                    luaR_addtraitdefaultcopy(L, classdef, trait, off);

                Closure* providedcopy = luaR_classtraitfunction(L, classdef, provided);
                luaD_checkstack(L, 1);
                setclvalue(L, L->top, providedcopy);
                L->top++;
                luaR_stamptraitcopy(L, providedcopy, classdef);
                names = luaR_qualifiedtable(L, classdef, trait, true);
                setclvalue(L, luaH_setstr(L, names, name), providedcopy);
                luaC_barriert(L, names, L->top - 1);
                L->top--;
                continue;
            }

            if (expected)
                continue;

            // A scoped field starts with the trait's value
            if (isfield)
            {
                names = luaR_qualifiedtable(L, classdef, trait, true);
                const TValue* value = &trait->slots[off - trait->fieldcount];
                setobj2t(L, luaH_setstr(L, names, name), value);
                luaC_barriert(L, names, value);
                continue;
            }

            Closure* copy = luaR_classtraitfunction(L, classdef, luaR_traitownfunction(trait, off));
            luaD_checkstack(L, 1);
            setclvalue(L, L->top, copy);
            L->top++;
            luaR_stamptraitcopy(L, copy, classdef);

            names = luaR_qualifiedtable(L, classdef, trait, true);
            setclvalue(L, luaH_setstr(L, names, name), copy);
            luaC_barriert(L, names, L->top - 1);
            L->top--;
        }
    }
}

// An array for a class's new layout, freed if an allocation raises before the class takes it with `release`
template<typename T>
struct PendingArray
{
    lua_State* L;
    T* data = NULL;
    uint32_t size = 0;
    uint8_t memcat = 0;

    explicit PendingArray(lua_State* L)
        : L(L)
    {
    }

    PendingArray(const PendingArray&) = delete;
    PendingArray& operator=(const PendingArray&) = delete;

    void allocate(uint32_t n, uint8_t category)
    {
        data = luaM_newarray(L, n, T, category);
        size = n;
        memcat = category;
    }

    T* release()
    {
        T* taken = data;
        data = NULL;
        return taken;
    }

    ~PendingArray()
    {
        if (data)
            luaM_freearray(L, data, size, T, memcat);
    }
};

// Luwu Tags (rfcs/tags.md): raises for the first per-value field one of the `numtraits` traits at `traits` would add
// to the tag `who`
static l_noret luaR_tagtraitfielderror(lua_State* L, const TraitImplementer& who, StkId traits, int numtraits)
{
    for (int i = 0; i < numtraits; i++)
    {
        const Class* trait = classvalue(traits + i);

        for (uint32_t off = 0; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            bool perValue = off < trait->fieldcount || luaR_isscopedobjectfield(trait, off);
            if (!perValue || (name && name == who.tagfield))
                continue;

            if (!who.tagfield)
                luaR_bodylesstagfielderror(L, who, trait);

            luaR_contracterror(
                L, who,
                luaG_errortext(
                    L,
                    "Tag '%s' can't implement '%s': its field '%s' would be stored in each value, and a tag holds one field",
                    getstr(who.name),
                    getstr(trait->name),
                    name ? getstr(name) : "?"
                )
            );
        }
    }

    luaR_contracterror(
        L, who,
        luaG_errortext(L, "Tag '%s' can't implement traits that add fields to each value", getstr(who.name))
    );
}

// Luwu Traits (rfcs/classes/traits.md): whether the value of `who` defines the metamethod `name` itself
static bool luaR_hasownvaluemetamethod(lua_State* L, const TraitImplementer& who, TString* name)
{
    // Luwu Tags (rfcs/tags.md): calling a tag makes a value, as calling a class makes an object
    return who.istag() ? name == L->global->tmname[TM_CALL] : !ttisnil(luaH_getstr(who.classdef->classmetatable, name));
}

// What luaR_resolvetraits found. The stack keeps the tables and the traits alive.
struct ResolvedTraits
{
    // the traits are on the stack from this index from the frame's base, the listed ones first
    int first;
    int count;

    // maps each trait to an array of the traits it needs
    LuaTable* edges;
    // holds every trait as a key
    LuaTable* implemented;

    // Maps each member name the class gets from a trait to that trait. An optional expected function that nothing defines
    // maps to `false`: it still gets a slot, and reading it gives nil. Static members have the second map (indexed by
    // luaR_isstaticat) because one may share its name with an object field.
    LuaTable* added[2];
    // Which fields are overridden, for Class::constantoverrides: declared by the class and a trait, or by traits that
    // need each other
    LuaTable* overridden;

    // how many members the traits add to a class
    uint32_t newfields;
    uint32_t newstatics;
    // how many of `newstatics` only the class value can read (Placement::isValueOnly)
    uint32_t newclassonly;
};

// Pushes an empty table that luaR_resolvetraits fills
static LuaTable* luaR_pushresolvetable(lua_State* L, int size)
{
    luaD_checkstack(L, 1);
    LuaTable* t = luaH_new(L, 0, size);
    sethvalue(L, L->top, t);
    L->top++;
    return t;
}

// Luwu Traits (rfcs/classes/traits.md): finds every trait that `who` implements by listing the `n` traits at the stack slot
// `listedslot`, and which of them provides each member. Raises unless they fit together and `who` has what they expect.
// It doesn't change `who`: a class that fails stays unconstructible (ClassStage::AwaitingTraits) and its statement can run again. The
// `__needs` functions it calls can run anything and move the stack. Returns false when one of them ran the statement of the
// class again and that run implemented the traits. The caller pops what this pushes.
static bool luaR_resolvetraits(
    lua_State* L,
    const TraitImplementer& who,
    ptrdiff_t listedslot,
    uint32_t n,
    ResolvedTraits& resolved
)
{
    // Luwu Tags (rfcs/tags.md): a tag reads what a trait's member places on `tags` where an object reads what it places on
    // `objects`. These two are about a trait's member in the class.
    const PlacementWord instances = who.instances();
    auto flagsat = [instances](const Class* trait, uint32_t off)
    {
        return luaR_classsideflags(trait, off, instances);
    };
    auto isstaticat = [instances](const Class* trait, uint32_t off)
    {
        return luaR_isstaticat(trait, off, instances);
    };

    const int numtraits = luaR_collecttraits(L, who, listedslot, n);
    const int first = cast_int(L->top - L->base) - numtraits;

    // A listed trait's copies are resolved before anything else, since resolving runs its `__needs` (a trait statement
    // whose static initializer implements the trait still has them pending)
    for (uint32_t i = 0; i < n; i++)
        luaR_resolvetraitcopies(L, luaR_astrait(classvalue(restorestack(L, listedslot) + i)));

    // implementing twice would grow the class's layout under its objects
    if (who.classdef && who.classdef->stage != ClassStage::AwaitingTraits)
        return false;

    auto traitat = [&](int i)
    {
        return classvalue(L->base + first + i);
    };

    LuaTable* edges = hvalue(L->base + first - 2);
    LuaTable* implemented = hvalue(L->base + first - 1);
    LuaTable* added[2] = {luaR_pushresolvetable(L, 8), luaR_pushresolvetable(L, 8)};
    // Every trait that provides each name, for choosing the one whose member the class gets, static ones in the second
    LuaTable* providers[2] = {luaR_pushresolvetable(L, 8), luaR_pushresolvetable(L, 8)};
    LuaTable* overridden = luaR_pushresolvetable(L, 0);
    resolved = {first, numtraits, edges, implemented, {added[0], added[1]}, overridden, 0, 0, 0};

    // Pass 1: the provided fields and the defined functions of every trait, by name
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = 0; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            uint32_t flags = flagsat(trait, off);
            bool isfield = off < trait->fieldcount;
            bool isclassfield = !isfield && (flags & LBC_CLASSMEMBER_FIELD) != 0;

            // a `own` member, the trait's `__create` and `__implemented` among them, belongs to the trait alone, and objects
            // read an `inherit(own & objects)` field on the trait
            bool provided = name && !(flags & LBC_CLASSMEMBER_EXPECTED) && !luaR_placement(flags).isTraitAlone() && !luaR_istraitinternal(name) &&
                            !luaR_isscoped(trait, off) && !luaR_isforwardedfield(trait, off);
            if (!provided)
                continue;

            // A static metamethod in the class body overrides the one from the trait. The class stores it in the metatable of
            // the class value instead of a member slot.
            bool ownvaluemetamethod = isstaticat(trait, off) && luaR_isvaluemetamethodat(trait, off) && luaR_hasownvaluemetamethod(L, who, name);
            if (ownvaluemetamethod)
            {
                if (flags & LBC_CLASSMEMBER_FINAL)
                    luaR_finalmembererror(L, &who.value, name, trait);
                continue;
            }

            // The class's own member overrides the trait's: the trait's copy of a function isn't added, and a field
            // keeps the class's slot, where the class's value is written after the trait's (INITTRAITS runs first)
            uint32_t ownoff = luaR_counterpart(who, name, trait, off);
            if (ownoff != LUAR_NOMEMBER)
            {
                ImplementerMember own = luaR_implementermember(who, ownoff, trait, off);

                if (flags & LBC_CLASSMEMBER_FINAL)
                    luaR_finalmembererror(L, &who.value, name, trait);

                if (luaR_isfieldat(trait, off) != own.isfield)
                    luaR_contracterror(
                        L, who,
                        luaG_errortext(
                            L,
                            "class '%s' can't declare '%s': trait '%s' already provides it",
                            getstr(who.name),
                            getstr(name),
                            getstr(trait->name)
                        )
                    );

                // a member is redeclared where the trait put it: on each object, shared or static
                if (!own.sameplacement)
                    luaR_traitrequirementerror(L, name, luaR_placementname(trait, off, instances), who, trait);

                // whether the member is public, and a field const, is part of what the trait promises about every class
                // implementing it
                if ((own.flags ^ flags) & LBC_CLASSMEMBER_PRIVATE)
                    luaR_traitrequirementerror(L, name, luaR_visibilityname(flags), who, trait);

                if ((isfield || isclassfield) && ((own.flags ^ flags) & LBC_CLASSMEMBER_CONST))
                    luaR_traitrequirementerror(L, name, (flags & LBC_CLASSMEMBER_CONST) ? "const" : "non-const", who, trait);

                // An overriding field has to give itself a value. Without one it would keep the trait's value when the
                // trait computes it, but lose it when it's a constant, which depends on how the trait happens to be written.
                if ((isfield || isclassfield) && !(own.flags & LBC_CLASSMEMBER_HASDEFAULT))
                    luaR_contracterror(
                        L, who,
                        luaG_errortext(
                            L,
                            "class '%s' overrides '%s' of trait '%s', so it has to give '%s' a value",
                            getstr(who.name),
                            getstr(name),
                            getstr(trait->name),
                            getstr(name)
                        )
                    );

                if (isfield)
                    setbvalue(luaH_setstr(L, overridden, name), 1);

                continue;
            }

            // This comes before a provider is chosen because the trait may have a function for tags with the field's name
            if (isfield && who.istag())
                luaR_tagtraitfielderror(L, who, L->base + first, numtraits);

            TValue* list = luaH_setstr(L, providers[isstaticat(trait, off)], name);
            if (!ttistable(list))
                sethvalue(L, list, luaH_new(L, 2, 0));

            LuaTable* names = hvalue(list);
            setclassvalue(L, luaH_setnum(L, names, luaH_getn(names) + 1), trait);
        }
    }

    // Pass 1b: which trait's member the class gets for each name. A trait's function overrides the function of a trait
    // it needs, so the provider that needs every other provider wins; with none, the class has to choose by defining
    // the function itself. Fields are never overridden.
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = 0; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            if (luaR_isscoped(trait, off))
                continue;

            bool isstatic = isstaticat(trait, off);
            const TValue* list = name ? luaH_getstr(providers[isstatic], name) : luaO_nilobject;
            bool undecided = ttistable(list) && ttisnil(luaH_getstr(added[isstatic], name));
            if (!undecided)
                continue;

            Class* winner = luaR_overridingtrait(L, edges, hvalue(list), who, name, isstatic);
            uint32_t winneroff = luaR_traitmemberoffset(winner, name, isstatic, instances);
            bool isfield = winneroff < winner->fieldcount;

            setclassvalue(L, luaH_setstr(L, added[isstatic], name), winner);

            if (isfield && luaH_getn(hvalue(list)) > 1)
                setbvalue(luaH_setstr(L, overridden, name), 1);

            if (isfield)
                resolved.newfields++;
            else
                resolved.newstatics++;

            if (!isfield && luaR_placement(flagsat(winner, winneroff)).isValueOnly())
                resolved.newclassonly++;
        }
    }

    // Luwu ok operators: a static `__ok` decides whether the class value is ok. A trait with a final `__ok` for objects refuses
    // one too.
    TString* okname = L->global->tmname[TM_OK];
    const TValue* okprovider = luaH_getstr(added[0], okname);
    if (ttisclass(okprovider))
    {
        Class* trait = classvalue(okprovider);
        bool isfinal = (trait->members[luaR_traitmemberoffset(trait, okname, false, instances)].flags & LBC_CLASSMEMBER_FINAL) != 0;
        bool hasstatic = (who.classdef && luaR_classvalueoffset(who.classdef, okname) != LUAR_NOMEMBER) || !ttisnil(luaH_getstr(added[1], okname));
        if (isfinal && hasstatic)
            luaR_finalmembererror(L, &who.value, okname, trait);
    }

    // Pass 2: an optional expected function that neither the class nor any trait defines still gets a slot
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            uint32_t flags = flagsat(trait, off);
            bool optional = name && (flags & LBC_CLASSMEMBER_EXPECTED) && (flags & LBC_CLASSMEMBER_OPTIONAL) && !luaR_isscoped(trait, off) &&
                            !luaR_placement(flags).isTraitAlone();

            bool isstatic = isstaticat(trait, off);
            bool definedElsewhere =
                optional && (luaR_counterpart(who, name, trait, off) != LUAR_NOMEMBER || !ttisnil(luaH_getstr(added[isstatic], name)));
            if (!optional || definedElsewhere)
                continue;

            setbvalue(luaH_setstr(L, added[isstatic], name), 0);
            resolved.newstatics++;

            if (luaR_placement(flags).isValueOnly())
                resolved.newclassonly++;
        }
    }

    // A static member and a member objects read only share a name when only objects read the second: the class value
    // would read both otherwise
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            bool addedstatic = name && !luaR_isscoped(trait, off) && isstaticat(trait, off) && !ttisnil(luaH_getstr(added[1], name));
            const TValue* other = addedstatic ? luaH_getstr(added[0], name) : luaO_nilobject;
            if (ttisnil(other))
                continue;

            // an optional function nobody defines (`false`) is placed like any other function
            Class* othertrait = ttisclass(other) ? classvalue(other) : trait;
            uint32_t otheroff = luaR_traitmemberoffset(othertrait, name, false, instances);
            bool apart = ttisclass(other) && (luaR_isobjectsonlyat(othertrait, otheroff) || luaR_isbesidevaluemetamethod(othertrait, otheroff, added[1]));
            if (!apart)
                luaR_traitrequirementerror(L, name, "static", who, othertrait);
        }
    }

    luaR_checktraitexpectations(L, who, L->base + first, numtraits, added);
    for (int i = 0; i < numtraits; i++)
        luaR_checkownexpectations(L, edges, traitat(i));

    // Luwu Traits (rfcs/classes/traits.md): each listed trait has what the traits it needs expect of their needing traits
    luaD_checkstack(L, 1);
    LuaTable* seen = luaH_new(L, 0, 4);
    sethvalue(L, L->top, seen);
    L->top++;
    for (uint32_t i = 0; i < n; i++)
    {
        Class* listedtrait = classvalue(restorestack(L, listedslot) + i);
        luaH_clear(seen);
        luaR_checkforwardedexpectations(L, edges, seen, who, listedtrait, listedtrait);
    }
    L->top--;

    // Luwu Tags (rfcs/tags.md): a tag holds one field in the TValue. No trait can add another one per value.
    for (int i = 0; who.istag() && i < numtraits; i++)
    {
        const Class* trait = traitat(i);
        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            if (luaR_isscopedobjectfield(trait, off))
                luaR_tagtraitfielderror(L, who, L->base + first, numtraits);
        }
    }

    luaR_checkqualified(L, who, first, numtraits, n, added);
    return true;
}

// Pushes the resolved traits in dependency order, each after the traits it needs, and returns the index of the first from
// the frame's base. The first `n` traits are the listed ones.
static int luaR_pushinitorder(lua_State* L, const ResolvedTraits& resolved, uint32_t n)
{
    LuaTable* done = luaR_pushresolvetable(L, resolved.count);
    int orderbase = cast_int(L->top - L->base);

    // only a listed trait can be a root: a listed trait needs every other one
    for (uint32_t i = 0; i < n; i++)
    {
        const TValue* trait = L->base + resolved.first + i;
        if (ttisnil(luaH_get(done, trait)))
            luaR_pushtraitinitorder(L, resolved.edges, done, resolved.implemented, classvalue(trait));
    }

    LUAU_ASSERT(cast_int(L->top - L->base) - orderbase == resolved.count);
    return orderbase;
}

void luaR_implementtraits(lua_State* L, Class* classdef, StkId listed, uint32_t n)
{
    LUAU_ASSERT(!classdef->istrait);

    // The chunk that declares the class ran again. The class constant is shared, and already implements its traits.
    if (classdef->stage != ClassStage::AwaitingTraits)
        return;

    // a trait's member in the class
    auto flagsat = [](const Class* trait, uint32_t off)
    {
        return luaR_classsideflags(trait, off, PlacementWord::Objects);
    };
    auto isstaticat = [](const Class* trait, uint32_t off)
    {
        return luaR_isstaticat(trait, off, PlacementWord::Objects);
    };

    ptrdiff_t listedslot = savestack(L, listed);
    ptrdiff_t oldtop = savestack(L, L->top);

    ResolvedTraits resolved;
    if (!luaR_resolvetraits(L, luaR_implementerof(L, classdef), listedslot, n, resolved))
    {
        L->top = restorestack(L, oldtop);
        return;
    }

    // An allocated object has no room for the fields a trait adds. Construction refuses a class whose traits are pending.
    // lua_implementtraits refuses a class that has constructed an object (ClassStage::Constructed).
    LUAU_ASSERT(classdef->stage == ClassStage::AwaitingTraits);

    const int numtraits = resolved.count;
    const int first = resolved.first;
    LuaTable* const* added = resolved.added;
    LuaTable* overridden = resolved.overridden;

    auto traitat = [&](int i)
    {
        return classvalue(L->base + first + i);
    };

    uint32_t ownninst = classdef->fieldcount;
    uint32_t ownnstatic = classdef->membercount - ownninst;
    // the class's own statics that its objects can read; the rest are read through the class value only
    uint32_t ownnvisible = classdef->objectmembercount - ownninst;

    // Luwu Traits (rfcs/classes/traits.md): the unnamed slots of the traits' per-object scoped fields that the class leaves
    // to the trait come after every named field, so no read by name can reach them (luaR_implementqualified records where
    // each is). The class's own slots hold the ones it gives a value.
    uint32_t newscoped = 0;
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
            newscoped += luaR_isscopedobjectfield(trait, off) && !luaR_classownsscopedslot(L, classdef, trait, off) ? 1 : 0;
    }

    uint32_t firstscoped = ownninst + resolved.newfields;
    uint32_t newninst = firstscoped + newscoped;
    uint32_t newnstatic = ownnstatic + resolved.newstatics;
    uint32_t newall = newninst + newnstatic;
    if (newall > LBC_CLASS_MEMBER_LIMIT)
        luaG_raisetoolarge(
            L, LUWU_ERRORAT_NEARESTLUA, newall,
            luaG_errortext(L, "class '%s' and the implemented traits have more than %d members", getstr(classdef->name), LBC_CLASS_MEMBER_LIMIT)
        );

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the positions the traits'
    // members bring go where their placement puts them, and may clash with the class's or leave a gap. That raises here,
    // while the class is still as it was.
    {
        luaR_PositionChecker checker(L, classdef);
        luaR_claimpositions(checker, classdef);

        for (int i = 0; i < numtraits; i++)
        {
            Class* trait = traitat(i);

            for (uint32_t off = 0; off < trait->membercount; off++)
            {
                TString* name = trait->members[off].name;
                uint32_t flags = trait->members[off].flags;
                bool positioned = name && trait->members[off].position && !(flags & LBC_CLASSMEMBER_EXPECTED) && !luaR_isscoped(trait, off);
                if (!positioned)
                    continue;

                const TValue* provider = luaH_getstr(added[isstaticat(trait, off)], name);
                if (!ttisclass(provider) || classvalue(provider) != trait)
                    continue;

                bool isfield = off < trait->fieldcount;
                Placement placement = luaR_placement(flags).copiedToClass(PlacementWord::Objects);
                bool onobjects = isfield || placement.isPlacedOn(PlacementWord::Objects);
                bool onvalue = !isfield && placement.isOnValue();
                checker.claim(name, trait->members[off].position, onobjects, onvalue);
            }
        }

        checker.finish();
    }

    luaD_checkstack(L, 1);
    LuaTable* newmap = luaH_new(L, 0, int(newall));
    sethvalue(L, L->top, newmap);
    L->top++;
    TString* initname = luaS_newliteral(L, "__init");

    bool hasinitializers = false;
    for (int i = 0; i < numtraits; i++)
        hasinitializers = hasinitializers || luaR_findstaticmember(L, traitat(i), "__traitinit") != NULL;

    PendingArray<Member> pendingmembers(L);
    pendingmembers.allocate(newall, classdef->memcat);
    Member* newmembers = pendingmembers.data;

    PendingArray<TValue> pendingstatics(L);
    pendingstatics.allocate(newnstatic, classdef->memcat);
    TValue* newstaticmembers = pendingstatics.data;
    // A trait's constant field defaults are in its shape, like a class's; they join the class's so that luaR_newobject
    // writes them with the rest and construction doesn't compute them
    bool anytraitconstdefault = false;
    for (int i = 0; i < numtraits && !anytraitconstdefault; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = 0; off < trait->fieldcount && !anytraitconstdefault; off++)
        {
            const TValue* provider = trait->members[off].name ? luaH_getstr(added[0], trait->members[off].name) : NULL;
            bool providedhere = provider && ttisclass(provider) && classvalue(provider) == trait;
            anytraitconstdefault = providedhere && (trait->members[off].flags & LBC_CLASSMEMBER_CONSTDEFAULT) != 0;
        }
    }

    bool needsdefaults = classdef->fielddefaults || anytraitconstdefault || newscoped > 0;
    PendingArray<TValue> pendingdefaults(L);
    if (needsdefaults)
        pendingdefaults.allocate(newninst, classdef->memcat);
    TValue* newdefaults = pendingdefaults.data;

    for (uint32_t i = 0; i < newall; i++)
        newmembers[i] = Member();

    for (uint32_t i = 0; i < newnstatic; i++)
        setnilvalue(&newstaticmembers[i]);

    // The static slots, in order: the class's own that its objects can read, the traits' that its objects can read, then
    // the same two for the members only the class value reads (Placement::isValueOnly)
    uint32_t newnvisible = ownnvisible + (resolved.newstatics - resolved.newclassonly);
    uint32_t ownnclassonly = ownnstatic - ownnvisible;

    // The class's own members stay in order: its fields first, where the compiler put them, then its functions,
    // shifted past the trait fields.
    for (uint32_t off = 0; off < ownninst; off++)
    {
        newmembers[off] = classdef->members[off];
        newmembers[off].nextnamesake = 0;
    }

    for (uint32_t s = 0; s < ownnstatic; s++)
    {
        uint32_t news = s < ownnvisible ? s : newnvisible + (s - ownnvisible);
        newmembers[newninst + news] = classdef->members[ownninst + s];
        newmembers[newninst + news].nextnamesake = 0;
        setobj(L, &newstaticmembers[news], &classdef->slots[s]);

        // Next to a value metamethod from a trait, only objects read the class's own metamethod of that name
        if (luaR_isbesidevaluemetamethod(classdef, ownninst + s, added[1]))
            newmembers[newninst + news].flags &= ~uint32_t(LBC_CLASSMEMBER_ONVALUE);
    }

    if (newdefaults)
    {
        for (uint32_t off = 0; off < newninst; off++)
        {
            if (off < ownninst && classdef->fielddefaults)
            {
                setobj(L, &newdefaults[off], &classdef->fielddefaults[off]);
            }
            else
            {
                setnilvalue(&newdefaults[off]);
            }
        }
    }

    // The trait members, in the order pass 1 and 2 counted them
    uint32_t nextfield = ownninst;
    uint32_t nextstatic = newninst + ownnvisible;
    uint32_t nextclassonly = newninst + newnvisible + ownnclassonly;

    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = 0; off < trait->membercount; off++)
        {
            // a scoped member is luaR_implementqualified's, and may share an unscoped member's name
            TString* name = trait->members[off].name;
            if (!name || luaR_isscoped(trait, off))
                continue;

            // only the trait that `added` credits with the name places it
            LuaTable* addedhere = added[isstaticat(trait, off)];
            const TValue* provider = luaH_getstr(addedhere, name);
            uint32_t flags = flagsat(trait, off);
            bool isexpected = (flags & LBC_CLASSMEMBER_EXPECTED) != 0;
            // a member implementing classes don't get can share its name with an object member they do (`own x`)
            bool reachesclass = !luaR_placement(flags).isTraitAlone();
            bool providedhere = ttisclass(provider) && classvalue(provider) == trait && !isexpected && reachesclass;
            // pass 2 marks an optional function nobody defines with `false`
            bool placeholderhere = ttisboolean(provider) && isexpected && (flags & LBC_CLASSMEMBER_OPTIONAL) && reachesclass;
            if (!providedhere && !placeholderhere)
                continue;

            // an optional function's placeholder is placed once, by the first trait expecting it
            if (ttisboolean(provider))
                setclassvalue(L, luaH_setstr(L, addedhere, name), trait);

            bool isfield = off < trait->fieldcount;
            bool classonly = !isfield && luaR_placement(flags).isValueOnly();
            uint32_t target = isfield ? nextfield++ : classonly ? nextclassonly++ : nextstatic++;

            newmembers[target].name = name;
            // access, constness and whether a metamethod is the class value's too carry over, and the placement is the class's
            // side of the trait's; the other bits describe the member's role in the trait (and a field's finality)
            bool anyfield = isfield || (flags & LBC_CLASSMEMBER_FIELD);
            uint32_t carried = LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_FIELD | LBC_CLASSMEMBER_VALUEMETAMETHOD |
                               (anyfield ? LBC_CLASSMEMBER_FINAL : 0);
            newmembers[target].flags = (flags & carried) | luaR_placement(flags).copiedToClass(PlacementWord::Objects).forClassOf(PlacementWord::Objects).memberFlags();
            newmembers[target].position = trait->members[off].position;
            if (luaR_isbesidevaluemetamethod(trait, off, added[1]))
                newmembers[target].flags &= ~uint32_t(LBC_CLASSMEMBER_ONVALUE);
            luaC_objbarrier(L, classdef, name);

            if (isfield && (flags & LBC_CLASSMEMBER_CONSTDEFAULT))
            {
                setobj(L, &newdefaults[target], &trait->fielddefaults[off]);
                luaC_barrier(L, classdef, &newdefaults[target]);
            }
        }
    }

    // The unnamed slots carry what a write checks, the class's own included; luaR_implementqualified gives the others their
    // values. A class's constant value goes back in after the trait's `__traitinit` computed the trait's (see
    // Class::constantoverrides), so those slots count as overridden.
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            if (!luaR_isscopedobjectfield(trait, off))
                continue;

            uint32_t carried = trait->members[off].flags & (LBC_CLASSMEMBER_PRIVATE | LBC_CLASSMEMBER_CONST | LBC_CLASSMEMBER_FINAL);
            if (!luaR_classownsscopedslot(L, classdef, trait, off))
            {
                newmembers[nextfield++].flags = carried | LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_FIELD | LBC_CLASSMEMBER_OBJECTS;
                continue;
            }

            uint32_t slot = uint32_t(nvalue(luaH_getstr(luaR_qualifiedtable(L, classdef, trait, false), trait->members[off].name)));
            newmembers[slot].flags |= carried;

            bool traitcomputes = !(trait->members[off].flags & LBC_CLASSMEMBER_EXPECTED) && ttisnil(&trait->slots[off - trait->fieldcount]);
            if (traitcomputes)
                setbvalue(luaH_setnum(L, overridden, int(slot) + 1), 1);
        }
    }

    LUAU_ASSERT(nextfield == newninst && nextstatic == newninst + newnvisible && nextclassonly == newall);

    // The overridden fields whose value is a constant default (see Class::constantoverrides)
    auto isoverriddenconst = [&](uint32_t off)
    {
        if (!newdefaults || ttisnil(&newdefaults[off]))
            return false;

        // an unnamed slot is overridden by its number (above)
        const TValue* entry = newmembers[off].name ? luaH_getstr(overridden, newmembers[off].name) : luaH_getnum(overridden, int(off) + 1);
        return !ttisnil(entry);
    };

    // without an initializer, nothing overwrites the constants
    uint32_t constantoverridecount = 0;
    for (uint32_t off = 0; off < newninst && hasinitializers; off++)
        constantoverridecount += isoverriddenconst(off) ? 1 : 0;

    PendingArray<uint32_t> pendingoverrides(L);
    uint32_t* constantoverrides = NULL;
    if (constantoverridecount > 0)
    {
        pendingoverrides.allocate(constantoverridecount, classdef->memcat);
        constantoverrides = pendingoverrides.data;

        uint32_t next = 0;
        for (uint32_t off = 0; off < newninst; off++)
            if (isoverriddenconst(off))
                constantoverrides[next++] = off;
    }

    // the static slots move past every new object slot
    uint32_t staticshift = newninst - ownninst;

    for (uint32_t off = 0; off < newall; off++)
    {
        // the per-object scoped fields' slots: the class's own, and the ones appended after every named field
        bool unnamed = off < newninst && !newmembers[off].name;
        if (unnamed)
            continue;

        // the slot reserved for `__init` has no name either (luaR_sealclassshape)
        TString* name = newmembers[off].name ? newmembers[off].name : initname;
        luaR_mapmembername(L, newmap, /* scopedoffsetsbyname= */ NULL, name, off, newmembers, newninst);
    }

    // Install the new layout. No object of this class exists yet: the class statement is still running.
    luaM_freearray(L, classdef->members, classdef->membercount, Member, classdef->memcat);
    luaM_freearray(L, classdef->slots, ownnstatic, TValue, classdef->memcat);
    if (classdef->fielddefaults)
        luaM_freearray(L, classdef->fielddefaults, ownninst, TValue, classdef->memcat);

    classdef->members = pendingmembers.release();
    classdef->slots = pendingstatics.release();
    classdef->fielddefaults = pendingdefaults.release();
    classdef->constantoverrides = pendingoverrides.release();
    classdef->constantoverridecount = constantoverridecount;
    classdef->fieldcount = newninst;
    classdef->membercount = newall;
    classdef->objectmembercount = newninst + newnvisible;
    classdef->offsetsbyname = newmap;
    luaC_objbarrier(L, classdef, newmap);

    if (luaR_hasinit(classdef))
        classdef->initoffset += staticshift;

    if (classdef->poddefaultsoffset != LUAR_NOMEMBER)
        classdef->poddefaultsoffset += staticshift;

    if (classdef->podimplementsoffset != LUAR_NOMEMBER)
        classdef->podimplementsoffset += staticshift;

    luaR_buildpositions(L, classdef, classdef->parametercount >= 0);

    // A default becomes the class's own method: a copy stamped with the class, so its `self` check, private access and
    // slot caches all belong to this class (luaR_addclassmember).
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            // a scoped member is luaR_implementqualified's
            TString* name = trait->members[off].name;
            uint32_t flags = flagsat(trait, off);
            if (!name || (flags & LBC_CLASSMEMBER_EXPECTED) || luaR_placement(flags).isTraitAlone() || luaR_isscoped(trait, off))
                continue;

            const TValue* provider = luaH_getstr(added[isstaticat(trait, off)], name);
            if (!ttisclass(provider) || classvalue(provider) != trait)
                continue;

            // Luwu Traits (rfcs/classes/traits.md): a field on the class value starts with the trait's value
            if (trait->members[off].flags & LBC_CLASSMEMBER_FIELD)
            {
                uint32_t target = luaR_classvalueoffset(classdef, name);
                TValue* slot = &classdef->slots[target - classdef->fieldcount];
                setobj(L, slot, &trait->slots[off - trait->fieldcount]);
                luaC_barrier(L, classdef, slot);
                continue;
            }

            luaD_checkstack(L, 1);
            setclvalue(L, L->top, luaR_classtraitfunction(L, classdef, luaR_traitownfunction(trait, off)));
            L->top++;
            // Objects or tags read at most one of the members the class declares under each name
            bool onvalue = luaR_placement(flags).isOnValue() && !luaR_isbesidevaluemetamethod(trait, off, added[1]);
            luaR_addclassmember(L, classdef, name, L->top - 1, onvalue ? LUAR_NEWMEMBER_CLASSVALUE : LUAR_NEWMEMBER_OBJECTS);
            L->top--;
        }
    }

    // A default the class overrides still gets a copy stamped with the class, for `Trait.method(obj)` to run
    for (int i = 0; i < numtraits; i++)
    {
        Class* trait = traitat(i);

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            TString* name = trait->members[off].name;
            if (!name || (trait->members[off].flags & (LBC_CLASSMEMBER_EXPECTED | LBC_CLASSMEMBER_FIELD)))
                continue;

            // only a method reads as a dispatcher; a static is called as itself
            const TValue* fn = &trait->slots[off - trait->fieldcount];
            if (!luaR_istraitdispatcher(fn))
                continue;

            // pass 1 credits the trait with every default the class doesn't define itself; a scoped one is
            // luaR_implementqualified's
            const TValue* provider = luaH_getstr(added[isstaticat(trait, off)], name);
            if ((ttisclass(provider) && classvalue(provider) == trait) || luaR_isscoped(trait, off))
                continue;

            luaR_addtraitdefaultcopy(L, classdef, trait, off);
        }
    }

    luaR_implementqualified(L, classdef, first, numtraits, firstscoped);

    // What construction runs for the trait fields that aren't constants (LOP_INITTRAITS): the class's copy of each
    // trait's `__traitinit`. They run in dependency order, so a trait that overrides a field of a trait it needs writes
    // that field last and its value is the one that stays. A copy writes the fields by name, so its slot caches learn
    // this class's offsets.
    const int orderbase = luaR_pushinitorder(L, resolved, n);

    // Which of the class's `implements` arguments (all the entries' arguments, in list order) a trait's copy takes:
    // its own entry's, or none for a trait the class didn't list
    auto argsof = [&](const Class* trait, uint32_t* offset, uint32_t* count)
    {
        *offset = 0;
        *count = 0;

        uint32_t entryoffset = 0;
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t entrycount = uint32_t(nvalue(restorestack(L, listedslot) + n + i));

            if (traitat(int(i)) == trait)
            {
                *offset = entryoffset;
                *count = entrycount;
                return;
            }

            entryoffset += entrycount;
        }
    };

    // Every entry is complete before the array is the class's. The copies below allocate, and the garbage collector may
    // visit the class then.
    ImplementedTrait* implementedtraits = luaM_newarray(L, numtraits, ImplementedTrait, classdef->memcat);
    for (int i = 0; i < numtraits; i++)
    {
        ImplementedTrait* entry = &implementedtraits[i];
        entry->trait = luaR_astrait(traitat(i));
        setnilvalue(&entry->initializer);
        argsof(entry->trait, &entry->firstarg, &entry->argcount);
        entry->hookpending = false;
    }

    for (int i = 0; i < numtraits; i++)
    {
        const Class* trait = classvalue(L->base + orderbase + i);
        uint32_t index = 0;
        while (implementedtraits[index].trait != trait)
            index++;
        implementedtraits[i].initorder = index;
    }

    classdef->traits = implementedtraits;
    classdef->traitcount = uint32_t(numtraits);
    for (int i = 0; i < numtraits; i++)
        luaC_objbarrier(L, classdef, traitat(i));

    for (int i = 0; i < numtraits && hasinitializers; i++)
    {
        ImplementedTrait* entry = &classdef->traits[i];
        const TValue* init = luaR_findstaticmember(L, entry->trait, "__traitinit");
        if (!init)
            continue;

        LUAU_ASSERT(ttisfunction(init));
        Closure* copy = luaR_classtraitfunction(L, classdef, init);
        setclvalue(L, &entry->initializer, copy);
        luaC_barrier(L, classdef, &entry->initializer);
        luaR_stamptraitcopy(L, copy, classdef);
    }

    for (uint32_t off = 0; off < classdef->membercount; off++)
        luaR_noteaccessflags(classdef, off);

    classdef->offsetsbyname->readonly = true;
    classdef->stage = ClassStage::Ready;
    // every compiled copy the class uses is a member, a trait default or a trait initializer by now
    classdef->compiledcopies = NULL;

    // Luwu opaque values: only the builtin trait `class.Opaque` provides `__opaque`, so implementing it marks the class
    if (!ttisnil(luaH_getstr(classdef->offsetsbyname, luaS_newliteral(L, LUWU_OPAQUE_MARK))))
        classdef->isopaque = true;

    // LBC_NEWCLASSMEMBER_IMPLEMENTED runs the `__implemented` hooks once the fields on the class value have their values
    for (int i = 0; i < numtraits; i++)
        classdef->traits[i].hookpending = luaR_findstaticmember(L, traitat(i), "__implemented") != NULL;

    L->top = restorestack(L, oldtop);
}

// Luwu Tags (rfcs/tags.md): pushes the pending `__implemented` hooks of the tag `id`, marks them as no longer pending, and
// returns how many it pushed
static uint32_t luaR_pushtaghooks(lua_State* L, int id)
{
    LuwuTagInfo& info = *luaY_info(L->global, id);
    if (!info.hookspending)
        return 0;

    info.hookspending = false;
    uint32_t numhooks = 0;
    for (;;)
    {
        const TValue* trait = luaH_getnum(info.traits, -int(numhooks) - 1);
        if (ttisnil(trait))
            return numhooks;

        luaD_checkstack(L, 1);
        setobj2s(L, L->top, luaR_findstaticmember(L, classvalue(trait), "__implemented"));
        L->top++;
        numhooks++;
    }
}

// Pushes the pending `__implemented` hooks of `classdef`, marks them as no longer pending, and returns how many it pushed
static uint32_t luaR_pushclasshooks(lua_State* L, Class* classdef)
{
    // A trait's hook runs after the hooks of the traits it needs
    luaD_checkstack(L, int(classdef->traitcount));
    uint32_t numhooks = 0;
    for (uint32_t i = 0; i < classdef->traitcount; i++)
    {
        ImplementedTrait* entry = &classdef->traits[classdef->traits[i].initorder];
        if (!entry->hookpending)
            continue;

        entry->hookpending = false;
        const TValue* hook = luaR_findstaticmember(L, entry->trait, "__implemented");
        LUAU_ASSERT(hook);
        setobj2s(L, L->top, hook);
        L->top++;
        numhooks++;
    }

    return numhooks;
}

void luaR_runimplementedhooks(lua_State* L, const TValue* target)
{
    // copied because the hooks can move the stack
    TValue given = *target;
    ptrdiff_t firstslot = savestack(L, L->top);

    // Every hook leaves the pending list before the first one runs because a hook can raise. Each hook runs only once even
    // when the class statement runs again.
    uint32_t numhooks = ttistag(&given) ? luaR_pushtaghooks(L, tagid(&given)) : luaR_pushclasshooks(L, classvalue(&given));
    if (numhooks == 0)
        return;

    // Each hook is given the finished class or the tag. An error in one is raised from the class statement.
    luaD_checkstack(L, 2);
    for (uint32_t i = 0; i < numhooks; i++)
    {
        StkId hook = restorestack(L, firstslot) + i;
        setobj2s(L, L->top, hook);
        setobj2s(L, L->top + 1, &given);
        L->top += 2;
        luaD_call(L, L->top - 2, 0);
    }

    L->top = restorestack(L, firstslot);
}

bool luaR_nexttraitinit(lua_State* L, StkId state, StkId frame, int nargs)
{
    LUAU_ASSERT(ttisnumber(state) && ttisobject(state + 1));

    Object* object = objectvalue(state + 1);
    Class* classdef = object->lclass;
    uint32_t next = uint32_t(nvalue(state));

    while (next < classdef->traitcount)
    {
        const ImplementedTrait* entry = &classdef->traits[classdef->traits[next].initorder];
        next++;
        if (ttisnil(&entry->initializer))
            continue;

        uint32_t argoffset = entry->firstarg;
        uint32_t argcount = entry->argcount;

        // the compiler passes every `implements` entry's arguments, which the class's entries index into
        LUAU_ASSERT(argoffset + argcount <= uint32_t(nargs));

        setnvalue(state, double(next));
        setobj2s(L, frame, &entry->initializer);
        setobj2s(L, frame + 1, state + 1);

        for (uint32_t a = 0; a < uint32_t(nargs); a++)
        {
            if (a < argcount)
            {
                setobj2s(L, frame + 2 + a, state + 2 + argoffset + a);
            }
            else
            {
                setnilvalue(frame + 2 + a);
            }
        }

        return true;
    }

    if (classdef->constantoverridecount == 0)
        return false;

    // An overridden field's constant goes back in last: allocation copied it in, then the overridden trait's initializer
    // wrote the field by name (see Class::constantoverrides)
    for (uint32_t i = 0; i < classdef->constantoverridecount; i++)
    {
        uint32_t off = classdef->constantoverrides[i];
        setobj(L, &luaR_members(object)[off], &classdef->fielddefaults[off]);
    }

    // the constants were already reachable from the class, but the object may have been blackened by an initializer
    luaC_barrierfast(L, object);

    return false;
}

// Whether the class value of a class implementing `trait` has every member the trait and the traits it needs give the class,
// none of them taking `self`
static bool luaR_onvaluesof(lua_State* L, Trait* trait)
{
    luaR_resolvetraitcopies(L, trait);
    return trait->resolvestate == LUAR_TRAITCOPIES_RESOLVED && !trait->needsobject;
}

bool luaR_valueimplements(lua_State* L, Class* classdef, Class* implemented)
{
    Trait* trait = luaR_astrait(implemented);
    if (!classdef->istrait)
    {
        return luaR_implements(classdef, trait) && luaR_onvaluesof(L, trait);
    }

    Trait* needing = luaR_astrait(classdef);
    luaR_resolvetraitcopies(L, needing);
    TValue key;
    setclassvalue(L, &key, trait);
    bool needs = needing->neededtraits && !ttisnil(luaH_get(needing->neededtraits, &key));
    if (!needs)
        return false;

    luaR_resolvetraitcopies(L, trait);
    return trait->resolvestate == LUAR_TRAITCOPIES_RESOLVED && !trait->hasnontraitmembers;
}

bool luaR_implements(const Class* classdef, const Class* trait)
{
    for (uint32_t i = 0; i < classdef->traitcount; i++)
        if (classdef->traits[i].trait == trait)
            return true;

    // Luwu opaque values: `class.Opaque` is the only opaque trait (luaopen_class), and a class marked through
    // lua_setclassopaque implements it too
    return trait->istrait && trait->isopaque && classdef->isopaque;
}

bool luaR_isnoneof(lua_State* L, const TValue* value, const Class* trait)
{
    return ttissymnone(value) && trait == L->global->builtinclasses[LUWU_BUILTIN_OPTION];
}

bool luaR_anyimplements(lua_State* L, const TValue* value, Class* trait)
{
    if (ttisclass(value))
        return luaR_valueimplements(L, classvalue(value), trait);
    if (ttisobject(value))
        return luaR_implements(objectvalue(value)->lclass, trait);
    if (!ttistag(value))
        return luaR_isnoneof(L, value, trait);
    if (!luaY_implements(L->global, value, trait))
        return false;

    // Luwu Tags (rfcs/tags.md): a constructor implements what the class value of a class with its traits would
    return !ttistagconstructor(value) || luaR_onvaluesof(L, luaR_astrait(trait));
}

// What `t`, a table keyed by classes, has for `key`
static const TValue* luaR_getbyclass(const LuaTable* t, const Class* key)
{
    TValue k;
    k.value.gc = cast_to(GCObject*, const_cast<Class*>(key));
    k.tt = LUA_TCLASS;
    return luaH_get(const_cast<LuaTable*>(t), &k);
}

bool luaR_tagtraitentry(const LuaTable* traits, const Class* trait)
{
    return !ttisnil(luaR_getbyclass(traits, trait)) || (trait && trait == luaR_tagbody(traits));
}

Trait* luaR_tagtraitat(const LuaTable* traits, int index)
{
    LUAU_ASSERT(index >= 1);
    // luaR_implementtagtraits makes room for every trait in the array
    if (index > traits->sizearray || !ttisclass(&traits->array[index - 1]))
        return NULL;
    return luaR_astrait(classvalue(&traits->array[index - 1]));
}

Class* luaR_tagbody(const LuaTable* traits)
{
    TValue key;
    setbvalue(&key, 1);
    const TValue* body = luaH_get(const_cast<LuaTable*>(traits), &key);
    return ttisclass(body) ? classvalue(body) : NULL;
}

// The key in LuwuTagInfo::traits of the values that the fields of `trait` have on the tag
static TValue luaR_tagvalueskey(const Class* trait, bool isbody)
{
    TValue key;
    if (isbody)
    {
        setbvalue(&key, 0);
    }
    else
    {
        key.value.gc = cast_to(GCObject*, const_cast<Class*>(trait));
        key.tt = LUA_TCLASS;
    }
    return key;
}

// The values that the fields of `trait` have on a tag with `traits`, by member offset plus 1. NULL without fields.
static LuaTable* luaR_tagvalues(const LuaTable* traits, const Class* trait)
{
    const TValue* values = luaR_getbyclass(traits, trait);
    if (ttisnil(values) && trait == luaR_tagbody(traits))
    {
        TValue key = luaR_tagvalueskey(trait, /* isbody= */ true);
        values = luaH_get(const_cast<LuaTable*>(traits), &key);
    }
    return ttistable(values) ? hvalue(values) : NULL;
}

// What a trait gives a tag for a name
struct TagMember
{
    uint32_t offset; // of the member in the trait, or LUAR_NOMEMBER when the trait doesn't provide the name
    bool expected;   // an optional function that nothing defines, which reads as nil
};

// What `trait` gives one side of a tag for `name`: with `isstatic`, what only a class value reads (a constructor stands for
// it), and otherwise what the tag reads
static TagMember luaR_tagmemberof(const Class* trait, TString* name, bool isstatic)
{
    const TagMember missing = {LUAR_NOMEMBER, false};
    // luaR_traitmemberoffset needs the trait to have the name
    if (isstatic && luaR_memberoffset(trait, name) == LUAR_NOMEMBER)
        return missing;

    uint32_t off = isstatic ? luaR_traitmemberoffset(trait, name, /* classvalue= */ true, PlacementWord::Tags)
                            : luaR_instanceoffset(trait, name, PlacementWord::Tags);
    if (off == LUAR_NOMEMBER || off < trait->fieldcount)
        return missing;

    uint32_t flags = luaR_classsideflags(trait, off, PlacementWord::Tags);
    Placement placement = luaR_placement(flags);
    bool expected = (flags & LBC_CLASSMEMBER_EXPECTED) != 0;
    bool provided = !luaR_isscoped(trait, off) && !placement.isTraitAlone() && placement.isValueOnly() == isstatic &&
                    (!expected || (flags & LBC_CLASSMEMBER_OPTIONAL)) && !luaR_istraitinternal(name);
    return provided ? TagMember{off, expected} : missing;
}

// The provider of the members of one side of a tag (luaR_tagmemberof). See luaR_tagmember.
static uint32_t luaR_tagmemberon(const LuaTable* traits, TString* name, bool isstatic, Class** provider)
{
    // What a `with` body defines replaces what the tag's other traits define: the body needs every one of those traits
    if (Class* body = luaR_tagbody(traits))
    {
        TagMember member = luaR_tagmemberof(body, name, isstatic);
        if (member.offset != LUAR_NOMEMBER && !member.expected)
        {
            *provider = body;
            return member.offset;
        }
    }

    Trait* trait;
    TagMember found = {LUAR_NOMEMBER, false};
    for (int i = 1; (trait = luaR_tagtraitat(traits, i)) != NULL; i++)
    {
        TagMember member = luaR_tagmemberof(trait, name, isstatic);
        if (member.offset == LUAR_NOMEMBER)
            continue;

        // of two traits, luaR_implementtraits made sure that one needs the other
        bool replaces = found.offset == LUAR_NOMEMBER || (found.expected && !member.expected) ||
                        (found.expected == member.expected && trait->neededtraits && !ttisnil(luaR_getbyclass(trait->neededtraits, *provider)));
        if (!replaces)
            continue;

        found = member;
        *provider = trait;
    }

    return found.offset;
}

uint32_t luaR_tagmember(const TValue* sym, const LuaTable* traits, TString* name, Class** provider)
{
    *provider = NULL;

    bool constructor = ttistagconstructor(sym);
    uint32_t offset = luaR_tagmemberon(traits, name, /* isstatic= */ constructor, provider);
    if (offset != LUAR_NOMEMBER || !luaY_istype(sym))
        return offset;

    return luaR_tagmemberon(traits, name, /* isstatic= */ !constructor, provider);
}

uint32_t luaR_declaredtagmember(const TValue* sym, const LuaTable* traits, TString* name, Class** provider)
{
    uint32_t offset = luaR_tagmember(sym, traits, name, provider);
    if (offset != LUAR_NOMEMBER || !ttistagconstructor(sym))
        return offset;

    return luaR_tagmemberon(traits, name, /* isstatic= */ false, provider);
}

bool luaR_tagreadsmember(const TValue* sym, const Class* trait, uint32_t off)
{
    TString* name = trait->members[off].name;
    if (!name)
        return false;

    return luaR_tagmemberof(trait, name, /* isstatic= */ false).offset == off ||
           (luaY_istype(sym) && luaR_tagmemberof(trait, name, /* isstatic= */ true).offset == off);
}

const TValue* luaR_tagmembervalue(const LuaTable* traits, const Class* provider, uint32_t off)
{
    uint32_t flags = provider->members[off].flags;
    if (flags & LBC_CLASSMEMBER_EXPECTED)
        return luaO_nilobject;

    if (!(flags & LBC_CLASSMEMBER_FIELD))
        return luaR_traitownfunction(provider, off);

    LuaTable* values = luaR_tagvalues(traits, provider);
    LUAU_ASSERT(values);
    return luaH_getnum(values, int(off) + 1);
}

const TValue* luaR_tagwrap(lua_State* L, const LuaTable* traits)
{
    const Class* body = luaR_tagbody(traits);
    if (!body)
        return NULL;

    uint32_t off = luaR_instanceoffset(body, luaS_newliteral(L, "__wrap"), PlacementWord::Tags);
    return off != LUAR_NOMEMBER ? luaR_traitownfunction(body, off) : NULL;
}

bool luaR_readtagmember(lua_State* L, const TValue* sym, TString* name, const Closure* accessor, StkId val)
{
    const LuwuTagInfo* info = luaY_info(L->global, tagid(sym));

    Class* provider;
    uint32_t off = luaR_tagmember(sym, info->traits, name, &provider);
    if (off == LUAR_NOMEMBER)
        return false;

    uint32_t flags = provider->members[off].flags;
    if ((flags & LBC_CLASSMEMBER_PRIVATE) && !luaR_ownstagtraits(info->traits, accessor))
    {
        TValue key;
        setsvalue(L, &key, name);
        luaG_privatetagaccesserror(L, &key, sym, accessor);
    }

    setobj2s(L, val, luaR_tagmembervalue(info->traits, provider, off));
    return true;
}

// The offset in `*provider` of the metamethod `name` that `sym` gets from its `traits`, or -1. A constructor uses a class
// value's metamethods (`static function __len(Self)`). A tag that holds nothing uses one of those when no trait gives it one
// that takes `self`.
static uint32_t luaR_tagmetamethodoffset(const TValue* sym, const LuaTable* traits, TString* name, Class** provider)
{
    *provider = NULL;

    uint32_t offset = ttistagconstructor(sym) ? LUAR_NOMEMBER : luaR_tagmemberon(traits, name, /* isstatic= */ false, provider);
    if (offset != LUAR_NOMEMBER || !luaY_istype(sym))
        return offset;

    offset = luaR_tagmemberon(traits, name, /* isstatic= */ true, provider);
    return offset != LUAR_NOMEMBER && luaR_isvaluemetamethodat(*provider, offset) ? offset : LUAR_NOMEMBER;
}

const TValue* luaR_tagmetamethod(lua_State* L, const TValue* sym, TString* name)
{
    const LuaTable* traits = luaY_traitsof(L->global, sym);
    if (!traits)
        return luaO_nilobject;

    Class* provider;
    uint32_t offset = luaR_tagmetamethodoffset(sym, traits, name, &provider);
    bool isfunction = offset != LUAR_NOMEMBER && !(provider->members[offset].flags & (LBC_CLASSMEMBER_FIELD | LBC_CLASSMEMBER_EXPECTED));
    return isfunction ? luaR_traitownfunction(provider, offset) : luaO_nilobject;
}

// Whether the member at `off` of `trait` is a one-value field that tags or their constructors read
static bool luaR_istagfield(const Class* trait, uint32_t off)
{
    uint32_t flags = luaR_classsideflags(trait, off, PlacementWord::Tags);
    return trait->members[off].name && (flags & LBC_CLASSMEMBER_FIELD) && !(flags & (LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_EXPECTED)) &&
           !luaR_placement(flags).isTraitAlone();
}

// Whether `traits` (LuwuTagInfo::traits, or NULL) is what a tag that lists the `n` traits at `listed` would get: the
// same traits whose fields still have the recorded values. A `with` body made each run counts as the same trait as the
// declaration it was copied from.
static bool luaR_hastagtraits(const LuaTable* traits, const TValue* listed, uint32_t n)
{
    if (!traits || nvalue(luaH_getnum(const_cast<LuaTable*>(traits), 0)) != double(n))
        return false;

    for (uint32_t i = 0; i < n; i++)
    {
        const Class* known = luaR_tagtraitat(traits, int(i) + 1);
        if (!ttisclass(listed + i) || !known)
            return false;

        const Class* trait = classvalue(listed + i);
        bool samebody = trait->origin.istagbody && trait->origin.declaration == known;
        if (trait != known && !samebody)
            return false;
    }

    Trait* trait;
    for (int i = 1; (trait = luaR_tagtraitat(traits, i)) != NULL; i++)
    {
        // a `with` body has no entry
        const TValue* values = luaR_getbyclass(traits, trait);
        if (!ttistable(values))
            continue;

        for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
        {
            const TValue* current = &trait->slots[off - trait->fieldcount];
            if (luaR_istagfield(trait, off) && !luaO_rawequalObj(current, luaH_getnum(hvalue(values), int(off) + 1)))
                return false;
        }
    }

    return true;
}

// Records the current values of the fields of `trait` in `traits` (LuwuTagInfo::traits)
static void luaR_settagvalues(
    lua_State* L,
    LuaTable* traits,
    Class* trait,
    bool isbody
)
{
    TValue key = luaR_tagvalueskey(trait, isbody);
    LuaTable* values = NULL;
    for (uint32_t off = trait->fieldcount; off < trait->membercount; off++)
    {
        if (!luaR_istagfield(trait, off))
            continue;

        if (!values)
        {
            values = luaH_new(L, 0, 1);
            sethvalue(L, luaH_set(L, traits, &key), values);
        }
        setobj2t(L, luaH_setnum(L, values, int(off) + 1), &trait->slots[off - trait->fieldcount]);
    }

    if (!values)
        setbvalue(luaH_set(L, traits, &key), 1);
}

// Records in `traits` (LuwuTagInfo::traits) that `body` is the `with` body of the tag
static void luaR_settagbody(lua_State* L, LuaTable* traits, Class* body)
{
    TValue key;
    setbvalue(&key, 1);
    setclassvalue(L, luaH_set(L, traits, &key), body);
}

// A copy of `traits` (LuwuTagInfo::traits) with `body` as the `with` body. Leaves out the values of the body's fields.
static LuaTable* luaR_withtagbody(lua_State* L, const LuaTable* traits, Class* body)
{
    const Class* previous = luaR_tagbody(traits);
    LuaTable* copy = luaH_clone(L, const_cast<LuaTable*>(traits));

    // the listed traits, then the hooks
    for (int step = 1; step >= -1; step -= 2)
    {
        const TValue* trait;
        for (int i = step; !ttisnil(trait = luaH_getnum(copy, i)); i += step)
            if (classvalue(trait) == previous)
                setclassvalue(L, luaH_setnum(L, copy, i), body);
    }

    luaR_settagbody(L, copy, body);
    return copy;
}

// Keeps the checked `traits` of a run on the constant `declaration` that the tag was copied from. The next runs only make a
// new `body`, and nothing the checks read changes with it. Does nothing when a run can differ in more than the body: when
// the body copies functions, or a trait is made each run too. Keeping one of those would also keep what it captured.
static void luaR_keeptagtraits(
    lua_State* L,
    int declaration,
    const LuaTable* traits,
    const Trait* body
)
{
    if (!body->origin.declaration || body->copiesfromneeded || luaY_info(L->global, declaration)->traits)
        return;

    const Class* trait;
    for (int i = 1; (trait = luaR_tagtraitat(traits, i)) != NULL; i++)
        if (trait != body && trait->origin.declaration)
            return;

    Trait* constant = luaR_astrait(body->origin.declaration);
    constant->neededtraits = body->neededtraits;
    if (constant->neededtraits)
        luaC_objbarrier(L, constant, constant->neededtraits);
    constant->needsobject = body->needsobject;
    constant->hasnontraitmembers = body->hasnontraitmembers;
    constant->resolvestate = body->resolvestate;

    luaY_settraits(L, declaration, luaR_withtagbody(L, traits, constant));
}

// Gives the tag `id` the traits an earlier run was checked with (luaR_keeptagtraits), and the `body` of this run
static void luaR_reusetagtraits(
    lua_State* L,
    int id,
    const LuaTable* known,
    Trait* body
)
{
    LUAU_ASSERT(body->origin.declaration);
    const Trait* constant = luaR_astrait(body->origin.declaration);
    LUAU_ASSERT(constant->resolvestate == LUAR_TRAITCOPIES_RESOLVED);
    if (body->resolvestate == LUAR_TRAITCOPIES_PENDING)
    {
        body->neededtraits = constant->neededtraits;
        if (body->neededtraits)
            luaC_objbarrier(L, body, body->neededtraits);
        body->needsobject = constant->needsobject;
        body->hasnontraitmembers = constant->hasnontraitmembers;
        body->resolvestate = LUAR_TRAITCOPIES_RESOLVED;
    }

    LuaTable* traits = luaR_withtagbody(L, known, body);
    luaR_settagvalues(L, traits, body, /* isbody= */ true);
    luaY_settraits(L, id, traits);
    luaC_checkGC(L);
}

// Luwu Tags (rfcs/tags.md): gives the tag `tag` the `n` traits at `listed` (the layout is luaR_implementtraits's).
// `flags` holds the LBC_IMPLEMENTS_TAG* flags. Raises for whatever a class's `implements` list
// would.
static void luaR_implementtagtraits(
    lua_State* L,
    const TValue* tag,
    StkId listed,
    uint32_t n,
    uint32_t flags
)
{
    int id = tagid(tag);
    luaY_info(L->global, id)->isvariant = (flags & LBC_IMPLEMENTS_TAGVARIANT) != 0;
    const LuaTable* known = luaY_info(L->global, id)->traits;
    if (luaR_hastagtraits(known, listed, n))
    {
        if (flags & LBC_IMPLEMENTS_TAGDECLARATION)
            luaR_reusetagtraits(L, id, known, luaR_astrait(classvalue(listed + (n - 1))));
        return;
    }

    ptrdiff_t listedslot = savestack(L, listed);
    ptrdiff_t oldtop = savestack(L, L->top);

    // `info` isn't used after this: a `__needs` function can register tags and move the registry's entries
    const LuwuTagInfo* info = luaY_info(L->global, id);
    const TraitImplementer who = {info->name, NULL, info->field, (flags & LBC_IMPLEMENTS_TAGVARIANT) != 0, *tag};

    ResolvedTraits resolved;
    bool pending = luaR_resolvetraits(L, who, listedslot, n, resolved);
    LUAU_ASSERT(pending);

    // finding which of two traits overrides the other reads Trait::neededtraits (luaR_tagmember)
    for (int i = 0; i < resolved.count; i++)
        luaR_resolvetraitcopies(L, luaR_astrait(classvalue(L->base + resolved.first + i)));

    const int orderbase = luaR_pushinitorder(L, resolved, n);
    luaD_checkstack(L, 1);
    LuaTable* traits = luaH_new(L, resolved.count, resolved.count + 2);
    sethvalue(L, L->top, traits);
    L->top++;

    setnvalue(luaH_setnum(L, traits, 0), double(n));
    Trait* body = (flags & LBC_IMPLEMENTS_TAGBODY) ? luaR_astrait(classvalue(restorestack(L, listedslot) + (n - 1))) : NULL;
    for (int i = 0; i < resolved.count; i++)
    {
        Class* trait = classvalue(L->base + resolved.first + i);
        setclassvalue(L, luaH_setnum(L, traits, i + 1), trait);
        luaR_settagvalues(L, traits, trait, trait == body);
    }

    int numhooks = 0;
    for (int i = 0; i < resolved.count; i++)
    {
        const TValue* trait = L->base + orderbase + i;
        if (luaR_findstaticmember(L, classvalue(trait), "__implemented"))
            setobj2t(L, luaH_setnum(L, traits, -++numhooks), trait);
    }

    if (body)
        luaR_settagbody(L, traits, body);
    if (flags & LBC_IMPLEMENTS_TAGDECLARATION)
        luaR_keeptagtraits(L, tagid(restorestack(L, listedslot) + n * 2), traits, body);

    luaY_settraits(L, id, traits);
    L->top = restorestack(L, oldtop);
    luaC_checkGC(L);
}

void luaR_implementlisted(
    lua_State* L,
    const TValue* target,
    StkId listed,
    uint32_t n,
    uint32_t tagflags
)
{
    if (ttistag(target))
        luaR_implementtagtraits(L, target, listed, n, tagflags);
    else
        luaR_implementtraits(L, classvalue(target), listed, n);
}

// Luwu bundles: how deep bundles nest inside a key before an inner one counts by identity. It bounds the C stack a table
// lookup uses: a chain of bundles can be as deep as a list.
static const int kKeyByValueDepth = 32;

// Luwu bundles: the heaviest bundle (LuauBundleKey::weight) that compares by value. Bundles can share nested bundles, so
// a few small ones can unfold to billions of values, and comparing two equal copies would visit all of them.
static const uint32_t kBundleWeightLimit = 1 << 16;

// Mixes `value` into the hash `h`. The shift brings the high bits down because the multiplication only moves bits up, and
// small whole numbers differ only in the high bits. Many pairs in a large grid would share a hash without it.
static unsigned int mixkeyhash(unsigned int h, unsigned int value)
{
    h = (h ^ value) * 0x01000193u;
    return h ^ (h >> 15);
}

// A value's hash. Values that are raw equal hash the same: the sign of a zero is dropped. A nested bundle gives the hash it
// was built with. The hash of a tag comes from the declaration and payload of that tag.
unsigned int luaR_valuehash(const TValue* value)
{
    switch (ttype(value))
    {
    case LUA_TTAG:
    case LUA_TGCTAG:
        return luaY_hash(value);
    case LUA_TNUMBER:
    {
        double n = nvalue(value);
        uint64_t bits;
        memcpy(&bits, &n, sizeof(bits));
        bits &= ~(uint64_t(1) << 63);
        return unsigned(bits) ^ unsigned(bits >> 32);
    }
    case LUA_TINTEGER:
    {
        uint64_t bits = uint64_t(lvalue(value));
        return unsigned(bits) ^ unsigned(bits >> 32);
    }
    case LUA_THEAPINTEGER:
        // equal bigints are separate objects, so the hash comes from the value
        return luaZ_hash(value);
    case LUA_TBOOLEAN:
        return unsigned(bvalue(value));
    case LUA_TSTRING:
        return tsvalue(value)->hash;
    case LUA_TLIGHTUSERDATA:
        return unsigned(uintptr_t(pvalue(value)));
    case LUA_TOBJECT:
        if (luaR_isbundle(objectvalue(value)))
            return luaR_bundlekey(objectvalue(value))->hash;
        return unsigned(uintptr_t(gcvalue(value)));
    case LUA_TVECTOR:
        return luaH_hashkey(value);
    default:
        return iscollectable(value) ? unsigned(uintptr_t(gcvalue(value))) : unsigned(ttype(value));
    }
}

// The key of a bundle holding `n` values: its hash, and its weight (the size of the tree it unfolds to)
static LuauBundleKey bundlekeyof(const TValue* values, uint32_t n)
{
    unsigned int h = mixkeyhash(0x811c9dc5u, n);
    uint64_t weight = 1;

    for (uint32_t i = 0; i < n; i++)
    {
        h = mixkeyhash(h, luaR_valuehash(&values[i]));

        bool nested = ttisobject(&values[i]) && luaR_isbundle(objectvalue(&values[i]));
        weight += nested ? luaR_bundlekey(objectvalue(&values[i]))->weight : 1;
    }

    // MurmurHash3 32-bit finalizer, as table keys use for pointers
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;

    LuauBundleKey key;
    key.hash = h;
    key.weight = weight > UINT32_MAX ? UINT32_MAX : uint32_t(weight);
    return key;
}

void luaR_sealbundle(Object* bundle)
{
    *luaR_bundlekey(bundle) = bundlekeyof(luaR_members(bundle), bundle->numberofmembers);
}

unsigned int luaR_keyhash(const Object* bundle)
{
    return luaR_bundlekey(bundle)->hash;
}

bool luaR_bundletooheavy(const Object* bundle)
{
    return luaR_bundlekey(bundle)->weight > kBundleWeightLimit;
}

static bool keyvaluesequal(const TValue* left, const TValue* right, uint32_t n, int depth);

// Past kKeyByValueDepth, or past the weight limit, a bundle is only equal to itself
static bool keyequal(const Object* a, const Object* b, int depth)
{
    if (a == b)
        return true;
    if (!luaR_isbundle(a) || !luaR_isbundle(b) || depth == 0)
        return false;
    if (a->numberofmembers != b->numberofmembers || luaR_bundlekey(a)->hash != luaR_bundlekey(b)->hash)
        return false;
    if (luaR_bundletooheavy(a) || luaR_bundletooheavy(b))
        return false;

    return keyvaluesequal(luaR_members(a), luaR_members(b), a->numberofmembers, depth - 1);
}

static bool keyvaluesequal(const TValue* left, const TValue* right, uint32_t n, int depth)
{
    for (uint32_t i = 0; i < n; i++)
    {
        bool equal;
        if (ttisobject(&left[i]) && ttisobject(&right[i]))
            equal = keyequal(objectvalue(&left[i]), objectvalue(&right[i]), depth);
        else
            equal = luaO_rawequalObj(&left[i], &right[i]);

        if (!equal)
            return false;
    }
    return true;
}

bool luaR_keyequal(const Object* a, const Object* b)
{
    return keyequal(a, b, kKeyByValueDepth);
}

bool luaR_bundlekeyprobe(const TValue* values, uint32_t n, unsigned int* hash)
{
    LuauBundleKey key = bundlekeyof(values, n);
    *hash = key.hash;
    return key.weight <= kBundleWeightLimit;
}

bool luaR_bundlekeyequals(const Object* bundle, unsigned int hash, const TValue* values, uint32_t n)
{
    // what keyequal decides for this bundle and a new one holding `values`, which is never the same object
    if (!luaR_isbundle(bundle) || bundle->numberofmembers != n || luaR_bundlekey(bundle)->hash != hash || luaR_bundletooheavy(bundle))
        return false;

    return keyvaluesequal(luaR_members(bundle), values, n, kKeyByValueDepth - 1);
}

// The class of a bundle of `size` values
static Class* bundleclass(lua_State* L, int size)
{
    if (size <= LUWU_BUNDLE_FIXED_MAX)
        return L->global->builtinclasses[LUWU_BUILTIN_BUNDLE0 + size];
    return L->global->builtinclasses[LUWU_BUILTIN_BIGBUNDLE];
}

Object* luaR_newbundleuninit(lua_State* L, int size, const char* what)
{
    LUAU_ASSERT(size >= 0);
    if (size > LUWU_BUNDLE_LIMIT)
        luaG_raisetoolarge(
            L, LUWU_ERRORAT_RUNNING, size,
            luaG_errortext(L, "%s: a bundle holds at most %d values, but got %d", what, LUWU_BUNDLE_LIMIT, size)
        );

    Class* classdef = bundleclass(L, size);
    if (!classdef)
        luaG_raiseabout(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDSTATE, NULL,
            luaG_errortext(L, "%s: open the bundle library (luaopen_bundle) before building a bundle", what)
        );

    Object* bundle = luaM_newgco(L, Object, luaR_bundleallocsize(uint32_t(size)), L->activememcat);
    luaC_init(L, bundle, LUA_TOBJECT);
    bundle->storagekind = LUAR_STORAGE_BUNDLE;
    bundle->lclass = classdef;
    bundle->numberofmembers = uint32_t(size);
    return bundle;
}

int luaR_bundlesize(const TValue* value)
{
    if (!ttisobject(value) || !luaR_isbundle(objectvalue(value)))
        return -1;
    return int(objectvalue(value)->numberofmembers);
}

void luaR_getbundleposition(lua_State* L, const Object* bundle, const TValue* key, StkId val)
{
    if (!ttisnumber(key))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the position", "number", key,
            luaG_errortext(L, "a bundle is indexed by position, but got %s", luaT_objtypename(L, key))
        );

    // checked before converting, which is undefined for a number out of an int's range
    double position = nvalue(key);
    bool inrange = position >= 1 && position <= double(bundle->numberofmembers) && position == floor(position);
    if (!inrange)
        luaG_raiseoutofrange(
            L, LUWU_ERRORAT_RUNNING, position, 1, bundle->numberofmembers,
            luaG_errortext(L, "position %.14g is out of range 1 to %d", position, int(bundle->numberofmembers))
        );

    setobj2s(L, val, &luaR_members(bundle)[int(position) - 1]);
}

l_noret luaR_bundleassignerror(lua_State* L, const Object* bundle, const TValue* key)
{
    TValue target;
    setobjectvalue(L, &target, const_cast<Object*>(bundle));
    if (ttisnumber(key))
        luaG_raisemember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, &target, NULL,
            luaG_errortext(L, "a bundle can't be changed; b:with(%.14g, value) makes a copy with that position replaced", nvalue(key))
        );
    luaG_raisemember(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, &target, NULL, luaG_errortext(L, "a bundle can't be changed"));
}

// Whether a builtin class's member is the class value's own metamethod: a name the registry allows on values, written
// static (luaR_NativeMember). Its function is a `method`, or for lua_newclass, one on the stack.
static bool luaR_isnativevaluemetamethod(const luaR_NativeMember& member)
{
    bool hasfunction = member.method || (member.isfunction && !(member.flags & LBC_CLASSMEMBER_EXPECTED));
    const Luau::ClassMemberName* special = Luau::findClassMemberName(member.name);
    return hasfunction && special && special->onValues && luaR_placement(member.flags).isValueOnly();
}

// The LBC_CLASSMEMBER_* bits of a member of a builtin class or trait. A member that names no placement gets the default
// one: each object holds a field, and a function is a method. A trait's method also reaches the tags that implement it.
static uint32_t luaR_nativememberflags(const luaR_NativeMember& member, bool istrait)
{
    bool isfield = !member.method && !member.isfunction;
    uint32_t flags = member.flags | (isfield ? LBC_CLASSMEMBER_FIELD : 0);

    // Luwu Traits (rfcs/classes/traits.md): a final field is also const, as the compiler marks one written in Luwu
    if (isfield && (flags & LBC_CLASSMEMBER_FINAL))
        flags |= LBC_CLASSMEMBER_CONST;

    if (!(flags & LBC_CLASSMEMBER_PLACEMENT))
    {
        flags |= LBC_CLASSMEMBER_OBJECTS;
        if (!isfield)
            flags |= LBC_CLASSMEMBER_ONVALUE | (istrait ? LBC_CLASSMEMBER_TAGS : 0);
    }
    return flags;
}

// Whether a builtin class's member follows the registry's rules for its name, as the parser holds a class body to them: a
// `__` field is one the registry names as a field, and a `__` function a metamethod, placed on the objects or (when the
// registry allows it) on the class value
#if defined(LUAU_ASSERTENABLED)
static bool luaR_isvalidnativemember(const luaR_NativeMember& member, bool istrait)
{
    if (member.name[0] != '_' || member.name[1] != '_')
        return true;

    const Luau::ClassMemberName* special = Luau::findClassMemberName(member.name);
    if (!special)
        return false;

    if (!member.method && !member.isfunction)
        return special->kind == Luau::ClassMemberNameKind::Field || special->kind == Luau::ClassMemberNameKind::BuiltinTraitField;

    // Luwu Traits (rfcs/classes/traits.md): a trait's `__implemented` and `__create` are its own, on the trait value, and so
    // are the `__needs` and `__traitinit` a native trait gives
    if (special->kind == Luau::ClassMemberNameKind::TraitHook)
        return istrait && (member.flags & LBC_CLASSMEMBER_PLACEMENT) == LBC_CLASSMEMBER_OWN;
    if (special->kind == Luau::ClassMemberNameKind::Internal)
        return istrait && (strcmp(member.name, "__needs") == 0 || strcmp(member.name, "__traitinit") == 0) &&
               (member.flags & LBC_CLASSMEMBER_PLACEMENT) == LBC_CLASSMEMBER_OWN;

    // Luwu ok operators: `__ok` can be a method of objects
    bool placed = luaR_placement(member.flags).isValueOnly();
    if (special->kind == Luau::ClassMemberNameKind::Field)
        return !placed;

    return special->kind == Luau::ClassMemberNameKind::Metamethod && (!placed || special->onValues);
}
#endif

// Whether a native member is a field: one with neither a method nor the marker of a function without one
static bool luaR_isnativefieldmember(const luaR_NativeMember& member)
{
    return !member.method && !member.isfunction;
}

// Whether a native member is a field that each object holds and that can't be read on the class value (Placement::isValueOnly).
// False for a trait's scoped field: the trait holds the first value and implementing classes add the slots for objects.
static bool luaR_isnativefield(const luaR_NativeMember& member)
{
    uint32_t flags = luaR_nativememberflags(member, /* istrait= */ false);
    bool onObjects = (flags & LBC_CLASSMEMBER_OBJECTS) && !(flags & (LBC_CLASSMEMBER_ONVALUE | LBC_CLASSMEMBER_SCOPED));
    return onObjects && luaR_isnativefieldmember(member);
}

// Whether a native member's slot stays empty: an expected function, which implementing classes define
static bool luaR_isnativeexpected(const luaR_NativeMember& member)
{
    return member.isfunction && !member.method && (member.flags & LBC_CLASSMEMBER_EXPECTED);
}

static Closure* luaR_newnativemethod(lua_State* L, const char* name, lua_CFunction method)
{
    Closure* cl = luaF_newCclosure(L, 0, L->gt);
    cl->c.f = method;
    cl->c.debugname = name;
    return cl;
}

static void luaR_addnativemethod(lua_State* L, Class* classdef, const char* name, lua_CFunction method)
{
    TValue value;
    setclvalue(L, &value, luaR_newnativemethod(L, name, method));
    luaR_addclassmember(L, classdef, luaS_new(L, name), &value, LUAR_NEWMEMBER_CLASSVALUE);
}

int luaR_falsemember(lua_State* L)
{
    // never called: luaR_newbuiltinclass stores `false` in the member instead
    LUAU_ASSERT(false);
    return 0;
}

// Adds how code reaches `classdef` to `b`: its outer classes' names, then its member name (`Error.NotFound`)
static void luaR_addclasspath(luaL_Strbuf* b, const Class* classdef)
{
    if (!classdef->outerclass)
    {
        luaL_addstring(b, getstr(classdef->name));
        return;
    }

    // a class's outer class is set once, by the class it's declared in, so the chain has no cycles
    luaR_addclasspath(b, classdef->outerclass);
    luaL_addchar(b, '.');
    luaL_addstring(b, getstr(classdef->nameinouter));
}

int luaR_builtinclasstostring(lua_State* L)
{
    // the class value's metatable only calls it with that class
    LUAU_ASSERT(L->top > L->base && ttisclass(L->base));
    const Class* classdef = classvalue(L->base);
    // Luwu Nested Declarations (rfcs/nested-declarations.md): a builtin class nested in another prints with its path
    luaL_Strbuf b;
    luaL_buffinit(L, &b);
    luaL_addstring(&b, "builtin ");
    luaL_addstring(&b, luaR_kindname(classdef));
    luaL_addchar(&b, ' ');
    luaR_addclasspath(&b, classdef);
    luaL_pushresult(&b);
    return 1;
}

// Builds a native class, or a trait when `istrait` is set (which has no `init`). A function member without a `method`
// that isn't expected takes the next function on the stack from `functions` up, when `functions` is set.
static Class* luaR_newnative(
    lua_State* L,
    const char* name,
    const luaR_NativeMember* members,
    int count,
    lua_CFunction init,
    bool istrait,
    StkId functions
)
{
    LUAU_ASSERT(!istrait || !init);
    ptrdiff_t functionsslot = functions ? savestack(L, functions) : 0;

    uint32_t numfields = 0;
    while (numfields < uint32_t(count) && luaR_isnativefield(members[numfields]))
        numfields++;

    // the class value's own metamethods have no member slot
    uint32_t numvalue = 0;
    for (int idx = 0; idx < count; idx++)
    {
#if defined(LUAU_ASSERTENABLED)
        LUAU_ASSERT(luaR_isvalidnativemember(members[idx], istrait));
        LUAU_ASSERT(!luaR_isnativeexpected(members[idx]) || istrait);
#endif
        numvalue += luaR_isnativevaluemetamethod(members[idx]) ? 1 : 0;
    }

    luaD_checkstack(L, 1);

    // Every part of the class is allocated separately, as the loader does it, so no GC step may run until the class is
    // anchored on the stack
    const ScopedSetGCThreshold pauseGC{L->global, SIZE_MAX};

    // every class has an `__init` member, `init` or the one that's only there to be refused by name
    uint32_t numslots = uint32_t(count) - numvalue;
    uint32_t numstatic = numslots - numfields + 1;
    Class* classdef = luaR_newclass(L, luaS_new(L, name), numfields, numstatic, /* hasmemberdefaults= */ false, istrait, /* declaration= */ NULL);
    LuaTable** scopedoffsets = istrait ? &luaR_astrait(classdef)->scopedoffsetsbyname : NULL;
    setclassvalue(L, L->top, classdef);
    incr_top(L);

    // Luwu Traits (rfcs/classes/traits.md): the slots only the class value reads (Placement::isValueOnly) come last, so
    // `__init` goes in front of them
    uint32_t initslot = numslots;
    uint32_t slot = 0;
    for (int idx = 0; idx < count; idx++)
    {
        if (luaR_isnativevaluemetamethod(members[idx]))
            continue;

        uint32_t flags = luaR_nativememberflags(members[idx], istrait);
        bool isstatic = luaR_placement(flags).isValueOnly();
        if (isstatic && initslot == numslots)
            initslot = slot++;

        LUAU_ASSERT((slot < numfields) == luaR_isnativefield(members[idx]));
        LUAU_ASSERT(isstatic == (initslot < slot));
        TString* membername = luaS_new(L, members[idx].name);
        classdef->members[slot].name = membername;
        classdef->members[slot].flags = flags;
        // a trait's scoped member may share an unscoped one's name
        luaR_mapmembername(L, classdef->offsetsbyname, scopedoffsets, membername, slot, classdef->members, numfields);

        if (members[idx].fast)
        {
            if (!classdef->fastmethods)
            {
                classdef->fastmethods = luaM_newarray(L, classdef->membercount, luaR_FastMethod, classdef->memcat);
                for (uint32_t i = 0; i < classdef->membercount; i++)
                    classdef->fastmethods[i] = NULL;
            }
            classdef->fastmethods[slot] = members[idx].fast;
        }
        slot++;
    }

    TString* initname = luaS_newliteral(L, "__init");
    classdef->members[initslot].name = initname;
    classdef->members[initslot].flags = 0;
    setnvalue(luaH_setstr(L, classdef->offsetsbyname, initname), double(initslot));

    // Luwu Destructuring (rfcs/destructuring.md): fields flagged LBC_CLASSMEMBER_POSITIONAL are read by `.(a, b)`, in
    // the order of their offsets
    int position = 0;
    for (uint32_t idx = 0; idx < numfields; idx++)
    {
        if (members[idx].flags & LBC_CLASSMEMBER_POSITIONAL)
            luaR_setmemberposition(classdef, idx, ++position);
    }

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a native class has no
    // primary constructor, so only the flagged fields have positions
    luaR_buildpositions(L, classdef, /* hasprimaryconstructor= */ false);

    luaR_sealclassshape(L, classdef);

    int nextfunction = 0;
    for (int idx = int(numfields); idx < count; idx++)
    {
        const luaR_NativeMember& member = members[idx];
        // a field on the class value stays nil until lua_setmemberdefault gives it a value
        if (luaR_isnativeexpected(member) || luaR_isnativefieldmember(member))
            continue;

        if (member.method == luaR_falsemember)
        {
            uint32_t offset = luaR_classvalueoffset(classdef, luaS_new(L, member.name));
            setbvalue(&classdef->slots[offset - classdef->fieldcount], false);
            continue;
        }

        luaD_checkstack(L, 1);
        if (member.method)
        {
            setclvalue(L, L->top, luaR_newnativemethod(L, member.name, member.method));
        }
        else
        {
            setobj2s(L, L->top, restorestack(L, functionsslot) + nextfunction++);
        }
        incr_top(L);

        TString* membername = luaS_new(L, member.name);
        if (luaR_isnativevaluemetamethod(member))
            luaR_addvaluemetamethod(L, classdef, membername, L->top - 1, member.flags);
        else
        {
            bool scoped = istrait && (member.flags & LBC_CLASSMEMBER_SCOPED) != 0;
            bool objectsonly = (member.flags & (LBC_CLASSMEMBER_ONVALUE | LBC_CLASSMEMBER_OBJECTS)) == LBC_CLASSMEMBER_OBJECTS;
            LuauNewMemberLookup lookup = scoped ? LUAR_NEWMEMBER_SCOPED : objectsonly ? LUAR_NEWMEMBER_OBJECTS : LUAR_NEWMEMBER_CLASSVALUE;
            luaR_addclassmember(L, classdef, membername, L->top - 1, lookup);
        }
        L->top--;
    }

    if (init)
        luaR_addnativemethod(L, classdef, "__init", init);

    return classdef;
}

Class* luaR_newbuiltinclass(lua_State* L, const char* name, const luaR_NativeMember* members, int count, lua_CFunction init)
{
    Class* classdef = luaR_newnative(L, name, members, count, init, /* istrait= */ false, /* functions= */ NULL);
    classdef->madeby = MadeBy::Builtin;
    return classdef;
}

Trait* luaR_newbuiltintrait(lua_State* L, const char* name, const luaR_NativeMember* members, int count)
{
    Trait* trait = luaR_astrait(luaR_newnative(L, name, members, count, /* init= */ NULL, /* istrait= */ true, /* functions= */ NULL));
    trait->madeby = MadeBy::Builtin;

    TValue print;
    setclvalue(L, &print, luaR_newnativemethod(L, "__tostring", luaR_builtinclasstostring));
    luaR_addvaluemetamethod(L, trait, luaS_newliteral(L, "__tostring"), &print, /* flags= */ 0);
    return trait;
}

Class* luaR_newnativewith(
    lua_State* L,
    const char* name,
    const luaR_NativeMember* members,
    int count,
    bool istrait,
    StkId functions
)
{
    return luaR_newnative(L, name, members, count, /* init= */ NULL, istrait, functions);
}

void luaR_setnativedefault(lua_State* L, Class* classdef, const char* name, const TValue* value)
{
    const TValue* offset = luaH_getstr(classdef->offsetsbyname, luaS_new(L, name));
    LUAU_ASSERT(!ttisnil(offset) && uint32_t(nvalue(offset)) < classdef->fieldcount);
    uint32_t slot = uint32_t(nvalue(offset));

    if (!classdef->fielddefaults)
    {
        classdef->fielddefaults = luaM_newarray(L, classdef->fieldcount, TValue, classdef->memcat);
        for (uint32_t i = 0; i < classdef->fieldcount; i++)
            setnilvalue(&classdef->fielddefaults[i]);
    }

    setobj(L, &classdef->fielddefaults[slot], value);
    luaC_barrier(L, classdef, value);
    classdef->members[slot].flags |= LBC_CLASSMEMBER_HASDEFAULT | LBC_CLASSMEMBER_CONSTDEFAULT;
}

void luaR_setclassnativedata(Class* classdef, uint32_t size, lua_Destructor dtor)
{
    classdef->nativedatasize = size;
    classdef->nativedestructor = dtor;
}

bool luaR_methodchecksself(const TValue* fn)
{
    return ttisfunction(fn) && !clvalue(fn)->isC && luaR_protochecksself(clvalue(fn)->l.p);
}

// The LOP_CHECKSELFCLASS of a method's prologue, or NULL for a function without one
static const Instruction* findselfcheck(const Proto* p)
{
    // The compiler puts the check first, after PREPVARARGS in a vararg method. A breakpoint replaces an opcode with
    // LOP_BREAK and keeps the original in `debuginsn`. A class made each run is loaded from its upvalue for the check.
    bool classisupvalue = (p->flags & LPF_CLASS_UPVALUE) != 0;
    for (int pc = 0; pc < p->sizecode && pc < 2 + int(classisupvalue); ++pc)
    {
        uint8_t op = p->debuginsn ? p->debuginsn[pc] : uint8_t(LUAU_INSN_OP(p->code[pc]));
        if (op == LOP_CHECKSELFCLASS)
            return LUAU_INSN_A(p->code[pc]) == 0 ? &p->code[pc] : NULL;
        if (op != LOP_PREPVARARGS && !(classisupvalue && op == LOP_GETUPVAL))
            return NULL;
    }

    return NULL;
}

bool luaR_protochecksself(const Proto* p)
{
    return findselfcheck(p) != NULL;
}

bool luaR_protochecksclass(const Proto* p)
{
    const Instruction* check = findselfcheck(p);
    return check && LUAU_INSN_C(*check) == LBC_SELFCLASS_CLASSMETHOD;
}

Object* luaR_checknativeself(lua_State* L, const Class* classdef, const char* method)
{
    if (L->top > L->base && ttisobject(L->base) && objectvalue(L->base)->lclass == classdef)
        return objectvalue(L->base);

    TValue none;
    setnilvalue(&none);
    luaG_selfclasserror(L, L->top > L->base ? L->base : &none, classdef, luaS_new(L, method), false);
}

// Luwu Traits (rfcs/classes/traits.md): the trait in `obj:Trait.name`. Raises when the name before `name` holds something else.
// `verb` is "read" or "write".
static Class* checkqualifier(
    lua_State* L,
    const TValue* traitvalue,
    TString* name,
    const char* verb
)
{
    if (!ttisclass(traitvalue) || !classvalue(traitvalue)->istrait)
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, "the name before the member", "trait", traitvalue,
            luaG_errortext(L, "attempt to %s '%s' through a %s; the name before it must be a trait", verb, getstr(name), luaT_objtypename(L, traitvalue))
        );
    return classvalue(traitvalue);
}

// Luwu Traits (rfcs/classes/traits.md): the trait and the receiver's class of a qualified read or write (`verb`) of `name`.
// Raises unless `traitvalue` is a trait that the receiver, an object or a class, implements.
static Class* luaR_qualifiedclass(lua_State* L, const TValue* receiver, const TValue* traitvalue, TString* name, const char* verb, Class** trait)
{
    *trait = checkqualifier(L, traitvalue, name, verb);

    Class* cls = NULL;
    if (ttisobject(receiver))
        cls = objectvalue(receiver)->lclass;
    else if (ttisclass(receiver) && !classvalue(receiver)->istrait)
        cls = classvalue(receiver);
    else
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, getstr(name), "an object or a class", receiver,
            luaG_errortext(L, "attempt to %s '%s.%s' of a %s; it needs an object or a class", verb, getstr((*trait)->name), getstr(name), luaT_objtypename(L, receiver))
        );

    if (!luaR_implements(cls, *trait))
        luaG_raiseexpected(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDTYPE, getstr(name), getstr((*trait)->name), receiver,
            luaG_errortext(L, "'%s' doesn't implement '%s'", getstr(cls->name), getstr((*trait)->name))
        );

    return cls;
}

// Luwu Traits (rfcs/classes/traits.md): raises when a qualified read or write (`verb`) of the scoped member at `off` of
// `trait` goes through the wrong receiver: a per-object field through a class, or a static member through an object
static void luaR_checkscopedreceiver(
    lua_State* L,
    const TValue* receiver,
    const Class* cls,
    const Class* trait,
    uint32_t off,
    const char* verb
)
{
    const char* traitname = getstr(trait->name);
    const char* name = getstr(trait->members[off].name);
    const char* classname = getstr(cls->name);

    if (luaR_isscopedobjectfield(trait, off) && !ttisobject(receiver))
        luaG_raisemember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, receiver, trait->members[off].name,
            luaG_errortext(L, "%s:%s.%s is a field of each object; %s it through an object of class '%s'", classname, traitname, name, verb, classname)
        );

    if (luaR_placement(trait->members[off].flags).isValueOnly() && ttisobject(receiver))
        luaG_raisemember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, receiver, trait->members[off].name,
            luaG_errortext(L, "%s:%s.%s is static; %s it through class '%s'", classname, traitname, name, verb, classname)
        );
}

// Luwu Traits (rfcs/classes/traits.md): `Trait:Trait.name` and `Trait:Self.name`, the trait's own version of its scoped
// function or class-level scoped field `name`. A class's version reaches the default it replaces this way.
static void luaR_gettraitversion(lua_State* L, StkId ra, const Class* receiver, const TValue* traitvalue, TString* name)
{
    const Class* trait = checkqualifier(L, traitvalue, name, "read");
    const char* qualifier = getstr(trait->name);
    if (trait != receiver)
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, receiver, name,
            luaG_errortext(L, "read '%s.%s' as '%s:Self.%s': a trait only has versions of the scoped members it declares", qualifier, getstr(name), qualifier, getstr(name))
        );

    uint32_t off = luaR_qualifiedoffset(receiver, name);
    if (off == LUAR_NOMEMBER || !luaR_isscoped(receiver, off))
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, receiver, name,
            luaG_errortext(L, "trait '%s' has no scoped function or field '%s'", getstr(receiver->name), getstr(name))
        );

    luaR_checkscopedaccess(L, receiver, receiver, off, name);

    if (luaR_isscopedobjectfield(receiver, off))
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, receiver, name,
            luaG_errortext(L, "%s:Self.%s is a field of each object; read it through an object of a class implementing '%s'", getstr(receiver->name), getstr(name), getstr(receiver->name))
        );

    if (receiver->members[off].flags & LBC_CLASSMEMBER_EXPECTED)
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, receiver, name,
            luaG_errortext(L, "trait '%s' has no '%s' to read: it only expects one from its classes", getstr(receiver->name), getstr(name))
        );

    setobj2s(L, ra, &receiver->slots[off - receiver->fieldcount]);
}

void luaR_getqualified(lua_State* L, StkId ra, const TValue* receiver, const TValue* traitvalue, TString* name)
{
    if (ttisclass(receiver) && classvalue(receiver)->istrait)
    {
        luaR_gettraitversion(L, ra, classvalue(receiver), traitvalue, name);
        return;
    }

    Class* trait = NULL;
    Class* cls = luaR_qualifiedclass(L, receiver, traitvalue, name, "read", &trait);

    uint32_t off = luaR_qualifiedoffset(trait, name);
    if (!luaR_isqualifiable(L, trait, off, name))
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, trait, name,
            luaG_errortext(L, "trait '%s' has no function or scoped field '%s'", getstr(trait->name), getstr(name))
        );

    if (luaR_isscoped(trait, off))
        luaR_checkscopedreceiver(L, receiver, cls, trait, off, "read");

    // The class's qualified implementation, its copy of a scoped default, or its value of a scoped field. A per-object
    // field's entry is the object slot that holds it (luaR_placescopedobjectfield).
    if (LuaTable* names = luaR_qualifiedtable(L, cls, trait, false))
    {
        const TValue* fn = luaH_getstr(names, name);
        if (!ttisnil(fn))
        {
            luaR_checkscopedaccess(L, trait, cls, off, name);

            if (luaR_isscopedobjectfield(trait, off))
            {
                setobj2s(L, ra, &luaR_members(objectvalue(receiver))[uint32_t(nvalue(fn))]);
            }
            else
            {
                setobj2s(L, ra, fn);
            }
            return;
        }
    }

    // A scoped function the class doesn't have is an optional expected one, or one a needing trait was to implement. A
    // scoped field is nil until its value is computed.
    if (luaR_isscoped(trait, off))
    {
        if (!(trait->members[off].flags & LBC_CLASSMEMBER_OPTIONAL) && !luaR_isscopedfield(trait, off))
            luaG_raiseclassmember(
                L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, cls, name,
                luaG_errortext(L, "'%s' doesn't implement '%s.%s'", getstr(cls->name), getstr(trait->name), getstr(name))
            );

        setnilvalue(ra);
        return;
    }

    // Otherwise it's the class's member of that name, which implementing the trait gave it
    uint32_t memberoffset = luaR_classvalueoffset(cls, name);
    LUAU_ASSERT(memberoffset != LUAR_NOMEMBER && memberoffset >= cls->fieldcount);

    TValue key;
    setsvalue(L, &key, name);
    luaR_checkprivateaccess(L, &key, cls, luaR_accessor(L), memberoffset);
    setobj2s(L, ra, &cls->slots[memberoffset - cls->fieldcount]);
}

TValue* luaR_scopedobjectfield(lua_State* L, Object* object, const Class* trait, TString* name)
{
    LuaTable* names = luaR_qualifiedtable(L, object->lclass, trait, false);
    if (!names)
        return NULL;

    LUAU_ASSERT(luaR_isscopedobjectfield(trait, luaR_qualifiedoffset(trait, name)));
    const TValue* slot = luaH_getstr(names, name);
    LUAU_ASSERT(ttisnumber(slot));
    return &luaR_members(object)[uint32_t(nvalue(slot))];
}

void luaR_setqualified(lua_State* L, const TValue* receiver, const TValue* traitvalue, TString* name, const TValue* value)
{
    Class* trait = NULL;
    Class* cls = luaR_qualifiedclass(L, receiver, traitvalue, name, "write", &trait);

    uint32_t off = luaR_qualifiedoffset(trait, name);
    bool scopedfield = off != LUAR_NOMEMBER && luaR_isscopedfield(trait, off);
    if (!scopedfield)
        luaG_raiseclassmember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_MISSINGMEMBER, trait, name,
            luaG_errortext(L, "trait '%s' has no scoped field '%s' to write", getstr(trait->name), getstr(name))
        );

    luaR_checkscopedreceiver(L, receiver, cls, trait, off, "write");
    luaR_checkscopedaccess(L, trait, cls, off, name);

    // A class value on each object is written through the class
    bool objectfield = luaR_isscopedobjectfield(trait, off);
    if (!objectfield && ttisobject(receiver))
        luaG_raisemember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, receiver, name,
            luaG_errortext(L, "%s:%s.%s is shared between all objects of its class and cannot be mutated through this object; mutate it through class '%s' instead", getstr(cls->name), getstr(trait->name), getstr(name), getstr(cls->name))
        );

    // A class that reaches the trait only through `needs` may have no value for an expected `scoped shared` or `scoped
    // static` field (luaR_implementqualified), and no table for the trait either
    LuaTable* names = luaR_qualifiedtable(L, cls, trait, true);
    TValue* entry = luaH_setstr(L, names, name);
    LUAU_ASSERT(!objectfield || ttisnumber(entry));

    if (objectfield)
    {
        Object* object = objectvalue(receiver);
        uint32_t slot = uint32_t(nvalue(entry));

        // `value` can be on the stack, which pushing the name below can move
        TValue written;
        setobj(L, &written, value);

        // a const field is written in `__init` like any of the object's
        if (cls->members[slot].flags & LBC_CLASSMEMBER_CONST)
        {
            // the message names the field as written, `Trait.name`
            luaO_pushfstring(L, "%s.%s", getstr(trait->name), getstr(name));
            luaR_checkconstassign(L, L->top - 1, object, luaR_accessor(L), slot);
            L->top--;
        }

        setobj(L, &luaR_members(object)[slot], &written);
        luaC_barrier(L, object, &written);
        return;
    }

    if (trait->members[off].flags & LBC_CLASSMEMBER_CONST)
        luaG_raisemember(
            L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_READONLY, receiver, name,
            luaG_errortext(L, "'%s.%s' is a const field of class '%s' and can't be assigned", getstr(trait->name), getstr(name), getstr(cls->name))
        );

    setobj2t(L, entry, value);
    luaC_barriert(L, names, value);
}

void luaR_setneeds(lua_State* L, Trait* trait, int n)
{
    LUAU_ASSERT(n >= 0);
    LuaTable* list = luaH_new(L, n, 0);
    trait->nativeneeds = list;
    luaC_objbarrier(L, trait, list);
    for (int i = 0; i < n; i++)
    {
        TValue* slot = luaH_setnum(L, list, i + 1);
        setobj2t(L, slot, L->top - n + i);
        luaC_barriert(L, list, L->top - n + i);
    }
    L->top -= n;
}
