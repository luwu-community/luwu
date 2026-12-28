// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lua.h"
#include "lualib.h"

#include "Luau/NativeNames.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Luwu Serialization (rfcs/serialization.md): what every format shares. Each class's plan says which field slots a format
// writes and under which keys, and decoding builds objects inside out: each map or call a format reads is offered to the
// classes a decode was given before the container holding it is built.

namespace Luau
{
namespace Serialization
{

// The namespace of the library's native traits and classes, which `typeof` of their objects starts with
inline const char* const kNamespace = "serialization";

// The field of a metatable that makes a table an array when it's empty
inline const char* const kArrayField = "__array";

// How much of the text an error quotes
inline constexpr size_t kExcerptLength = 24;

// What the text holds at `at`, up to the end of its line, for an error
inline std::string excerptAt(const char* at, const char* end)
{
    const char* stop = at;
    while (stop < end && *stop != '\n' && *stop != '\r' && size_t(stop - at) < kExcerptLength)
        stop++;
    return std::string(at, size_t(stop - at));
}

// `Fmt.config()`'s default, which renames and skips nothing
int codecDefaultConfig(lua_State* L);

// `Fmt.detect(input)`'s default, which recognizes nothing
int codecDefaultDetect(lua_State* L);

// `Cls:Fmt:deserialize(options, input)`'s default, which builds the object from the map the cursor is at. Upvalue 1 is the
// format's table of class plans, and upvalue 2 whether the format names classes (FieldPlans).
int codecDeserializeFields(lua_State* L);

// Pushes the class of the cursors `detect` and `deserialize` read with
void pushCursorClass(lua_State* L);

// Luwu Serialization (rfcs/serialization.md): the plans of a format's classes, which encoding and decoding share. A
// class's plan is a table: its array part holds the field slots the format writes, each followed by the key it's written
// under. Its `tag` field holds the tag `Fmt.config()` gave, and its `parameters` field how many of the slots are primary
// constructor parameters' fields, which come first in parameter order. A class's positions are for destructuring and
// needn't follow its parameters (rfcs/classes/positional-fields-pattern-matching-destructuring.md), so formats build
// objects from the parameters.
class FieldPlans
{
public:
    // `traitRef` and `cacheRef` are registry references to the format trait and to a table with weak keys of each class's
    // plan, which the caller keeps alive. A format that `namesClasses` (Luwon) tags a class with its name when its config
    // gives no tag.
    FieldPlans(lua_State* L, int traitRef, int cacheRef, bool namesClasses)
        : L(L)
        , traitRef(traitRef)
        , cacheRef(cacheRef)
        , namesClasses(namesClasses)
    {
        lua_getref(L, traitRef);
        formatName = lua_getclassname(L, -1);
        lua_pop(L, 1);
    }

    // Makes later calls use the stack of `thread`
    void setThread(lua_State* thread)
    {
        L = thread;
    }

    // Why a plan couldn't be made
    std::string problem;
    // The format trait's name, `Json`, `Jsonc` or `Luwon`, for errors
    std::string formatName;

    // `Json.serialize of '` for a message about a class's version of the format's member `name`, which the class name
    // follows
    std::string member(const char* name) const
    {
        return formatName + "." + name + " of '";
    }

