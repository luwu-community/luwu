// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Codec.h"
#include "Collections.h"
#include "Comments.h"
#include "LuwonReader.h"

#include "Luau/LuwonSyntax.h"

#include "lua.h"
#include "lualib.h"

#include <functional>
#include <math.h>
#include <optional>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

LUAU_FASTFLAG(DebugLuwuBundles)

// Luwu Serialization (rfcs/serialization.md): the builder of Lua values every nested text format decodes through.
// JsoncReader and LuwonReader report what they read to it, comments included, and it builds each table at its final size
// once its items are read. Maps and calls become objects of the decode's classes inside out, as they end.

namespace Luau
{
namespace Serialization
{

// The most items or entries an unfinished container keeps on the Lua stack before moving them into its table
inline constexpr int kPendingItems = 1024;

// The Lua stack slots decoding may use. A C function gets LUAI_MAXCSTACK (8000) by default; past this, unfinished
// containers move their items into their tables early.
inline constexpr int kStackBudget = 6000;

// How many values decoding pushes between checks of the stack, and the slots of each check it keeps spare
inline constexpr int kRoomChunk = 64;
inline constexpr int kRoomSlack = 8;

inline constexpr const char* kNoRoomForInteger = "The stack has no room for an integer";

// Replaces the `count` arguments above `base` with `Tagged(tag, { args... })`, for the Tagged class at `tagged`
inline void pushTagged(lua_State* L, int tagged, int base, int count, const std::string& tag)
{
    lua_createtable(L, count, 0);
    lua_insert(L, base + 1);
    for (int i = count; i >= 1; i--)
        lua_rawseti(L, base + 1, i);
    lua_pushvalue(L, tagged);
    lua_insert(L, base + 1);
    lua_pushlstring(L, tag.data(), tag.size());
    lua_insert(L, base + 2);
    lua_newobject(L, base + 1);
}

// Pushes a scalar Luwon value
inline void pushScalar(lua_State* L, const LuwonScalar& value)
{
    switch (value.kind)
    {
    case LuwonScalar::Kind::Nil:
        lua_pushnil(L);
        return;
    case LuwonScalar::Kind::None:
        lua_pushsymnone(L);
        return;
    case LuwonScalar::Kind::Boolean:
        lua_pushboolean(L, value.boolean);
        return;
    case LuwonScalar::Kind::Number:
        lua_pushnumber(L, value.number);
        return;
    case LuwonScalar::Kind::String:
        lua_pushlstring(L, value.text().data(), value.text().size());
        return;
    case LuwonScalar::Kind::Vector:
#if LUA_VECTOR_SIZE == 4
        lua_pushvector(L, value.vector[0], value.vector[1], value.vector[2], value.vector[3]);
#else
        lua_pushvector(L, value.vector[0], value.vector[1], value.vector[2]);
#endif
        return;
    case LuwonScalar::Kind::Integer:
        // the reader's literals come from lua_pushintegerliteral, so they always read back
        lua_pushparsedinteger(L, value.text().data(), value.text().size());
        return;
    }
}

// Builds the values a JsoncReader or LuwonReader reads on the Lua stack. Each unfinished container keeps its items on the
// stack until it ends, and then moves them into a table created at its final size. With `keepComments`, a table whose
// items have comments carries them (Comments.h): the comments on lines of their own above an item, and the one after it on
// its last line. A Luwon file's root table also carries what encoding needs to write the file back: its consts, the items
// written as a const's name, and its declarations.
class LuaValueBuilder
{
public:
    // `recognizer` turns finished maps and calls into objects of the classes a decode was given, or is null. `arraymeta` is
    // the metatable of empty JSON arrays (0 for Luwon), and `tagged` the stack index of `serialization.Tagged` (0 when the
    // library isn't open).
    LuaValueBuilder(lua_State* L, int arraymeta, ClassRecognizer* recognizer, bool keepComments, int tagged = 0)
        : L(L)
        , arraymeta(arraymeta)
        , tagged(tagged)
        , recognizer(recognizer)
        , keepComments(keepComments)
    {
    }

    ~LuaValueBuilder()
    {
        if (sharedRefs != LUA_NOREF)
            lua_unref(L, sharedRefs);
    }

    LuaValueBuilder(const LuaValueBuilder&) = delete;
    LuaValueBuilder& operator=(const LuaValueBuilder&) = delete;

    // The comments above the whole text's value
    std::vector<std::string> header;

    // Says where in the text the reader is, for where each container starts
    std::function<const char*()> position;

    // Luwon: makes the tables that hold the file's consts, what encoding needs, the key strings, and the tags. They take four
    // slots below the value.
    void startLuwon()
    {
        lua_newtable(L);
        constValues = lua_gettop(L);
        lua_newtable(L);
        fileConsts = lua_gettop(L);
        lua_newtable(L);
        keyStrings = lua_gettop(L);
        lua_newtable(L);
        fileTags = lua_gettop(L);
    }

    // Luwon: puts what encoding needs on the root value's metatable when it's a table, and takes the slots startLuwon made
    // off the stack, leaving the value on top
    void finishLuwon()
    {
        int root = lua_gettop(L);
        bool annotates =
            keepComments && lua_istable(L, root) && (lua_objlen(L, fileConsts) > 0 || !declarations.empty() || !header.empty());
        if (annotates && pushOwnCommentMetatable(L, root))
        {
            if (!header.empty())
            {
                lua_createtable(L, int(header.size()), 0);
                for (size_t i = 0; i < header.size(); i++)
                {
                    lua_pushlstring(L, header[i].data(), header[i].size());
                    lua_rawseti(L, -2, int(i + 1));
                }
                lua_rawsetfield(L, -2, "header");
            }
            if (lua_objlen(L, fileConsts) > 0)
            {
                lua_pushvalue(L, fileConsts);
                lua_rawsetfield(L, -2, "consts");
            }
            if (!declarations.empty())
            {
                lua_createtable(L, int(declarations.size()), 0);
                for (size_t i = 0; i < declarations.size(); i++)
                {
                    lua_pushlstring(L, declarations[i].data(), declarations[i].size());
                    lua_rawseti(L, -2, int(i + 1));
                }
                lua_rawsetfield(L, -2, "declarations");
            }
            if (!declaredClasses.empty())
            {
                lua_createtable(L, 0, int(declaredClasses.size()));
                for (const std::string& name : declaredClasses)
                {
                    lua_pushboolean(L, 1);
                    lua_rawsetfield(L, -2, name.c_str());
                }
                lua_rawsetfield(L, -2, "declared");
            }
            lua_pop(L, 1);
        }
        lua_replace(L, constValues);
        lua_settop(L, constValues);
    }

