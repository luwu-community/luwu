// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "LuwonFormat.h"

#include "Codec.h"
#include "TreeWriter.h"

#include "Luau/Common.h"
#include "Luau/Lexer.h"
#include "Luau/Luwon.h"
#include "Luau/LuwonSyntax.h"

#include "luwon.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

LUAU_FASTFLAG(LuwuNonePrimitive)

// Luwu Serialization (rfcs/serialization.md): `serialization.Luwon`, Luwu's data notation as a format. Decoding reads a
// data file into its value tree without running it (Config/src/Luwon.cpp), then pushes the tree onto the stack, building
// classes inside out through the same recognizer as JSON. Encoding writes through TreeWriter, except for tables that carry
// comments or were decoded from a text, which go through the notation's own writer and editor so the comments, consts and
// layout stay.
//
// A table that has comments carries them in a metatable that has no metamethods, so the table behaves like any other:
//
//     {
//         __luwon = true,
//         fields = { [key] = { above = { string }, after = string? } },   -- positional items under their index
//         source = string,       -- only on the table a file returns: the file's text
//     }

namespace Luau
{
namespace Serialization
{

// The registry key of `serialization.Tagged`, which `luwon_load` builds unknown calls with
static const char* const kTaggedClassKey = "serialization_tagged";

// The field of a metatable that holds a table's comments
static const char* const kLuwonField = "__luwon";

namespace
{

// The text a value tree was read from, for the positions errors and recognizers report
struct LuwonText
{
    std::string_view source;
    std::vector<size_t> lineOffsets;

    const char* at(const Location& location) const
    {
        return source.data() + luwonOffsetOf(lineOffsets, source, location.begin);
    }
};

// Pushes a table key, which is a string, number or boolean
void pushKey(lua_State* L, const LuwonValue& key)
{
    if (key.kind == LuwonValue::Kind::String)
        lua_pushlstring(L, key.bytes.data(), key.bytes.size());
    else if (key.kind == LuwonValue::Kind::Number)
        lua_pushnumber(L, key.number);
    else
        lua_pushboolean(L, key.boolean);
}

bool hasComments(const std::optional<LuwonComments>& comments)
{
    return comments && (!comments->above.empty() || comments->after);
}

// Pushes the metatable of the table at `idx` when it's Luwon's and returns true. Returns false with nothing pushed
// otherwise, and sets `foreign` when the table has a metatable that isn't Luwon's.
bool pushLuwonMetatable(lua_State* L, int idx, bool& foreign)
{
    foreign = false;
    if (!lua_getmetatable(L, idx))
        return false;

    lua_rawgetfield(L, -1, kLuwonField);
    bool isLuwon = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    if (isLuwon)
        return true;

    lua_pop(L, 1);
    foreign = true;
    return false;
}

// Gives the table at `idx` a Luwon metatable unless it has one, and pushes it. Returns false with nothing pushed when the
// table has another metatable.
bool pushOwnLuwonMetatable(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    bool foreign = false;
    if (pushLuwonMetatable(L, idx, foreign))
        return true;
    if (foreign)
        return false;

    lua_createtable(L, 0, 2);
    lua_pushboolean(L, 1);
    lua_rawsetfield(L, -2, kLuwonField);
    lua_pushvalue(L, -1);
    lua_setmetatable(L, idx);
    return true;
}

// Pushes `{ above = { string }, after = string? }`
void pushCommentInfo(lua_State* L, const LuwonComments& comments)
{
    lua_createtable(L, 0, 2);
    lua_createtable(L, int(comments.above.size()), 0);
    for (size_t i = 0; i < comments.above.size(); i++)
    {
        lua_pushlstring(L, comments.above[i].text.data(), comments.above[i].text.size());
        lua_rawseti(L, -2, int(i + 1));
    }
    lua_rawsetfield(L, -2, "above");

    if (comments.after)
    {
        lua_pushlstring(L, comments.after->text.data(), comments.after->text.size());
        lua_rawsetfield(L, -2, "after");
    }
}

// Puts the text on the metatable of the value on top of the stack when it's a table, so encoding it edits the text
void markRoot(lua_State* L, std::string_view source)
{
    if (!lua_istable(L, -1) || !pushOwnLuwonMetatable(L, -1))
        return;

    lua_pushlstring(L, source.data(), source.size());
    lua_rawsetfield(L, -2, "source");
    lua_pop(L, 1);
}

// Pushes a value tree onto the stack. A call builds the class `recognizer` has for its name, or a `serialization.Tagged`
// holding the name and the arguments; a map is offered to the recognizer's classes once it's built.
class LuwonPusher
{
public:
    // `tagged` is the stack index of `serialization.Tagged`, or 0 when the library isn't open
    LuwonPusher(lua_State* L, const LuwonText& text, ClassRecognizer* recognizer, int tagged)
        : L(L)
        , text(text)
        , recognizer(recognizer)
        , tagged(tagged)
    {
        lua_newtable(L);
        cache = lua_gettop(L);
    }

    ~LuwonPusher()
    {
        lua_remove(L, cache);
    }

    LuwonPusher(const LuwonPusher&) = delete;
    LuwonPusher& operator=(const LuwonPusher&) = delete;

    // Why the value couldn't be pushed, and where the text holds the value that stopped it
    std::string problem;
    const char* problemAt = nullptr;