    // Pushes the plan of the class at `idx`, or of the object at `idx`'s class: the field slots the format writes, each
    // followed by the key it's written under. Primary constructor parameters come first, in their order, then the other
    // named fields in slot order, with the class's `Fmt.config()` applied. Each class's plan is made once.
    bool pushPlan(int idx)
    {
        if (lua_isclass(L, idx))
            lua_pushvalue(L, idx);
        else
            lua_classof(L, idx);
        int cls = lua_gettop(L);
        lua_getref(L, cacheRef);
        lua_pushvalue(L, cls);
        if (lua_rawget(L, -2) == LUA_TTABLE)
        {
            lua_replace(L, cls);
            lua_settop(L, cls);
            return true;
        }
        lua_pop(L, 1);
        int cache = lua_gettop(L);

        if (!pushConfig(cls))
            return false;
        int config = lua_gettop(L);
        lua_getfield(L, config, "rename");
        int rename = lua_gettop(L);
        lua_getfield(L, config, "skip");
        int skip = lua_gettop(L);
        if (!checkConfigNames(cls, rename, skip))
            return false;
        if (lua_getfield(L, config, "tag") != LUA_TNIL)
            return fail(member("config") + lua_getclassname(L, cls) + "' gives a 'tag'; give the class a 'static __tag = \"...\"' instead");
        lua_pop(L, 1);

        lua_newtable(L);
        int plan = lua_gettop(L);
        int entries = 0;
        int writtenParameters = 0;
        // -1 without a primary constructor
        int parameters = std::max(lua_getconstructorcount(L, cls), 0);
        std::vector<int> parameterSlots = constructorSlots(cls, parameters);
        int count = lua_getfieldcount(L, cls);
        for (int i = 1; i <= parameters + count; i++)
        {
            // the parameters' fields first, then every slot that isn't one
            int slot = i <= parameters ? parameterSlots[i - 1] : i - parameters;
            bool parameterField = i > parameters && std::find(parameterSlots.begin(), parameterSlots.end(), slot) != parameterSlots.end();
            if (slot <= 0 || parameterField || lua_getfieldinfo(L, cls, slot) < 0)
                continue;

            int name = lua_gettop(L);
            if (!lua_isnil(L, skip) && listHolds(skip, name))
            {
                lua_settop(L, plan);
                continue;
            }

            if (i <= parameters)
                writtenParameters++;
            lua_pushnumber(L, slot);
            lua_rawseti(L, plan, ++entries);
            if (!lua_isnil(L, rename))
            {
                lua_pushvalue(L, name);
                lua_rawget(L, rename);
                if (lua_isnil(L, -1))
                    lua_pop(L, 1);
                else
                    lua_replace(L, name);
            }
            lua_rawseti(L, plan, ++entries);
            lua_settop(L, plan);
        }

        // the tag decoding recognizes the class's objects by, and encoding writes
        if (!pushTag(cls))
            return false;
        lua_setfield(L, plan, "tag");
        lua_pushnumber(L, writtenParameters);
        lua_setfield(L, plan, "parameters");

        lua_pushvalue(L, cls);
        lua_pushvalue(L, plan);
        lua_rawset(L, cache);
        lua_replace(L, cls);
        lua_settop(L, cls);
        return true;
    }

    // Pushes the tag the class at `cls` is written with and recognized by, or nil when it has none: its `static __tag`
    // (a class name, or a namespace, `.` and a class name, the way an embedder names a native class), what `typeof` gives
    // for a builtin or native class's objects (`@std/fs/path.Path`), or the class's name in a format that `namesClasses`
    bool pushTag(int cls)
    {
        if (lua_getmemberaccess(L, cls, "__tag") != LUA_MEMBERMISSING)
        {
            lua_getfield(L, cls, "__tag");
            size_t length = 0;
            const char* tag = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;
            size_t nameStart = 0;
            bool valid = tag && (isValidNativeClassName(tag, length) || isValidNativeTypeName(tag, length, nameStart));
            if (!valid)
                return fail(
                    std::string("the __tag of '") + lua_getclassname(L, cls) +
                    "' must be a class name, or a namespace, '.' and a class name, like 'my_lib.Point'"
                );
            return true;
        }

        const char* typeName = lua_getclasstypeof(L, cls);
        if (typeName)
            lua_pushstring(L, typeName);
        else if (namesClasses)
            lua_pushstring(L, lua_getclassname(L, cls));
        else
            lua_pushnil(L);
        return true;
    }