    bool comment(std::string_view text, bool ownLine)
    {
        if (!keepComments)
            return true;

        if (frames.empty())
        {
            if (!ownLine && lastConst != 0)
            {
                setConstField(lastConst, "after", text);
                lastConst = 0;
                return true;
            }
            pendingAbove.emplace_back(text);
            return true;
        }

        Frame& frame = frames.back();
        if (frame.kind == Kind::Call || frame.kind == Kind::Bundle)
            return true;
        bool after = !ownLine && frame.lastFinished && !frame.comments.empty() && frame.comments.back().item == frame.items;
        bool afterNew = !ownLine && frame.lastFinished && !after;
        if (afterNew)
            frame.comments.push_back({frame.items, lastKeyOf(frame), {}, {}});
        if ((after || afterNew) && frame.comments.back().after.empty())
            frame.comments.back().after = std::string(text);
        else
            pendingAbove.emplace_back(text);
        return true;
    }

    const char* problem()
    {
        return stopped;
    }

    // Where the text holds what stopped the build, or null when the reader's position says
    const char* problemPosition() const
    {
        return stoppedAt;
    }

    // JSONC

    bool beginArray()
    {
        return beginContainer(Kind::Array);
    }

    bool beginObject()
    {
        return beginContainer(Kind::Object);
    }

    bool key(std::string_view key)
    {
        if (!roomForValue())
            return false;
        lua_pushlstring(L, key.data(), key.size());
        frames.back().keyPushed = true;
        if (key == "$tag")
            frames.back().tagKey = true;
        if (keepComments)
            startItem(lua_gettop(L));
        return true;
    }

    bool string(std::string_view value)
    {
        if (!roomForValue())
            return false;
        startValue();
        lua_pushlstring(L, value.data(), value.size());
        return valueDone();
    }

    bool number(double value)
    {
        if (!roomForValue())
            return false;
        startValue();
        lua_pushnumber(L, value);
        return valueDone();
    }

    bool boolean(bool value)
    {
        if (!roomForValue())
            return false;
        startValue();
        lua_pushboolean(L, value);
        return valueDone();
    }

    bool null()
    {
        if (!roomForValue())
            return false;
        startValue();
        lua_pushsymnone(L);
        return valueDone();
    }

    bool endArray()
    {
        Frame& frame = frames.back();
        flushItems(frame, frame.count + frame.pending);
        setComments(frame);

        // An empty array keeps saying it's an array when it's written back
        if (frame.count == 0)
        {
            lua_pushvalue(L, arraymeta);
            lua_setmetatable(L, frame.table);
        }
        return endContainer();
    }

    bool endObject()
    {
        Frame& frame = frames.back();
        flushEntries(frame, frame.pending);
        setComments(frame);

        // Luwu Serialization (rfcs/serialization.md): decoding runs inside out, so the map's contents are objects already
        bool built = false;
        if (frame.tagKey && !buildCollection(frame, built))
            return false;
        if (!built && recognizer && !recognize(frame.table, frame.start))
            return false;
        return endContainer();
    }

    // Luwon

    // A statement starts: the comments above the first statement, and above the `return`, are the file's header, and the
    // ones above any other belong to it
    bool beginStatement(bool returns)
    {
        lastConst = 0;
        statementAbove.clear();
        if (!statementSeen || returns)
        {
            statementSeen = true;
            for (std::string& text : pendingAbove)
                header.push_back(std::move(text));
        }
        else
        {
            statementAbove = std::move(pendingAbove);
        }
        pendingAbove.clear();
        return true;
    }

    bool scalar(const LuwonScalar& value)
    {
        if (value.kind == LuwonScalar::Kind::None && !FFlag::LuwuNonePrimitive)
            return fail("'None' isn't available in this runtime (FFlag LuwuNonePrimitive)");
        if (!roomForValue())
            return false;
        startValue();
        pushScalar(L, value);
        return valueDone();
    }

    // `types.number`, `integer.u8`, or the tag of a class the decode was given
    bool typeValue(const std::string& name, const char* at)
    {
        if (!roomForValue())
            return false;
        startValue();
        if (pushTag(name))
            return valueDone();
        if (isNested(name))
        {
            const NestedDeclaration* declaration = recognizer->findNested(name);
            if (!declaration)
                return failAt(at, recognizer->problem);
            lua_getref(L, declaration->ref);
            return valueDone();
        }
        std::string problem;
        if (!pushTypeNamed(name, problem))
            return failAt(at, problem);
        return valueDone();
    }

    bool hasNested(const std::string& name)
    {
        return recognizer && recognizer->findOuter(name) != LUA_NOREF;
    }

    // Whether `name` is a path that starts at something the decode was given, like `Shape.Circle`
    bool isNested(const std::string& name)
    {
        size_t dot = name.find('.');
        return dot != std::string::npos && hasNested(name.substr(0, dot));
    }

    bool buffer(std::string_view bytes)
    {
        if (!roomForValue())
            return false;
        startValue();
        void* data = lua_newbuffer(L, bytes.size());
        if (!bytes.empty())
            memcpy(data, bytes.data(), bytes.size());
        return valueDone();
    }

    bool beginTable(const char* at)
    {
        if (!beginContainer(Kind::Table))
            return false;
        frames.back().start = at;
        return true;
    }

    bool key(const LuwonScalar& key, const char* at)
    {
        if (!roomForValue())
            return false;
        Frame& frame = frames.back();
        if (key.interned)
            pushName(key.view.data(), key.view.size());
        else
            pushScalar(L, key);
        frame.keyPushed = true;
        frame.keyed++;
        // the reader finds a string key written twice, and the table checks the others as they go in
        if (key.kind != LuwonScalar::Kind::String)
            frame.checkedKeys.push_back({frame.count + frame.pending, at});
        if (key.kind == LuwonScalar::Kind::Number)
            frame.numberKeys.push_back({key.number, at});
        if (keepComments)
            startItem(lua_gettop(L));
        return true;
    }