    // Pushes `value`, which the text holds from `start`, or sets `problem` and returns false
    bool push(const LuwonValue& value, const char* start)
    {
        switch (value.kind)
        {
        case LuwonValue::Kind::Nil:
            lua_pushnil(L);
            return true;
        case LuwonValue::Kind::None:
            if (!FFlag::LuwuNonePrimitive)
                return fail("'none' isn't available in this runtime (FFlag LuwuNonePrimitive)", start);
            lua_pushsymnone(L);
            return true;
        case LuwonValue::Kind::Boolean:
            lua_pushboolean(L, value.boolean);
            return true;
        case LuwonValue::Kind::Number:
            lua_pushnumber(L, value.number);
            return true;
        case LuwonValue::Kind::String:
            lua_pushlstring(L, value.bytes.data(), value.bytes.size());
            return true;
        case LuwonValue::Kind::Vector:
#if LUA_VECTOR_SIZE == 4
            lua_pushvector(L, value.vector[0], value.vector[1], value.vector[2], value.vector[3]);
#else
            lua_pushvector(L, value.vector[0], value.vector[1], value.vector[2]);
#endif
            return true;
        case LuwonValue::Kind::Buffer:
        {
            void* data = lua_newbuffer(L, value.bytes.size());
            if (!value.bytes.empty())
                memcpy(data, value.bytes.data(), value.bytes.size());
            return true;
        }
        case LuwonValue::Kind::Table:
            return pushTable(*value.table, start);
        case LuwonValue::Kind::Object:
            return pushCall(value, start);
        case LuwonValue::Kind::Bundle:
            return pushBundle(value, start);
        }

        LUAU_UNREACHABLE();
    }

private:
    lua_State* L;
    const LuwonText& text;
    ClassRecognizer* recognizer;
    int tagged;
    // The values of the tables already pushed, keyed by the tree's table: a const used twice is one table
    int cache = 0;

    bool fail(std::string message, const char* at)
    {
        problem = std::move(message);
        problemAt = at;
        return false;
    }

    const char* startOf(const LuwonEntry& entry, const char* fallback) const
    {
        return entry.site ? text.at(entry.site->value) : fallback;
    }

    bool pushTable(const LuwonTable& table, const char* start)
    {
        lua_pushlightuserdata(L, const_cast<LuwonTable*>(&table));
        if (lua_rawget(L, cache) != LUA_TNIL)
            return true;
        lua_pop(L, 1);

        if (table.constructor)
            start = text.at(*table.constructor);

        lua_createtable(L, int(table.array.size()), int(table.entries.size()));
        int idx = lua_gettop(L);
        bool commented = false;
        for (size_t i = 0; i < table.array.size(); i++)
        {
            const LuwonEntry& item = table.array[i];
            if (!push(item.value, startOf(item, start)))
                return false;
            lua_rawseti(L, idx, int(i + 1));
            commented = commented || hasComments(item.comments);
        }

        for (const LuwonEntry& entry : table.entries)
        {
            pushKey(L, entry.key);
            if (!push(entry.value, startOf(entry, start)))
                return false;
            lua_rawset(L, idx);
            commented = commented || hasComments(entry.comments);
        }

        if (commented)
            setComments(idx, table);

        // Luwu Serialization (rfcs/serialization.md): decoding runs inside out, so the map's contents are objects already
        if (recognizer && table.array.empty() && !recognizer->recognize(idx, start))
            return fail(recognizer->problem, start);

        lua_pushlightuserdata(L, const_cast<LuwonTable*>(&table));
        lua_pushvalue(L, idx);
        lua_rawset(L, cache);
        return true;
    }

    // Gives the table at `idx` a metatable holding the comments of its items
    void setComments(int idx, const LuwonTable& table)
    {
        pushOwnLuwonMetatable(L, idx);
        lua_newtable(L);
        for (size_t i = 0; i < table.array.size(); i++)
        {
            if (!hasComments(table.array[i].comments))
                continue;
            pushCommentInfo(L, *table.array[i].comments);
            lua_rawseti(L, -2, int(i + 1));
        }
        for (const LuwonEntry& entry : table.entries)
        {
            if (!hasComments(entry.comments))
                continue;
            pushKey(L, entry.key);
            pushCommentInfo(L, *entry.comments);
            lua_rawset(L, -3);
        }
        lua_rawsetfield(L, -2, "fields");
        lua_pop(L, 1);
    }

    // A call: the class a decode was given under its name, a builtin class, or a `serialization.Tagged`
    bool pushCall(const LuwonValue& call, const char* start)
    {
        int base = lua_gettop(L);
        for (const LuwonValue& arg : call.args)
        {
            if (!push(arg, start))
                return false;
        }
        int count = int(call.args.size());

        const DecodeCandidate* candidate = recognizer ? recognizer->findTagged(call.bytes) : nullptr;
        if (candidate)
            return recognizer->buildCall(*candidate, base, count, start) || fail(recognizer->problem, start);

        if (std::optional<bool> built = pushBuiltin(call, base, count, start))
            return *built;

        if (tagged == 0)
            return fail("'" + call.bytes + "' isn't a class this file can build: the serialization library isn't open", start);

        // `Tagged(name, { args... })`
        lua_createtable(L, count, 0);
        lua_insert(L, base + 1);
        for (int i = count; i >= 1; i--)
            lua_rawseti(L, base + 1, i);
        lua_pushvalue(L, tagged);
        lua_insert(L, base + 1);
        lua_pushlstring(L, call.bytes.data(), call.bytes.size());
        lua_insert(L, base + 2);
        lua_newobject(L, base + 1);
        return true;
    }

    // A bundle, `.(1, 2)`
    bool pushBundle(const LuwonValue& bundle, const char* start)
    {
        if (!lua_checkstack(L, int(bundle.args.size())))
            return fail("stack overflow", start);

        for (const LuwonValue& value : bundle.args)
        {
            if (!push(value, start))
                return false;
        }

        lua_packbundle(L, int(bundle.args.size()));
        return true;
    }

    // A builtin class (`collections.pair(1, 2)`), built from its library's copy in the registry, which a global of the same
    // name can't replace. Returns nullopt for any other name.
    std::optional<bool> pushBuiltin(const LuwonValue& call, int base, int count, const char* start)
    {
        for (const LuwonBuiltinClass& builtin : luwonBuiltinClasses())
        {
            if (call.bytes != std::string(builtin.library) + "." + builtin.name)
                continue;
            if (size_t(count) != builtin.fields.size())
                return fail(call.bytes + " takes " + std::to_string(builtin.fields.size()) + " values, but got " + std::to_string(count), start);

            lua_getfield(L, LUA_REGISTRYINDEX, "_LOADED");
            lua_getfield(L, -1, builtin.library);
            bool open = lua_istable(L, -1) && lua_getfield(L, -1, builtin.name) == LUA_TCLASS;
            if (!open)
                return fail(call.bytes + " isn't available in this runtime", start);
            lua_insert(L, base + 1);
            lua_settop(L, base + 1 + count);
            lua_newobject(L, base + 1);
            return true;
        }
        return std::nullopt;
    }
};

// Whether a number lexeme is written in decimal digits, which from_chars reads. Hexadecimal and binary numbers, digit
// separators and integer suffixes go to the value tree reader.
bool isDecimal(const Lexeme& lexeme)
{
    const char* text = lexeme.data;
    const char* end = text + lexeme.getLength();
    for (const char* c = text; c < end; c++)
    {
        bool decimal = (*c >= '0' && *c <= '9') || *c == '.' || *c == 'e' || *c == 'E' || *c == '+' || *c == '-';
        if (!decimal)
            return false;
    }
    return true;
}

// Reads a data file that returns literals, tables and calls straight onto the stack, the way JSON is read: each table is
// built at its final size once its items are read, and calls and maps are built into objects inside out. A file that
// declares consts or types, builds strings, has comments or anything else the notation allows goes to the value tree
// reader instead (Result::Elsewhere), which also reports every error in the notation.
class LuwonDirectReader
{
public:
    enum class Result
    {
        Pushed,
        Elsewhere,
        Failed,
    };

