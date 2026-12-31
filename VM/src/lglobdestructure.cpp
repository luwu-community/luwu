// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

// Luwu Destructuring (rfcs/destructuring.md): the error `const .{ * } = value` raises. It writes the pattern that binds what
// `value` holds. Nothing here may run a script or metamethod: the value has to stay as it is while its names are read.
#include "ldebug.h"

#include "lapi.h"
#include "lclass.h"
#include "ldo.h"
#include "lgc.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "ltag.h"
#include "ltm.h"

#include "Luau/Bytecode.h"
#include "Luau/GlobDestructure.h"

#include <string.h>

// How far a chain of `__index` tables is followed
static const int kMaxIndexChain = 10;

namespace
{

struct GlobValueReader
{
    lua_State* L;
    // The running function, whose private access decides which members are listed
    const Closure* accessor;

    Luau::GlobKeys keys;
    Luau::GlobForm form;

    // Why the names of a value are unknown, when they can't all be read
    const char* hidden = nullptr;

    // Luwu opaque values: whether the value is an opaque class or belongs to one. No name of it is listed, even for the
    // class's own code, because whoever catches the error can read it.
    bool opaque = false;

    LuaTable* visited[kMaxIndexChain];
    int visitedCount = 0;

    GlobValueReader(lua_State* L, const Closure* accessor, const Luau::GlobSource& source)
        : L(L)
        , accessor(accessor)
        , keys(Luau::kGlobNameLimit, source)
        , form(source.form)
    {
    }

    bool alreadyRead(const TValue* key) const
    {
        for (int i = 0; i < visitedCount; ++i)
        {
            if (!ttisnil(luaH_get(visited[i], key)))
                return true;
        }
        return false;
    }

    void addKey(const TValue* key)
    {
        if (alreadyRead(key))
            return;

        // A metatable holds metamethods for the VM next to the names meant to be read
        bool isInherited = visitedCount > 0;
        if (isInherited && ttisstring(key) && strncmp(svalue(key), "__", 2) == 0)
            return;

        if (ttisstring(key))
            keys.add(svalue(key), tsvalue(key)->len);
        else if (ttisnumber(key))
            keys.add(nvalue(key));
        else
            keys.addUnlisted();
    }

    void readTable(LuaTable* table)
    {
        for (int i = 0; i < table->sizearray; ++i)
        {
            if (ttisnil(&table->array[i]))
                continue;
            TValue key;
            setnvalue(&key, double(i + 1));
            addKey(&key);
        }

        for (int i = 0; i < sizenode(table); ++i)
        {
            LuaNode* node = gnode(table, i);
            if (ttisnil(gval(node)))
                continue;
            TValue key;
            getnodekey(L, &key, node);
            addKey(&key);
        }
    }