    bool endTable()
    {
        Frame& frame = frames.back();
        // `{ [1] = "a", "b" }` writes index 1 twice
        for (const NumberKey& key : frame.numberKeys)
        {
            bool positional = key.number >= 1 && key.number <= double(frame.positional) && key.number == floor(key.number);
            if (positional)
                return failAt(key.at, "Index " + formatLuwonNumber(key.number) + " is already a positional item of this table");
        }
        if (!flushPairs(frame))
            return false;
        setComments(frame);
        setConstRefs(frame);

        bool map = frame.positional == 0;
        if (recognizer && map && !recognize(frame.table, frame.start))
            return false;
        return endContainer();
    }

    bool beginCall(const char* at)
    {
        if (!beginContainer(Kind::Call))
            return false;
        frames.back().start = at;
        return true;
    }

    // Replaces the call's arguments with what it builds: the class the decode was given with its tag, a builtin class, or a
    // Tagged
    bool endCall(const std::string& name, const char* at)
    {
        Frame& frame = frames.back();
        int base = frame.base;
        int count = lua_gettop(L) - base;

        if (!lua_checkstack(L, LUA_MINSTACK))
            return failAt(at, "the text nests too deeply to read");
        if (pushTag(name))
        {
            if (!buildTag(name, base, count, at))
                return false;
            frames.pop_back();
            return valueDone();
        }

        if (isNested(name))
        {
            if (!buildNested(name, base, count, at))
                return false;
            frames.pop_back();
            return valueDone();
        }

        auto declared = classTags.find(name);
        std::string tag = declared == classTags.end() ? name : declared->second;
        const DecodeCandidate* candidate = recognizer ? recognizer->findTagged(tag) : nullptr;
        if (!candidate && recognizer && declared == classTags.end())
            candidate = recognizer->findByName(name);

        if (candidate)
        {
            if (!recognizer->buildCall(*candidate, base, count, at))
                return failAt(at, recognizer->problem);
        }
        else if (std::optional<bool> built = pushBuiltin(name, base, count, at))
        {
            if (!*built)
                return false;
        }
        else if (tagged == 0)
        {
            return failAt(at, "'" + name + "' isn't a class this file can build: the serialization library isn't open");
        }
        else
        {
            pushTagged(L, tagged, base, count, tag);
        }
        frames.pop_back();
        return valueDone();
    }

    bool beginBundle(const char* at)
    {
        if (!FFlag::DebugLuwuBundles)
            return failAt(at, "Bundles aren't available in this runtime (FFlag DebugLuwuBundles)");
        if (!beginContainer(Kind::Bundle))
            return false;
        frames.back().start = at;
        return true;
    }

    bool endBundle()
    {
        int count = lua_gettop(L) - frames.back().base;
        lua_packbundle(L, count);
        frames.pop_back();
        return valueDone();
    }

    // An item's value that's a const starts here, before anything of the item is on the stack, so this is where its
    // container flushes. commit() can't: the flush would pair the const's value with the items below it.
    bool pushConst(size_t slot)
    {
        if (!roomForValue())
            return false;
        lua_rawgeti(L, constValues, int(slot));
        return true;
    }

    bool dupTemp()
    {
        if (!roomForValue(/* flushes= */ false))
            return false;
        lua_pushvalue(L, -1);
        return true;
    }

    void popTemp()
    {
        lua_pop(L, 1);
    }

    // The temporary on top is the value of the item being read
    bool commit()
    {
        if (frames.empty())
            return true;
        if (!roomForValue(/* flushes= */ false))
            return false;
        // a positional item's index goes below its value
        int value = lua_gettop(L);
        startValue();
        if (lua_gettop(L) > value)
        {
            lua_insert(L, value);
            frames.back().lastKeySlot = value;
        }
        return valueDone();
    }

    bool readField(const LuwonScalar& key, const char* at, LuwonScalar& scalar, const char*& kind)
    {
        if (!lua_istable(L, -1))
            return failAt(at, std::string("Can't read a field from a ") + kindOf(-1));
        pushScalar(L, key);
        lua_rawget(L, -2);
        lua_remove(L, -2);
        return takeRead(scalar, kind);
    }

    // `x.1`: the argument a Tagged was called with, a bundle's value, or the field of a class's primary constructor
    bool readPosition(size_t position, const char* at, LuwonScalar& scalar, const char*& kind)
    {
        int value = lua_gettop(L);
        bool positioned = lua_type(L, value) == LUA_TOBJECT;
        if (!positioned)
            return failAt(at, std::string("A ") + kindOf(value) + " has no positions; read its item with '[" + std::to_string(position) + "]' or '.[...]'");

        // a position past INT_MAX is 0, which nothing has
        int index = position <= size_t(INT_MAX) ? int(position) : 0;
        if (tagged != 0 && lua_classis(L, value, tagged))
        {
            lua_getfield(L, value, "args");
            lua_rawgeti(L, -1, index);
            lua_replace(L, value);
            lua_settop(L, value);
            return takeRead(scalar, kind);
        }

        int values = lua_unpackbundle(L, value);
        if (values >= 0)
        {
            bool inbundle = index >= 1 && index <= values;
            if (inbundle)
                lua_pushvalue(L, value + index);
            else
                lua_pushnil(L);
            lua_replace(L, value);
            lua_settop(L, value);
            return takeRead(scalar, kind);
        }

        if (lua_getposition(L, value, index) == LUA_TNONE)
            return failAt(at, "'" + std::string(lua_getclassname(L, value)) + "' has no position " + std::to_string(position));
        lua_replace(L, value);
        return takeRead(scalar, kind);
    }

    bool storeConst(size_t slot, const std::string& name)
    {
        lua_pushvalue(L, -1);
        lua_rawseti(L, constValues, int(slot));
        return recordConst(name);
    }

    bool scalarConst(const std::string& name, const LuwonScalar& value)
    {
        pushScalar(L, value);
        return recordConst(name);
    }

    // The item being read is written as the const's name
    bool itemConst(const std::string& name)
    {
        if (!keepComments || frames.empty() || frames.back().kind != Kind::Table)
            return true;
        pendingConst = name;
        return true;
    }

    // A type or `declare` statement, kept as written. `declaredClass` names the class a `declare class` declares, which
    // encoding then doesn't declare again for its tag.
    bool declaration(std::string_view text, const std::string& declaredClass)
    {
        std::string written;
        for (const std::string& above : statementAbove)
            written += above + "\n";
        statementAbove.clear();
        declarations.push_back(written + std::string(text));
        if (!declaredClass.empty())
            declaredClasses.push_back(declaredClass);
        return true;
    }

    bool tag(const std::string& name, const std::string& tag)
    {
        classTags[name] = tag;
        return true;
    }