    // `tagged` is the stack index of `serialization.Tagged`, or 0 when the library isn't open
    LuwonDirectReader(lua_State* L, std::string_view source, ClassRecognizer* recognizer, int tagged)
        : L(L)
        , source(source)
        , recognizer(recognizer)
        , tagged(tagged)
        , names(allocator)
        , lexer(source.data(), source.size(), names)
    {
        lexer.setSkipComments(false);
    }

    // Why a class couldn't be built, and where the text holds it
    std::string problem;
    const char* problemAt = nullptr;

    // Pushes the value the text returns. The stack is as it was when it doesn't return Pushed.
    Result read()
    {
        int top = lua_gettop(L);
        Result result = readFile();
        if (result != Result::Pushed)
            lua_settop(L, top);
        return result;
    }

private:
    // The items a table being read keeps on the stack before they move into it, as JSON's reader does
    static constexpr int kPendingPairs = 512;

    lua_State* L;
    std::string_view source;
    ClassRecognizer* recognizer;
    int tagged;
    Allocator allocator;
    AstNameTable names;
    Lexer lexer;
    size_t depth = 0;
    std::string scratch;

    Result readFile()
    {
        if (next().type != Lexeme::ReservedReturn)
            return Result::Elsewhere;
        next();

        Result result = readValue();
        if (result != Result::Pushed)
            return result;
        if (lexer.current().type == ';')
            next();
        return lexer.current().type == Lexeme::Eof ? Result::Pushed : Result::Elsewhere;
    }

    const Lexeme& next()
    {
        return lexer.next();
    }

    // Where the text holds the lexeme just read, for errors
    const char* here() const
    {
        const Lexeme& lexeme = lexer.current();
        size_t length = lexeme.type == Lexeme::Name ? strlen(lexeme.name) : 1;
        size_t offset = lexer.getOffset();
        return source.data() + (offset >= length ? offset - length : 0);
    }

    // Reads the value at the current lexeme, pushes it, and moves past it
    Result readValue()
    {
        if (!lua_checkstack(L, 8))
            return Result::Elsewhere;

        const Lexeme& lexeme = lexer.current();
        switch (int(lexeme.type))
        {
        case Lexeme::ReservedNil:
            lua_pushnil(L);
            break;
        case Lexeme::ReservedTrue:
        case Lexeme::ReservedFalse:
            lua_pushboolean(L, lexeme.type == Lexeme::ReservedTrue);
            break;
        case Lexeme::Number:
        case '-':
            return readNumber();
        case Lexeme::QuotedString:
        case Lexeme::RawString:
            if (!readString())
                return Result::Elsewhere;
            break;
        case '{':
            return readTable();
        case Lexeme::Name:
            return readName();
        default:
            return Result::Elsewhere;
        }

        next();
        return Result::Pushed;
    }

    // A number, or a negated one: decimal digits only, so the rest of the number syntax goes to the value tree reader
    Result readNumber()
    {
        bool negative = lexer.current().type == '-';
        if (negative && next().type != Lexeme::Number)
            return Result::Elsewhere;

        const Lexeme& lexeme = lexer.current();
        if (!isDecimal(lexeme))
            return Result::Elsewhere;
        const char* text = lexeme.data;
        const char* end = text + lexeme.getLength();

        double number = 0.0;
        std::from_chars_result parsed = std::from_chars(text, end, number);
        if (parsed.ec != std::errc() || parsed.ptr != end)
            return Result::Elsewhere;

        // NaN and the infinities are written as divisions
        if (next().type == '/')
            return Result::Elsewhere;
        lua_pushnumber(L, negative ? -number : number);
        return Result::Pushed;
    }

    // Pushes the string at the current lexeme, its escapes read. Returns false for one the value tree reader reports.
    bool readString()
    {
        const Lexeme& lexeme = lexer.current();
        std::string_view raw(lexeme.data, lexeme.getLength());
        bool plain = lexeme.type == Lexeme::QuotedString && raw.find('\\') == std::string_view::npos;
        if (plain)
        {
            lua_pushlstring(L, raw.data(), raw.size());
            return true;
        }

        scratch.assign(raw.data(), raw.size());
        if (lexeme.type == Lexeme::RawString)
            Lexer::fixupMultilineString(scratch);
        else if (!Lexer::fixupQuotedString(scratch))
            return false;
        lua_pushlstring(L, scratch.data(), scratch.size());
        return true;
    }

    // `none`, a call to a class (`Point(1, 2)`, `Size { w = 1 }`), `vector.create(...)` or `buffer.fromstring("...")`
    Result readName()
    {
        const char* start = here();
        std::string name = lexer.current().name;
        const Lexeme& after = next();
        if (name == "none" && after.type != '(' && after.type != '{' && after.type != '.')
        {
            if (!FFlag::LuwuNonePrimitive)
                return Result::Elsewhere;
            lua_pushsymnone(L);
            return Result::Pushed;
        }

        if (after.type == '.')
            return readLibraryCall(name);
        if (after.type != '(' && after.type != '{')
            return Result::Elsewhere;

        int base = lua_gettop(L);
        int count = 0;
        if (after.type == '{')
        {
            Result result = readTable();
            if (result != Result::Pushed)
                return result;
            count = 1;
        }
        else
        {
            Result result = readArguments(count);
            if (result != Result::Pushed)
                return result;
        }
        return buildCall(name, base, count, start);
    }