    // Reads `value` and the tables behind its `__index`
    void readIndexable(const TValue* value)
    {
        while (visitedCount < kMaxIndexChain)
        {
            if (luaR_isopaque(L, value))
            {
                hidden = visitedCount == 0 ? "it's opaque" : "its '__index' is opaque";
                return;
            }

            LuaTable* metatable = nullptr;
            if (ttistable(value))
            {
                LuaTable* table = hvalue(value);
                readTable(table);
                visited[visitedCount++] = table;
                metatable = table->metatable;
            }
            else if (ttisuserdata(value))
            {
                metatable = uvalue(value)->metatable;
            }
            else
            {
                metatable = L->global->mt[ttype(value)];
            }

            if (!metatable)
                return;

            const TValue* index = luaH_getstr(metatable, L->global->tmname[TM_INDEX]);
            if (ttisnil(index))
                return;

            // A locked metatable hides what it holds from scripts. The error would reveal it.
            if (!ttisnil(luaH_getstr(metatable, L->global->tmname[TM_METATABLE])))
            {
                hidden = "its metatable is locked";
                return;
            }

            if (ttisfunction(index))
            {
                hidden = "its '__index' is a function";
                return;
            }

            value = index;
            bool isLoop = false;
            for (int i = 0; i < visitedCount; ++i)
                isLoop = isLoop || (ttistable(value) && hvalue(value) == visited[i]);
            if (isLoop)
                return;
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): whether an object, or else the class value, reads the member at `offset`. Objects
    // don't have a `static` member, and a class value doesn't have an `inherit(objects)` one.
    static bool isReadThrough(const Class* cls, uint32_t offset, bool throughObject)
    {
        if (offset < cls->fieldcount)
            return throughObject;

        uint32_t flags = cls->members[offset].flags;
        if (flags & (LBC_CLASSMEMBER_EXPECTED | LBC_CLASSMEMBER_UNREADABLE))
            return false;
        return (flags & (throughObject ? LBC_CLASSMEMBER_OBJECTS : LBC_CLASSMEMBER_ONVALUE)) != 0;
    }

    // Whether code in `accessor` may read the member at `offset`: a public one, one of the accessor's class, or one that the
    // accessor's trait declares private
    bool isAccessible(const Class* cls, uint32_t offset) const
    {
        bool isPrivate = (cls->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
        return !isPrivate || luaR_closureownsprivateaccess(cls, accessor) || luaR_traitownsprivateaccess(cls, accessor, offset);
    }

    // The members code in `accessor` may read. A class itself has only its static ones.
    void readClass(const Class* cls, uint32_t firstOffset, bool throughObject)
    {
        if (cls->isopaque)
        {
            opaque = true;
            return;
        }

        for (uint32_t offset = firstOffset; offset < cls->membercount; ++offset)
        {
            const TString* name = cls->members[offset].name;
            if (!name || strncmp(getstr(name), "__", 2) == 0)
                continue;
            if (!isReadThrough(cls, offset, throughObject))
                continue;

            if (!isAccessible(cls, offset))
                continue;
            keys.add(getstr(name), name->len);
        }
    }

    // The positions code in `accessor` may read. A pattern can't skip one, so they end at the first private one.
    void readPositions(const Class* cls)
    {
        for (int i = 0; i < cls->objectpositioncount; ++i)
        {
            uint32_t offset = cls->objectpositions[i];
            if (!isAccessible(cls, offset))
                break;
            const TString* name = cls->members[offset].name;
            keys.addPosition(std::string(getstr(name), name->len));
        }
    }

    void readObject(const Object* object)
    {
        // Luwu bundles: the values are what a bundle is for, so its methods aren't listed
        if (luaR_isbundle(object))
        {
            for (uint32_t i = 0; i < uint32_t(object->numberofmembers); ++i)
                keys.addPosition("");
            return;
        }

        readClass(object->lclass, 0, /* throughObject= */ true);
        if (form != Luau::GlobForm::Fields && !opaque)
            readPositions(object->lclass);
    }

    // Luwu Tags (rfcs/tags.md): the field that a tag holds and the members that its traits and `with` body give it
    void readTag(const TValue* tag)
    {
        if (luaY_isplain(tagid(tag)))
            return;

        const LuwuTagInfo* info = luaY_info(L->global, tagid(tag));
        TValue payload;
        bool readsField = luaY_getpayload(tag, &payload) && (!info->privatefield || luaR_ownstag(info->traits, accessor));
        if (readsField)
            keys.add(getstr(info->field), info->field->len);

        const Class* trait;
        for (int i = 1; info->traits && (trait = luaR_tagtraitat(info->traits, i)) != nullptr; ++i)
            readTagTrait(tag, info->traits, trait);

        // The field is the tag's one position too
        if (readsField && form != Luau::GlobForm::Fields)
            keys.addPosition(std::string(getstr(info->field), info->field->len));
    }

    // The members of `trait` that code in `accessor` may read on `tag`. Two traits of a tag can have members with the same
    // name, and the tag reads only one of them.
    void readTagTrait(const TValue* tag, const LuaTable* traits, const Class* trait)
    {
        for (uint32_t offset = trait->fieldcount; offset < trait->membercount; ++offset)
        {
            TString* name = trait->members[offset].name;
            if (!name || strncmp(getstr(name), "__", 2) == 0)
                continue;

            Class* provider = nullptr;
            bool isRead = luaR_tagmember(tag, traits, name, &provider) == offset && provider == trait;
            bool isPrivate = (trait->members[offset].flags & LBC_CLASSMEMBER_PRIVATE) != 0;
            if (isRead && (!isPrivate || luaR_ownstagtraits(traits, accessor)))
                keys.add(getstr(name), name->len);
        }
    }

    void read(const TValue* value)
    {
        if (ttisobject(value))
        {
            readObject(objectvalue(value));
        }
        else if (ttisclass(value))
        {
            readClass(classvalue(value), classvalue(value)->fieldcount, /* throughObject= */ false);
        }
        else if (ttistag(value))
        {
            readTag(value);
        }
        else if (ttisvector(value))
        {
            for (const char* component : {"x", "y", "z"})
                keys.add(component, 1);
#if LUA_VECTOR_SIZE == 4
            keys.add("w", 1);
#endif
        }
        else if (!ttisnil(value))
        {
            readIndexable(value);
        }
    }
};

} // namespace

// The table of globals every script starts with. In a sandboxed thread, that is the last table behind `__index`: the ones
// before it hold what the script assigns.
static LuaTable* builtinGlobals(lua_State* L)
{
    LuaTable* globals = L->global->mainthread->gt;
    for (int i = 0; i < kMaxIndexChain && globals->metatable; ++i)
    {
        const TValue* index = luaH_getstr(globals->metatable, L->global->tmname[TM_INDEX]);
        if (!ttistable(index))
            break;
        globals = hvalue(index);
    }
    return globals;
}

static bool isBuiltinGlobal(lua_State* L, const std::string& name)
{
    // compared by content: making a Lua string to look `name` up with could run the garbage collector
    LuaTable* globals = builtinGlobals(L);
    for (int i = 0; i < sizenode(globals); ++i)
    {
        const LuaNode* node = gnode(globals, i);
        if (ttisnil(gval(node)) || ttype(gkey(node)) != LUA_TSTRING)
            continue;
        const TString* key = &gkey(node)->value.gc->ts;
        if (key->len == name.size() && memcmp(getstr(key), name.data(), name.size()) == 0)
            return true;
    }
    return false;
}

static std::string describeValue(lua_State* L, const TValue* value)
{
    if (ttisnil(value))
        return "nil";
    if (ttistable(value))
        return "an empty table";
    if (ttisobject(value) && luaR_isbundle(objectvalue(value)))
        return "an empty bundle";
    if (ttisobject(value))
        return std::string("a '") + getstr(objectvalue(value)->lclass->name) + "' with no members this code can read";
    if (ttisclass(value))
        return "a class with no static members this code can read";

    std::string type = luaT_objtypename(L, value);
    return (type == "integer" ? "an " : "a ") + type;
}

static std::string globMessage(lua_State* L, const TValue* value, const TString* encoded)
{
    Luau::GlobSource source = Luau::decodeGlobSource(getstr(encoded), encoded->len);

    LUAU_ASSERT(isLua(L->ci));
    GlobValueReader reader(L, clvalue(L->ci->func), source);
    reader.read(value);

    if (reader.opaque)
        return Luau::globUnlistableMessage(source, "it's opaque", Luau::GlobReader::Runtime);

    if (!reader.keys.empty())
    {
        auto isBuiltin = [L](const std::string& name)
        {
            return isBuiltinGlobal(L, name);
        };
        return Luau::globPatternMessage(source, reader.keys.pattern(isBuiltin), Luau::GlobReader::Runtime);
    }

    if (reader.hidden)
        return Luau::globUnlistableMessage(source, reader.hidden, Luau::GlobReader::Runtime);
    return Luau::globNothingMessage(source, describeValue(L, value), Luau::GlobReader::Runtime);
}

// Leaves the error on the stack. Raising it is up to the caller, once the C++ strings used here are freed.
static void pushGlobError(lua_State* L, const TValue* value, const TString* encoded)
{
    std::string message = globMessage(L, value, encoded);

    // luaG_pusherror cuts a long message short. It only makes the `file:line: ` before this one.
    luaG_pusherror(L, "");
    message.insert(0, svalue(L->top - 1), tsvalue(L->top - 1)->len);
    L->top--;
    lua_pushlstring(L, message.data(), message.size());
}

l_noret luaG_globdestructureerror(lua_State* L, const TValue* value, const TString* source)
{
    pushGlobError(L, value, source);
    luaD_throw(L, LUA_ERRRUN);
}
