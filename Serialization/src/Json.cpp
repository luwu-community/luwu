// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Json.h"

#include "Codec.h"
#include "Comments.h"

#include "Luau/JsoncReader.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <string.h>
#include <string>
#include <vector>

// Luwu Serialization (rfcs/serialization.md): decoding `serialization.Json` and `Jsonc`. Decoding reads JSONC (JSON with
// `//` and `/* */` comments and trailing commas) straight onto the Lua stack, so each table is built at its final size.
// Writing is TreeWriter's.

namespace Luau
{
namespace Serialization
{

// The most items or entries an unfinished array or object keeps on the Lua stack before moving them into its table
static constexpr int kPendingItems = 1024;

// The Lua stack slots decoding may use. A C function gets LUAI_MAXCSTACK (8000) by default; past this, unfinished
// arrays and objects move their items into their tables early.
static constexpr int kStackBudget = 6000;

// How many values decoding pushes between checks of the stack, and the slots of each check it keeps spare
static constexpr int kRoomChunk = 64;
static constexpr int kRoomSlack = 8;

namespace
{

// Replaces the table at `idx`, which the text holds from `start`, with an object when one of `recognizer`'s classes
// recognizes it. Returns false and sets `problem` when building the object failed.
static bool recognizeObject(ClassRecognizer& recognizer, int idx, const char* start, const char*& problem);

// Builds the values a JsoncReader reads on the Lua stack. Each unfinished array or object keeps its items on the stack
// until it ends, and then moves them into a table created at its final size. With `keepComments`, a table whose items
// have comments carries them (Comments.h): the comments on lines of their own above an item, and the one after it on its
// last line.
class LuaValueBuilder
{
public:
    // `recognizer` turns finished maps into objects of the classes a decode was given, or is null
    LuaValueBuilder(lua_State* L, int arraymeta, ClassRecognizer* recognizer, bool keepComments)
        : L(L)
        , arraymeta(arraymeta)
        , recognizer(recognizer)
        , keepComments(keepComments)
    {
    }

    // The comments above the whole text's value
    std::vector<std::string> header;