    // `(a, b, ...)`, each pushed; the lexer is at `(`
    Result readArguments(int& count)
    {
        if (++depth > kLuwonMaxDepth)
            return Result::Elsewhere;

        count = 0;
        next();
        while (lexer.current().type != ')')
        {
            if (count > 0)
            {
                if (lexer.current().type != ',')
                    return Result::Elsewhere;
                next();
            }
            Result result = readValue();
            if (result != Result::Pushed)
                return result;
            count++;
        }
        next();
        depth--;
        return Result::Pushed;
    }

    // `vector.create(...)` and `buffer.fromstring("...")`; the lexer is at the `.`
    Result readLibraryCall(const std::string& library)
    {
        if (next().type != Lexeme::Name)
            return Result::Elsewhere;
        std::string function = lexer.current().name;
        if (next().type != '(')
            return Result::Elsewhere;

        int base = lua_gettop(L);
        int count = 0;
        Result result = readArguments(count);
        if (result != Result::Pushed)
            return result;

        bool vector = library == "vector" && function == "create" && (count == 3 || count == 4);
        if (vector)
        {
            for (int i = 1; i <= count; i++)
            {
                if (lua_type(L, base + i) != LUA_TNUMBER)
                    return Result::Elsewhere;
            }
            float components[4] = {};
            for (int i = 0; i < count; i++)
                components[i] = float(lua_tonumber(L, base + 1 + i));
            lua_settop(L, base);
#if LUA_VECTOR_SIZE == 4
            lua_pushvector(L, components[0], components[1], components[2], components[3]);
#else
            if (count == 4)
                return Result::Elsewhere;
            lua_pushvector(L, components[0], components[1], components[2]);
#endif
            return Result::Pushed;
        }

        bool buffer = library == "buffer" && function == "fromstring" && count == 1 && lua_type(L, base + 1) == LUA_TSTRING;
        if (!buffer)
            return Result::Elsewhere;
        size_t length = 0;
        const char* bytes = lua_tolstring(L, base + 1, &length);
        void* data = lua_newbuffer(L, length);
        if (length > 0)
            memcpy(data, bytes, length);
        lua_replace(L, base + 1);
        return Result::Pushed;
    }

    // Replaces the `count` arguments above `base` with what the call `name` builds: the class the decode was given with
    // that tag, or a Tagged
    Result buildCall(const std::string& name, int base, int count, const char* start)
    {
        const DecodeCandidate* candidate = recognizer ? recognizer->findTagged(name) : nullptr;
        if (candidate)
        {
            if (recognizer->buildCall(*candidate, base, count, start))
                return Result::Pushed;
            problem = recognizer->problem;
            problemAt = start;
            return Result::Failed;
        }

        if (tagged == 0)
            return Result::Elsewhere;

        // `Tagged(name, { args... })`
        lua_createtable(L, count, 0);
        lua_insert(L, base + 1);
        for (int i = count; i >= 1; i--)
            lua_rawseti(L, base + 1, i);
        lua_pushvalue(L, tagged);
        lua_insert(L, base + 1);
        lua_pushlstring(L, name.data(), name.size());
        lua_insert(L, base + 2);
        lua_newobject(L, base + 1);
        return Result::Pushed;
    }

    // A table: its items are kept on the stack as key and value pairs, positional ones under their index, and move into
    // the table, created at its final size, when it ends
    Result readTable()
    {
        if (++depth > kLuwonMaxDepth)
            return Result::Elsewhere;

        const char* start = here();
        int base = lua_gettop(L);
        int table = 0;
        int positional = 0;
        int keyed = 0;
        int pending = 0;
        next();
        while (lexer.current().type != '}')
        {
            Result result = readItem(positional, keyed);
            if (result != Result::Pushed)
                return result;
            pending++;

            Lexeme::Type separator = lexer.current().type;
            if (separator == ',' || separator == ';')
                next();
            else if (separator != '}')
                return Result::Elsewhere;

            if (pending >= kPendingPairs && !flush(base, table, positional, keyed, pending))
                return Result::Elsewhere;
        }
        next();

        if (!flush(base, table, positional, keyed, pending))
            return Result::Elsewhere;
        depth--;

        // Luwu Serialization (rfcs/serialization.md): decoding runs inside out, so the map's contents are objects already
        bool map = positional == 0;
        if (recognizer && map && !recognizer->recognize(base + 1, start))
        {
            problem = recognizer->problem;
            problemAt = start;
            return Result::Failed;
        }
        return Result::Pushed;
    }

    // One item of a table, pushed as its key and its value
    Result readItem(int& positional, int& keyed)
    {
        const Lexeme& lexeme = lexer.current();
        if (lexeme.type == '[')
        {
            next();
            Result result = readValue();
            if (result != Result::Pushed)
                return result;
            int type = lua_type(L, -1);
            bool keyable = type == LUA_TSTRING || type == LUA_TBOOLEAN || type == LUA_TNUMBER;
            if (!keyable || lexer.current().type != ']' || next().type != '=')
                return Result::Elsewhere;
            next();
            keyed++;
        }
        else if (lexeme.type == Lexeme::Name && lexer.lookahead().type == '=')
        {
            lua_pushstring(L, lexeme.name);
            next();
            next();
            keyed++;
        }
        else
        {
            lua_pushnumber(L, ++positional);
        }

        Result result = readValue();
        if (result != Result::Pushed)
            return result;

        // a nil item is a hole, and a nil value reserves its key: the value tree reader keeps both straight
        return lua_isnil(L, -1) ? Result::Elsewhere : Result::Pushed;
    }