    // Luwu Tags (rfcs/tags.md): a `tag` statement's `name`, whose field is `field` or "". It's the tag the decode was given
    // under that name, or else a new one that lasts as long as its values.
    bool declareTag(const std::string& name, const std::string& field, const char* at)
    {
        if (!lua_checkstack(L, LUA_MINSTACK))
            return failAt(at, "the text nests too deeply to read");
        if (lua_rawgetfield(L, fileTags, name.c_str()) != LUA_TNIL)
            return failAt(at, "This file already declares a tag named '" + name + "'");
        lua_pop(L, 1);

        declaredClasses.push_back(name);
        if (recognizer && recognizer->findClass(name))
            return failAt(at, "This file declares '" + name + "' as a tag, but it's a class in 'options.classes'");
        int given = recognizer ? recognizer->findTag(name) : LUA_NOREF;
        if (given != LUA_NOREF)
            lua_getref(L, given);
        else
            lua_pushnewtag(L, name.c_str(), field.empty() ? nullptr : field.c_str());

        const char* givenField = lua_gettagfield(L, -1);
        if (field != (givenField ? givenField : ""))
        {
            std::string holds = givenField ? "has the field '" + std::string(givenField) + "'" : "has no field";
            return failAt(at, "This file's declaration of '" + name + "' doesn't match the tag in 'options.classes', which " + holds);
        }

        lua_rawsetfield(L, fileTags, name.c_str());
        return true;
    }

    // Luwu Integers (rfcs/integers.md): reads an integer literal as the VM does, and gives the literal that writes it
    bool integer(std::string_view written, const char* at, std::string& literal)
    {
        if (!lua_checkstack(L, LUA_MINSTACK))
            return failAt(at, kNoRoomForInteger);

        auto parse = [](lua_State* L, void* ud)
        {
            std::string_view* text = static_cast<std::string_view*>(ud);
            lua_pushparsedinteger(L, text->data(), text->size());
        };
        if (lua_rawpcall(L, 0, parse, &written) != LUA_OK)
            return failWithError(at);
        return takeIntegerResult(at, nullptr, literal);
    }

    // Luwu Integers (rfcs/integers.md): `a op b` where `a` or `b` is an integer, computed as the VM computes it
    bool arithmetic(LuwonArithmetic op, const LuwonScalar& a, const LuwonScalar& b, const char* at, LuwonScalar& result, std::string& literal)
    {
        if (!lua_checkstack(L, LUA_MINSTACK))
            return failAt(at, kNoRoomForInteger);

        int luaOp = arithOpOf(op);
        bool unary = op == LuwonArithmetic::Negate;
        pushScalar(L, a);
        if (!unary)
            pushScalar(L, b);
        auto compute = [](lua_State* L, void* ud)
        {
            lua_arith(L, *static_cast<int*>(ud));
        };
        if (lua_rawpcall(L, unary ? 1 : 2, compute, &luaOp) != LUA_OK)
            return failWithError(at);
        return takeIntegerResult(at, &result, literal);
    }

    // Luwu Integers (rfcs/integers.md): an integer as `tostring` gives it, for `..` and interpolation
    bool integerText(const LuwonScalar& value, std::string& text)
    {
        if (!lua_checkstack(L, LUA_MINSTACK))
            return fail(kNoRoomForInteger);

        pushScalar(L, value);
        size_t length = 0;
        const char* written = luaL_tolstring(L, -1, &length);
        text.assign(written, length);
        lua_pop(L, 2);
        return true;
    }

private:
    enum class Kind
    {
        Array,
        Object,
        Table,
        Call,
        Bundle,
    };

    // The key of an item: its position in an array, or its key
    struct ItemKey
    {
        enum class Kind
        {
            Index,
            String,
            Number,
            Boolean,
            Integer,
        };
        Kind kind = Kind::Index;
        // a string key, or an integer key's literal
        std::string string;
        double number = 0.0;
        bool boolean = false;
    };

    // The comments of an item: its position among the items (from 1), its key, and its comments
    struct ItemComments
    {
        int item;
        ItemKey key;
        std::vector<std::string> above;
        std::string after;
    };

    struct NumberKey
    {
        double number;
        const char* at;
    };

    struct CheckedKey
    {
        int pair;
        const char* at;
    };

    // A container being read
    struct Frame
    {
        Kind kind = Kind::Array;
        // the stack slot below its items, and its table's slot once it has one (0 until then)
        int base = 0;
        int table = 0;
        // items already in the table, and items (or key and value pairs) still on the stack
        int count = 0;
        int pending = 0;
        // a key is on the stack and its value isn't read yet
        bool keyPushed = false;
        // JSON: the object has a "$tag" key, which a lossless encode writes (buildCollection)
        bool tagKey = false;
        // where the text holds it, from its opening bracket
        const char* start = nullptr;
        // the items started so far, whether the last one's value is read, and its key
        int items = 0;
        bool lastFinished = false;
        // the stack slot of the last item's key, or 0 for an array's item
        int lastKeySlot = 0;
        // the items that have comments, in order
        std::vector<ItemComments> comments;
        // Luwon: its positional and keyed items so far, the number and boolean keys to check for a second write (by the
        // position of their pair among the items, from 0), and its number keys
        int positional = 0;
        int keyed = 0;
        std::vector<CheckedKey> checkedKeys;
        size_t nextChecked = 0;
        std::vector<NumberKey> numberKeys;
        // Luwon: the items written as a const's name
        std::vector<std::pair<ItemKey, std::string>> constRefs;
    };

    lua_State* L;
    int arraymeta;
    int tagged;
    ClassRecognizer* recognizer;
    bool keepComments;
    // The comments read since the last item, which go above the next
    std::vector<std::string> pendingAbove;
    std::vector<Frame> frames;
    const char* stopped = nullptr;
    const char* stoppedAt = nullptr;
    std::string stoppedText;
    // Values that can still be pushed before the stack is checked again
    int room = 0;

