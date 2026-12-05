// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Json.h"

#include "Luau/JsoncReader.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <charconv>
#include <math.h>
#include <optional>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

// Luwu Serialization (rfcs/serialization.md): `serialization.Json`. Decoding reads JSONC (JSON with `//` and `/* */`
// comments and trailing commas) straight onto the Lua stack, so each table is built at its final size. Encoding writes
// JSON into one growing string. Both work through the public C API, as an embedder's format would.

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

// How much of the text an error quotes
static constexpr size_t kExcerptLength = 24;

// The namespace of the library's native classes
static const char* const kNamespace = "serialization";

// The field of a metatable that makes a table an array when it's empty
static const char* const kArrayField = "__array";

namespace
{

class ClassRecognizer;

// Replaces the table at `idx`, which the text holds from `start`, with an object when one of `recognizer`'s classes
// recognizes it. Returns false and sets `problem` when building the object failed.
static bool recognizeObject(ClassRecognizer& recognizer, int idx, const char* start, const char*& problem);

// Builds the values a JsoncReader reads on the Lua stack. Each unfinished array or object keeps its items on the stack
// until it ends, and then moves them into a table created at its final size.
class LuaValueBuilder
{
public:
    // `recognizer` turns finished maps into objects of the classes a decode was given, or is null
    LuaValueBuilder(lua_State* L, int arraymeta, ClassRecognizer* recognizer)
        : L(L)
        , arraymeta(arraymeta)
        , recognizer(recognizer)
    {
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
        return true;
    }

    bool string(std::string_view value)
    {
        if (!roomForValue())
            return false;
        lua_pushlstring(L, value.data(), value.size());
        return valueDone();
    }

    bool number(double value)
    {
        if (!roomForValue())
            return false;
        lua_pushnumber(L, value);
        return valueDone();
    }

    bool boolean(bool value)
    {
        if (!roomForValue())
            return false;
        lua_pushboolean(L, value);
        return valueDone();
    }

    bool null()
    {
        if (!roomForValue())
            return false;
        lua_pushsymnone(L);
        return valueDone();
    }

    bool endArray()
    {
        Frame& frame = frames.back();
        flushItems(frame, frame.count + frame.pending);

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

        // Luwu Serialization (rfcs/serialization.md): decoding runs inside out, so the map's contents are objects already
        if (recognizer && !recognizeObject(*recognizer, frame.table, frame.start, stopped))
            return false;
        return endContainer();
    }

private:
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
    };

    lua_State* L;
    int arraymeta;
    ClassRecognizer* recognizer;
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

        Frame frame;
        frame.object = object;
        frame.base = lua_gettop(L);
        // the reader is past the opening bracket
        frame.start = reader ? reader->position() - 1 : nullptr;
        frames.push_back(frame);
        return true;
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

// What the text holds at `at`, up to the end of its line, for an error
static std::string excerptAt(const char* at, const char* end)
{
    const char* stop = at;
    while (stop < end && *stop != '\n' && *stop != '\r' && size_t(stop - at) < kExcerptLength)
        stop++;
    return std::string(at, size_t(stop - at));
}

} // namespace


namespace
{

// What a character needs to be written inside a JSON string: 0 for itself, 'u' for a \u escape, or the letter of its
// short escape
struct EscapeTable
{
    char escapes[256];

    EscapeTable()
    {
        memset(escapes, 0, sizeof(escapes));
        for (int c = 0; c < 0x20; c++)
            escapes[c] = 'u';
        escapes[int('"')] = '"';
        escapes[int('\\')] = '\\';
        escapes[int('\b')] = 'b';
        escapes[int('\f')] = 'f';
        escapes[int('\n')] = 'n';
        escapes[int('\r')] = 'r';
        escapes[int('\t')] = 't';
    }
};

static const EscapeTable kEscapes;

static const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

struct JsonWriteOptions
{
    bool pretty = false;
    bool sorted = false;
};

// Luwu Serialization (rfcs/serialization.md): the plans of a format's classes, which encoding and decoding share. A
// class's plan is a table: its array part holds the field slots the format writes, each followed by the key it's written
// under, and its `tag` field holds the tag `Json.config()` gave.
class FieldPlans
{
public:
    // `traitRef` and `cacheRef` are registry references to the format trait and to a table with weak keys of each class's
    // plan, which the caller keeps alive
    FieldPlans(lua_State* L, int traitRef, int cacheRef)
        : L(L)
        , traitRef(traitRef)
        , cacheRef(cacheRef)
    {
        lua_getref(L, traitRef);
        formatName = lua_getclassname(L, -1);
        lua_pop(L, 1);
    }

    // Why a plan couldn't be made
    std::string problem;
    // The format trait's name, `Json` or `Jsonc`, for errors
    std::string formatName;

    // `Json.serialize of '` for a message about a class's version of the format's member `name`, which the class name
    // follows
    std::string member(const char* name) const
    {
        return formatName + "." + name + " of '";
    }

    // Pushes the plan of the class at `idx`, or of the object at `idx`'s class: the field slots JSON writes, each followed
    // by the key it's written under. Primary constructor parameters come first, in their order, then the other named fields in slot order, with
    // the class's `Json.config()` applied. Each class's plan is made once.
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

        lua_newtable(L);
        int plan = lua_gettop(L);
        int entries = 0;
        // -1 without a primary constructor
        int positions = std::max(lua_getpositionalcount(L, cls), 0);
        int count = lua_getfieldcount(L, cls);
        for (int i = 1; i <= positions + count; i++)
        {
            // the positions first, then every slot that isn't one
            int slot = i <= positions ? lua_getpositionalslot(L, cls, i) : i - positions;
            bool positional = i > positions && isPositionalSlot(cls, slot, positions);
            if (slot <= 0 || positional || lua_getfieldinfo(L, cls, slot) < 0)
                continue;

            int name = lua_gettop(L);
            if (!lua_isnil(L, skip) && listHolds(skip, name))
            {
                lua_settop(L, plan);
                continue;
            }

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
        if (lua_getfield(L, config, "tag") == LUA_TBOOLEAN && lua_toboolean(L, -1))
        {
            lua_pop(L, 1);
            lua_pushstring(L, lua_getclassname(L, cls));
        }
        if (!lua_isnil(L, -1) && !lua_isboolean(L, -1) && !lua_isstring(L, -1))
            return fail(member("config") + lua_getclassname(L, cls) + "' must give 'tag' as a string or true");
        lua_setfield(L, plan, "tag");

        lua_pushvalue(L, cls);
        lua_pushvalue(L, plan);
        lua_rawset(L, cache);
        lua_replace(L, cls);
        lua_settop(L, cls);
        return true;
    }