    // Moves the `pending` pairs above the table's slot into it, creating it right above `base` with room for the items
    // read so far the first time. Returns false for a key written twice, which the value tree reader reports.
    bool flush(int base, int& table, int positional, int keyed, int& pending)
    {
        if (table == 0)
        {
            lua_createtable(L, positional, keyed);
            lua_insert(L, base + 1);
            table = base + 1;
        }

        int first = table + 1;
        for (int i = 0; i < pending; i++)
        {
            lua_pushvalue(L, first + 2 * i);
            bool taken = lua_rawget(L, table) != LUA_TNIL;
            lua_pop(L, 1);
            if (taken)
                return false;
            lua_pushvalue(L, first + 2 * i);
            lua_pushvalue(L, first + 2 * i + 1);
            lua_rawset(L, table);
        }
        lua_settop(L, table);
        pending = 0;
        return true;
    }
};

// Whether every lexeme of the text is one LuwonDirectReader reads: decimal numbers, and `nil` only as the whole value. A
// decode whose classes run code of their own checks this first, so that a file the direct reader would leave halfway
// doesn't run that code twice.
bool hasOnlyDirectLexemes(std::string_view source)
{
    Allocator allocator;
    AstNameTable names(allocator);
    Lexer lexer(source.data(), source.size(), names);
    lexer.setSkipComments(false);
    if (lexer.next().type != Lexeme::ReservedReturn)
        return false;
    if (lexer.next().type == Lexeme::ReservedNil)
        return lexer.next().type == Lexeme::Eof;

    for (;; lexer.next())
    {
        const Lexeme& lexeme = lexer.current();
        switch (int(lexeme.type))
        {
        case Lexeme::Eof:
            return true;
        case Lexeme::Number:
            if (!isDecimal(lexeme))
                return false;
            break;
        case Lexeme::ReservedTrue:
        case Lexeme::ReservedFalse:
        case Lexeme::QuotedString:
        case Lexeme::RawString:
        case Lexeme::Name:
        case '{':
        case '}':
        case '(':
        case ')':
        case '[':
        case ']':
        case '=':
        case ',':
        case ';':
        case '-':
        case '.':
            break;
        default:
            return false;
        }
    }
}

// Raises `Error.CannotBeParsed(excerpt, "line L, column C: message")` for the text at `at`, or the message alone when the
// error variant at `variant` is nil
[[noreturn]] void raiseParseError(lua_State* L, int variant, std::string_view source, const char* at, const std::string& message)
{
    int line = 1;
    const char* lineStart = source.data();
    for (const char* c = source.data(); at && c < at; c++)
    {
        if (*c == '\n')
        {
            line++;
            lineStart = c + 1;
        }
    }
    int column = at ? int(at - lineStart) + 1 : 1;
    std::string excerpt = at ? excerptAt(at, source.data() + source.size()) : std::string();

    if (lua_isnil(L, variant))
    {
        lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
        lua_error(L);
    }

    lua_pushvalue(L, variant);
    if (excerpt.empty())
        lua_pushnil(L);
    else
        lua_pushlstring(L, excerpt.data(), excerpt.size());
    lua_pushfstring(L, "line %d, column %d: %s", line, column, message.c_str());
    lua_call(L, 2, 1);
    lua_error(L);
}

// The stack a value tree may need while it's pushed: each nested table holds a table, a key, a value and a call's
// arguments, and recognizing a map needs a few more
constexpr int kPushSlots = int(kLuwonMaxDepth * 8 + 32);

// Pushes the value of a data file's text, its returned table carrying the text, or sets `problem` and where the text
// holds it and returns false. `recognizer`, which may be null, builds the classes of a decode. The direct reader reads
// the text unless it uses more of the notation than it reads, or `recognizer`'s classes run code of their own and the
// text might not suit it, since leaving it halfway would run that code twice.
bool pushLuwon(
    lua_State* L,
    std::string_view source,
    ClassRecognizer* recognizer,
    int tagged,
    std::string& problem,
    const char*& problemAt
)
{
    bool direct = !recognizer || !recognizer->runsClassCode() || hasOnlyDirectLexemes(source);
    if (direct)
    {
        LuwonDirectReader reader(L, source, recognizer, tagged);
        LuwonDirectReader::Result result = reader.read();
        if (result == LuwonDirectReader::Result::Pushed)
        {
            markRoot(L, source);
            return true;
        }
        if (result == LuwonDirectReader::Result::Failed)
        {
            problem = reader.problem;
            problemAt = reader.problemAt;
            return false;
        }
    }

    LuwonDocument document = readLuwon(source);
    LuwonText text{source, luwonLineOffsets(source)};
    if (!document.errors.empty())
    {
        problem = document.errors.front().message;
        problemAt = text.at(document.errors.front().location);
        return false;
    }
    if (!lua_checkstack(L, kPushSlots))
    {
        problem = "not enough Lua stack space to read the text";
        return false;
    }

    bool pushed = false;
    {
        LuwonPusher pusher(L, text, recognizer, tagged);
        pushed = pusher.push(*document.value, text.at(document.root.value));
        if (!pushed)
        {
            problem = pusher.problem;
            problemAt = pusher.problemAt;
        }
    }
    if (pushed)
        markRoot(L, source);
    return pushed;
}

// Decodes the text at 1 with the options at 2 and returns 1 with the value pushed. With a class at `rootcls`, the text
// holds an object of it.
int decodeText(lua_State* L, int rootcls)
{
    size_t size = 0;
    const char* data = nullptr;
    if (lua_isbuffer(L, 1))
        data = static_cast<const char*>(lua_tobuffer(L, 1, &size));
    else
        data = luaL_checklstring(L, 1, &size);
    std::string_view source(data, size);

    if (!lua_isnoneornil(L, 2))
        luaL_checktype(L, 2, LUA_TTABLE);
    lua_settop(L, std::max(rootcls, 2));
    int classes = 0;
    if (!lua_isnil(L, 2) && lua_getfield(L, 2, "classes") != LUA_TNIL)
    {
        luaL_checktype(L, -1, LUA_TTABLE);
        classes = lua_gettop(L);
    }

    std::string problem;
    const char* problemAt = nullptr;
    {
        pushBoxedTrait(L, LuwonTraitBox);
        DecodeRefs refs{L, lua_ref(L, -1), lua_ref(L, lua_upvalueindex(LuwonPlans))};
        lua_pop(L, 1);
        FieldPlans plans(L, refs.trait, refs.cache, /* namesClasses= */ true);
        ClassRecognizer recognizer(
            L,
            plans,
            refs.trait,
            2,
            lua_upvalueindex(LuwonCursorClass),
            lua_upvalueindex(LuwonParseError),
            data,
            /* mapTags= */ false
        );
        bool loaded = (classes == 0 || recognizer.load(classes)) && (rootcls == 0 || recognizer.add(rootcls));
        if (!loaded)
        {
            lua_pushstring(L, recognizer.problem.c_str());
            lua_error(L);
        }

        ClassRecognizer* known = recognizer.empty() ? nullptr : &recognizer;
        bool pushed = pushLuwon(L, source, known, lua_upvalueindex(LuwonTaggedClass), problem, problemAt);
        if (pushed && rootcls != 0 && !recognizer.coerceRoot(lua_gettop(L), rootcls))
        {
            problem = recognizer.problem;
            problemAt = data;
        }

        if (problem.empty())
            return 1;
    }

    raiseParseError(L, lua_upvalueindex(LuwonParseError), source, problemAt, problem);
}

// A comment's text as a file holds it: a string that doesn't start with `--` becomes a line comment
std::string commentText(const char* text, size_t length)
{
    std::string result(text, length);
    if (result.rfind("--", 0) == 0)
        return result;
    return "-- " + result;
}

// Reads `{ above = { string }?, after = string? }` at `idx`. Returns false when its shape is wrong.
bool readCommentInfo(lua_State* L, int idx, LuwonComments& out)
{
    idx = lua_absindex(L, idx);
    if (!lua_istable(L, idx))
        return false;

    lua_rawgetfield(L, idx, "above");
    bool aboveOk = lua_isnil(L, -1) || lua_istable(L, -1);
    if (lua_istable(L, -1))
    {
        int length = lua_objlen(L, -1);
        for (int i = 1; i <= length && aboveOk; i++)
        {
            lua_rawgeti(L, -1, i);
            size_t size = 0;
            const char* text = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &size) : nullptr;
            if (text)
                out.above.push_back({commentText(text, size), std::nullopt});
            aboveOk = text != nullptr;
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_rawgetfield(L, idx, "after");
    bool afterOk = lua_isnil(L, -1) || lua_type(L, -1) == LUA_TSTRING;
    if (lua_type(L, -1) == LUA_TSTRING)
    {
        size_t size = 0;
        const char* text = lua_tolstring(L, -1, &size);
        out.after = LuwonComment{commentText(text, size), std::nullopt};
    }
    lua_pop(L, 1);
    return aboveOk && afterOk;
}

// Converts a Lua value to the notation's value tree with the comments its tables carry, for the notation's writer and
// editor. Anything but a plain value or a table is written by TreeWriter and read back, so objects are written the
// same way on both paths.
class LuwonConverter
{
public:
    LuwonConverter(lua_State* L, int optionsidx)
        : L(L)
        , optionsidx(optionsidx)
    {
    }

    std::string problem;

    bool convert(int idx, LuwonValue& out, const std::string& path)
    {
        if (depth >= kLuwonMaxDepth)
            return fail("tables nest more than " + std::to_string(kLuwonMaxDepth) + " deep at " + path);
        if (!lua_checkstack(L, 8))
            return fail("stack overflow");

        idx = lua_absindex(L, idx);
        switch (lua_type(L, idx))
        {
        case LUA_TNIL:
            out = LuwonValue{};
            return true;
        case LUA_TSYMNONE:
            out = LuwonValue{LuwonValue::Kind::None};
            return true;
        case LUA_TBOOLEAN:
            out = LuwonValue{LuwonValue::Kind::Boolean};
            out.boolean = lua_toboolean(L, idx);
            return true;
        case LUA_TNUMBER:
            out = LuwonValue{LuwonValue::Kind::Number};
            out.number = lua_tonumber(L, idx);
            return true;
        case LUA_TSTRING:
        {
            size_t length = 0;
            const char* data = lua_tolstring(L, idx, &length);
            out = LuwonValue{LuwonValue::Kind::String};
            out.bytes.assign(data, length);
            return true;
        }
        case LUA_TTABLE:
            return convertTable(idx, out, path);
        default:
            return convertWritten(idx, out, path);
        }
    }

private:
    lua_State* L;
    int optionsidx;
    size_t depth = 0;
    std::vector<const void*> inProgress;
    std::unordered_map<const void*, std::shared_ptr<const LuwonTable>> done;

    bool fail(std::string message)
    {
        problem = std::move(message);
        return false;
    }

    // A value TreeWriter writes, read back as a literal
    bool convertWritten(int idx, LuwonValue& out, const std::string& path)
    {
        WriteOptions options;
        options.syntax = TreeSyntax::Luwon;
        options.ignoreComments = true;
        options.statement = true;
        TreeWriteResult written = writeTree(L, idx, optionsidx, options);
        if (!written.problem.empty())
            return fail(written.problem + " at " + path);

        LuwonDocument document = readLuwon(written.text);
        if (!document.errors.empty())
            return fail("the Luwon written for " + path + " doesn't read back: " + document.errors.front().message);
        out = std::move(*document.value);
        return true;
    }

    bool convertTable(int idx, LuwonValue& out, const std::string& path)
    {
        const void* identity = lua_topointer(L, idx);
        out = LuwonValue{LuwonValue::Kind::Table};
        if (auto it = done.find(identity); it != done.end())
        {
            out.table = it->second;
            return true;
        }
        if (std::find(inProgress.begin(), inProgress.end(), identity) != inProgress.end())
            return fail("a table can't contain itself, at " + path);

        int top = lua_gettop(L);
        int fields = 0;
        bool foreign = false;
        if (pushLuwonMetatable(L, idx, foreign))
        {
            lua_rawgetfield(L, -1, "fields");
            if (lua_istable(L, -1))
                fields = lua_gettop(L);
        }

        inProgress.push_back(identity);
        depth++;
        std::shared_ptr<LuwonTable> table = std::make_shared<LuwonTable>();
        bool converted = convertItems(idx, fields, *table, path) && convertEntries(idx, fields, *table, path);
        depth--;
        inProgress.pop_back();
        lua_settop(L, top);
        if (!converted)
            return false;

        done[identity] = table;
        out.table = std::move(table);
        return true;
    }

    // The comments `fields` (a stack index, or 0) holds for the key on top of the stack, which it pops
    bool commentsFor(int fields, std::optional<LuwonComments>& out, const std::string& path)
    {
        if (fields == 0)
        {
            lua_pop(L, 1);
            return true;
        }

        lua_rawget(L, fields);
        bool ok = true;
        if (!lua_isnil(L, -1))
        {
            LuwonComments comments;
            ok = readCommentInfo(L, -1, comments);
            if (ok)
                out = std::move(comments);
        }
        lua_pop(L, 1);
        return ok || fail("the comments stored for " + path + " must be { above = { string }?, after = string? }");
    }

    bool convertItems(int idx, int fields, LuwonTable& table, const std::string& path)
    {
        for (int i = 1;; i++)
        {
            if (lua_rawgeti(L, idx, i) == LUA_TNIL)
            {
                lua_pop(L, 1);
                return true;
            }

            std::string itemPath = path + "[" + std::to_string(i) + "]";
            LuwonValue value;
            bool converted = convert(-1, value, itemPath);
            lua_pop(L, 1);
            if (!converted)
                return false;

            std::optional<LuwonComments> comments;
            lua_pushinteger(L, i);
            if (!commentsFor(fields, comments, itemPath))
                return false;
            table.array.push_back(LuwonEntry{LuwonValue{}, std::move(value), std::nullopt, std::move(comments)});
        }
    }

    struct ConvertedEntry
    {
        LuwonValue key;
        LuwonValue value;
        std::optional<LuwonComments> comments;
    };

    static int keyRank(LuwonValue::Kind kind)
    {
        if (kind == LuwonValue::Kind::Number)
            return 0;
        if (kind == LuwonValue::Kind::String)
            return 1;
        return 2;
    }

    // Numbers, then strings, then booleans, as TreeWriter orders them
    static bool keyBefore(const LuwonValue& a, const LuwonValue& b)
    {
        if (a.kind != b.kind)
            return keyRank(a.kind) < keyRank(b.kind);
        if (a.kind == LuwonValue::Kind::Number)
            return a.number < b.number;
        if (a.kind == LuwonValue::Kind::String)
            return a.bytes < b.bytes;
        return !a.boolean && b.boolean;
    }

    static std::string keyPath(const LuwonValue& key)
    {
        if (key.kind == LuwonValue::Kind::String)
            return "." + key.bytes;
        if (key.kind == LuwonValue::Kind::Number)
            return "[" + formatLuwonNumber(key.number) + "]";
        return key.boolean ? "[true]" : "[false]";
    }

    bool convertEntries(int idx, int fields, LuwonTable& table, const std::string& path)
    {
        std::vector<ConvertedEntry> entries;
        for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
        {
            int keyType = lua_type(L, -2);
            double number = keyType == LUA_TNUMBER ? lua_tonumber(L, -2) : 0.0;
            bool positional = keyType == LUA_TNUMBER && number >= 1.0 && number <= double(table.array.size()) && number == double(size_t(number));
            if (positional)
            {
                lua_pop(L, 2);
                continue;
            }

            bool keyOk = keyType == LUA_TSTRING || keyType == LUA_TBOOLEAN || (keyType == LUA_TNUMBER && number == number);
            if (!keyOk)
            {
                lua_pop(L, 2);
                return fail(std::string("a table key in Luwon must be a string, a number other than NaN, or a boolean, at ") + path);
            }

            ConvertedEntry entry;
            lua_pushvalue(L, -2);
            bool converted = convert(-1, entry.key, path);
            lua_pop(L, 1);
            converted = converted && convert(-1, entry.value, path + keyPath(entry.key));
            lua_pop(L, 1);
            if (converted)
            {
                lua_pushvalue(L, -1);
                converted = commentsFor(fields, entry.comments, path + keyPath(entry.key));
            }
            lua_pop(L, 1);
            if (!converted)
                return false;
            entries.push_back(std::move(entry));
        }

        std::stable_sort(
            entries.begin(),
            entries.end(),
            [](const ConvertedEntry& a, const ConvertedEntry& b)
            {
                return keyBefore(a.key, b.key);
            }
        );
        for (ConvertedEntry& entry : entries)
            table.add(std::move(entry.key), std::move(entry.value), std::nullopt, std::move(entry.comments));
        return true;
    }
};

// Pushes a copy of the table at `idx`, nested tables included, so changing what Luwon.comments returns changes nothing
// until Luwon.setcomments
void pushCopy(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    lua_createtable(L, 0, 2);
    for (int iter = 0; (iter = lua_rawiter(L, idx, iter)) >= 0;)
    {
        if (lua_istable(L, -1))
        {
            pushCopy(L, -1);
            lua_remove(L, -2);
        }
        lua_rawset(L, -3);
    }
}

// Builds `{ above = { string }, after = string? }` from what Luwon.setcomments was given: each `above` line is a comment,
// and a string that doesn't start with `--` becomes a line comment. Returns false when its shape is wrong.
bool pushNewCommentInfo(lua_State* L, int given)
{
    LuwonComments comments;
    if (!readCommentInfo(L, given, comments))
        return false;

    // a line comment's lines each become a comment; a block comment's are kept together
    LuwonComments split;
    for (const LuwonComment& comment : comments.above)
    {
        bool block = comment.text.rfind("--[", 0) == 0;
        size_t start = 0;
        while (start <= comment.text.size())
        {
            size_t end = block ? std::string::npos : comment.text.find('\n', start);
            if (end == std::string::npos)
                end = comment.text.size();
            std::string line = start == 0 ? comment.text.substr(0, end) : commentText(comment.text.data() + start, end - start);
            split.above.push_back({std::move(line), std::nullopt});
            start = end + 1;
        }
    }
    split.after = comments.after;
    if (split.after && split.after->text.find_first_of("\r\n") != std::string::npos)
        return false;

    pushCommentInfo(L, split);
    return true;
}

} // namespace

int luwonDecode(lua_State* L)
{
    return decodeText(L, 0);
}

int luwonDecodeAs(lua_State* L)
{
    // (Self, text, options?): move Self after the text and options
    luaL_checktype(L, 1, LUA_TCLASS);
    lua_settop(L, 3);
    lua_pushvalue(L, 1);
    lua_remove(L, 1);
    return decodeText(L, 3);
}

int luwonEncode(lua_State* L)
{
    luaL_checkany(L, 1);
    if (lua_isnoneornil(L, 2))
    {
        lua_settop(L, 1);
        lua_newtable(L);
    }
    else
    {
        luaL_checktype(L, 2, LUA_TTABLE);
    }
    lua_settop(L, 2);

    // The text a decoded table was read from, which encoding edits
    std::optional<std::string> source;
    bool foreign = false;
    if (lua_istable(L, 1) && pushLuwonMetatable(L, 1, foreign))
    {
        if (lua_rawgetfield(L, -1, "source") == LUA_TSTRING)
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, -1, &length);
            source.emplace(text, length);
        }
        lua_settop(L, 2);
    }