    bool comment(std::string_view text, bool ownLine)
    {
        if (!keepComments)
            return true;

        if (frames.empty())
        {
            if (!rootStarted)
                header.emplace_back(text);
            return true;
        }

        Frame& frame = frames.back();
        bool after = !ownLine && frame.lastFinished && !frame.comments.empty() && frame.comments.back().item == frame.items;
        bool afterNew = !ownLine && frame.lastFinished && !after;
        if (afterNew)
            frame.comments.push_back({frame.items, frame.lastKey, {}, {}});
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

    // The reader feeding the builder, which says where each map starts in the text
    void track(const JsoncReader<LuaValueBuilder>* source)
    {
        reader = source;
    }

    bool beginArray()
    {
        return beginContainer(false);
    }

    bool beginObject()
    {
        return beginContainer(true);
    }

    bool key(std::string_view key)
    {
        if (!roomForValue())
            return false;
        lua_pushlstring(L, key.data(), key.size());
        frames.back().keyPushed = true;
        if (keepComments)
            startItem(key);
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
        if (recognizer && !recognizeObject(*recognizer, frame.table, frame.start, stopped))
            return false;
        return endContainer();
    }

private:
    // The comments of an item: its position among the items (from 1), its key in an object, and its comments
    struct ItemComments
    {
        int item;
        std::string key;
        std::vector<std::string> above;
        std::string after;
    };

    // An array or object being read
    struct Frame
    {
        bool object = false;
        // the stack slot below its items, and its table's slot once it has one (0 until then)
        int base = 0;
        int table = 0;
        // items already in the table, and items (or key and value pairs) still on the stack
        int count = 0;
        int pending = 0;
        // an object's key is on the stack and its value isn't read yet
        bool keyPushed = false;
        // where the text holds it, from its opening bracket
        const char* start = nullptr;
        // the items started so far, whether the last one's value is read, and its key in an object
        int items = 0;
        bool lastFinished = false;
        std::string lastKey;
        // the items that have comments, in order
        std::vector<ItemComments> comments;
    };

    lua_State* L;
    int arraymeta;
    ClassRecognizer* recognizer;
    bool keepComments;
    // The comments read since the last item, which go above the next
    std::vector<std::string> pendingAbove;
    bool rootStarted = false;
    const JsoncReader<LuaValueBuilder>* reader = nullptr;
    std::vector<Frame> frames;
    const char* stopped = nullptr;
    // Values that can still be pushed before the stack is checked again
    int room = 0;

    bool fail(const char* message)
    {
        stopped = message;
        return false;
    }

    bool beginContainer(bool object)
    {
        if (!roomForValue())
            return false;
        startValue();

        Frame frame;
        frame.object = object;
        frame.base = lua_gettop(L);
        // the reader is past the opening bracket
        frame.start = reader ? reader->position() - 1 : nullptr;
        frames.push_back(frame);
        return true;
    }

    // Before a value: an array's item starts, or the whole text's value does
    void startValue()
    {
        if (!keepComments)
            return;
        if (frames.empty())
        {
            rootStarted = true;
            for (std::string& comment : pendingAbove)
                header.push_back(std::move(comment));
            pendingAbove.clear();
            return;
        }
        if (!frames.back().object)
            startItem({});
    }

    // An item of the innermost container starts, under `key` in an object; the comments read since the last one go above it
    void startItem(std::string_view key)
    {
        Frame& frame = frames.back();
        frame.items++;
        frame.lastFinished = false;
        frame.lastKey = std::string(key);
        if (pendingAbove.empty())
            return;
        frame.comments.push_back({frame.items, frame.lastKey, std::move(pendingAbove), {}});
        pendingAbove.clear();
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
            if (frame.object)
                lua_pushlstring(L, item.key.data(), item.key.size());
            else
                lua_pushinteger(L, item.item);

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

    bool endContainer()
    {
        lua_settop(L, frames.back().table);
        frames.pop_back();
        return valueDone();
    }

    // Counts the value just pushed as an item of the array or object it's in
    bool valueDone()
    {
        if (frames.empty())
            return true;

        Frame& frame = frames.back();
        frame.pending++;
        frame.keyPushed = false;
        frame.lastFinished = true;
        return true;
    }

    // Makes room on the stack for one more value, moving the innermost container's items into its table when it holds
    // too many or the stack is full
    bool roomForValue()
    {
        if (!frames.empty())
        {
            Frame& frame = frames.back();
            if (frame.pending >= kPendingItems && !frame.keyPushed)
                flush(frame);
        }

        if (room > 0)
        {
            room--;
            return true;
        }
        return refillRoom();
    }

    // Checks the stack once for the next kRoomChunk values. Past the budget, the innermost container moves its items into
    // its table first.
    bool refillRoom()
    {
        if (lua_gettop(L) + kRoomChunk > kStackBudget && !frames.empty() && !frames.back().keyPushed)
            flush(frames.back());

        if (lua_gettop(L) + kRoomChunk > kStackBudget || !lua_checkstack(L, kRoomChunk))
            return fail("the text nests too deeply to read");

        // a flush and a new table each need a few slots beyond the values themselves
        room = kRoomChunk - kRoomSlack;
        return true;
    }

    void flush(Frame& frame)
    {
        if (frame.object)
            flushEntries(frame, frame.pending * 2);
        else
            flushItems(frame, (frame.count + frame.pending) * 2);
    }

    // Gives `frame` its table, of `sizeHint` slots, right above its base
    void ensureTable(Frame& frame, int sizeHint)
    {
        if (frame.table != 0)
            return;

        if (frame.object)
            lua_createtable(L, 0, sizeHint);
        else
            lua_createtable(L, sizeHint, 0);
        lua_insert(L, frame.base + 1);
        frame.table = frame.base + 1;
    }

    void flushItems(Frame& frame, int sizeHint)
    {
        ensureTable(frame, sizeHint);

        // lua_rawseti pops the top, so the last item goes in first
        for (int i = frame.pending; i >= 1; i--)
            lua_rawseti(L, frame.table, frame.count + i);
        frame.count += frame.pending;
        frame.pending = 0;
    }

    // In the text's order, so a repeated key keeps its last value
    void flushEntries(Frame& frame, int sizeHint)
    {
        ensureTable(frame, sizeHint);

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
};

// Puts the comments above the text's value on the metatable of the value at `idx`, when it's a table
static void setHeader(lua_State* L, int idx, const std::vector<std::string>& header)
{
    if (header.empty() || !lua_istable(L, idx) || !pushOwnCommentMetatable(L, idx))
        return;

    lua_createtable(L, int(header.size()), 0);
    for (size_t i = 0; i < header.size(); i++)
    {
        lua_pushlstring(L, header[i].data(), header[i].size());
        lua_rawseti(L, -2, int(i + 1));
    }
    lua_rawsetfield(L, -2, "header");
    lua_pop(L, 1);
}

static bool recognizeObject(ClassRecognizer& recognizer, int idx, const char* start, const char*& problem)
{
    if (recognizer.recognize(idx, start))
        return true;
    problem = recognizer.problem.c_str();
    return false;
}

// Decodes the text at 1 with the options at 2 and returns 1 with the value pushed. With a class at `rootcls`, the text
// holds an object of it, which is built from the top value when nothing recognized it.
static int decodeText(lua_State* L, int rootcls)
{
    size_t size = 0;
    const char* text = nullptr;
    if (lua_isbuffer(L, 1))
        text = static_cast<const char*>(lua_tobuffer(L, 1, &size));
    else
        text = luaL_checklstring(L, 1, &size);

    if (!lua_isnoneornil(L, 2))
        luaL_checktype(L, 2, LUA_TTABLE);
    lua_settop(L, std::max(rootcls, 2));
    int classes = 0;
    if (!lua_isnil(L, 2) && lua_getfield(L, 2, "classes") != LUA_TNIL)
    {
        luaL_checktype(L, -1, LUA_TTABLE);
        classes = lua_gettop(L);
    }

    {
        pushBoxedTrait(L, DecodeTraitBox);
        DecodeRefs refs{L, lua_ref(L, -1), lua_ref(L, lua_upvalueindex(DecodePlans))};
        lua_pop(L, 1);
        FieldPlans plans(L, refs.trait, refs.cache, /* namesClasses= */ false);
        ClassRecognizer recognizer(
            L,
            plans,
            refs.trait,
            2,
            lua_upvalueindex(DecodeCursorClass),
            lua_upvalueindex(DecodeParseError),
            text,
            /* mapTags= */ true
        );
        bool loaded = (classes == 0 || recognizer.load(classes)) && (rootcls == 0 || recognizer.add(rootcls));
        if (!loaded)
        {
            lua_pushstring(L, recognizer.problem.c_str());
            lua_error(L);
        }
        int base = lua_gettop(L);

        bool strict = lua_toboolean(L, lua_upvalueindex(DecodeStrict));
        LuaValueBuilder builder(L, lua_upvalueindex(DecodeArrayMeta), recognizer.empty() ? nullptr : &recognizer, !strict);
        JsoncReader<LuaValueBuilder> reader(builder, text, size, strict);
        builder.track(&reader);
        if (reader.read())
        {
            setHeader(L, base + 1, builder.header);
            if (rootcls != 0 && !recognizer.coerceRoot(base + 1, rootcls))
            {
                lua_pushstring(L, recognizer.problem.c_str());
                lua_error(L);
            }
            return 1;
        }

        int line = 0;
        int column = 0;
        reader.problemPosition(line, column);
        std::string excerpt = excerptAt(reader.problemAt, text + size);

        lua_settop(L, base);
        lua_pushvalue(L, lua_upvalueindex(DecodeParseError));
        if (excerpt.empty())
            lua_pushnil(L);
        else
            lua_pushlstring(L, excerpt.data(), excerpt.size());
        lua_pushfstring(L, "line %d, column %d: %s", line, column, reader.problem);
    }

    // `Error.CannotBeParsed(excerpt, message)`, or the message when the result library isn't open
    if (lua_isnil(L, -3))
        lua_error(L);

    lua_call(L, 2, 1);
    lua_error(L);
}

} // namespace

int jsonDecode(lua_State* L)
{
    return decodeText(L, 0);
}

int jsonDecodeAs(lua_State* L)
{
    // (Self, text, options?): move Self after the text and options
    luaL_checktype(L, 1, LUA_TCLASS);
    lua_settop(L, 3);
    lua_pushvalue(L, 1);
    lua_remove(L, 1);
    return decodeText(L, 3);
}

} // namespace Serialization
} // namespace Luau