    // The field slot each of the class at `cls`'s `parameters` primary constructor parameters fills, in parameter order
    std::vector<int> constructorSlots(int cls, int parameters)
    {
        std::vector<int> slots;
        int count = lua_getfieldcount(L, cls);
        for (int param = 1; param <= parameters; param++)
        {
            int found = 0;
            if (lua_getconstructorname(L, cls, param))
            {
                int name = lua_gettop(L);
                for (int slot = 1; slot <= count && !found; slot++)
                {
                    if (lua_getfieldinfo(L, cls, slot) < 0)
                        continue;
                    if (lua_rawequal(L, -1, name))
                        found = slot;
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
            slots.push_back(found);
        }
        return slots;
    }

    // Whether the list at `list` holds the string at `value`
    bool listHolds(int list, int value)
    {
        int length = lua_objlen(L, list);
        for (int i = 1; i <= length; i++)
        {
            lua_rawgeti(L, list, i);
            bool equal = lua_rawequal(L, -1, value);
            lua_pop(L, 1);
            if (equal)
                return true;
        }
        return false;
    }

    // Pushes the table the class at `cls` returns from `Fmt.config()`, or an empty one when it keeps the default
    bool pushConfig(int cls)
    {
        lua_getref(L, traitRef);
        lua_getqualified(L, cls, -1, "config");
        lua_remove(L, -2);
        if (lua_tocfunction(L, -1) == codecDefaultConfig)
        {
            lua_pop(L, 1);
            lua_newtable(L);
            return true;
        }

        lua_call(L, 0, 1);
        if (!lua_istable(L, -1))
            return fail(member("config") + lua_getclassname(L, cls) + "' must return a table");
        return true;
    }

    // Fails for a name in `rename` (a map) or `skip` (a list) that isn't one of the class's fields
    bool checkConfigNames(int cls, int rename, int skip)
    {
        if (!lua_isnil(L, rename) && !lua_istable(L, rename))
            return fail(member("config") + lua_getclassname(L, cls) + "' must give 'rename' as a table");
        if (!lua_isnil(L, skip) && !lua_istable(L, skip))
            return fail(member("config") + lua_getclassname(L, cls) + "' must give 'skip' as a list");

        if (lua_istable(L, rename))
        {
            for (int iter = 0; (iter = lua_rawiter(L, rename, iter)) >= 0;)
            {
                bool known = isFieldName(cls, lua_gettop(L) - 1);
                bool text = lua_type(L, -1) == LUA_TSTRING;
                std::string name = describeName(lua_gettop(L) - 1);
                lua_pop(L, 2);
                if (!known)
                    return fail(member("config") + lua_getclassname(L, cls) + "' renames " + name + ", which isn't one of its fields");
                if (!text)
                    return fail(member("config") + lua_getclassname(L, cls) + "' renames a field to a value that isn't a string");
            }
        }

        if (lua_istable(L, skip))
        {
            int length = lua_objlen(L, skip);
            for (int i = 1; i <= length; i++)
            {
                lua_rawgeti(L, skip, i);
                bool known = isFieldName(cls, lua_gettop(L));
                std::string name = describeName(lua_gettop(L));
                lua_pop(L, 1);
                if (!known)
                    return fail(member("config") + lua_getclassname(L, cls) + "' skips " + name + ", which isn't one of its fields");
            }
        }
        return true;
    }

    // `'name'` for a string at `idx`, and the value's type otherwise, for an error
    std::string describeName(int idx)
    {
        if (lua_type(L, idx) == LUA_TSTRING)
            return std::string("'") + lua_tostring(L, idx) + "'";
        return std::string("a ") + lua_typename(L, lua_type(L, idx));
    }

    // Whether the value at `name` is the name of one of the class at `cls`'s named fields
    bool isFieldName(int cls, int name)
    {
        if (lua_type(L, name) != LUA_TSTRING)
            return false;

        int count = lua_getfieldcount(L, cls);
        for (int slot = 1; slot <= count; slot++)
        {
            if (lua_getfieldinfo(L, cls, slot) < 0)
                continue;
            bool equal = lua_rawequal(L, -1, name);
            lua_pop(L, 1);
            if (equal)
                return true;
        }
        return false;
    }


private:
    lua_State* L;
    int traitRef;
    int cacheRef;
    bool namesClasses;

    bool fail(std::string message)
    {
        problem = std::move(message);
        return false;
    }
};

// Registry references a decode holds, freed when it ends however it ends
struct DecodeRefs
{
    lua_State* L;
    int trait;
    int cache;

    ~DecodeRefs()
    {
        lua_unref(L, trait);
        lua_unref(L, cache);
    }
};

// Pushes the format trait a decode closure keeps in the box at upvalue `box`, a table holding it at index 1. The box is
// filled once the trait is built, since the closures are among its members.
inline void pushBoxedTrait(lua_State* L, int box)
{
    lua_rawgeti(L, lua_upvalueindex(box), 1);
}

// A class decoding may build: its plan's keys, the keys of its primary constructor's parameters (empty for a parameter the
// format skips), its tag, and whether it has its own `detect` and `deserialize`
struct DecodeCandidate
{
    int classRef = LUA_NOREF;
    int planRef = LUA_NOREF;
    std::string tag;
    // the class's name, which lossless JSON tags a class without a `__tag` with
    std::string name;
    bool hasDetect = false;
    bool hasDeserialize = false;
    std::vector<std::string> keys;
    std::vector<int> slots;
    // the key of each primary constructor parameter's field, in parameter order; empty for one the format doesn't write
    std::vector<std::string> parameterKeys;
};

// Luwu Nested Declarations (rfcs/nested-declarations.md): a class, trait, enum, or tag that a text names by its path, like
// `Shape.Circle`
struct NestedDeclaration
{
    int ref = LUA_NOREF;
    // `candidate` is how the class is built
    bool buildable = false;
    DecodeCandidate candidate;
};

// Whether the class at `cls` has its own version of the format trait at `trait`'s scoped member `name`, rather than the
// trait's default `fallback`
inline bool hasOwnMember(lua_State* L, int cls, int trait, const char* name, lua_CFunction fallback)
{
    lua_getqualified(L, cls, trait, name);
    bool own = lua_tocfunction(L, -1) != fallback;
    lua_pop(L, 1);
    return own;
}

// The candidate for the class at `cls`, whose plan is at `plan`, for the format trait at `trait`. It holds references the
// caller frees.
inline DecodeCandidate makeCandidate(lua_State* L, int cls, int plan, int trait)
{
    DecodeCandidate candidate;
    candidate.classRef = lua_ref(L, cls);
    candidate.planRef = lua_ref(L, plan);

    if (lua_rawgetfield(L, plan, "tag") == LUA_TSTRING)
        candidate.tag = lua_tostring(L, -1);
    lua_pop(L, 1);
    candidate.name = lua_getclassname(L, cls);

    candidate.hasDetect = hasOwnMember(L, cls, trait, "detect", codecDefaultDetect);
    candidate.hasDeserialize = hasOwnMember(L, cls, trait, "deserialize", codecDeserializeFields);

    int entries = lua_objlen(L, plan) / 2;
    for (int i = 0; i < entries; i++)
    {
        lua_rawgeti(L, plan, 2 * i + 1);
        candidate.slots.push_back(int(lua_tonumber(L, -1)));
        lua_rawgeti(L, plan, 2 * i + 2);
        candidate.keys.push_back(lua_tostring(L, -1));
        lua_pop(L, 2);
    }

    int parameters = lua_getconstructorcount(L, cls);
    for (int param = 1; param <= parameters; param++)
    {
        std::string name;
        if (lua_getconstructorname(L, cls, param))
        {
            name = lua_tostring(L, -1);
            lua_pop(L, 1);
        }

        // the key the plan writes the parameter's field under, renamed or not
        std::string key;
        for (size_t i = 0; i < candidate.slots.size() && key.empty(); i++)
        {
            if (lua_getfieldinfo(L, cls, candidate.slots[i]) < 0)
                continue;
            bool same = name == lua_tostring(L, -1);
            lua_pop(L, 1);
            if (same)
                key = candidate.keys[i];
        }
        candidate.parameterKeys.push_back(key);
    }

    return candidate;
}

inline void releaseCandidate(lua_State* L, const DecodeCandidate& candidate)
{
    lua_unref(L, candidate.classRef);
    lua_unref(L, candidate.planRef);
}

// Why the default `deserialize` can't build the class at `cls`, or an empty string when it can. A class whose `__init` is
// its own and that has no primary constructor takes arguments the default can't know.
inline std::string defaultDeserializeProblem(lua_State* L, int cls, const FieldPlans& plans)
{
    if (lua_getconstructorcount(L, cls) >= 0)
        return std::string();

    int hasmethods = 0;
    if (lua_getclassdatashape(L, cls, &hasmethods) != LUA_CLASSDATA_NONE)
    {
        lua_pop(L, 1);
        return std::string();
    }

    std::string name = lua_getclassname(L, cls);
    const char* constructor = lua_gettagfield(L, cls) ? "__wrap" : "__init";
    return "Implement " + plans.member("deserialize") + name + "': the default one can't call the class's " + constructor;
}

// Frees a candidate's references however the scope ends
struct CandidateGuard
{
    lua_State* L;
    const DecodeCandidate& candidate;

    ~CandidateGuard()
    {
        releaseCandidate(L, candidate);
    }
};

// Pushes an object of `candidate`'s class built from the map at `map`: the default `deserialize`. A class with a primary
// constructor is called with its parameters' values, and its other fields are written by slot; a class without one gets
// the POD constructor's table of field values. Keys that aren't fields are ignored.
inline void buildObject(lua_State* L, const DecodeCandidate& candidate, int map)
{
    lua_getref(L, candidate.classRef);
    int cls = lua_gettop(L);

    if (lua_getconstructorcount(L, cls) >= 0)
    {
        for (const std::string& key : candidate.parameterKeys)
        {
            if (key.empty())
                lua_pushnil(L);
            else
                lua_rawgetfield(L, map, key.c_str());
        }
        lua_newobject(L, cls);

        // the fields that aren't the constructor's parameters
        for (size_t i = 0; i < candidate.keys.size(); i++)
        {
            bool parameterField = std::find(candidate.parameterKeys.begin(), candidate.parameterKeys.end(), candidate.keys[i]) !=
                                  candidate.parameterKeys.end();
            if (parameterField)
                continue;
            if (lua_rawgetfield(L, map, candidate.keys[i].c_str()) == LUA_TNIL)
            {
                lua_pop(L, 1);
                continue;
            }
            lua_setfieldslot(L, cls, candidate.slots[i]);
        }
        return;
    }

    lua_createtable(L, 0, int(candidate.keys.size()));
    int fields = lua_gettop(L);
    for (size_t i = 0; i < candidate.keys.size(); i++)
    {
        bool present = lua_rawgetfield(L, map, candidate.keys[i].c_str()) != LUA_TNIL;
        if (!present || lua_getfieldinfo(L, cls, candidate.slots[i]) < 0)
        {
            lua_settop(L, fields);
            continue;
        }
        lua_insert(L, -2);
        lua_rawset(L, fields);
    }
    lua_newobject(L, cls);
}

// The field slots of a `serialization.Cursor` (pushCursorClass): the value it's at, the decode's options, the format
// trait, and the error variant its failures raise
enum CursorField
{
    CursorCurrent = 1,
    CursorOptions,
    CursorFormat,
    CursorError,
};

// The native data of a `serialization.Cursor`: whether its decode is still running, and the text and where in it the value
// being recognized starts, for errors
struct CursorData
{
    bool live;
    const char* text;
    const char* at;
};

// The data of the cursor at `idx`, or raises once its decode has ended
CursorData* checkCursor(lua_State* L, int idx = 1);

// Raises `Error.CannotBeParsed(nil, message)` for the value the cursor at 1 is at, with its line and column
[[noreturn]] void raiseAtCursor(lua_State* L, CursorData* data, const std::string& message);

// What `input:kind()` says about the value at `idx`
const char* cursorKindOf(lua_State* L, int idx);

// Luwu Serialization (rfcs/serialization.md): the classes `options.classes` gives a decode. A call names its class by the
// class's tag (Luwon's `Point(1, 2)`). A map is recognized by its tag (JSON's `{ "$tag": ..., "fields": ... }`), then by a
// class's `detect`, then by its fields. Classes with their own `deserialize` read through a `serialization.Cursor`.
class ClassRecognizer
{
public:
    // `optionsidx` holds the decode's options, `cursorclassidx` the cursor class, and `errorvariantidx` the error a cursor's
    // failures raise. `text` is the text the decode reads. `mapTags` recognizes JSON's tagged maps.
    ClassRecognizer(
        lua_State* L,
        FieldPlans& plans,
        int traitRef,
        int optionsidx,
        int cursorclassidx,
        int errorvariantidx,
        const char* text,
        bool mapTags
    )
        : L(L)
        , plans(plans)
        , traitRef(traitRef)
        , text(text)
        , mapTags(mapTags)
    {
        optionsRef = lua_ref(L, optionsidx);
        cursorClassRef = lua_ref(L, cursorclassidx);
        errorRef = lua_ref(L, errorvariantidx);
    }

    ~ClassRecognizer()
    {
        // a detect or deserialize function may have kept the cursor
        if (cursorData)
            cursorData->live = false;

        for (const DecodeCandidate& candidate : candidates)
            releaseCandidate(L, candidate);
        for (const auto& [name, ref] : traits)
            lua_unref(L, ref);
        for (const auto& [name, ref] : tags)
            lua_unref(L, ref);
        for (const auto& [path, declaration] : nested)
        {
            lua_unref(L, declaration.ref);
            if (declaration.buildable)
                releaseCandidate(L, declaration.candidate);
        }
        lua_unref(L, optionsRef);
        lua_unref(L, cursorClassRef);
        lua_unref(L, errorRef);
        lua_unref(L, cursorRef);
    }

    ClassRecognizer(const ClassRecognizer&) = delete;
    ClassRecognizer& operator=(const ClassRecognizer&) = delete;

    std::string problem;

    // Reads the list of classes at `classes`
    bool load(int classes)
    {
        int length = lua_objlen(L, classes);
        for (int i = 1; i <= length; i++)
        {
            lua_rawgeti(L, classes, i);
            int cls = lua_gettop(L);
            // Luwu Tags (rfcs/tags.md): a tag, or the constructor of a tag with a field
            bool declaresTag = lua_istag(L, cls) && lua_gettagpayload(L, cls) == LUA_TNONE;
            lua_settop(L, cls);
            if (declaresTag)
            {
                tags.emplace_back(lua_gettagname(L, cls), lua_ref(L, cls));
                lua_settop(L, cls - 1);
                continue;
            }
            if (!lua_isclass(L, cls))
                return fail("options.classes holds a " + std::string(lua_typename(L, lua_type(L, cls))) + " where a class or trait goes");
            // a trait builds nothing, but a container's element type can name it
            if (lua_istrait(L, cls))
                traits.emplace_back(lua_getclassname(L, cls), lua_ref(L, cls));
            else if (!add(cls))
                return false;
            lua_settop(L, cls - 1);
        }
        return true;
    }

    // Makes the candidate that builds the class at `cls`, the top of the stack
    bool makeBuildable(int cls, DecodeCandidate& candidate)
    {
        if (!plans.pushPlan(cls))
            return fail(plans.problem);
        lua_getref(L, traitRef);
        candidate = makeCandidate(L, cls, cls + 1, cls + 2);
        lua_settop(L, cls);

        std::string unbuildable = candidate.hasDeserialize ? std::string() : defaultDeserializeProblem(L, cls, plans);
        if (unbuildable.empty())
            return true;
        releaseCandidate(L, candidate);
        return fail(unbuildable);
    }

    // Adds the class at `cls`. Two classes with the same tag are an error because the tag says which class a value has.
    bool add(int cls)
    {
        DecodeCandidate candidate;
        if (!makeBuildable(cls, candidate))
            return false;

        const DecodeCandidate* same = candidate.tag.empty() ? nullptr : findTagged(candidate.tag);
        if (same)
        {
            lua_getref(L, same->classRef);
            bool twice = lua_rawequal(L, -1, cls);
            lua_pop(L, 1);
            std::string tag = candidate.tag;
            releaseCandidate(L, candidate);
            if (twice)
                return fail("'" + std::string(lua_getclassname(L, cls)) + "' is in options.classes twice; remove one");
            return fail("Two classes in options.classes have the tag '" + tag + "', so a decode couldn't tell them apart");
        }

        candidates.push_back(std::move(candidate));
        return true;
    }

    bool empty() const
    {
        return candidates.empty() && traits.empty() && tags.empty();
    }

    // Whether a class runs code of its own while it's recognized or built: a `detect` or a `deserialize`
    bool runsClassCode() const
    {
        for (const DecodeCandidate& candidate : candidates)
        {
            if (candidate.hasDetect || candidate.hasDeserialize)
                return true;
        }
        return false;
    }

    // Replaces the table at `idx`, which starts at `start` in the text, with an object when one of the classes
    // recognizes it
    bool recognize(int idx, const char* start)
    {
        if (!lua_checkstack(L, kRecognizeSlots))
            return fail("the text nests too deeply to read");

        int top = lua_gettop(L);
        // the fields of a class without a `__tag` were recognized by their keys already
        int fields = mapTags && lua_rawgetfield(L, idx, "$tag") == LUA_TSTRING ? lua_rawgetfield(L, idx, "fields") : LUA_TNIL;
        bool tagged = (fields == LUA_TTABLE || fields == LUA_TOBJECT) && entryCount(idx) == 2;
        if (tagged)
        {
            const char* tag = lua_tostring(L, top + 1);
            const DecodeCandidate* candidate = findClass(tag);
            if (candidate && fields == LUA_TTABLE)
                return buildInto(*candidate, top + 2, idx, top, start);

            bool built = false;
            if (candidate)
            {
                lua_getref(L, candidate->classRef);
                built = lua_classis(L, top + 2, -1);
                lua_pop(L, 1);
            }
            if (built)
                lua_replace(L, idx);
            lua_settop(L, top);
            return true;
        }
        lua_settop(L, top);

        for (const DecodeCandidate& candidate : candidates)
        {
            if (!candidate.hasDetect)
                continue;

            // `Cls:Format.detect(input)`
            lua_getref(L, candidate.classRef);
            lua_getref(L, traitRef);
            lua_getqualified(L, -2, -1, "detect");
            pushCursorAt(idx, start);
            lua_call(L, 1, 1);
            bool detected = lua_toboolean(L, -1);
            lua_settop(L, top);
            if (detected)
                return buildInto(candidate, idx, idx, top, start);
        }

        for (const DecodeCandidate& candidate : candidates)
        {
            if (candidate.tag.empty() && !candidate.hasDetect && fieldsMatch(candidate, idx))
                return buildInto(candidate, idx, idx, top, start);
        }
        return true;
    }

    // The class whose tag is `tag`, or null
    const DecodeCandidate* findTagged(std::string_view tag) const
    {
        for (const DecodeCandidate& candidate : candidates)
        {
            if (candidate.tag == tag)
                return &candidate;
        }
        return nullptr;
    }

    // The reference to the trait in options.classes called `name`, or LUA_NOREF
    int findTrait(std::string_view name) const
    {
        for (const auto& [traitName, ref] : traits)
        {
            if (traitName == name)
                return ref;
        }
        return LUA_NOREF;
    }

    // The reference to the tag in options.classes called `name`, or LUA_NOREF
    int findTag(std::string_view name) const
    {
        for (const auto& [tagName, ref] : tags)
        {
            if (tagName == name)
                return ref;
        }
        return LUA_NOREF;
    }

    // The reference to the class, trait, or enum in options.classes called `name`, or LUA_NOREF
    int findOuter(std::string_view name) const
    {
        const DecodeCandidate* candidate = findByName(name);
        return candidate ? candidate->classRef : findTrait(name);
    }

    // The declaration that `path` (`Shape.Circle`) reaches through a class, trait, or enum in options.classes, or null with
    // `problem` set
    const NestedDeclaration* findNested(const std::string& path)
    {
        auto known = nested.find(path);
        if (known != nested.end())
            return &known->second;
        if (!lua_checkstack(L, kRecognizeSlots))
        {
            problem = "the text nests too deeply to read";
            return nullptr;
        }

        int top = lua_gettop(L);
        size_t dot = path.find('.');
        std::string outer = path.substr(0, dot);
        lua_getref(L, findOuter(outer));
        int value = top + 1;
        while (dot != std::string::npos)
        {
            size_t end = path.find('.', dot + 1);
            std::string name = path.substr(dot + 1, end == std::string::npos ? end : end - dot - 1);
            int access = lua_isclass(L, value) ? lua_getmemberaccess(L, value, name.c_str()) : LUA_MEMBERMISSING;
            if (access == LUA_MEMBERPUBLIC)
                lua_getfield(L, value, name.c_str());

            bool declares = access == LUA_MEMBERPUBLIC && (lua_isclass(L, -1) || (lua_istag(L, -1) && lua_gettagpayload(L, -1) == LUA_TNONE));
            if (!declares)
            {
                lua_settop(L, top);
                problem = access == LUA_MEMBERPRIVATE ? "'" + name + "' is private in '" + outer + "'"
                                                      : "'" + outer + "' has no class or tag called '" + name + "'";
                return nullptr;
            }
            lua_replace(L, value);
            lua_settop(L, value);
            outer += "." + name;
            dot = end;
        }

        NestedDeclaration declaration;
        declaration.buildable = lua_isclass(L, value) && !lua_istrait(L, value);
        if (declaration.buildable && !makeBuildable(value, declaration.candidate))
        {
            lua_settop(L, top);
            return nullptr;
        }
        declaration.ref = lua_ref(L, value);
        lua_settop(L, top);
        return &nested.emplace(path, std::move(declaration)).first->second;
    }

    // The class a lossless encode names `tag`: its `__tag`, or its name when it has none
    const DecodeCandidate* findClass(std::string_view tag) const
    {
        for (const DecodeCandidate& candidate : candidates)
        {
            bool named = candidate.tag.empty() && candidate.name == tag;
            if (candidate.tag == tag || named)
                return &candidate;
        }
        return nullptr;
    }

    // The one class whose tag ends in the class name `name` (`Path` for `@std/fs/path.Path`), or null when none or several
    // do. A Luwon call names a class this way when the file doesn't declare its tag.
    const DecodeCandidate* findByName(std::string_view name) const
    {
        const DecodeCandidate* found = nullptr;
        for (const DecodeCandidate& candidate : candidates)
        {
            std::string_view tag = candidate.tag;
            size_t dot = tag.rfind('.');
            std::string_view tagName = dot == std::string_view::npos ? tag : tag.substr(dot + 1);
            if (tagName != name)
                continue;
            if (found)
                return nullptr;
            found = &candidate;
        }
        return found;
    }

    // Replaces the `count` arguments of a call above `base`, which the text holds from `start`, with the object of
    // `candidate`'s class they build. One table argument (`Point { x = 1 }`) is a map of its fields, and any other
    // arguments are the primary constructor's. A class's own `deserialize` reads the one argument, or an array of several.
    bool buildCall(const DecodeCandidate& candidate, int base, int count, const char* start)
    {
        if (!lua_checkstack(L, kRecognizeSlots))
            return fail("the text nests too deeply to read");

        lua_getref(L, candidate.classRef);
        bool holdsValue = lua_gettagfield(L, -1) != nullptr;
        lua_pop(L, 1);

        // a table given to a tag class is the value of its one field
        bool map = count == 1 && lua_istable(L, base + 1) && !candidate.hasDeserialize && !holdsValue;
        if (map)
            return buildInto(candidate, base + 1, base + 1, base + 1, start);

        if (candidate.hasDeserialize)
        {
            if (count != 1)
                packArguments(base, count);
            return buildInto(candidate, base + 1, base + 1, base + 1, start);
        }

        lua_getref(L, candidate.classRef);
        int cls = lua_gettop(L);
        int parameters = lua_getconstructorcount(L, cls);
        std::string name = lua_getclassname(L, cls);
        if (parameters < 0)
            return fail("Write " + name + " { ... } here: '" + name + "' has no primary constructor, so it takes a table of its fields");
        if (parameters != count)
            return fail("'" + name + "' takes " + std::to_string(parameters) + " values, but got " + std::to_string(count));

        lua_insert(L, base + 1);
        lua_newobject(L, base + 1);
        return true;
    }

    // Replaces the value at `idx`, the whole text's, with an object of the class at `cls` unless it is one already
    bool coerceRoot(int idx, int cls)
    {
        if (lua_classis(L, idx, cls))
            return true;
        if (!lua_istable(L, idx))
            return fail(std::string("expected a ") + lua_getclassname(L, cls) + " at the top of the text, got a " + cursorKindOf(L, idx));

        for (const DecodeCandidate& candidate : candidates)
        {
            lua_getref(L, candidate.classRef);
            bool same = lua_rawequal(L, -1, cls);
            lua_pop(L, 1);
            if (same)
                return buildInto(candidate, idx, idx, lua_gettop(L), text);
        }
        return fail("the class isn't one of the decode's classes");
    }

private:
    // The stack slots recognizing and building one object use beyond the map
    static constexpr int kRecognizeSlots = 32;

    lua_State* L;
    FieldPlans& plans;
    int traitRef;
    const char* text;
    bool mapTags;
    int optionsRef = LUA_NOREF;
    int cursorClassRef = LUA_NOREF;
    int errorRef = LUA_NOREF;
    int cursorRef = LUA_NOREF;
    CursorData* cursorData = nullptr;
    std::vector<DecodeCandidate> candidates;
    // the traits in options.classes by name, which only a container's element type reads
    std::vector<std::pair<std::string, int>> traits;
    // the tags in options.classes by name. Only Luwon reads them, and a tag class is one of the candidates.
    std::vector<std::pair<std::string, int>> tags;
    // the declarations findNested has reached, by path
    std::unordered_map<std::string, NestedDeclaration> nested;

    bool fail(std::string message)
    {
        problem = std::move(message);
        return false;
    }

    // Pushes the decode's cursor, made once, at the value at `idx`
    void pushCursorAt(int idx, const char* start)
    {
        if (cursorRef == LUA_NOREF)
        {
            lua_getref(L, cursorClassRef);
            lua_newobject(L, -1);
            int cursor = lua_gettop(L);
            lua_getref(L, optionsRef);
            lua_setfieldslot(L, cursor, CursorOptions);
            lua_getref(L, traitRef);
            lua_setfieldslot(L, cursor, CursorFormat);
            lua_getref(L, errorRef);
            lua_setfieldslot(L, cursor, CursorError);
            cursorData = static_cast<CursorData*>(lua_tonativeobject(L, cursor));
            cursorData->live = true;
            cursorData->text = text;
            cursorRef = lua_ref(L, cursor);
            lua_pop(L, 1);
        }

        lua_getref(L, cursorRef);
        lua_pushvalue(L, idx);
        lua_setfieldslot(L, -2, CursorCurrent);
        cursorData->at = start;
    }

    // Replaces the `count` values above `base` with an array of them
    void packArguments(int base, int count)
    {
        lua_createtable(L, count, 0);
        lua_insert(L, base + 1);
        for (int i = count; i >= 1; i--)
            lua_rawseti(L, base + 1, i);
    }

    int entryCount(int idx)
    {
        int count = 0;
        for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
        {
            lua_pop(L, 2);
            count++;
        }
        return count;
    }

    // Whether every key of the map at `idx` is one the class writes, and it has every constructor parameter's key
    bool fieldsMatch(const DecodeCandidate& candidate, int idx)
    {
        bool any = false;
        for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
        {
            size_t length = 0;
            const char* key = lua_type(L, -2) == LUA_TSTRING ? lua_tolstring(L, -2, &length) : nullptr;
            lua_pop(L, 2);
            bool known = key && std::find(candidate.keys.begin(), candidate.keys.end(), std::string_view(key, length)) != candidate.keys.end();
            if (!known)
                return false;
            any = true;
        }

        for (const std::string& key : candidate.parameterKeys)
        {
            if (key.empty())
                continue;
            bool present = lua_rawgetfield(L, idx, key.c_str()) != LUA_TNIL;
            lua_pop(L, 1);
            if (!present)
                return false;
        }
        return any;
    }

    // Builds an object of `candidate` from the map at `map`, through the class's own `deserialize` when it writes one,
    // puts it at `idx` in place of the table there, and leaves the stack at `top`
    bool buildInto(const DecodeCandidate& candidate, int map, int idx, int top, const char* start)
    {
        if (!candidate.hasDeserialize)
        {
            buildObject(L, candidate, map);
            lua_replace(L, idx);
            lua_settop(L, top);
            return true;
        }

        // `Cls:Format:deserialize(options, input)`
        lua_getref(L, candidate.classRef);
        int cls = lua_gettop(L);
        lua_getref(L, traitRef);
        lua_getqualified(L, cls, -1, "deserialize");
        lua_remove(L, -2);
        lua_pushvalue(L, cls);
        lua_getref(L, optionsRef);
        pushCursorAt(map, start);
        lua_call(L, 3, 1);

        if (!lua_classis(L, -1, cls))
        {
            lua_getref(L, traitRef);
            std::string name = lua_getclassname(L, cls);
            std::string message = std::string(lua_getclassname(L, -1)) + ".deserialize of '" + name + "' must return a " + name +
                                  ", but returned a " + lua_typename(L, lua_type(L, -2));
            return fail(message);
        }

        lua_replace(L, idx);
        lua_settop(L, top);
        return true;
    }
};

// Raises `Error.CannotBeParsed(excerpt, "line L, column C: message")` for the text at `at`, or the message alone when the
// error variant at `variant` is nil
[[noreturn]] void raiseParseError(lua_State* L, int variant, std::string_view source, const char* at, const std::string& message);

} // namespace Serialization
} // namespace Luau