    std::string problem;
    {
        if (!source)
        {
            WriteOptions options;
            options.syntax = TreeSyntax::Luwon;
            options.statement = true;
            TreeWriteResult written = writeTree(L, 1, 2, options);
            if (written.problem.empty())
            {
                lua_pushlstring(L, written.text.data(), written.text.size());
                return 1;
            }
            if (!written.hasComments)
                problem = std::move(written.problem);
        }

        if (problem.empty())
        {
            LuwonConverter converter(L, 2);
            LuwonValue value;
            if (!converter.convert(1, value, "value"))
                problem = std::move(converter.problem);
            else
            {
                LuwonWriteResult written = source ? editLuwon(*source, value) : writeLuwon(value);
                if (!written.error)
                {
                    lua_pushlstring(L, written.text.data(), written.text.size());
                    return 1;
                }
                problem = std::move(*written.error);
            }
        }
    }

    lua_pushlstring(L, problem.data(), problem.size());
    lua_error(L);
}

int luwonComments(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 2);

    bool foreign = false;
    if (!pushLuwonMetatable(L, 1, foreign))
    {
        lua_pushnil(L);
        return 1;
    }

    if (lua_rawgetfield(L, -1, "fields") != LUA_TTABLE)
    {
        lua_pushnil(L);
        return 1;
    }
    lua_pushvalue(L, 2);
    if (lua_rawget(L, -2) == LUA_TTABLE)
        pushCopy(L, -1);
    else
        lua_pushnil(L);
    return 1;
}

