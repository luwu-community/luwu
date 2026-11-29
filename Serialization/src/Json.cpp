// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Json.h"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <charconv>
#include <math.h>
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

// How deep arrays and objects may nest, for reading and for writing. It bounds the C stack both use.
static constexpr int kMaxDepth = 512;

// The most items or entries an unfinished array or object keeps on the Lua stack before moving them into its table
static constexpr int kPendingItems = 1024;

// The Lua stack slots decoding may use. A C function gets LUAI_MAXCSTACK (8000) by default; past this, unfinished
// arrays and objects move their items into their tables early.
static constexpr int kStackBudget = 6000;

// How much of the text an error quotes
static constexpr size_t kExcerptLength = 24;

// The field of a metatable that makes a table an array when it's empty
static const char* const kArrayField = "__array";

namespace
{

class JsonReader
{
public:
    JsonReader(lua_State* L, const char* text, size_t size, int arraymeta)
        : L(L)
        , at(text)
        , end(text + size)
        , arraymeta(arraymeta)
    {
    }

    // Pushes the value the whole text holds, or sets `problem` and returns false
    bool readDocument()
    {
        if (!skipSpace() || !readValue(0) || !skipSpace())
            return false;

        if (at != end)
            return fail("expected the end of the text after the value");
        return true;
    }

    const char* problem = nullptr;
    const char* problemAt = nullptr;

private:
    lua_State* L;
    const char* at;
    const char* end;
    int arraymeta;
    std::string scratch;

    bool fail(const char* message)
    {
        problem = message;
        problemAt = at;
        return false;
    }

    bool skipSpace()
    {
        while (at < end)
        {
            char c = *at;
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
            {
                at++;
            }
            else if (c == '/' && at + 1 < end && at[1] == '/')
            {
                while (at < end && *at != '\n')
                    at++;
            }
            else if (c == '/' && at + 1 < end && at[1] == '*')
            {
                const char* close = at + 2;
                while (close + 1 < end && !(close[0] == '*' && close[1] == '/'))
                    close++;
                if (close + 1 >= end)
                    return fail("a /* comment isn't closed");
                at = close + 2;
            }
            else
            {
                break;
            }
        }
        return true;
    }

    bool expectLiteral(const char* word, size_t length)
    {
        if (size_t(end - at) < length || memcmp(at, word, length) != 0)
            return fail("expected a value");
        at += length;
        return true;
    }

    // Makes sure the stack has room for `slots` more values, moving nothing
    bool roomFor(int slots)
    {
        if (lua_gettop(L) + slots > kStackBudget || !lua_checkstack(L, slots))
            return fail("the text nests too deeply to read");
        return true;
    }

    bool readValue(int depth)
    {
        if (at == end)
            return fail("expected a value, but the text ended");

        switch (*at)
        {
        case '{':
            return readObject(depth + 1);
        case '[':
            return readArray(depth + 1);
        case '"':
            return readString();
        case 't':
            if (!expectLiteral("true", 4))
                return false;
            lua_pushboolean(L, 1);
            return true;
        case 'f':
            if (!expectLiteral("false", 5))
                return false;
            lua_pushboolean(L, 0);
            return true;
        case 'n':
            if (!expectLiteral("null", 4))
                return false;
            lua_pushsymnone(L);
            return true;
        default:
            if (*at == '-' || (*at >= '0' && *at <= '9'))
                return readNumber();
            return fail("expected a value");
        }
    }

    static bool isDigit(char c)
    {
        return c >= '0' && c <= '9';
    }

    bool readDigits()
    {
        if (at == end || !isDigit(*at))
            return fail("expected a digit");
        while (at < end && isDigit(*at))
            at++;
        return true;
    }