    // Luwon: the values of the consts that hold tables, objects, bundles and buffers, by slot, and the file's consts in
    // order as `{ name, value, above?, after? }`
    int constValues = 0;
    int fileConsts = 0;
    // the index in fileConsts of the statement's last const, for a comment after it on its line
    int lastConst = 0;
    bool statementSeen = false;
    std::vector<std::string> statementAbove;
    std::vector<std::string> declarations;
    std::vector<std::string> declaredClasses;
    std::unordered_map<std::string, std::string> classTags;
    // the const the item being read is written as
    std::string pendingConst;
    // Luwon: the Lua strings of the names keys are written with, by the lexer's pointer for the name, and the table holding
    // them by index
    struct NameString
    {
        const char* name = nullptr;
        int index = 0;
    };
    static constexpr size_t kNameStrings = 256;
    NameString nameStrings[kNameStrings];
    int keyStrings = 0;
    // Luwu Tags (rfcs/tags.md): the stack index of the tags the file declares, by name
    int fileTags = 0;
    int keyStringCount = 0;
    // the literal of the last integer takeRead read, which the reader copies
    std::string readLiteral;
    // the metatable the last table with const names but no comments got, and those names
    int sharedRefs = LUA_NOREF;
    std::vector<std::pair<ItemKey, std::string>> lastRefs;

    bool fail(const char* message)
    {
        stopped = message;
        return false;
    }

    bool failAt(const char* at, std::string message)
    {
        stoppedAt = at;
        stoppedText = std::move(message);
        stopped = stoppedText.c_str();
        return false;
    }

    static int arithOpOf(LuwonArithmetic op)
    {
        switch (op)
        {
        case LuwonArithmetic::Add:
            return LUA_OPADD;
        case LuwonArithmetic::Sub:
            return LUA_OPSUB;
        case LuwonArithmetic::Mul:
            return LUA_OPMUL;
        case LuwonArithmetic::Div:
            return LUA_OPDIV;
        case LuwonArithmetic::FloorDiv:
            return LUA_OPIDIV;
        case LuwonArithmetic::Mod:
            return LUA_OPMOD;
        case LuwonArithmetic::Pow:
            return LUA_OPPOW;
        case LuwonArithmetic::Negate:
            return LUA_OPUNM;
        }
        LUAU_UNREACHABLE();
    }

    // Stops with the error on top, which a lua_rawpcall pushed, as the problem at `at`. A library error starts with the
    // line of the script that decodes, which `at` replaces.
    bool failWithError(const char* at)
    {
        std::string message = luaL_tolstring(L, -1, nullptr);
        luaL_where(L, 1);
        std::string_view where = lua_tostring(L, -1);
        bool located = !where.empty() && std::string_view(message).substr(0, where.size()) == where;
        if (located)
            message.erase(0, where.size());
        lua_pop(L, 3);
        return failAt(at, std::move(message));
    }

    // Pops the value an integer operation gave. An integer gives its literal; with `result`, a number is a scalar too.
    bool takeIntegerResult(const char* at, LuwonScalar* result, std::string& literal)
    {
        if (lua_pushintegerliteral(L, -1))
        {
            size_t length = 0;
            const char* written = lua_tolstring(L, -1, &length);
            literal.assign(written, length);
            lua_pop(L, 2);
            if (result)
                result->kind = LuwonScalar::Kind::Integer;
            return true;
        }

        bool number = result && lua_type(L, -1) == LUA_TNUMBER;
        if (!number)
        {
            std::string kind = kindOf(-1);
            lua_pop(L, 1);
            return failAt(at, "Integer arithmetic gave a " + kind + ", which a data file can't hold");
        }
        result->kind = LuwonScalar::Kind::Number;
        result->number = lua_tonumber(L, -1);
        lua_pop(L, 1);
        return true;
    }

    const char* kindOf(int idx)
    {
        idx = lua_absindex(L, idx);
        switch (lua_type(L, idx))
        {
        case LUA_TTABLE:
            return "table";
        case LUA_TBUFFER:
            return "buffer";
        case LUA_TOBJECT:
        {
            int top = lua_gettop(L);
            bool bundle = lua_unpackbundle(L, idx) >= 0;
            lua_settop(L, top);
            return bundle ? "bundle" : "object";
        }
        default:
            return lua_typename(L, lua_type(L, idx));
        }
    }

    // Pushes a name the lexer interned as a Lua string. The rows of a table repeat their keys, so each name's string is
    // kept by the name's pointer and read back instead of hashed again.
    void pushName(const char* name, size_t length)
    {
        NameString& slot = nameStrings[(reinterpret_cast<uintptr_t>(name) >> 3) % kNameStrings];
        if (slot.name == name)
        {
            lua_rawgeti(L, keyStrings, slot.index);
            return;
        }

        lua_pushlstring(L, name, length);
        slot.name = name;
        slot.index = ++keyStringCount;
        lua_pushvalue(L, -1);
        lua_rawseti(L, keyStrings, slot.index);
    }

    // Reads the value on top as a scalar, popping it, or keeps it as a temporary of its kind
    bool takeRead(LuwonScalar& scalar, const char*& kind)
    {
        kind = nullptr;
        switch (lua_type(L, -1))
        {
        case LUA_TNIL:
            scalar.kind = LuwonScalar::Kind::Nil;
            break;
        case LUA_TSYMNONE:
            scalar.kind = LuwonScalar::Kind::None;
            break;
        case LUA_TBOOLEAN:
            scalar.kind = LuwonScalar::Kind::Boolean;
            scalar.boolean = lua_toboolean(L, -1);
            break;
        case LUA_TNUMBER:
            scalar.kind = LuwonScalar::Kind::Number;
            scalar.number = lua_tonumber(L, -1);
            break;
        case LUA_TSTRING:
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, -1, &length);
            scalar.kind = LuwonScalar::Kind::String;
            // only valid until the next GC step: the reader copies it
            scalar.view = std::string_view(text, length);
            break;
        }
        case LUA_TINTEGER:
        case LUA_THEAPINTEGER:
        {
            // valid until the next read: the reader copies it
            lua_pushintegerliteral(L, -1);
            readLiteral = lua_tostring(L, -1);
            lua_pop(L, 1);
            scalar.kind = LuwonScalar::Kind::Integer;
            scalar.view = readLiteral;
            break;
        }
        case LUA_TVECTOR:
        {
            const float* v = lua_tovector(L, -1);
            scalar.kind = LuwonScalar::Kind::Vector;
            for (int i = 0; i < LUA_VECTOR_SIZE; i++)
                scalar.vector[i] = v[i];
            break;
        }
        case LUA_TTABLE:
            kind = "table";
            return true;
        case LUA_TBUFFER:
            kind = "buffer";
            return true;
        default:
        {
            int top = lua_gettop(L);
            bool bundle = lua_unpackbundle(L, top) >= 0;
            lua_settop(L, top);
            kind = bundle ? "bundle" : "object";
            return true;
        }
        }
        lua_pop(L, 1);
        return true;
    }