int luwonSetComments(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);

    int keyType = lua_type(L, 2);
    bool validKey = keyType == LUA_TSTRING || keyType == LUA_TBOOLEAN || (keyType == LUA_TNUMBER && lua_tonumber(L, 2) == lua_tonumber(L, 2));
    if (!validKey)
        luaL_argerror(L, 2, "a key in Luwon must be a string, a number other than NaN, or a boolean");

    if (!pushOwnLuwonMetatable(L, 1))
        luaL_error(L, "Luwon.setcomments: can't store comments on a table that has a metatable");
    int metatable = lua_gettop(L);

    if (lua_rawgetfield(L, metatable, "fields") != LUA_TTABLE)
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, metatable, "fields");
    }
    int fields = lua_gettop(L);

    if (!pushNewCommentInfo(L, 3))
        luaL_argerror(L, 3, "comments must be { above = { string }?, after = string? } with no line break in 'after'");

    lua_pushvalue(L, 2);
    lua_insert(L, -2);
    lua_rawset(L, fields);
    return 0;
}

int luwonSource(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);

    bool foreign = false;
    if (!pushLuwonMetatable(L, 1, foreign))
    {
        lua_pushnil(L);
        return 1;
    }

    lua_rawgetfield(L, -1, "source");
    return 1;
}