    bool isPositionalSlot(int cls, int slot, int positions)
    {
        for (int position = 1; position <= positions; position++)
        {
            if (lua_getpositionalslot(L, cls, position) == slot)
                return true;
        }
        return false;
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

    // Pushes the table the class at `cls` returns from `Json.config()`, or an empty one when it keeps the default
    bool pushConfig(int cls)
    {
        lua_getref(L, traitRef);
        lua_getqualified(L, cls, -1, "config");
        lua_remove(L, -2);
        if (lua_tocfunction(L, -1) == jsonDefaultConfig)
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

    bool fail(std::string message)
    {
        problem = std::move(message);
        return false;
    }
};

class JsonWriter;

// The native data of a `serialization.JsonWriter` object: the writer a class's `Json.serialize` writes into, or null once
// the encode that made it has ended
struct JsonWriterData
{
    JsonWriter* writer;
};

class JsonWriter
{
public:
    // Called from `Json.encode`: the caller's options table is at `optionsidx`, and the values the encode closure keeps
    // are its upvalues. They're held by reference, since a class's `Json.serialize` writes from frames of its own.
    JsonWriter(lua_State* L, JsonWriteOptions options, int optionsidx)
        : L(L)
        , options(options)
    {
        optionsRef = lua_ref(L, optionsidx);
        for (int i = 0; i < kUpvalues; i++)
            upvalueRefs[i] = lua_ref(L, lua_upvalueindex(i + 1));
        plans.emplace(L, upvalueRefs[JsonTrait], upvalueRefs[PlanCache]);
    }

    ~JsonWriter()
    {
        // a serialize function may have kept the writer object
        if (writerData)
            writerData->writer = nullptr;

        lua_unref(L, optionsRef);
        lua_unref(L, writerRef);
        for (int ref : upvalueRefs)
            lua_unref(L, ref);
    }

    JsonWriter(const JsonWriter&) = delete;
    JsonWriter& operator=(const JsonWriter&) = delete;

    std::string out;

    // Why the value couldn't be written, and where in it, written as the path from the top (`value.handler[2]`)
    std::string problem;
    std::string problemPath;

    // Writes the value at `idx`, an absolute index, or sets `problem` and returns false
    bool writeValue(int idx)
    {
        switch (lua_type(L, idx))
        {
        case LUA_TNIL:
        case LUA_TSYMNONE:
            out += "null";
            return true;
        case LUA_TBOOLEAN:
            out += lua_toboolean(L, idx) ? "true" : "false";
            return true;
        case LUA_TNUMBER:
            writeNumber(lua_tonumber(L, idx));
            return true;
        case LUA_TINTEGER:
        {
            char buffer[24];
            std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), lua_tointeger64(L, idx, nullptr));
            out.append(buffer, result.ptr);
            return true;
        }
        case LUA_TSTRING:
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, idx, &length);
            writeString(text, length);
            return true;
        }
        case LUA_TVECTOR:
            writeVector(lua_tovector(L, idx));
            return true;
        case LUA_TBUFFER:
        {
            size_t length = 0;
            const unsigned char* bytes = static_cast<const unsigned char*>(lua_tobuffer(L, idx, &length));
            writeBase64(bytes, length);
            return true;
        }
        case LUA_TTABLE:
            return writeTable(idx);
        default:
            return writeOther(idx);
        }
    }

    // Luwu Serialization (rfcs/serialization.md): the writes a class's `Json.serialize` makes through its writer object.
    // Each call writes exactly one value at its level, a map or an array holding several when it needs more.

    // Before a value: the separator and the check that a value may go here
    bool streamBeforeValue()
    {
        if (calls.empty())
            return fail("this writer only writes while a serialize function runs");

        Call& call = calls.back();
        if (stream.size() == call.frameBase)
        {
            if (call.wrote)
                return fail("a serialize function writes one value; open a map or an array to write several");
            call.wrote = true;
            return true;
        }

        StreamFrame& frame = stream.back();
        if (frame.object)
        {
            if (!frame.keyWritten)
                return fail("write a key before each value of a map");
            frame.keyWritten = false;
            return true;
        }

        if (!frame.first)
            out.push_back(',');
        frame.first = false;
        newline();
        return true;
    }

    bool streamValue(int idx)
    {
        return streamBeforeValue() && writeValue(idx);
    }

    bool streamOpen(bool object)
    {
        if (!streamBeforeValue())
            return false;
        if (open.size() + openBundles >= size_t(kJsonMaxDepth))
            return fail("tables nest too deeply to write");

        out.push_back(object ? '{' : '[');
        stream.push_back({object, true, false});
        // a placeholder, so the indentation counts the open map or array
        open.push_back(nullptr);
        return true;
    }

    bool streamKey(int idx)
    {
        bool inMap = !calls.empty() && stream.size() > calls.back().frameBase && stream.back().object;
        if (!inMap)
            return fail("only a map has keys; open one with map()");

        StreamFrame& frame = stream.back();
        if (frame.keyWritten)
            return fail("write the value of the last key before the next key");
        if (!frame.first)
            out.push_back(',');
        frame.first = false;
        frame.keyWritten = true;
        newline();
        return writeKey(idx);
    }

    bool streamClose()
    {
        if (calls.empty() || stream.size() == calls.back().frameBase)
            return fail("nothing is open to close");

        StreamFrame frame = stream.back();
        if (frame.keyWritten)
            return fail("the last key of the map has no value");

        closeWith(frame.object ? '}' : ']', !frame.first);
        stream.pop_back();
        open.pop_back();
        return true;
    }

    // Writes the fields of the object at `idx`, for `Json.serialize`'s default
    bool streamFields(int idx)
    {
        bool running = !calls.empty() && calls.back().object == lua_topointer(L, idx);
        return streamBeforeValue() && writeFields(idx, running);
    }