    // Adds the value on top, popped, to the file's consts under `name`
    bool recordConst(const std::string& name)
    {
        if (!keepComments)
        {
            lua_pop(L, 1);
            return true;
        }

        lua_createtable(L, 0, 4);
        lua_insert(L, -2);
        lua_rawsetfield(L, -2, "value");
        lua_pushlstring(L, name.data(), name.size());
        lua_rawsetfield(L, -2, "name");
        if (!statementAbove.empty())
        {
            lua_createtable(L, int(statementAbove.size()), 0);
            for (size_t i = 0; i < statementAbove.size(); i++)
            {
                lua_pushlstring(L, statementAbove[i].data(), statementAbove[i].size());
                lua_rawseti(L, -2, int(i + 1));
            }
            lua_rawsetfield(L, -2, "above");
            statementAbove.clear();
        }
        lastConst = lua_objlen(L, fileConsts) + 1;
        lua_rawseti(L, fileConsts, lastConst);
        return true;
    }

    void setConstField(int index, const char* field, std::string_view text)
    {
        lua_rawgeti(L, fileConsts, index);
        lua_pushlstring(L, text.data(), text.size());
        lua_rawsetfield(L, -2, field);
        lua_pop(L, 1);
    }

    // Replaces an object a lossless encode wrote for a `collections` data structure with the structure (Collections.h):
    // `{ "$tag": "vec", "type": "types.number", "elements": [...] }` or `{ "$tag": "text", "value": "hé" }`
    bool buildCollection(Frame& frame, bool& built)
    {
        int top = lua_gettop(L);
        Collection collection = lua_rawgetfield(L, frame.table, "$tag") == LUA_TSTRING ? collectionTagged(lua_tostring(L, -1)) : Collection::None;
        lua_settop(L, top);
        bool sequence = collection == Collection::Vec || collection == Collection::VecDeque;
        bool typed = sequence && lua_rawgetfield(L, frame.table, "type") != LUA_TNIL;
        bool data = lua_rawgetfield(L, frame.table, sequence ? "elements" : "value") != LUA_TNIL;
        bool shaped = collection != Collection::None && data && frame.count == (typed ? 3 : 2);
        lua_settop(L, top);
        if (!shaped)
            return true;

        std::string problem;
        if (typed)
        {
            lua_rawgetfield(L, frame.table, "type");
            bool named = lua_type(L, -1) == LUA_TSTRING;
            size_t length = 0;
            const char* text = named ? lua_tolstring(L, -1, &length) : "";
            std::string name(text, length);
            lua_settop(L, top);
            if (!named)
                return failAt(frame.start, std::string("a ") + collectionName(collection) + "'s type is a string like \"types.number\"");
            if (!pushTypeNamed(name, problem))
                return failAt(frame.start, problem);
            lua_rawsetfield(L, frame.table, "type");
        }

        if (!pushCollectionFromRecord(L, collection, frame.table, problem))
            return failAt(frame.start, problem);
        lua_replace(L, frame.table);
        lua_settop(L, top);
        built = true;
        return true;
    }

    // Luwu Tags (rfcs/tags.md): pushes the tag or constructor called `name` that the file declares or the decode was given.
    // Returns false and pushes nothing when there's none.
    bool pushTag(const std::string& name)
    {
        if (fileTags == 0)
            return false;
        if (lua_rawgetfield(L, fileTags, name.c_str()) != LUA_TNIL)
            return true;
        lua_pop(L, 1);

        int given = recognizer ? recognizer->findTag(name) : LUA_NOREF;
        if (given == LUA_NOREF)
            return false;
        lua_getref(L, given);
        return true;
    }

    // Replaces the `count` arguments above `base` and the constructor on top of them with the tag it makes
    bool buildTag(const std::string& name, int base, int count, const char* at)
    {
        if (!lua_gettagfield(L, -1))
            return failAt(at, "Remove the parentheses: the tag '" + name + "' has no field");
        if (count != 1)
            return failAt(at, "'" + name + "' takes 1 value, but got " + std::to_string(count));
        // the file holds the value that `__wrap` returned, and calling the tag would convert that value again
        if (lua_getconstructorcount(L, -1) < 0)
            return failAt(at, "Data files can't build the tag '" + name + "': decoding can't call the tag's __wrap");

        lua_insert(L, base + 1);
        // a nil value runs the default of the tag's field
        if (lua_pcall(L, 1, 1, 0) != LUA_OK)
            return failWithError(at);
        return true;
    }

    // Replaces the `count` arguments above `base` with the object or tag that the declaration at `path` makes
    bool buildNested(const std::string& path, int base, int count, const char* at)
    {
        const NestedDeclaration* declaration = recognizer->findNested(path);
        if (!declaration)
            return failAt(at, recognizer->problem);
        if (declaration->buildable)
            return recognizer->buildCall(declaration->candidate, base, count, at) || failAt(at, recognizer->problem);

        lua_getref(L, declaration->ref);
        if (lua_isclass(L, -1))
            return failAt(at, "Data files can't build '" + path + "': it's a trait or an enum");
        return buildTag(path, base, count, at);
    }

    // Pushes the type `name` names: a value of `types` or `integer`, or a class the decode was given, by its tag or name
    bool pushTypeNamed(std::string_view name, std::string& problem)
    {
        for (std::string_view library : {"types", "integer"})
        {
            bool inLibrary = name.size() > library.size() + 1 && name.substr(0, library.size()) == library && name[library.size()] == '.';
            if (!inLibrary)
                continue;
            std::string libraryName(library);
            std::string_view member = name.substr(library.size() + 1);
            int top = lua_gettop(L);
            bool found = false;
            if (lua_getglobal(L, libraryName.c_str()) == LUA_TTABLE)
            {
                // by length: a name holding a NUL byte isn't the member its first part names
                lua_pushlstring(L, member.data(), member.size());
                found = lua_rawget(L, -2) != LUA_TNIL;
            }
            if (!found)
            {
                lua_settop(L, top);
                problem = "'" + std::string(name) + "' isn't a type in this runtime";
                return false;
            }
            lua_remove(L, -2);
            return true;
        }

        std::string written(name);
        auto declared = classTags.find(written);
        std::string tag = declared == classTags.end() ? written : declared->second;
        const DecodeCandidate* candidate = recognizer ? recognizer->findClass(tag) : nullptr;
        if (!candidate && recognizer)
            candidate = recognizer->findByName(written);
        int trait = recognizer && !candidate ? recognizer->findTrait(written) : LUA_NOREF;
        if (trait != LUA_NOREF)
        {
            lua_getref(L, trait);
            return true;
        }
        if (!candidate)
        {
            problem = "Unknown name '" + written + "': a data file can only use consts declared above and the classes the decode was given";
            return false;
        }
        lua_getref(L, candidate->classRef);
        return true;
    }