    bool readNumber()
    {
        const char* start = at;
        if (*at == '-')
            at++;

        if (at < end && *at == '0')
            at++;
        else if (!readDigits())
            return false;

        bool whole = true;
        if (at < end && *at == '.')
        {
            at++;
            whole = false;
            if (!readDigits())
                return false;
        }

        bool negativeExponent = false;
        if (at < end && (*at == 'e' || *at == 'E'))
        {
            at++;
            whole = false;
            if (at < end && (*at == '+' || *at == '-'))
                negativeExponent = *at++ == '-';
            if (!readDigits())
                return false;
        }

        // Whole numbers of up to 15 digits are exact in a double, so they skip the general conversion
        bool negative = *start == '-';
        size_t digits = size_t(at - start) - (negative ? 1 : 0);
        if (whole && digits <= 15)
        {
            int64_t value = 0;
            for (const char* digit = negative ? start + 1 : start; digit < at; digit++)
                value = value * 10 + (*digit - '0');
            lua_pushnumber(L, negative ? -double(value) : double(value));
            return true;
        }

        double value = 0.0;
        std::from_chars_result result = std::from_chars(start, at, value);
        if (result.ec == std::errc::result_out_of_range)
        {
            // Like JavaScript and Python, a number too large for a double is infinite and one too small is zero
            value = negativeExponent ? 0.0 : HUGE_VAL;
            if (negative)
                value = -value;
        }
        else if (result.ec != std::errc() || result.ptr != at)
        {
            at = start;
            return fail("expected a number");
        }

        lua_pushnumber(L, value);
        return true;
    }

    static int hexValue(char c)
    {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    }

    // The four hex digits of a `\u` escape at `at`, or -1
    int readHex4()
    {
        if (end - at < 4)
            return -1;

        int value = 0;
        for (int i = 0; i < 4; i++)
        {
            int digit = hexValue(at[i]);
            if (digit < 0)
                return -1;
            value = value * 16 + digit;
        }
        at += 4;
        return value;
    }

    void appendUtf8(uint32_t codepoint)
    {
        if (codepoint < 0x80)
        {
            scratch.push_back(char(codepoint));
        }
        else if (codepoint < 0x800)
        {
            scratch.push_back(char(0xC0 | (codepoint >> 6)));
            scratch.push_back(char(0x80 | (codepoint & 0x3F)));
        }
        else if (codepoint < 0x10000)
        {
            scratch.push_back(char(0xE0 | (codepoint >> 12)));
            scratch.push_back(char(0x80 | ((codepoint >> 6) & 0x3F)));
            scratch.push_back(char(0x80 | (codepoint & 0x3F)));
        }
        else
        {
            scratch.push_back(char(0xF0 | (codepoint >> 18)));
            scratch.push_back(char(0x80 | ((codepoint >> 12) & 0x3F)));
            scratch.push_back(char(0x80 | ((codepoint >> 6) & 0x3F)));
            scratch.push_back(char(0x80 | (codepoint & 0x3F)));
        }
    }

    bool readEscape()
    {
        // `at` is past the backslash
        if (at == end)
            return fail("a string isn't closed");

        char c = *at++;
        switch (c)
        {
        case '"':
        case '\\':
        case '/':
            scratch.push_back(c);
            return true;
        case 'b':
            scratch.push_back('\b');
            return true;
        case 'f':
            scratch.push_back('\f');
            return true;
        case 'n':
            scratch.push_back('\n');
            return true;
        case 'r':
            scratch.push_back('\r');
            return true;
        case 't':
            scratch.push_back('\t');
            return true;
        case 'u':
            break;
        default:
            at--;
            return fail("expected an escape: \\\" \\\\ \\/ \\b \\f \\n \\r \\t or \\u");
        }

        int unit = readHex4();
        if (unit < 0)
            return fail("expected four hex digits after \\u");

        uint32_t codepoint = uint32_t(unit);
        bool high = unit >= 0xD800 && unit <= 0xDBFF;
        bool lowFollows = high && end - at >= 6 && at[0] == '\\' && at[1] == 'u';
        if (lowFollows)
        {
            const char* save = at;
            at += 2;
            int low = readHex4();
            if (low >= 0xDC00 && low <= 0xDFFF)
                codepoint = 0x10000 + ((uint32_t(unit) - 0xD800) << 10) + (uint32_t(low) - 0xDC00);
            else
                at = save;
        }

        appendUtf8(codepoint);
        return true;
    }