// `Tagged(name, args)`
static int taggedInit(lua_State* L)
{
    luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    lua_settop(L, 3);
    lua_setfieldslot(L, 1, 2);
    lua_setfieldslot(L, 1, 1);
    return 0;
}

// A Tagged as the call it holds, through `Luwon.encode` in the box at upvalue 1
static int taggedToString(lua_State* L)
{
    lua_settop(L, 1);
    lua_rawgeti(L, lua_upvalueindex(1), 1);
    if (!lua_isfunction(L, -1))
        luaL_error(L, "serialization.Tagged can't be written before the serialization library is open");
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);

    // `return <call>\n`
    size_t length = 0;
    const char* text = lua_tolstring(L, -1, &length);
    size_t prefix = strlen("return ");
    lua_pushlstring(L, text + prefix, length - prefix - 1);
    return 1;
}

void pushTaggedClass(lua_State* L, int box)
{
    const lua_ClassMember members[] = {
        {"name", LUA_CLASSMEMBER_FIELD},
        {"args", LUA_CLASSMEMBER_FIELD},
        {"__init", LUA_CLASSMEMBER_METHOD},
        {"__tostring", LUA_CLASSMEMBER_METHOD},
    };

    box = lua_absindex(L, box);
    lua_pushcfunction(L, taggedInit, "__init");
    lua_pushvalue(L, box);
    lua_pushcclosure(L, taggedToString, "__tostring", 1);
    lua_newclass(L, kNamespace, "Tagged", members, int(sizeof(members) / sizeof(members[0])), 0);

    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kTaggedClassKey);
}

} // namespace Serialization
} // namespace Luau

int luwon_load(lua_State* L, const char* chunkname, const char* source, size_t size)
{
    using namespace Luau::Serialization;

    std::string_view text(source, size);
    std::string name = chunkname[0] == '@' || chunkname[0] == '=' ? chunkname + 1 : chunkname;
    int top = lua_gettop(L);

    std::string message;
    {
        lua_getfield(L, LUA_REGISTRYINDEX, kTaggedClassKey);
        int tagged = lua_type(L, -1) == LUA_TCLASS ? lua_gettop(L) : 0;

        std::string problem;
        const char* problemAt = nullptr;
        if (pushLuwon(L, text, nullptr, tagged, problem, problemAt))
        {
            // the value goes where the Tagged class was
            lua_replace(L, top + 1);
            return 0;
        }

        int line = 1;
        for (const char* c = text.data(); problemAt && c < problemAt; c++)
            line += *c == '\n';
        message = name + ":" + std::to_string(line) + ": " + problem;
    }

    lua_settop(L, top);
    lua_pushlstring(L, message.data(), message.size());
    return 1;
}
