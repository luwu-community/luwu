// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "luwuserialization.h"

#include "Codec.h"
#include "Comments.h"
#include "Json.h"
#include "LuwonFormat.h"
#include "TreeWriter.h"

#include "Luau/Common.h"

#include "lualib.h"

#include <algorithm>

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuSerialization)

// Luwu Serialization (rfcs/serialization.md): the `serialization` library. Its traits and classes are native ones,
// built through the same C API embedders use for their formats.

namespace
{

using Luau::Serialization::kNamespace;

int pushNeed(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    return 1;
}

// Pushes `Codec`, the trait every format needs
void pushCodec(lua_State* L)
{
    lua_newtrait(L, kNamespace, "Codec", nullptr, 0);
}

// Pushes `TreeParser`, the trait of nested text formats, which needs the trait at `codec`. Its engine is C++ (Json.cpp),
// and the formats built in give it their rules directly until rule members can be declared from C.
void pushTreeParser(lua_State* L, int codec)
{
    const lua_ClassMember members[] = {
        {"__needs", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
    };
    lua_pushvalue(L, codec);
    lua_pushcclosure(L, pushNeed, "__needs", 1);
    lua_newtrait(L, kNamespace, "TreeParser", members, 1);
}

// Pushes `Commented`, the trait of formats that keep comments, which needs the trait at `treeparser`. Every trait that
// needs it gets `comments` and `setcomments` (`inherit(traits)`).
void pushCommented(lua_State* L, int treeparser)
{
    const lua_ClassMember members[] = {
        {"comments", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_TRAITS},
        {"setcomments", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_TRAITS},
        {"__needs", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
    };
    lua_pushcfunction(L, Luau::Serialization::codecComments, "comments");
    lua_pushcfunction(L, Luau::Serialization::codecSetComments, "setcomments");
    lua_pushvalue(L, treeparser);
    lua_pushcclosure(L, pushNeed, "__needs", 1);
    lua_newtrait(L, kNamespace, "Commented", members, int(sizeof(members) / sizeof(members[0])));
}

// Pushes the shared metatable that marks a table as an array, which an empty JSON array gets so it's written back as one
void pushArrayMetatable(lua_State* L)
{
    lua_createtable(L, 0, 1);
    lua_pushboolean(L, 1);
    lua_rawsetfield(L, -2, "__array");
    lua_setreadonly(L, -1, 1);
}

// Pushes the error variant decoding raises, or nil when the result library isn't open
void pushParseError(lua_State* L)
{
    if (lua_getglobal(L, "Error") == LUA_TNIL)
        return;

    lua_getfield(L, -1, "CannotBeParsed");
    lua_remove(L, -2);
}

// Pushes the class `collections.<name>`, which formats write as an array, or nil without the collections library
void pushCollectionClass(lua_State* L, const char* name)
{
    if (lua_getglobal(L, "collections") != LUA_TTABLE)
    {
        lua_pop(L, 1);
        lua_pushnil(L);
        return;
    }

    lua_getfield(L, -1, name);
    lua_remove(L, -2);
}

// Pushes a table whose keys don't keep their values alive
void pushWeakKeyedTable(lua_State* L)
{
    lua_newtable(L);
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "k");
    lua_rawsetfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
}

// Pushes `Writer`, the trait of the objects a class's `serialize` writes its value with
void pushWriter(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"value", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
        {"map", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
        {"array", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
        {"key", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
        {"entry", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
        {"close", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
    };
    lua_newtrait(L, kNamespace, "Writer", members, int(sizeof(members) / sizeof(members[0])));
}

// Pushes the upvalues `Json.decode` and `Cls:Json:decode` share, in jsonDecode's order
void pushDecodeUpvalues(lua_State* L, bool strict, int arraymeta, int traitbox, int plans, int cursorclass)
{
    lua_pushvalue(L, arraymeta);
    pushParseError(L);
    lua_pushboolean(L, strict);
    lua_pushvalue(L, traitbox);
    lua_pushvalue(L, plans);
    lua_pushvalue(L, cursorclass);
}

// Pushes the upvalues of a format's encode, in EncodeUpvalue's order (TreeWriter.h). The format trait is set once it's
// built (finishFormat).
void pushEncodeUpvalues(lua_State* L, int writerclass, int plans, int taggedclass)
{
    pushCollectionClass(L, "Vec");
    pushCollectionClass(L, "VecDeque");
    lua_pushnil(L);
    lua_pushvalue(L, writerclass);
    lua_pushvalue(L, plans);
    lua_pushvalue(L, taggedclass);
}

// Pushes the default `deserialize`, given the format's plans at `plans` and whether the format names classes
void pushDefaultDeserialize(lua_State* L, int plans, bool namesClasses)
{
    lua_pushvalue(L, plans);
    lua_pushboolean(L, namesClasses);
    lua_pushcclosure(L, Luau::Serialization::codecDeserializeFields, "deserialize", 2);
}

// Gives the format trait on top of the stack to its encode closure and to the box its decode closures read it from
void finishFormat(lua_State* L, int traitbox)
{
    lua_getfield(L, -1, "encode");
    lua_pushvalue(L, -2);
    lua_setupvalue(L, -2, Luau::Serialization::EncodeFormatTrait);
    lua_pop(L, 1);

    lua_pushvalue(L, -1);
    lua_rawseti(L, traitbox, 1);
}

// The members every format declares. A scoped member is the slot of the trait that declares it, and each format declaring
// them lets a class give `Json`, `Jsonc` and `Luwon` different ones. A format's member list starts with these.
const lua_ClassMember kFormatMembers[] = {
    {"encode", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
    {"decode", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
    {"serialize", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_SCOPED},
    {"deserialize", LUA_CLASSMEMBER_CLASSMETHOD | LUA_CLASSMEMBER_SCOPED},
    {"decode", LUA_CLASSMEMBER_CLASSMETHOD | LUA_CLASSMEMBER_SCOPED},
    {"detect", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_SCOPED},
    {"config", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_SCOPED},
    {"__needs", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
};
constexpr int kFormatMemberCount = int(sizeof(kFormatMembers) / sizeof(kFormatMembers[0]));

// Pushes the format trait `name`, `Json` or `Jsonc`, given the trait it needs at `treeparser`, the array metatable at
// `arraymeta`, the class of writer objects at `writerclass`, the cursor class at `cursorclass` and the Tagged class at
// `taggedclass`. The two share one codec: `strict` makes decoding refuse comments and trailing commas. `needed` is the
// trait the format needs: TreeParser for `Json`, and Commented for `Jsonc`, which keeps comments.
void pushJsonFormat(
    lua_State* L,
    const char* name,
    bool strict,
    int needed,
    int arraymeta,
    int writerclass,
    int cursorclass,
    int taggedclass
)
{
    // each class's plan, which encoding and decoding share
    pushWeakKeyedTable(L);
    int plans = lua_gettop(L);
    // the trait goes in this box once it's built, for the scoped `decode`'s closure, which implementing classes share
    lua_createtable(L, 1, 0);
    int traitbox = lua_gettop(L);

    pushEncodeUpvalues(L, writerclass, plans, taggedclass);
    lua_CFunction encode = strict ? Luau::Serialization::jsonEncode : Luau::Serialization::jsoncEncode;
    lua_pushcclosure(L, encode, "encode", Luau::Serialization::kEncodeUpvalues);

    pushDecodeUpvalues(L, strict, arraymeta, traitbox, plans, cursorclass);
    lua_pushcclosure(L, Luau::Serialization::jsonDecode, "decode", 6);

    lua_pushcfunction(L, Luau::Serialization::codecSerializeFields, "serialize");
    pushDefaultDeserialize(L, plans, /* namesClasses= */ false);
    pushDecodeUpvalues(L, strict, arraymeta, traitbox, plans, cursorclass);
    lua_pushcclosure(L, Luau::Serialization::jsonDecodeAs, "decode", 6);
    lua_pushcfunction(L, Luau::Serialization::codecDefaultDetect, "detect");
    lua_pushcfunction(L, Luau::Serialization::codecDefaultConfig, "config");

    lua_pushvalue(L, needed);
    lua_pushcclosure(L, pushNeed, "__needs", 1);

    lua_newtrait(L, kNamespace, name, kFormatMembers, kFormatMemberCount);
    finishFormat(L, traitbox);

    lua_remove(L, traitbox);
    lua_remove(L, plans);
}

// Pushes the upvalues `Luwon.decode` and `Cls:Luwon:decode` share, in LuwonDecodeUpvalue's order
void pushLuwonDecodeUpvalues(lua_State* L, int traitbox, int plans, int cursorclass, int taggedclass)
{
    pushParseError(L);
    lua_pushvalue(L, traitbox);
    lua_pushvalue(L, plans);
    lua_pushvalue(L, cursorclass);
    lua_pushvalue(L, taggedclass);
}

// Pushes `Luwon`, given the trait it needs at `commented` and the classes as pushJsonFormat takes them
void pushLuwonFormat(lua_State* L, int commented, int writerclass, int cursorclass, int taggedclass)
{
    lua_ClassMember members[kFormatMemberCount + 1];
    std::copy(kFormatMembers, kFormatMembers + kFormatMemberCount, members);
    members[kFormatMemberCount] = {"source", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN};

    pushWeakKeyedTable(L);
    int plans = lua_gettop(L);
    lua_createtable(L, 1, 0);
    int traitbox = lua_gettop(L);

    pushEncodeUpvalues(L, writerclass, plans, taggedclass);
    lua_pushcclosure(L, Luau::Serialization::luwonEncode, "encode", Luau::Serialization::kEncodeUpvalues);

    pushLuwonDecodeUpvalues(L, traitbox, plans, cursorclass, taggedclass);
    lua_pushcclosure(L, Luau::Serialization::luwonDecode, "decode", 5);

    lua_pushcfunction(L, Luau::Serialization::codecSerializeFields, "serialize");
    pushDefaultDeserialize(L, plans, /* namesClasses= */ true);
    pushLuwonDecodeUpvalues(L, traitbox, plans, cursorclass, taggedclass);
    lua_pushcclosure(L, Luau::Serialization::luwonDecodeAs, "decode", 5);
    lua_pushcfunction(L, Luau::Serialization::codecDefaultDetect, "detect");
    lua_pushcfunction(L, Luau::Serialization::codecDefaultConfig, "config");

    lua_pushvalue(L, commented);
    lua_pushcclosure(L, pushNeed, "__needs", 1);

    lua_pushcfunction(L, Luau::Serialization::luwonSource, "source");

    lua_newtrait(L, kNamespace, "Luwon", members, kFormatMemberCount + 1);
    finishFormat(L, traitbox);

    lua_remove(L, traitbox);
    lua_remove(L, plans);
}

// `serialization.array(t?)`: `t`, or a new table, marked as an array so it's written as one even when it's empty
int serializationArray(lua_State* L)
{
    if (lua_isnoneornil(L, 1))
    {
        lua_settop(L, 0);
        lua_newtable(L);
    }
    else
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_settop(L, 1);

        // the same rule as setmetatable
        if (luaL_getmetafield(L, 1, "__metatable"))
            luaL_error(L, "cannot change a protected metatable");
    }

    lua_pushvalue(L, lua_upvalueindex(1));
    lua_setmetatable(L, 1);
    return 1;
}

} // namespace

int luaopen_serialization(lua_State* L)
{
    if (!FFlag::DebugLuwuSerialization || !FFlag::LuwuClasses || !FFlag::LuwuTraits)
        return 0;

    lua_createtable(L, 0, 10);
    int library = lua_gettop(L);

    pushArrayMetatable(L);
    int arraymeta = lua_gettop(L);

    pushCodec(L);
    int codec = lua_gettop(L);

    pushWriter(L);
    int writer = lua_gettop(L);

    Luau::Serialization::pushTreeWriterClass(L, writer);
    int writerclass = lua_gettop(L);

    // `Luwon.encode` goes in this box once `Luwon` is built, for `Tagged`'s `__tostring`
    lua_createtable(L, 1, 0);
    int taggedbox = lua_gettop(L);
    Luau::Serialization::pushTaggedClass(L, taggedbox);
    int taggedclass = lua_gettop(L);

    pushTreeParser(L, codec);
    int treeparser = lua_gettop(L);

    Luau::Serialization::pushCursorClass(L);
    int cursorclass = lua_gettop(L);

    pushCommented(L, treeparser);
    int commented = lua_gettop(L);

    pushJsonFormat(L, "Jsonc", /* strict= */ false, commented, arraymeta, writerclass, cursorclass, taggedclass);
    lua_setfield(L, library, "Jsonc");
    pushJsonFormat(L, "Json", /* strict= */ true, treeparser, arraymeta, writerclass, cursorclass, taggedclass);
    lua_setfield(L, library, "Json");
    pushLuwonFormat(L, commented, writerclass, cursorclass, taggedclass);
    lua_getfield(L, -1, "encode");
    lua_rawseti(L, taggedbox, 1);
    lua_setfield(L, library, "Luwon");

    lua_pushvalue(L, taggedclass);
    lua_setfield(L, library, "Tagged");

    lua_pushvalue(L, treeparser);
    lua_setfield(L, library, "TreeParser");

    lua_pushvalue(L, commented);
    lua_setfield(L, library, "Commented");

    lua_pushvalue(L, cursorclass);
    lua_setfield(L, library, "Cursor");

    lua_pushvalue(L, writer);
    lua_setfield(L, library, "Writer");

    lua_pushvalue(L, codec);
    lua_setfield(L, library, "Codec");

    lua_pushvalue(L, arraymeta);
    lua_pushcclosure(L, serializationArray, "array", 1);
    lua_setfield(L, library, "array");

    lua_settop(L, library);
    lua_setreadonly(L, library, 1);
    lua_pushvalue(L, library);
    lua_setglobal(L, LUA_SERIALIZATIONLIBNAME);
    return 1;
}