private:
    lua_State* L;
    JsonWriteOptions options;

    // `Json.encode`'s upvalues, in order: `collections.Vec`, `collections.VecDeque`, `Json`, the writer class, and a
    // table with weak keys holding each class's plan (pushPlan)
    static constexpr int kUpvalues = 5;
    enum Upvalue
    {
        VecClass,
        VecDequeClass,
        JsonTrait,
        WriterClass,
        PlanCache,
    };
    int upvalueRefs[kUpvalues] = {};
    int optionsRef = LUA_NOREF;
    std::optional<FieldPlans> plans;
    // The tables being written, outermost first, which a table can't contain. A map or array that a serialize function
    // opened is a null entry.
    std::vector<const void*> open;
    // How many bundles are being written, which count toward kJsonMaxDepth without indenting what's in them
    size_t openBundles = 0;

    // A map or array a serialize function opened
    struct StreamFrame
    {
        bool object;
        bool first;
        bool keyWritten;
    };

    // A class's `Json.serialize` that is running: where its maps and arrays start in `stream`, whether it wrote its
    // value, and the object it writes
    struct Call
    {
        size_t frameBase;
        bool wrote;
        const void* object;
    };

    std::vector<StreamFrame> stream;
    std::vector<Call> calls;

    // The writer object serialize functions get, once it's made
    int writerRef = LUA_NOREF;
    JsonWriterData* writerData = nullptr;

    // Pushes one of `Json.encode`'s upvalues
    void pushUpvalue(Upvalue upvalue)
    {
        lua_getref(L, upvalueRefs[upvalue]);
    }

    bool fail(std::string message)
    {
        problem = std::move(message);
        return false;
    }

    // How deep the value being written is: the open tables, maps and arrays, but not the objects whose serialize
    // functions are running, which write their own maps and arrays
    size_t indentLevel() const
    {
        return open.size() - calls.size();
    }

    void newline()
    {
        if (!options.pretty)
            return;
        out.push_back('\n');
        out.append(indentLevel() * 4, ' ');
    }

    void writeNumber(double value)
    {
        if (!isfinite(value))
        {
            out += "null";
            return;
        }

        char buffer[32];
        // the range check runs first: converting a double past int64_t's range is undefined behavior
        bool exact = fabs(value) < 9007199254740992.0 && value == double(int64_t(value)) && !(value == 0.0 && signbit(value));
        std::to_chars_result result = exact ? std::to_chars(buffer, buffer + sizeof(buffer), int64_t(value))
                                            : std::to_chars(buffer, buffer + sizeof(buffer), value);
        out.append(buffer, result.ptr);
    }

    void writeVector(const float* v)
    {
        out.push_back('[');
        for (int i = 0; i < LUA_VECTOR_SIZE; i++)
        {
            if (i > 0)
                out += options.pretty ? ", " : ",";
            writeNumber(double(v[i]));
        }
        out.push_back(']');
    }

    void writeString(const char* text, size_t length)
    {
        out.push_back('"');
        size_t start = 0;
        for (size_t i = 0; i < length; i++)
        {
            char escape = kEscapes.escapes[(unsigned char)text[i]];
            if (escape == 0)
                continue;

            out.append(text + start, i - start);
            start = i + 1;
            out.push_back('\\');
            if (escape == 'u')
            {
                static const char hex[] = "0123456789abcdef";
                unsigned char c = (unsigned char)text[i];
                out += "u00";
                out.push_back(hex[c >> 4]);
                out.push_back(hex[c & 15]);
            }
            else
            {
                out.push_back(escape);
            }
        }
        out.append(text + start, length - start);
        out.push_back('"');
    }

    void writeBase64(const unsigned char* bytes, size_t length)
    {
        out.push_back('"');
        size_t i = 0;
        for (; i + 3 <= length; i += 3)
        {
            uint32_t chunk = (uint32_t(bytes[i]) << 16) | (uint32_t(bytes[i + 1]) << 8) | bytes[i + 2];
            out.push_back(kBase64[(chunk >> 18) & 63]);
            out.push_back(kBase64[(chunk >> 12) & 63]);
            out.push_back(kBase64[(chunk >> 6) & 63]);
            out.push_back(kBase64[chunk & 63]);
        }
        if (i < length)
        {
            uint32_t chunk = uint32_t(bytes[i]) << 16;
            if (i + 1 < length)
                chunk |= uint32_t(bytes[i + 1]) << 8;
            out.push_back(kBase64[(chunk >> 18) & 63]);
            out.push_back(kBase64[(chunk >> 12) & 63]);
            out.push_back(i + 1 < length ? kBase64[(chunk >> 6) & 63] : '=');
            out.push_back('=');
        }
        out.push_back('"');
    }

    // An object, userdata or anything else that isn't data: written as its `__tostring` when it has one
    bool writeOther(int idx)
    {
        // room for the class lookups below: a bundle's values were pushed right up to the frame's limit
        if (!lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int type = lua_type(L, idx);
        if (type == LUA_TOBJECT && lua_isopaque(L, idx))
            return fail(std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as JSON: it's opaque");
        if (isSequence(idx))
            return writeSequence(idx);
        if (type == LUA_TOBJECT && implementsJson(idx))
            return writeSerialized(idx);
        int base = lua_gettop(L);
        int bundled = type == LUA_TOBJECT ? lua_unpackbundle(L, idx) : -1;
        if (bundled >= 0)
            return writeBundle(base, bundled);

        bool printable = (type == LUA_TOBJECT || type == LUA_TUSERDATA) && luaL_getmetafield(L, idx, "__tostring");
        if (!printable)
        {
            if (type == LUA_TOBJECT)
                return fail(
                    std::string("can't write an object of class '") + lua_getclassname(L, idx) +
                    "' as JSON; implement serialization." + plans->formatName + " or give the class a __tostring"
                );
            return fail(std::string("can't write a ") + lua_typename(L, type) + " as JSON");
        }

        lua_pop(L, 1);
        size_t length = 0;
        const char* text = luaL_tolstring(L, idx, &length);
        writeString(text, length);
        lua_pop(L, 1);
        return true;
    }

    // Whether the object at `idx` implements `Json`
    bool implementsJson(int idx)
    {
        pushUpvalue(JsonTrait);
        bool implements = lua_istrait(L, -1) && lua_classimplements(L, idx, -1);
        lua_pop(L, 1);
        return implements;
    }

    // Writes the object at `idx`, whose class implements `Json`, through its `Json.serialize`. The default writes the
    // fields directly; a class's own version gets the writer object.
    bool writeSerialized(int idx)
    {
        pushUpvalue(JsonTrait);
        lua_getqualified(L, idx, -1, "serialize");
        lua_remove(L, -2);
        if (lua_tocfunction(L, -1) == jsonSerializeFields)
        {
            lua_pop(L, 1);
            return writeFields(idx);
        }

        const void* object = lua_topointer(L, idx);
        if (std::find(open.begin(), open.end(), object) != open.end())
            return fail("an object can't contain itself");
        if (!lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int fn = lua_gettop(L);
        pushWriterObject();
        open.push_back(object);
        calls.push_back({stream.size(), false, object});

        lua_pushvalue(L, fn);
        lua_pushvalue(L, idx);
        lua_getref(L, optionsRef);
        lua_getref(L, writerRef);
        lua_call(L, 3, 0);
        lua_settop(L, fn - 1);

        Call call = calls.back();
        calls.pop_back();
        open.pop_back();

        const char* name = lua_getclassname(L, idx);
        if (stream.size() != call.frameBase)
            return fail(plans->member("serialize") + name + "' left a map or an array open; close it with close()");
        if (!call.wrote)
            return fail(plans->member("serialize") + name + "' wrote nothing; write its value with value()");
        return true;
    }

    // Makes the writer object serialize functions get, once per encode
    void pushWriterObject()
    {
        if (writerRef != LUA_NOREF)
            return;

        pushUpvalue(WriterClass);
        lua_newobject(L, -1);
        writerData = static_cast<JsonWriterData*>(lua_tonativeobject(L, -1));
        writerData->writer = this;
        writerRef = lua_ref(L, -1);
        lua_pop(L, 1);
    }

    // Writes the object at `idx` as a JSON object of its named fields, in the order of their slots: the default for a
    // class that implements `Json`. Implementing it lets JSON hold the private fields too.
    // `selfSerializing` is set when the object's own serialize function asked for its fields, so it's already in `open`.
    bool writeFields(int idx, bool selfSerializing = false)
    {
        // `obj:Json:serialize(...)` reaches here without writeOther, which refuses opaque objects
        if (lua_isopaque(L, idx))
            return fail(std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as JSON: it's opaque");

        const void* object = lua_topointer(L, idx);
        if (!selfSerializing && std::find(open.begin(), open.end(), object) != open.end())
            return fail("an object can't contain itself");
        if (open.size() + openBundles >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int top = lua_gettop(L);
        if (!plans->pushPlan(idx))
            return fail(plans->problem);
        int plan = lua_gettop(L);
        int entries = lua_objlen(L, plan) / 2;

        // A class with a tag is written as `{ "$tag": tag, "fields": { ... } }`, which decoding recognizes it by
        bool tagged = lua_rawgetfield(L, plan, "tag") == LUA_TSTRING;
        if (tagged)
        {
            size_t length = 0;
            const char* tag = lua_tolstring(L, -1, &length);
            open.push_back(nullptr);
            out.push_back('{');
            newline();
            writeString("$tag", 4);
            out += options.pretty ? ": " : ":";
            writeString(tag, length);
            out.push_back(',');
            newline();
            writeString("fields", 6);
            out += options.pretty ? ": " : ":";
        }
        lua_settop(L, plan);

        open.push_back(object);
        out.push_back('{');
        for (int i = 0; i < entries; i++)
        {
            lua_rawgeti(L, plan, 2 * i + 1);
            int slot = int(lua_tonumber(L, -1));
            lua_rawgeti(L, plan, 2 * i + 2);
            int key = lua_gettop(L);
            lua_getfieldslot(L, idx, slot);
            bool written = writeEntry(key, key + 1, i == 0);
            lua_settop(L, plan);
            if (!written)
            {
                open.pop_back();
                lua_settop(L, top);
                return false;
            }
        }
        closeWith('}', entries > 0);
        open.pop_back();
        if (tagged)
        {
            closeWith('}', true);
            open.pop_back();
        }
        lua_settop(L, top);
        return true;
    }

    // Writes a bundle's `count` values, which lua_unpackbundle pushed above `base`, as an array on one line
    bool writeBundle(int base, int count)
    {
        if (open.size() + openBundles >= size_t(kJsonMaxDepth))
        {
            lua_settop(L, base);
            return fail("tables nest too deeply to write");
        }

        openBundles++;
        out.push_back('[');
        for (int i = 1; i <= count; i++)
        {
            if (i > 1)
                out += options.pretty ? ", " : ",";
            if (!writeValue(base + i))
            {
                problemPath = "[" + std::to_string(i) + "]" + problemPath;
                lua_settop(L, base);
                openBundles--;
                return false;
            }
        }
        out.push_back(']');
        lua_settop(L, base);
        openBundles--;
        return true;
    }

    // Whether the object at `idx` is a `collections.Vec` or `collections.VecDeque`
    bool isSequence(int idx)
    {
        for (Upvalue upvalue : {VecClass, VecDequeClass})
        {
            pushUpvalue(upvalue);
            bool sequence = !lua_isnil(L, -1) && lua_classis(L, idx, -1);
            lua_pop(L, 1);
            if (sequence)
                return true;
        }
        return false;
    }

    // Writes the `Vec` or `VecDeque` at `idx` as an array of its items, read through its `__len` and `at`
    bool writeSequence(int idx)
    {
        const void* sequence = lua_topointer(L, idx);
        if (std::find(open.begin(), open.end(), sequence) != open.end())
            return fail("a Vec can't contain itself");
        if (open.size() + openBundles >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        luaL_callmeta(L, idx, "__len");
        int length = int(lua_tonumber(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, idx, "at");
        int at = lua_gettop(L);

        open.push_back(sequence);
        out.push_back('[');
        for (int i = 1; i <= length; i++)
        {
            if (i > 1)
                out.push_back(',');
            newline();

            lua_pushvalue(L, at);
            lua_pushvalue(L, idx);
            lua_pushinteger(L, i);
            lua_call(L, 2, 1);
            bool written = writeValue(lua_gettop(L));
            lua_pop(L, 1);
            if (!written)
            {
                open.pop_back();
                lua_settop(L, at - 1);
                problemPath = "[" + std::to_string(i) + "]" + problemPath;
                return false;
            }
        }
        closeWith(']', length > 0);
        open.pop_back();
        lua_settop(L, at - 1);
        return true;
    }

    // Whether the table at `idx` is written as an array, and its length when it is: a table whose keys are exactly 1 to
    // its length, or an empty one whose metatable says it's an array
    bool isArray(int idx, int& length)
    {
        length = lua_objlen(L, idx);
        if (length == 0)
        {
            int top = lua_gettop(L);
            bool marked = false;
            if (lua_getmetatable(L, idx))
            {
                lua_rawgetfield(L, -1, kArrayField);
                marked = lua_toboolean(L, -1);
            }
            lua_settop(L, top);
            return marked && isEmpty(idx);
        }

        int count = 0;
        for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
        {
            bool item = lua_type(L, -2) == LUA_TNUMBER && lua_tonumber(L, -2) >= 1 && lua_tonumber(L, -2) <= length &&
                        lua_tonumber(L, -2) == double(int(lua_tonumber(L, -2)));
            lua_pop(L, 2);
            if (!item)
                return false;
            count++;
        }
        return count == length;
    }

    bool isEmpty(int idx)
    {
        int iter = lua_rawiter(L, idx, 0);
        if (iter >= 0)
            lua_pop(L, 2);
        return iter < 0;
    }

    bool writeTable(int idx)
    {
        const void* table = lua_topointer(L, idx);
        if (std::find(open.begin(), open.end(), table) != open.end())
            return fail("a table can't contain itself");
        if (open.size() + openBundles >= size_t(kJsonMaxDepth))
            return fail("tables nest too deeply to write");
        if (!lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int top = lua_gettop(L);
        int length = 0;
        bool array = isArray(idx, length);
        lua_settop(L, top);

        open.push_back(table);
        bool written = array ? writeArray(idx, length) : writeObject(idx);
        open.pop_back();
        return written;
    }

    bool writeArray(int idx, int length)
    {
        out.push_back('[');
        for (int i = 1; i <= length; i++)
        {
            if (i > 1)
                out.push_back(',');
            newline();

            lua_rawgeti(L, idx, i);
            bool written = writeValue(lua_gettop(L));
            lua_pop(L, 1);
            if (!written)
            {
                problemPath = "[" + std::to_string(i) + "]" + problemPath;
                return false;
            }
        }

        closeWith(']', length > 0);
        return true;
    }

    void closeWith(char bracket, bool hadItems)
    {
        if (hadItems && options.pretty)
        {
            out.push_back('\n');
            out.append((indentLevel() - 1) * 4, ' ');
        }
        out.push_back(bracket);
    }

    // Writes the key at `idx` with its colon, or fails for a key JSON can't hold
    bool writeKey(int idx)
    {
        int type = lua_type(L, idx);
        if (type == LUA_TSTRING)
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, idx, &length);
            writeString(text, length);
        }
        else if (type == LUA_TNUMBER)
        {
            out.push_back('"');
            writeNumber(lua_tonumber(L, idx));
            out.push_back('"');
        }
        else
        {
            return fail(std::string("JSON keys are strings, so a ") + lua_typename(L, type) + " key can't be written");
        }

        out += options.pretty ? ": " : ":";
        return true;
    }

    // `.key` or `["key"]` for an error's path
    std::string describeKey(int idx)
    {
        if (lua_type(L, idx) == LUA_TSTRING)
            return std::string(".") + lua_tostring(L, idx);
        if (lua_type(L, idx) == LUA_TNUMBER)
            return "[" + std::string(luaL_tolstring(L, idx, nullptr)) + "]";
        return "[" + std::string(lua_typename(L, lua_type(L, idx))) + "]";
    }

    bool writeEntry(int keyidx, int valueidx, bool first)
    {
        if (!first)
            out.push_back(',');
        newline();

        if (!writeKey(keyidx) || !writeValue(valueidx))
        {
            int top = lua_gettop(L);
            problemPath = describeKey(keyidx) + problemPath;
            lua_settop(L, top);
            return false;
        }
        return true;
    }

    bool writeObject(int idx)
    {
        out.push_back('{');
        bool first = true;

        if (options.sorted)
        {
            if (!writeSortedEntries(idx, first))
                return false;
        }
        else
        {
            for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
            {
                int top = lua_gettop(L);
                bool written = writeEntry(top - 1, top, first);
                lua_settop(L, top - 2);
                if (!written)
                    return false;
                first = false;
            }
        }

        closeWith('}', !first);
        return true;
    }

    // The entries of the table at `idx` in the order of their keys as JSON writes them
    bool writeSortedEntries(int idx, bool& first)
    {
        struct Key
        {
            std::string text;
            int position;
        };

        std::vector<Key> keys;
        lua_newtable(L);
        int keytable = lua_gettop(L);
        for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
        {
            lua_pop(L, 1);
            int position = int(keys.size()) + 1;
            size_t length = 0;
            const char* text = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;
            keys.push_back({text ? std::string(text, length) : std::string(), position});
            lua_rawseti(L, keytable, position);
        }

        std::stable_sort(
            keys.begin(),
            keys.end(),
            [](const Key& a, const Key& b)
            {
                return a.text < b.text;
            }
        );

        for (const Key& key : keys)
        {
            lua_rawgeti(L, keytable, key.position);
            lua_pushvalue(L, -1);
            lua_rawget(L, idx);
            int top = lua_gettop(L);
            bool written = writeEntry(top - 1, top, first);
            lua_settop(L, keytable);
            if (!written)
                return false;
            first = false;
        }

        lua_settop(L, keytable - 1);
        return true;
    }
};

static bool optionalFlag(lua_State* L, int options, const char* name)
{
    lua_getfield(L, options, name);
    bool set = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return set;
}

// The writer of the `serialization.JsonWriter` at `idx`, or raises once its encode has ended
static JsonWriter* checkWriter(lua_State* L, int idx = 1)
{
    JsonWriterData* data = static_cast<JsonWriterData*>(luaL_checknativeobject(L, idx, kNamespace, "JsonWriter"));
    if (!data->writer)
        luaL_error(L, "this writer is finished; a serialize function can only write while it runs");
    return data->writer;
}

// Raises the problem `writer` stopped on
static l_noret raiseProblem(lua_State* L, JsonWriter* writer)
{
    if (writer->problemPath.empty())
        lua_pushstring(L, writer->problem.c_str());
    else
        lua_pushfstring(L, "%s (at value%s)", writer->problem.c_str(), writer->problemPath.c_str());
    writer->problem.clear();
    writer->problemPath.clear();
    lua_error(L);
}

static int writerValue(lua_State* L)
{
    JsonWriter* writer = checkWriter(L);
    luaL_checkany(L, 2);
    if (!writer->streamValue(2))
        raiseProblem(L, writer);
    return 0;
}

static int writerMap(lua_State* L)
{
    JsonWriter* writer = checkWriter(L);
    if (!writer->streamOpen(true))
        raiseProblem(L, writer);
    return 0;
}

static int writerArray(lua_State* L)
{
    JsonWriter* writer = checkWriter(L);
    if (!writer->streamOpen(false))
        raiseProblem(L, writer);
    return 0;
}

static int writerKey(lua_State* L)
{
    JsonWriter* writer = checkWriter(L);
    luaL_checkany(L, 2);
    if (!writer->streamKey(2))
        raiseProblem(L, writer);
    return 0;
}

static int writerEntry(lua_State* L)
{
    JsonWriter* writer = checkWriter(L);
    luaL_checkany(L, 2);
    if (!writer->streamKey(2) || !writer->streamValue(3))
        raiseProblem(L, writer);
    return 0;
}

static int writerClose(lua_State* L)
{
    JsonWriter* writer = checkWriter(L);
    if (!writer->streamClose())
        raiseProblem(L, writer);
    return 0;
}

} // namespace

namespace
{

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
static void pushBoxedTrait(lua_State* L, int box)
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
    bool hasDetect = false;
    bool hasDeserialize = false;
    std::vector<std::string> keys;
    std::vector<int> slots;
    std::vector<std::string> positionalKeys;
};

// Whether the class at `cls` has its own version of the format trait at `trait`'s scoped member `name`, rather than the
// trait's default `fallback`
static bool hasOwnMember(lua_State* L, int cls, int trait, const char* name, lua_CFunction fallback)
{
    lua_getqualified(L, cls, trait, name);
    bool own = lua_tocfunction(L, -1) != fallback;
    lua_pop(L, 1);
    return own;
}

// The candidate for the class at `cls`, whose plan is at `plan`, for the format trait at `trait`. It holds references the
// caller frees.
static DecodeCandidate makeCandidate(lua_State* L, int cls, int plan, int trait)
{
    DecodeCandidate candidate;
    candidate.classRef = lua_ref(L, cls);
    candidate.planRef = lua_ref(L, plan);

    if (lua_rawgetfield(L, plan, "tag") == LUA_TSTRING)
        candidate.tag = lua_tostring(L, -1);
    lua_pop(L, 1);

    candidate.hasDetect = hasOwnMember(L, cls, trait, "detect", jsonDefaultDetect);
    candidate.hasDeserialize = hasOwnMember(L, cls, trait, "deserialize", jsonDeserializeFields);

    int entries = lua_objlen(L, plan) / 2;
    for (int i = 0; i < entries; i++)
    {
        lua_rawgeti(L, plan, 2 * i + 1);
        candidate.slots.push_back(int(lua_tonumber(L, -1)));
        lua_rawgeti(L, plan, 2 * i + 2);
        candidate.keys.push_back(lua_tostring(L, -1));
        lua_pop(L, 2);
    }

    int positions = lua_getpositionalcount(L, cls);
    for (int position = 1; position <= positions; position++)
    {
        int slot = lua_getpositionalslot(L, cls, position);
        auto found = std::find(candidate.slots.begin(), candidate.slots.end(), slot);
        bool written = found != candidate.slots.end();
        candidate.positionalKeys.push_back(written ? candidate.keys[found - candidate.slots.begin()] : std::string());
    }

    return candidate;
}

static void releaseCandidate(lua_State* L, const DecodeCandidate& candidate)
{
    lua_unref(L, candidate.classRef);
    lua_unref(L, candidate.planRef);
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
static void buildObject(lua_State* L, const DecodeCandidate& candidate, int map)
{
    lua_getref(L, candidate.classRef);
    int cls = lua_gettop(L);

    if (lua_getpositionalcount(L, cls) >= 0)
    {
        for (const std::string& key : candidate.positionalKeys)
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
            bool positional = std::find(candidate.positionalKeys.begin(), candidate.positionalKeys.end(), candidate.keys[i]) !=
                              candidate.positionalKeys.end();
            if (positional)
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
static CursorData* checkCursor(lua_State* L, int idx = 1)
{
    CursorData* data = static_cast<CursorData*>(luaL_checknativeobject(L, idx, kNamespace, "Cursor"));
    if (!data->live)
        luaL_error(L, "this cursor is finished; a detect or deserialize function can only read while its decode runs");
    return data;
}

// Raises `Error.CannotBeParsed(nil, message)` for the value the cursor at 1 is at, with its line and column
static l_noret raiseAtCursor(lua_State* L, CursorData* data, const std::string& message)
{
    int line = 1;
    const char* lineStart = data->text;
    for (const char* c = data->text; data->at && c < data->at; c++)
    {
        if (*c == '\n')
        {
            line++;
            lineStart = c + 1;
        }
    }
    int column = data->at ? int(data->at - lineStart) + 1 : 1;

    lua_getfieldslot(L, 1, CursorError);
    if (lua_isnil(L, -1))
    {
        lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
        lua_error(L);
    }
    lua_pushnil(L);
    lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
    lua_call(L, 2, 1);
    lua_error(L);
}

// What `input:kind()` says about the value at `idx`
static const char* cursorKindOf(lua_State* L, int idx)
{
    switch (lua_type(L, idx))
    {
    case LUA_TNIL:
    case LUA_TSYMNONE:
        return "null";
    case LUA_TBOOLEAN:
        return "boolean";
    case LUA_TNUMBER:
        return "number";
    case LUA_TSTRING:
        return "string";
    case LUA_TOBJECT:
        return "object";
    case LUA_TTABLE:
    {
        if (lua_objlen(L, idx) > 0)
            return "array";
        bool marked = false;
        if (lua_getmetatable(L, idx))
        {
            lua_rawgetfield(L, -1, kArrayField);
            marked = lua_toboolean(L, -1);
            lua_pop(L, 2);
        }
        return marked ? "array" : "map";
    }
    default:
        return lua_typename(L, lua_type(L, idx));
    }
}

static int cursorKind(lua_State* L)
{
    checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    lua_pushstring(L, cursorKindOf(L, -1));
    return 1;
}

static int cursorValue(lua_State* L)
{
    checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    return 1;
}

// Pushes the current value when it's of `type`, or raises
static void pushCurrentOf(lua_State* L, int type, const char* kind)
{
    CursorData* data = checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    if (lua_type(L, -1) != type)
        raiseAtCursor(L, data, std::string("expected a ") + kind + ", got a " + cursorKindOf(L, -1));
}

static int cursorString(lua_State* L)
{
    pushCurrentOf(L, LUA_TSTRING, "string");
    return 1;
}

static int cursorNumber(lua_State* L)
{
    pushCurrentOf(L, LUA_TNUMBER, "number");
    return 1;
}

static int cursorBoolean(lua_State* L)
{
    pushCurrentOf(L, LUA_TBOOLEAN, "boolean");
    return 1;
}

// The iterator `input:map()` and `input:array()` give: upvalue 1 is the cursor, 2 the table, 3 where the iteration is, and
// 4 whether it iterates an array. Each step makes the entry's value the cursor's current value, and the end makes it the
// table again.
static int cursorStep(lua_State* L)
{
    int cursor = lua_upvalueindex(1);
    int table = lua_upvalueindex(2);
    int iter = int(lua_tonumber(L, lua_upvalueindex(3)));
    bool array = lua_toboolean(L, lua_upvalueindex(4));

    if (array)
    {
        iter++;
        if (iter > lua_objlen(L, table))
        {
            lua_pushvalue(L, table);
            lua_setfieldslot(L, cursor, CursorCurrent);
            return 0;
        }
        lua_pushnumber(L, iter);
        lua_replace(L, lua_upvalueindex(3));
        lua_rawgeti(L, table, iter);
        lua_setfieldslot(L, cursor, CursorCurrent);
        lua_pushnumber(L, iter);
        return 1;
    }

    iter = lua_rawiter(L, table, iter);
    if (iter < 0)
    {
        lua_pushvalue(L, table);
        lua_setfieldslot(L, cursor, CursorCurrent);
        return 0;
    }
    lua_pushnumber(L, iter);
    lua_replace(L, lua_upvalueindex(3));
    lua_setfieldslot(L, cursor, CursorCurrent);
    return 1;
}

// `input:map()` and `input:array()`
static int cursorIterate(lua_State* L, bool array)
{
    CursorData* data = checkCursor(L);
    lua_getfieldslot(L, 1, CursorCurrent);
    int current = lua_gettop(L);
    bool fits = lua_istable(L, current) && (strcmp(cursorKindOf(L, current), array ? "array" : "map") == 0 || lua_objlen(L, current) == 0);
    if (!fits)
        raiseAtCursor(L, data, std::string("expected ") + (array ? "an array" : "a map") + ", got a " + cursorKindOf(L, current));

    lua_pushvalue(L, 1);
    lua_pushvalue(L, current);
    lua_pushnumber(L, 0);
    lua_pushboolean(L, array);
    lua_pushcclosure(L, cursorStep, array ? "array" : "map", 4);
    return 1;
}

static int cursorMap(lua_State* L)
{
    return cursorIterate(L, false);
}

static int cursorArray(lua_State* L)
{
    return cursorIterate(L, true);
}

// `input:object(Cls)`: the current value as a `Cls`, which it is already when the decode recognized it
static int cursorObject(lua_State* L)
{
    CursorData* data = checkCursor(L);
    luaL_checktype(L, 2, LUA_TCLASS);
    lua_settop(L, 2);
    lua_getfieldslot(L, 1, CursorCurrent);
    if (lua_classis(L, 3, 2))
        return 1;

    // `Cls:Format:deserialize(options, input)`, with the cursor at the same value, which may be any kind: the default
    // takes a map, and a class's own version may read a string or an array
    lua_getfieldslot(L, 1, CursorFormat);
    lua_getqualified(L, 2, -1, "deserialize");
    lua_pushvalue(L, 2);
    lua_getfieldslot(L, 1, CursorOptions);
    lua_pushvalue(L, 1);
    lua_call(L, 3, 1);
    if (!lua_classis(L, -1, 2))
        raiseAtCursor(L, data, std::string("deserialize of '") + lua_getclassname(L, 2) + "' must return a " + lua_getclassname(L, 2));
    return 1;
}

static int cursorFail(lua_State* L)
{
    CursorData* data = checkCursor(L);
    raiseAtCursor(L, data, luaL_checkstring(L, 2));
}

// Luwu Serialization (rfcs/serialization.md): the classes `options.classes` gives a decode, which recognize their objects
// among the maps it reads by a tag, their `detect` or their fields, in that order (SERIALIZATION.CLAUDE.md has the rules).
// Classes with their own `deserialize` read through a `serialization.Cursor`.
class ClassRecognizer
{
public:
    // `optionsidx` holds the decode's options, `cursorclassidx` the cursor class, and `errorvariantidx` the error a cursor's
    // failures raise. `text` is the text the decode reads.
    ClassRecognizer(lua_State* L, FieldPlans& plans, int traitRef, int optionsidx, int cursorclassidx, int errorvariantidx, const char* text)
        : L(L)
        , plans(plans)
        , traitRef(traitRef)
        , text(text)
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
            bool valid = lua_isclass(L, cls) && !lua_istrait(L, cls);
            if (!valid)
                return fail("options.classes holds a " + std::string(lua_typename(L, lua_type(L, cls))) + " where a class goes");
            if (!add(cls))
                return false;
            lua_settop(L, cls - 1);
        }
        return true;
    }

    // Adds the class at `cls`
    bool add(int cls)
    {
        if (!plans.pushPlan(cls))
            return fail(plans.problem);
        lua_getref(L, traitRef);
        candidates.push_back(makeCandidate(L, cls, cls + 1, cls + 2));
        lua_settop(L, cls);
        return true;
    }

    bool empty() const
    {
        return candidates.empty();
    }

    // Replaces the table at `idx`, which starts at `start` in the text, with an object when one of the classes
    // recognizes it
    bool recognize(int idx, const char* start)
    {
        if (!lua_checkstack(L, kRecognizeSlots))
            return fail("the text nests too deeply to read");

        int top = lua_gettop(L);
        bool tagged = lua_rawgetfield(L, idx, "$tag") == LUA_TSTRING && lua_rawgetfield(L, idx, "fields") == LUA_TTABLE &&
                      entryCount(idx) == 2;
        if (tagged)
        {
            const char* tag = lua_tostring(L, top + 1);
            for (const DecodeCandidate& candidate : candidates)
            {
                if (candidate.tag == tag)
                    return buildInto(candidate, top + 2, idx, top, start);
            }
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
    int optionsRef = LUA_NOREF;
    int cursorClassRef = LUA_NOREF;
    int errorRef = LUA_NOREF;
    int cursorRef = LUA_NOREF;
    CursorData* cursorData = nullptr;
    std::vector<DecodeCandidate> candidates;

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

        for (const std::string& key : candidate.positionalKeys)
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

static bool recognizeObject(ClassRecognizer& recognizer, int idx, const char* start, const char*& problem)
{
    if (recognizer.recognize(idx, start))
        return true;
    problem = recognizer.problem.c_str();
    return false;
}

// The upvalues `Json.decode` and `Cls:Json:decode` share (pushJsonFormat)
enum DecodeUpvalue
{
    DecodeArrayMeta = 1,
    DecodeParseError,
    DecodeStrict,
    DecodeTraitBox,
    DecodePlans,
    DecodeCursorClass,
};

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
        FieldPlans plans(L, refs.trait, refs.cache);
        ClassRecognizer recognizer(L, plans, refs.trait, 2, lua_upvalueindex(DecodeCursorClass), lua_upvalueindex(DecodeParseError), text);
        bool loaded = (classes == 0 || recognizer.load(classes)) && (rootcls == 0 || recognizer.add(rootcls));
        if (!loaded)
        {
            lua_pushstring(L, recognizer.problem.c_str());
            lua_error(L);
        }
        int base = lua_gettop(L);

        LuaValueBuilder builder(L, lua_upvalueindex(DecodeArrayMeta), recognizer.empty() ? nullptr : &recognizer);
        bool strict = lua_toboolean(L, lua_upvalueindex(DecodeStrict));
        JsoncReader<LuaValueBuilder> reader(builder, text, size, strict);
        builder.track(&reader);
        if (reader.read())
        {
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

int jsonDefaultConfig(lua_State* L)
{
    lua_newtable(L);
    return 1;
}

int jsonDefaultDetect(lua_State* L)
{
    lua_pushboolean(L, 0);
    return 1;
}

int jsonDeserializeFields(lua_State* L)
{
    // (Self, options, input)
    luaL_checktype(L, 1, LUA_TCLASS);
    CursorData* data = checkCursor(L, 3);
    lua_getfieldslot(L, 3, CursorCurrent);
    int value = lua_gettop(L);
    if (!lua_istable(L, value))
    {
        // raiseAtCursor reads the cursor at 1
        std::string message = std::string("expected a map for ") + lua_getclassname(L, 1) + ", got a " + cursorKindOf(L, value);
        lua_pushvalue(L, 3);
        lua_replace(L, 1);
        raiseAtCursor(L, data, message);
    }

    lua_getfieldslot(L, 3, CursorFormat);
    DecodeRefs refs{L, lua_ref(L, -1), lua_ref(L, lua_upvalueindex(1))};
    lua_pop(L, 1);
    FieldPlans plans(L, refs.trait, refs.cache);
    if (!plans.pushPlan(1))
    {
        lua_pushstring(L, plans.problem.c_str());
        lua_error(L);
    }

    int plan = lua_gettop(L);
    lua_getref(L, refs.trait);
    DecodeCandidate candidate = makeCandidate(L, 1, plan, plan + 1);
    CandidateGuard guard{L, candidate};
    buildObject(L, candidate, value);
    return 1;
}

void pushCursorClass(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"current", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"options", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"format", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"error", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"kind", LUA_CLASSMEMBER_METHOD},
        {"value", LUA_CLASSMEMBER_METHOD},
        {"string", LUA_CLASSMEMBER_METHOD},
        {"number", LUA_CLASSMEMBER_METHOD},
        {"boolean", LUA_CLASSMEMBER_METHOD},
        {"map", LUA_CLASSMEMBER_METHOD},
        {"array", LUA_CLASSMEMBER_METHOD},
        {"object", LUA_CLASSMEMBER_METHOD},
        {"fail", LUA_CLASSMEMBER_METHOD},
    };

    lua_pushcfunction(L, cursorKind, "kind");
    lua_pushcfunction(L, cursorValue, "value");
    lua_pushcfunction(L, cursorString, "string");
    lua_pushcfunction(L, cursorNumber, "number");
    lua_pushcfunction(L, cursorBoolean, "boolean");
    lua_pushcfunction(L, cursorMap, "map");
    lua_pushcfunction(L, cursorArray, "array");
    lua_pushcfunction(L, cursorObject, "object");
    lua_pushcfunction(L, cursorFail, "fail");
    lua_newclass(L, kNamespace, "Cursor", members, int(sizeof(members) / sizeof(members[0])), sizeof(CursorData));
}

int jsonSerializeFields(lua_State* L)
{
    // (self, options, out)
    luaL_checktype(L, 1, LUA_TOBJECT);
    JsonWriter* writer = checkWriter(L, 3);
    if (!writer->streamFields(1))
        raiseProblem(L, writer);
    return 0;
}

void pushJsonWriterClass(lua_State* L, int writertrait)
{
    const lua_ClassMember members[] = {
        {"value", LUA_CLASSMEMBER_METHOD},
        {"map", LUA_CLASSMEMBER_METHOD},
        {"array", LUA_CLASSMEMBER_METHOD},
        {"key", LUA_CLASSMEMBER_METHOD},
        {"entry", LUA_CLASSMEMBER_METHOD},
        {"close", LUA_CLASSMEMBER_METHOD},
    };

    lua_pushcfunction(L, writerValue, "value");
    lua_pushcfunction(L, writerMap, "map");
    lua_pushcfunction(L, writerArray, "array");
    lua_pushcfunction(L, writerKey, "key");
    lua_pushcfunction(L, writerEntry, "entry");
    lua_pushcfunction(L, writerClose, "close");
    lua_newclass(L, kNamespace, "JsonWriter", members, int(sizeof(members) / sizeof(members[0])), sizeof(JsonWriterData));

    lua_pushvalue(L, writertrait);
    lua_implementtraits(L, -2, 1);
}

int jsonEncode(lua_State* L)
{
    luaL_checkany(L, 1);
    JsonWriteOptions options;
    if (lua_isnoneornil(L, 2))
    {
        lua_settop(L, 1);
        lua_newtable(L);
    }
    else
    {
        luaL_checktype(L, 2, LUA_TTABLE);
        options.pretty = optionalFlag(L, 2, "pretty");
        options.sorted = optionalFlag(L, 2, "sorted");
    }
    lua_settop(L, 2);

    {
        JsonWriter writer(L, options, 2);
        if (writer.writeValue(1))
        {
            lua_pushlstring(L, writer.out.data(), writer.out.size());
            return 1;
        }

        if (writer.problemPath.empty())
            lua_pushstring(L, writer.problem.c_str());
        else
            lua_pushfstring(L, "%s (at value%s)", writer.problem.c_str(), writer.problemPath.c_str());
    }

    lua_error(L);
}

} // namespace Serialization
} // namespace Luau