    bool recognize(int idx, const char* start)
    {
        if (recognizer->recognize(idx, start))
            return true;
        return failAt(start, recognizer->problem);
    }

    // A builtin class (`collections.pair(1, 2)`), built from its library's copy in the registry, which a global of the same
    // name can't replace. Returns nullopt for any other name.
    std::optional<bool> pushBuiltin(const std::string& name, int base, int count, const char* at)
    {
        Collection collection = collectionCalled(name);
        if (collection != Collection::None)
        {
            std::string problem;
            if (!buildCollectionFromCall(L, name, base, count, problem))
                return failAt(at, problem);
            return true;
        }

        for (const LuwonBuiltinClass& builtin : luwonBuiltinClasses())
        {
            if (name != std::string(builtin.library) + "." + builtin.name)
                continue;
            if (size_t(count) != builtin.fields.size())
                return failAt(at, name + " takes " + std::to_string(builtin.fields.size()) + " values, but got " + std::to_string(count));

            lua_getfield(L, LUA_REGISTRYINDEX, "_LOADED");
            lua_getfield(L, -1, builtin.library);
            bool open = lua_istable(L, -1) && lua_getfield(L, -1, builtin.name) == LUA_TCLASS;
            if (!open)
                return failAt(at, name + " isn't available in this runtime");
            lua_insert(L, base + 1);
            lua_settop(L, base + 1 + count);
            lua_newobject(L, base + 1);
            return true;
        }
        return std::nullopt;
    }

    bool beginContainer(Kind kind)
    {
        if (!roomForValue())
            return false;
        startValue();

        Frame frame;
        frame.kind = kind;
        frame.base = lua_gettop(L);
        // the reader is past the opening bracket
        frame.start = position ? position() - 1 : nullptr;
        frames.push_back(std::move(frame));
        return true;
    }

    // Before a value: an array's item starts, a Luwon table's positional item pushes its index, or the whole text's value
    // starts
    void startValue()
    {
        if (frames.empty())
        {
            if (keepComments)
            {
                for (std::string& comment : pendingAbove)
                    header.push_back(std::move(comment));
                pendingAbove.clear();
            }
            return;
        }

        Frame& frame = frames.back();
        if (frame.kind == Kind::Table && !frame.keyPushed)
        {
            frame.positional++;
            lua_pushinteger(L, frame.positional);
            frame.keyPushed = true;
            if (keepComments)
                startItem(lua_gettop(L));
            return;
        }
        if (frame.kind == Kind::Array && keepComments)
            startItem(0);
    }

    // An item of the innermost container starts, with its key at `keySlot` on the stack (0 for an array's item); the
    // comments read since the last one go above it
    void startItem(int keySlot)
    {
        Frame& frame = frames.back();
        frame.items++;
        frame.lastFinished = false;
        frame.lastKeySlot = keySlot;
        if (pendingAbove.empty())
            return;
        frame.comments.push_back({frame.items, lastKeyOf(frame), std::move(pendingAbove), {}});
        pendingAbove.clear();
    }