    // Pushes the string at `at`, which starts with its opening quote
    bool readString()
    {
        at++;
        const char* start = at;
        while (at < end && *at != '"' && *at != '\\' && (unsigned char)*at >= 0x20)
            at++;

        if (at < end && *at == '"')
        {
            lua_pushlstring(L, start, size_t(at - start));
            at++;
            return true;
        }

        scratch.assign(start, size_t(at - start));
        while (at < end)
        {
            char c = *at;
            if (c == '"')
            {
                at++;
                lua_pushlstring(L, scratch.data(), scratch.size());
                return true;
            }
            if ((unsigned char)c < 0x20)
                return fail("a string can't hold a control character; write it as an escape such as \\n");

            at++;
            if (c != '\\')
                scratch.push_back(c);
            else if (!readEscape())
                return false;
        }

        return fail("a string isn't closed");
    }

    // Moves the `pending` items on top of the stack into the array whose table is at `table` (0 until it has one, which
    // this creates at `base + 1`). The items go in at `count + 1` onwards.
    void flushItems(int base, int& table, int count, int pending, int sizeHint)
    {
        if (table == 0)
        {
            lua_createtable(L, sizeHint, 0);
            lua_insert(L, base + 1);
            table = base + 1;
        }

        // lua_rawseti pops the top, so the last item goes in first
        for (int i = pending; i >= 1; i--)
            lua_rawseti(L, table, count + i);
    }

    bool readArray(int depth)
    {
        if (depth > kMaxDepth)
            return fail("the text nests arrays and objects too deeply to read");

        at++;
        int base = lua_gettop(L);
        int table = 0;
        int count = 0;
        int pending = 0;

        if (!skipSpace())
            return false;

        while (at < end && *at != ']')
        {
            if (pending == kPendingItems || lua_gettop(L) + 4 > kStackBudget)
            {
                flushItems(base, table, count, pending, (count + pending) * 2);
                count += pending;
                pending = 0;
            }

            if (!roomFor(4) || !readValue(depth))
                return false;
            pending++;

            if (!skipSpace())
                return false;
            if (at < end && *at == ',')
            {
                at++;
                if (!skipSpace())
                    return false;
            }
            else if (at < end && *at != ']')
            {
                return fail("expected ',' or ']' after an array item");
            }
        }

        if (at == end)
            return fail("an array isn't closed with ']'");
        at++;

        flushItems(base, table, count, pending, count + pending);
        count += pending;

        // An empty array keeps saying it's an array when it's written back
        if (count == 0)
        {
            lua_pushvalue(L, arraymeta);
            lua_setmetatable(L, table);
        }
        return true;
    }

    bool readObject(int depth)
    {
        if (depth > kMaxDepth)
            return fail("the text nests arrays and objects too deeply to read");

        at++;
        int base = lua_gettop(L);
        int table = 0;
        int pending = 0;

        if (!skipSpace())
            return false;

        while (at < end && *at != '}')
        {
            if (pending == kPendingItems / 2 || lua_gettop(L) + 6 > kStackBudget)
            {
                flushEntries(base, table, pending, pending * 2);
                pending = 0;
            }

            if (*at != '"')
                return fail("expected a key in double quotes");
            if (!roomFor(6) || !readString())
                return false;

            if (!skipSpace())
                return false;
            if (at == end || *at != ':')
                return fail("expected ':' after a key");
            at++;
            if (!skipSpace() || !readValue(depth))
                return false;
            pending++;

            if (!skipSpace())
                return false;
            if (at < end && *at == ',')
            {
                at++;
                if (!skipSpace())
                    return false;
            }
            else if (at < end && *at != '}')
            {
                return fail("expected ',' or '}' after an object's entry");
            }
        }

        if (at == end)
            return fail("an object isn't closed with '}'");
        at++;

        flushEntries(base, table, pending, pending);
        return true;
    }

    // Moves the `pending` key and value pairs on top of the stack into the object whose table is at `table` (0 until it
    // has one, which this creates at `base + 1`), in the order the text has them, so a repeated key keeps its last value
    void flushEntries(int base, int& table, int pending, int sizeHint)
    {
        if (table == 0)
        {
            lua_createtable(L, 0, sizeHint);
            lua_insert(L, base + 1);
            table = base + 1;
        }

        int first = table + 1;
        for (int i = 0; i < pending; i++)
        {
            lua_pushvalue(L, first + 2 * i);
            lua_pushvalue(L, first + 2 * i + 1);
            lua_rawset(L, table);
        }
        lua_settop(L, table);
    }
};

// The line and column (both from 1) of `at` in `text`
static void lineAndColumn(const char* text, const char* at, int& line, int& column)
{
    line = 1;
    const char* lineStart = text;
    for (const char* c = text; c < at; c++)
    {
        if (*c == '\n')
        {
            line++;
            lineStart = c + 1;
        }
    }
    column = int(at - lineStart) + 1;
}

// What the text holds at `at`, up to the end of its line, for an error
static std::string excerptAt(const char* at, const char* end)
{
    const char* stop = at;
    while (stop < end && *stop != '\n' && *stop != '\r' && size_t(stop - at) < kExcerptLength)
        stop++;
    return std::string(at, size_t(stop - at));
}

} // namespace

int jsonDecode(lua_State* L)
{
    size_t size = 0;
    const char* text = nullptr;
    if (lua_isbuffer(L, 1))
        text = static_cast<const char*>(lua_tobuffer(L, 1, &size));
    else
        text = luaL_checklstring(L, 1, &size);

    lua_settop(L, 1);
    int arraymeta = lua_upvalueindex(1);

    {
        JsonReader reader(L, text, size, arraymeta);
        if (reader.readDocument())
            return 1;

        int line = 0;
        int column = 0;
        lineAndColumn(text, reader.problemAt, line, column);
        std::string excerpt = excerptAt(reader.problemAt, text + size);

        lua_settop(L, 1);
        lua_pushvalue(L, lua_upvalueindex(2));
        if (excerpt.empty())
            lua_pushnil(L);
        else
            lua_pushlstring(L, excerpt.data(), excerpt.size());
        lua_pushfstring(L, "%s at line %d, column %d", reader.problem, line, column);
    }

    // `Error.CannotBeParsed(excerpt, message)`, or the message when the result library isn't open
    if (lua_isnil(L, 2))
        lua_error(L);

    lua_call(L, 2, 1);
    lua_error(L);
}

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

class JsonWriter
{
public:
    JsonWriter(lua_State* L, JsonWriteOptions options)
        : L(L)
        , options(options)
    {
    }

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

private:
    lua_State* L;
    JsonWriteOptions options;
    // The tables being written, outermost first, which a table can't contain
    std::vector<const void*> open;

    bool fail(std::string message)
    {
        problem = std::move(message);
        return false;
    }

    void newline()
    {
        if (!options.pretty)
            return;
        out.push_back('\n');
        out.append(open.size() * 4, ' ');
    }

    void writeNumber(double value)
    {
        if (!isfinite(value))
        {
            out += "null";
            return;
        }

        char buffer[32];
        bool exact = value == double(int64_t(value)) && fabs(value) < 9007199254740992.0 && !(value == 0.0 && signbit(value));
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
        int type = lua_type(L, idx);
        bool printable = (type == LUA_TOBJECT || type == LUA_TUSERDATA) && luaL_getmetafield(L, idx, "__tostring");
        if (!printable)
        {
            if (type == LUA_TOBJECT)
                return fail(std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as JSON; give the class a __tostring");
            return fail(std::string("can't write a ") + lua_typename(L, type) + " as JSON");
        }

        lua_pop(L, 1);
        size_t length = 0;
        const char* text = luaL_tolstring(L, idx, &length);
        writeString(text, length);
        lua_pop(L, 1);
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
        if (open.size() >= size_t(kMaxDepth))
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
            out.append((open.size() - 1) * 4, ' ');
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

} // namespace

int jsonEncode(lua_State* L)
{
    luaL_checkany(L, 1);
    JsonWriteOptions options;
    if (!lua_isnoneornil(L, 2))
    {
        luaL_checktype(L, 2, LUA_TTABLE);
        options.pretty = optionalFlag(L, 2, "pretty");
        options.sorted = optionalFlag(L, 2, "sorted");
    }
    lua_settop(L, 1);

    {
        JsonWriter writer(L, options);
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