    // The key of the item read last, which is still on the stack: its comments and const name are only read until the
    // next item starts
    ItemKey lastKeyOf(const Frame& frame)
    {
        ItemKey key;
        if (frame.lastKeySlot == 0)
            return key;
        switch (lua_type(L, frame.lastKeySlot))
        {
        case LUA_TSTRING:
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, frame.lastKeySlot, &length);
            key.kind = ItemKey::Kind::String;
            key.string.assign(text, length);
            break;
        }
        case LUA_TNUMBER:
            key.kind = ItemKey::Kind::Number;
            key.number = lua_tonumber(L, frame.lastKeySlot);
            break;
        case LUA_TINTEGER:
        case LUA_THEAPINTEGER:
            key.kind = ItemKey::Kind::Integer;
            lua_pushintegerliteral(L, frame.lastKeySlot);
            key.string = lua_tostring(L, -1);
            lua_pop(L, 1);
            break;
        default:
            key.kind = ItemKey::Kind::Boolean;
            key.boolean = lua_toboolean(L, frame.lastKeySlot);
            break;
        }
        return key;
    }

    void pushItemKey(const Frame& frame, const ItemComments& item)
    {
        pushKeyOf(frame, item.key, item.item);
    }

    void pushKeyOf(const Frame& frame, const ItemKey& key, int item)
    {
        switch (key.kind)
        {
        case ItemKey::Kind::Index:
            lua_pushinteger(L, frame.kind == Kind::Table ? int(key.number) : item);
            return;
        case ItemKey::Kind::String:
            lua_pushlstring(L, key.string.data(), key.string.size());
            return;
        case ItemKey::Kind::Number:
            lua_pushnumber(L, key.number);
            return;
        case ItemKey::Kind::Boolean:
            lua_pushboolean(L, key.boolean);
            return;
        case ItemKey::Kind::Integer:
            lua_pushparsedinteger(L, key.string.data(), key.string.size());
            return;
        }
    }

    // Gives the finished container `frame` a metatable holding its items' comments. Comments after its last item and
    // before its closing bracket have no item to go with.
    void setComments(Frame& frame)
    {
        pendingAbove.clear();
        if (frame.comments.empty())
            return;

        pushOwnCommentMetatable(L, frame.table);
        lua_createtable(L, 0, int(frame.comments.size()));
        for (const ItemComments& item : frame.comments)
        {
            pushItemKey(frame, item);
            LuwonComments comments;
            for (const std::string& text : item.above)
                comments.above.push_back({text, std::nullopt});
            if (!item.after.empty())
                comments.after = LuwonComment{item.after, std::nullopt};
            pushCommentInfo(L, comments);
            lua_rawset(L, -3);
        }
        lua_rawsetfield(L, -2, "fields");
        lua_pop(L, 1);
    }

    // Luwon: gives the finished table the names of the consts its items are written as, `{ [key] = name }`
    void setConstRefs(Frame& frame)
    {
        if (frame.constRefs.empty())
            return;

        // Rows that use the same consts under the same keys share one metatable, unless they have comments of their own
        if (frame.comments.empty())
        {
            bool same = sharedRefs != LUA_NOREF && sameRefs(frame.constRefs, lastRefs);
            if (!same)
            {
                if (sharedRefs != LUA_NOREF)
                    lua_unref(L, sharedRefs);
                pushSharedCommentMetatable(L);
                pushRefs(frame);
                lua_rawsetfield(L, -2, "refs");
                sharedRefs = lua_ref(L, -1);
                lua_pop(L, 1);
                lastRefs = frame.constRefs;
            }
            lua_getref(L, sharedRefs);
            lua_setmetatable(L, frame.table);
            return;
        }

        pushOwnCommentMetatable(L, frame.table);
        pushRefs(frame);
        lua_rawsetfield(L, -2, "refs");
        lua_pop(L, 1);
    }

    static bool sameKey(const ItemKey& a, const ItemKey& b)
    {
        return a.kind == b.kind && a.string == b.string && a.number == b.number && a.boolean == b.boolean;
    }

    static bool sameRefs(const std::vector<std::pair<ItemKey, std::string>>& a, const std::vector<std::pair<ItemKey, std::string>>& b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); i++)
        {
            if (!sameKey(a[i].first, b[i].first) || a[i].second != b[i].second)
                return false;
        }
        return true;
    }

    // Pushes `{ [key] = name }` for the items of `frame` written as a const's name
    void pushRefs(const Frame& frame)
    {
        lua_createtable(L, 0, int(frame.constRefs.size()));
        for (const auto& [key, name] : frame.constRefs)
        {
            pushKeyOf(frame, key, 0);
            lua_pushlstring(L, name.data(), name.size());
            lua_rawset(L, -3);
        }
    }

    bool endContainer()
    {
        lua_settop(L, frames.back().table);
        frames.pop_back();
        return valueDone();
    }

    // Counts the value just pushed as an item of the container it's in
    bool valueDone()
    {
        if (frames.empty())
            return true;

        Frame& frame = frames.back();
        frame.pending++;
        frame.keyPushed = false;
        frame.lastFinished = true;
        if (!pendingConst.empty() && frame.kind == Kind::Table)
            frame.constRefs.push_back({lastKeyOf(frame), std::move(pendingConst)});
        pendingConst.clear();
        return true;
    }

    // Makes room on the stack for one more value, moving the innermost container's items into its table when it holds
    // too many or the stack is full
    // A temporary that isn't an item yet sits above the container's items, so making room for one doesn't flush.
    bool roomForValue(bool flushes = true)
    {
        if (flushes && !frames.empty())
        {
            Frame& frame = frames.back();
            if (frame.pending >= kPendingItems && !frame.keyPushed && !flush(frame))
                return false;
        }

        // a Luwon table's positional item pushes its index below its value
        bool positional = !frames.empty() && frames.back().kind == Kind::Table && !frames.back().keyPushed;
        int slots = positional ? 2 : 1;
        if (room < slots && !refillRoom(flushes))
            return false;
        room -= slots;
        return true;
    }

    // Checks the stack once for the next kRoomChunk values. Past the budget, the innermost container moves its items into
    // its table first.
    bool refillRoom(bool flushes)
    {
        bool full = lua_gettop(L) + kRoomChunk > kStackBudget;
        if (flushes && full && !frames.empty() && !frames.back().keyPushed && !flush(frames.back()))
            return false;

        if (lua_gettop(L) + kRoomChunk > kStackBudget || !lua_checkstack(L, kRoomChunk))
            return fail("the text nests too deeply to read");

        // a flush and a new table each need a few slots beyond the values themselves
        room = kRoomChunk - kRoomSlack;
        return true;
    }

    // Moves the container's items into its table. A call's and a bundle's arguments stay on the stack.
    bool flush(Frame& frame)
    {
        switch (frame.kind)
        {
        case Kind::Object:
            flushEntries(frame, frame.pending * 2);
            return true;
        case Kind::Array:
            flushItems(frame, (frame.count + frame.pending) * 2);
            return true;
        case Kind::Table:
            return flushPairs(frame);
        case Kind::Call:
        case Kind::Bundle:
            return true;
        }
        return true;
    }

    // Gives `frame` its table, of `sizeHint` slots, right above its base
    void ensureTable(Frame& frame, int arrayHint, int hashHint)
    {
        if (frame.table != 0)
            return;

        lua_createtable(L, arrayHint, hashHint);
        lua_insert(L, frame.base + 1);
        frame.table = frame.base + 1;
    }

    void flushItems(Frame& frame, int sizeHint)
    {
        ensureTable(frame, sizeHint, 0);

        // lua_rawseti pops the top, so the last item goes in first
        for (int i = frame.pending; i >= 1; i--)
            lua_rawseti(L, frame.table, frame.count + i);
        frame.count += frame.pending;
        frame.pending = 0;
    }

    // In the text's order, so a repeated key keeps its last value
    void flushEntries(Frame& frame, int sizeHint)
    {
        ensureTable(frame, 0, sizeHint);

        int first = frame.table + 1;
        for (int i = 0; i < frame.pending; i++)
        {
            lua_pushvalue(L, first + 2 * i);
            lua_pushvalue(L, first + 2 * i + 1);
            lua_rawset(L, frame.table);
        }
        lua_settop(L, frame.table);
        frame.count += frame.pending;
        frame.pending = 0;
    }

    // Luwon: moves the pending key and value pairs into the table. A key written twice is an error.
    bool flushPairs(Frame& frame)
    {
        ensureTable(frame, frame.positional, frame.keyed);

        // A number or boolean key written twice: each is set as it's checked, so the second finds the first. String keys the
        // reader checked, and a number key a positional item takes endTable checked.
        int first = frame.table + 1;
        for (; frame.nextChecked < frame.checkedKeys.size(); frame.nextChecked++)
        {
            const CheckedKey& checked = frame.checkedKeys[frame.nextChecked];
            int key = first + 2 * (checked.pair - frame.count);
            lua_pushvalue(L, key);
            bool taken = lua_rawget(L, frame.table) != LUA_TNIL;
            lua_pop(L, 1);
            if (taken)
                return failAt(checked.at, "This key is already in the table");
            lua_pushvalue(L, key);
            lua_pushvalue(L, key + 1);
            lua_rawset(L, frame.table);
        }

        // lua_rawset takes the pair on top, so the pairs go in from the last
        for (int i = 0; i < frame.pending; i++)
            lua_rawset(L, frame.table);
        frame.count += frame.pending;
        frame.pending = 0;
        return true;
    }
};

} // namespace Serialization
} // namespace Luau
