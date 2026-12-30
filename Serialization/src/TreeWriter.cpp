// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "TreeWriter.h"

#include "Codec.h"
#include "Collections.h"
#include "Comments.h"
#include "Utf8.h"
#include "Luau/LuwonNotation.h"

#include "Luau/DenseHash2.h"
#include "Luau/JsoncReader.h"
#include "Luau/Lexer.h"
#include "Luau/LuwonSyntax.h"
#include "Luau/NativeNames.h"

#include <algorithm>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <charconv>
#include <math.h>
#include <optional>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

// Luwu Serialization (rfcs/serialization.md): the writer of the nested text formats, JSON and Luwon. It writes into one
// growing string, reads objects' fields by slot through their class's plan, and hands a class's own `serialize` a writer
// object that writes into the same string.

namespace Luau
{

// A type name with its article for a message: "a function", "an integer". "userdata" takes "a".
static std::string withArticle(const char* typeName)
{
    bool vowelSound = typeName[0] && strchr("aeio", typeName[0]);
    return std::string(vowelSound ? "an " : "a ") + typeName;
}
namespace Serialization
{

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
        // past ASCII: the start of a UTF-8 character, which is checked
        for (int c = 0x80; c < 0x100; c++)
            escapes[c] = 'U';
    }
};

static const EscapeTable kEscapes;

// What a byte needs to be written inside a Luwon string: 0 for itself, 'd' for a three-digit decimal escape, or the letter
// of its short escape. Bytes past ASCII are written as they are.
struct LuwonEscapeTable
{
    char escapes[256];

    LuwonEscapeTable()
    {
        memset(escapes, 0, sizeof(escapes));
        for (int c = 0; c < 0x20; c++)
            escapes[c] = 'd';
        escapes[0x7f] = 'd';
        // past ASCII: the start of a UTF-8 character, which is checked
        for (int c = 0x80; c < 0x100; c++)
            escapes[c] = 'U';
        escapes[int('"')] = '"';
        escapes[int('\\')] = '\\';
        escapes[int('\n')] = 'n';
        escapes[int('\r')] = 'r';
        escapes[int('\t')] = 't';
    }
};

static const LuwonEscapeTable kLuwonEscapes;

// The first byte at or after `from` that a string needs to escape (one below 0x20, `"` or `\`, and 0x7f in Luwon) or that
// starts a character past ASCII, which the writer checks is UTF-8. Strings
// are mostly plain text, so eight bytes are checked at a time, and the rest one by one. It's out of line, so the writers it's
// called from stay small.
LUAU_NOINLINE static size_t findEscapeInWords(const char* text, size_t from, size_t length, const char (&escapes)[256], bool luwon)
{
    size_t i = from;
#if defined(__SSE2__) || defined(_M_X64)
    // x86-64 always has SSE2: sixteen bytes at a time
    const __m128i space = _mm_set1_epi8(0x1f);
    const __m128i quote = _mm_set1_epi8('"');
    const __m128i backslash = _mm_set1_epi8('\\');
    const __m128i erase = _mm_set1_epi8(luwon ? 0x7f : '"');
    for (; i + 16 <= length; i += 16)
    {
        __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text + i));
        // a byte at most 0x1f is its own unsigned minimum with 0x1f
        __m128i control = _mm_cmpeq_epi8(_mm_min_epu8(bytes, space), bytes);
        __m128i matches = _mm_or_si128(
            _mm_or_si128(control, _mm_cmpeq_epi8(bytes, quote)),
            _mm_or_si128(_mm_cmpeq_epi8(bytes, backslash), _mm_cmpeq_epi8(bytes, erase))
        );
        int mask = _mm_movemask_epi8(matches) | _mm_movemask_epi8(bytes);
        if (mask != 0)
            return i + detail::countTrailingZeroes(uint64_t(unsigned(mask)));
    }
#endif
#if (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_MSC_VER)
    const uint64_t ones = 0x0101010101010101ull;
    const uint64_t highs = 0x8080808080808080ull;
    for (; i + 8 <= length; i += 8)
    {
        uint64_t word;
        memcpy(&word, text + i, 8);

        // Each mask sets the high bit of the bytes that match. A borrow can only set bits past the first match, so the
        // lowest set bit is always the first byte to escape.
        uint64_t control = (word - ones * 0x20) & ~word & highs;
        uint64_t quote = word ^ (ones * '"');
        uint64_t backslash = word ^ (ones * '\\');
        uint64_t matches = control | ((quote - ones) & ~quote & highs) | ((backslash - ones) & ~backslash & highs) | (word & highs);
        if (luwon)
        {
            uint64_t erase = word ^ (ones * 0x7f);
            matches |= (erase - ones) & ~erase & highs;
        }
        if (matches != 0)
            return i + detail::countTrailingZeroes(matches) / 8;
    }
#endif
    while (i < length && escapes[(unsigned char)text[i]] == 0)
        i++;
    return i;
}

// findEscapeInWords, but a short string is checked one byte at a time here
static size_t findEscape(const char* text, size_t from, size_t length, const char (&escapes)[256], bool luwon)
{
    if (length - from >= 16)
        return findEscapeInWords(text, from, length, escapes, luwon);

    size_t i = from;
    while (i < length && escapes[(unsigned char)text[i]] == 0)
        i++;
    return i;
}

// A Luwon table holding this many columns or fewer, its indentation included, is written on one line
static constexpr size_t kLuwonLineWidth = 100;
static constexpr size_t kLuwonIndentWidth = 4;

static const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

class TreeWriter;


// The native data of a `serialization.TreeWriter` object: the writer a class's `Fmt.serialize` writes into, or null once
// the encode that made it has ended
struct TreeWriterData
{
    TreeWriter* writer;
};

class TreeWriter
{
public:
    // Called from an encode closure: the caller's options table is at `optionsidx`, and the values the closure keeps are
    // its upvalues. They're held by reference, since a class's `serialize` writes from frames of its own.
    TreeWriter(lua_State* L, WriteOptions options, int optionsidx)
        : L(L)
        , options(options)
        , luwon(options.syntax == TreeSyntax::Luwon)
    {
        optionsRef = lua_ref(L, optionsidx);
        for (int i = 0; i < kEncodeUpvalues; i++)
            upvalueRefs[i] = lua_ref(L, lua_upvalueindex(i + 1));
        plans.emplace(L, upvalueRefs[FormatTrait], upvalueRefs[PlanCache], luwon);
    }

    ~TreeWriter()
    {
        // a serialize function may have kept the writer object
        if (writerData)
            writerData->writer = nullptr;

        lua_unref(L, optionsRef);
        lua_unref(L, writerRef);
        lua_unref(L, keyAnchorRef);
        for (int ref : upvalueRefs)
            lua_unref(L, ref);
    }

    TreeWriter(const TreeWriter&) = delete;
    TreeWriter& operator=(const TreeWriter&) = delete;

    friend TreeWriteResult Luau::Serialization::writeTree(lua_State* L, int valueidx, int optionsidx, const WriteOptions& options);

    std::string out;

    // Why the value couldn't be written, and where in it, written as the path from the top (`value.handler[2]`)
    std::string problem;
    std::string problemPath;

    // Writes the value at `idx`, an absolute index, or sets `problem` and returns false
    bool writeValue(int idx)
    {
        // a tag's address is its payload's
        if (!sharedConsts.empty() && !lua_istag(L, idx))
        {
            auto shared = sharedConsts.find(lua_topointer(L, idx));
            if (shared != sharedConsts.end() && !consts[shared->second].writing)
                return writeConstName(idx, shared->second);
        }

        switch (lua_type(L, idx))
        {
        case LUA_TNIL:
            out += luwon ? "nil" : "null";
            return true;
        case LUA_TSYMNONE:
            out += luwon ? "None" : "null";
            return true;
        case LUA_TBOOLEAN:
            out += lua_toboolean(L, idx) ? "true" : "false";
            return true;
        case LUA_TNUMBER:
            writeNumber(lua_tonumber(L, idx));
            return true;
        case LUA_TINTEGER:
        case LUA_THEAPINTEGER:
        {
            // Luwu Integers (rfcs/integers.md): Luwon writes an integer's literal (`7u8`, `-5int`, `integer.dynamic.max`).
            // JSON writes its digits, since a JSON number can be any length, and can't write the limits of `int`.
            size_t length = 0;
            lua_pushintegerliteral(L, idx);
            const char* literal = lua_tolstring(L, -1, &length);
            size_t sign = literal[0] == '-' ? 1 : 0;
            size_t digits = sign + strspn(literal + sign, "0123456789");
            bool limit = digits == sign;
            bool smallest = limit && strcmp(literal, "integer.dynamic.min") == 0;
            if (luwon)
                out.append(literal, length);
            else if (!limit)
                out.append(literal, digits);
            lua_pop(L, 1);

            if (limit && !luwon)
                return fail(
                    smallest ? "can't write integer.dynamic.min as JSON: an int has no smallest value"
                             : "can't write integer.dynamic.max as JSON: an int has no largest value"
                );
            return true;
        }
        case LUA_TSTRING:
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, idx, &length);
            return writeString(text, length);
        }
        case LUA_TVECTOR:
            writeVector(lua_tovector(L, idx));
            return true;
        case LUA_TBUFFER:
        {
            size_t length = 0;
            const unsigned char* bytes = static_cast<const unsigned char*>(lua_tobuffer(L, idx, &length));
            if (luwon)
            {
                out += "buffer.fromstring(";
                writeString(reinterpret_cast<const char*>(bytes), length);
                out.push_back(')');
            }
            else
                writeBase64(bytes, length);
            return true;
        }
        case LUA_TTABLE:
            return luwon ? writeLuwonTable(idx) : writeTable(idx);
        default:
            return writeOther(idx);
        }
    }

    // Luwu Serialization (rfcs/serialization.md): the writes a class's `Fmt.serialize` makes through its writer object.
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

        beforeItem(frame.first);
        frame.first = false;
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
        if (depth() >= size_t(kJsonMaxDepth))
            return fail("tables nest too deeply to write");

        openContainer(object ? '{' : '[');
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
        beforeItem(frame.first);
        frame.first = false;
        frame.keyWritten = true;
        return writeKey(idx);
    }

    bool streamClose()
    {
        if (calls.empty() || stream.size() == calls.back().frameBase)
            return fail("nothing is open to close");

        StreamFrame frame = stream.back();
        if (frame.keyWritten)
            return fail("the last key of the map has no value");

        closeContainer(frame.object ? '}' : ']', !frame.first);
        stream.pop_back();
        open.pop_back();
        return true;
    }

    // Writes the fields of the object at `idx`, for `Fmt.serialize`'s default
    bool streamFields(int idx)
    {
        bool running = !calls.empty() && calls.back().object == lua_topointer(L, idx);
        return streamBeforeValue() && writeFields(idx, running);
    }


private:
    lua_State* L;
    WriteOptions options;
    bool luwon;

    // The encode closure's upvalues (EncodeUpvalue), counted from 0
    enum Upvalue
    {
        VecClass,
        VecDequeClass,
        OrderedMapClass,
        TextClass,
        FormatTrait,
        WriterClass,
        PlanCache,
        TaggedClass,
    };
    int upvalueRefs[kEncodeUpvalues] = {};
    int optionsRef = LUA_NOREF;
    // Whether optionsRef holds the effective `lossless` yet (pushSerializeOptions)
    bool serializeOptionsChecked = false;
    std::optional<FieldPlans> plans;
    // The tables being written, outermost first, which a table can't contain. A map or array that a serialize function
    // opened is a null entry.
    std::vector<const void*> open;
    // How many bundles are being written, which count toward kJsonMaxDepth without indenting what's in them
    size_t openBundles = 0;
    // The args tables of the serialization.Tagged values being written, which can't contain their Tagged. They count
    // toward kJsonMaxDepth without indenting what's in them.
    std::vector<const void*> openTagged;

    // How deeply the value being written is nested, for kJsonMaxDepth
    size_t depth() const
    {
        return open.size() + openBundles + openTagged.size();
    }

    // A map or array a serialize function opened
    struct StreamFrame
    {
        bool object;
        bool first;
        bool keyWritten;
    };

    // A class's `Fmt.serialize` that is running: where its maps and arrays start in `stream`, whether it wrote its
    // value, and the object it writes
    struct Call
    {
        size_t frameBase;
        bool wrote;
        const void* object;
    };

    // Luwu Tags (rfcs/tags.md): the declaration of a tag the text uses
    struct WrittenTag
    {
        int id;
        // the name of the declared field, or ""
        std::string field;
        // false for a tag that holds a value and implements a trait or has a `with` body: a data file can't declare its functions
        bool declarable;
    };

    std::vector<StreamFrame> stream;
    std::vector<Call> calls;

    // JSONC: the stack index of the comments of the items of the table being written (Comments.h), or 0
    int itemComments = 0;
    // Luwon: the tags with a namespace written so far, by class name
    std::map<std::string, std::string> declaredTags;
    // Luwu Tags (rfcs/tags.md): the tags written so far, by name
    std::map<std::string, WrittenTag> writtenTags;

    // Sets `itemComments` to 0 for a scope, and back to what it was when the scope ends
    struct CommentsOff
    {
        int& comments;
        int saved;

        explicit CommentsOff(int& comments)
            : comments(comments)
            , saved(comments)
        {
            comments = 0;
        }

        ~CommentsOff()
        {
            comments = saved;
        }
    };
    // JSONC: the comment after the item just written, which goes after the comma that follows it
    std::string pendingAfter;
    // JSONC: the comment after the item being written, until its value is
    std::string afterItem;

    // A Luwon table being written: where its `{` is in `out`, where its items begin in `luwonItems`, and whether an item
    // spans lines or has comments. It's written on one line, and moves each item to a line of its own when it closes if
    // they don't fit.
    struct LuwonLayout
    {
        size_t start;
        size_t firstItem;
        bool multiline;
    };
    std::vector<LuwonLayout> layouts;
    // An item of an open Luwon table: where it starts in `out`, its comments above included, and the comment after it,
    // which goes after its comma
    struct LuwonItem
    {
        size_t start;
        std::string after;
    };
    // The items of the open Luwon tables, the innermost table's last. A table's items are all written before the next
    // item of the table holding it starts.
    std::vector<LuwonItem> luwonItems;


    // Luwon: a table or object the value holds in more than one place, or one a decoded file declared as a const, written
    // once as a const
    struct SharedConst
    {
        // the key the value was first found under, which names the const when it can, or the name the file gave it
        std::string hint;
        // `const <name> = ` goes before it once names are chosen
        std::string text;
        bool defined = false;
        bool writing = false;
        // a file declared it under `hint`, with these comments
        bool named = false;
        std::vector<std::string> above;
        std::string after;
    };

    // Luwon: a const a decoded file declared, with the comments above it and after it on its line
    struct FileConst
    {
        std::string name;
        std::vector<std::string> above;
        std::string after;
        // a scalar's value as Luwon writes it
        std::string text;
    };
    // The consts holding strings, numbers and other values that aren't tables or objects, in the file's order
    std::vector<FileConst> fileScalars;
    // The stack index of a table of their values by name, or 0
    int fileScalarValues = 0;
    // The consts holding tables and objects, by the value's identity
    std::unordered_map<const void*, FileConst> fileContainers;
    // The file's type and `declare` statements, as written, and the classes they declare
    std::string fileDeclarations;
    std::unordered_set<std::string> fileDeclaredClasses;
    // The stack index of the names of the consts the items of the Luwon table being written are written as, or 0
    int itemRefs = 0;

    // Reads what a table decoded from a file carries for writing the file back: its consts and declarations
    bool loadFile(int root)
    {
        bool foreign = false;
        if (!lua_istable(L, root) || !pushCommentMetatable(L, root, foreign))
            return true;
        int meta = lua_gettop(L);

        if (lua_rawgetfield(L, meta, "declarations") == LUA_TTABLE)
        {
            for (int i = 1; lua_rawgeti(L, -1, i) == LUA_TSTRING; i++)
            {
                fileDeclarations += lua_tostring(L, -1);
                fileDeclarations += "\n";
                lua_pop(L, 1);
            }
        }
        lua_settop(L, meta);
        if (lua_rawgetfield(L, meta, "declared") == LUA_TTABLE)
        {
            for (int iter = 0; (iter = lua_rawiter(L, -1, iter)) >= 0;)
            {
                if (lua_type(L, -2) == LUA_TSTRING)
                    fileDeclaredClasses.insert(lua_tostring(L, -2));
                lua_pop(L, 2);
            }
        }
        lua_settop(L, meta);

        if (lua_rawgetfield(L, meta, "consts") != LUA_TTABLE)
        {
            lua_settop(L, meta - 1);
            return true;
        }
        int list = lua_gettop(L);
        // the values stay on the stack below what's written, for the items written as their names
        lua_newtable(L);
        lua_replace(L, meta);
        fileScalarValues = meta;

        for (int i = 1; lua_rawgeti(L, list, i) == LUA_TTABLE; i++)
        {
            int entry = lua_gettop(L);
            FileConst file;
            lua_rawgetfield(L, entry, "name");
            file.name = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_rawgetfield(L, entry, "after");
            file.after = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            if (lua_rawgetfield(L, entry, "above") == LUA_TTABLE)
            {
                for (int j = 1; lua_rawgeti(L, -1, j) == LUA_TSTRING; j++)
                {
                    file.above.push_back(lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
            }
            lua_settop(L, entry);
            if (!isLuwonName(file.name))
            {
                lua_settop(L, list);
                continue;
            }

            lua_rawgetfield(L, entry, "value");
            int value = lua_gettop(L);
            int type = lua_type(L, value);
            if (type == LUA_TTABLE || type == LUA_TOBJECT || type == LUA_TBUFFER)
            {
                fileContainers[lua_topointer(L, value)] = std::move(file);
                lua_settop(L, list);
                continue;
            }

            std::string saved;
            std::swap(saved, out);
            bool written = writeValue(value);
            std::swap(saved, out);
            if (!written)
                return false;
            file.text = std::move(saved);
            lua_pushvalue(L, value);
            lua_rawsetfield(L, fileScalarValues, file.name.c_str());
            takenNames.insert(file.name);
            fileScalars.push_back(std::move(file));
            lua_settop(L, list);
        }
        lua_settop(L, list - 1);
        return true;
    }

    // Writes the name of the const the item at `key` was written as when its value at `value` is still that const's
    void pushItemRefs(int idx)
    {
        bool foreign = false;
        itemRefs = 0;
        if (fileScalarValues == 0 || !pushCommentMetatable(L, idx, foreign))
            return;
        if (lua_rawgetfield(L, -1, "refs") != LUA_TTABLE)
        {
            lua_pop(L, 2);
            return;
        }
        lua_remove(L, -2);
        itemRefs = lua_gettop(L);
    }

    bool writeConstRef(int key, int value)
    {
        if (itemRefs == 0)
            return false;

        int top = lua_gettop(L);
        lua_pushvalue(L, key);
        if (lua_rawget(L, itemRefs) != LUA_TSTRING)
        {
            lua_settop(L, top);
            return false;
        }
        std::string name = lua_tostring(L, -1);
        lua_rawgetfield(L, fileScalarValues, name.c_str());
        bool same = lua_rawequal(L, -1, value);
        lua_settop(L, top);
        if (same)
            out += name;
        return same;
    }
    std::vector<SharedConst> consts;
    // The index in `consts` of each shared table or object
    std::unordered_map<const void*, size_t> sharedConsts;
    // The consts in the order they're defined, each after the consts it uses
    std::vector<size_t> constOrder;
    // The names the text calls or reads, which a const can't take
    std::unordered_set<std::string> takenNames;

    // A const's name is written as kConstMark, its index and kConstMark until names are chosen. Luwon's writer escapes
    // the byte in strings, and it's never in a name.
    static constexpr char kConstMark = '\x01';

    // How many places each table or object was found in, and the key it was first found under. The key is a copy: a
    // class's `config` runs during counting and can delete the key and collect it.
    struct Reach
    {
        size_t count = 0;
        std::string hint;
    };

    // Finds the tables and objects the value at `idx` holds in more than one place and makes each a const. It follows
    // tables, the fields of objects with the default `serialize` and `serialization.Tagged` arguments, but runs no
    // class's `serialize`: a value only one of those writes is written in place.
    void findSharedValues(int idx)
    {
        std::unordered_map<const void*, Reach> reached;
        std::vector<const void*> order;
        countReferences(idx, "", 0, reached, order);
        for (const void* identity : order)
        {
            const Reach& reach = reached[identity];
            auto file = fileContainers.find(identity);
            if (file != fileContainers.end())
            {
                sharedConsts[identity] = consts.size();
                consts.push_back({file->second.name, "", false, false, true, file->second.above, file->second.after});
                continue;
            }
            if (reach.count < 2)
                continue;
            sharedConsts[identity] = consts.size();
            consts.push_back({std::string(reach.hint), "", false, false, false, {}, ""});
        }
    }

    void countReferences(
        int idx,
        std::string_view hint,
        size_t level,
        std::unordered_map<const void*, Reach>& reached,
        std::vector<const void*>& order
    )
    {
        int type = lua_type(L, idx);
        bool shareable = type == LUA_TTABLE || (type == LUA_TOBJECT && (isTagged(idx) || collectionOf(idx) != Collection::None || implementsFormat(idx)));
        if (!shareable)
            return;

        const void* identity = lua_topointer(L, idx);
        Reach& reach = reached[identity];
        if (reach.count++ > 0)
            return;
        reach.hint = hint;
        order.push_back(identity);
        // the writer reports values nested too deeply
        if (level >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 6))
            return;

        int top = lua_gettop(L);
        if (type == LUA_TTABLE)
        {
            // only tables and objects can be shared, so only they are pushed
            lua_Scalar key;
            lua_Scalar value;
            for (int iter = 0; (iter = lua_rawiterscalars(L, idx, iter, &key, &value)) >= 0;)
            {
                if (value.type != LUA_TTABLE && value.type != LUA_TOBJECT)
                    continue;
                lua_rawiter(L, idx, iter - 1);
                std::string_view hint = key.type == LUA_TSTRING ? std::string_view(key.string, key.length) : std::string_view();
                countReferences(lua_gettop(L), hint, level + 1, reached, order);
                lua_settop(L, top);
            }
            return;
        }

        if (isTagged(idx))
        {
            lua_getfield(L, idx, "args");
            if (lua_istable(L, -1))
            {
                int args = lua_gettop(L);
                for (int i = 1; i <= lua_objlen(L, args); i++)
                {
                    lua_rawgeti(L, args, i);
                    countReferences(lua_gettop(L), "", level + 1, reached, order);
                    lua_settop(L, args);
                }
            }
            lua_settop(L, top);
            return;
        }

        if (!implementsFormat(idx) || lua_isopaque(L, idx))
            return;
        pushUpvalue(FormatTrait);
        lua_getqualified(L, idx, -1, "serialize");
        bool defaultFields = lua_tocfunction(L, -1) == codecSerializeFields;
        lua_settop(L, top);
        if (!defaultFields || !plans->pushPlan(idx))
            return;

        int plan = lua_gettop(L);
        int entries = lua_objlen(L, plan) / 2;
        for (int i = 0; i < entries; i++)
        {
            lua_rawgeti(L, plan, 2 * i + 1);
            int slot = int(lua_tonumber(L, -1));
            lua_rawgeti(L, plan, 2 * i + 2);
            size_t length = 0;
            const char* field = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : "";
            std::string fieldName(field, length);
            lua_settop(L, plan);
            lua_getfieldslot(L, idx, slot);
            countReferences(lua_gettop(L), fieldName, level + 1, reached, order);
            lua_settop(L, plan);
        }
        lua_settop(L, top);
    }

    // The name of the class of the object at `idx` with its first letter in lowercase, which names a const of one with no
    // key: `const point = Point(1, 2)`
    std::string classHint(int idx)
    {
        std::string name;
        if (isTagged(idx))
        {
            lua_getfield(L, idx, "name");
            if (lua_type(L, -1) == LUA_TSTRING)
                name = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        else if (const char* className = lua_getclassname(L, idx))
        {
            name = className;
        }

        name = name.substr(name.find_last_of('.') == std::string::npos ? 0 : name.find_last_of('.') + 1);
        if (!name.empty())
            name[0] = char(tolower((unsigned char)name[0]));
        return name;
    }

    // Writes the name of the const for the shared value at `idx`, writing the const first if this is its first use
    bool writeConstName(int idx, size_t index)
    {
        if (!consts[index].defined && !defineConst(idx, index))
            return false;

        out.push_back(kConstMark);
        out += std::to_string(index);
        out.push_back(kConstMark);
        return true;
    }

    // The text of a const being written, which goes on its own, outside the tables being laid out
    struct ConstDefinition
    {
        TreeWriter& writer;
        SharedConst& shared;
        std::string out;
        std::vector<LuwonLayout> layouts;
        std::vector<LuwonItem> luwonItems;

        ConstDefinition(TreeWriter& writer, SharedConst& shared)
            : writer(writer)
            , shared(shared)
        {
            std::swap(out, writer.out);
            std::swap(layouts, writer.layouts);
            std::swap(luwonItems, writer.luwonItems);
            shared.writing = true;
        }

        ~ConstDefinition()
        {
            std::swap(out, writer.out);
            std::swap(layouts, writer.layouts);
            std::swap(luwonItems, writer.luwonItems);
            shared.writing = false;
        }

        ConstDefinition(const ConstDefinition&) = delete;
        ConstDefinition& operator=(const ConstDefinition&) = delete;
    };

    // Writes the shared value at `idx` as the text of its const
    bool defineConst(int idx, size_t index)
    {
        if (consts[index].hint.empty() && lua_type(L, idx) == LUA_TOBJECT)
            consts[index].hint = classHint(idx);

        std::string text;
        {
            ConstDefinition definition(*this, consts[index]);
            if (!writeValue(idx))
                return false;
            text = std::move(out);
        }

        consts[index].text = std::move(text);
        consts[index].defined = true;
        constOrder.push_back(index);
        return true;
    }

    // Chooses each const's name: the key it was first found under when that's a name the text doesn't use, and `shared`
    // otherwise, with a number after it when it's taken
    std::vector<std::string> nameConsts()
    {
        for (const char* name : {"vector", "buffer", "None", "none", "const", "continue", "export", "type", "declare", "class", "trait", "tag", "collections"})
            takenNames.insert(name);
        for (const LuwonBuiltinClass& builtin : luwonBuiltinClasses())
            takenNames.insert(builtin.library);

        std::vector<std::string> names(consts.size());
        for (size_t index : constOrder)
        {
            if (!consts[index].named)
                continue;
            names[index] = consts[index].hint;
            takenNames.insert(names[index]);
        }
        for (size_t index : constOrder)
        {
            if (consts[index].named)
                continue;
            const std::string& hint = consts[index].hint;
            std::string base = isLuwonName(hint) ? hint : "shared";
            std::string name = base;
            for (int n = 2; takenNames.count(name); n++)
                name = base + "_" + std::to_string(n);
            takenNames.insert(name);
            names[index] = std::move(name);
        }
        return names;
    }

    // `text` with each const's mark replaced by its name
    static std::string withConstNames(const std::string& text, const std::vector<std::string>& names)
    {
        std::string result;
        result.reserve(text.size());
        size_t start = 0;
        for (size_t mark = text.find(kConstMark); mark != std::string::npos; mark = text.find(kConstMark, start))
        {
            size_t end = text.find(kConstMark, mark + 1);
            LUAU_ASSERT(end != std::string::npos);
            result.append(text, start, mark - start);
            result += names[size_t(strtoull(text.c_str() + mark + 1, nullptr, 10))];
            start = end + 1;
        }
        result.append(text, start, std::string::npos);
        return result;
    }

    // A const's declaration with its comments
    static bool appendConst(
        std::string& declarations,
        const std::string& name,
        const std::string& text,
        const std::vector<std::string>& above,
        const std::string& after
    )
    {
        for (const std::string& comment : above)
        {
            std::optional<std::string> written = luwonCommentText(comment);
            if (!written)
                return false;
            declarations += *written + "\n";
        }
        declarations += "const " + name + " = " + text;
        if (!after.empty())
        {
            std::optional<std::string> written = luwonCommentText(after);
            if (!written)
                return false;
            declarations += " " + *written;
        }
        declarations += "\n";
        return true;
    }

    // Puts the file's declarations and the const declarations ahead of the `return`, and the consts' names in `out`
    bool writeConstDeclarations()
    {
        if (constOrder.empty() && fileScalars.empty() && fileDeclarations.empty())
            return true;

        std::vector<std::string> names = nameConsts();
        std::string declarations = fileDeclarations;
        for (const FileConst& file : fileScalars)
        {
            if (!appendConst(declarations, file.name, file.text, file.above, file.after))
                return fail("can't write a comment that isn't one whole comment");
        }
        for (size_t index : constOrder)
        {
            const SharedConst& shared = consts[index];
            if (!appendConst(declarations, names[index], withConstNames(shared.text, names), shared.above, shared.after))
                return fail("can't write a comment that isn't one whole comment");
        }
        out = declarations + "\n" + withConstNames(out, names);
        return true;
    }

    // The writer object serialize functions get, once it's made
    int writerRef = LUA_NOREF;
    TreeWriterData* writerData = nullptr;

    // Pushes one of the encode closure's upvalues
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

    // Opens a table, array or map. JSON writes `bracket`, and Luwon starts a layout.
    void openContainer(char bracket)
    {
        if (!luwon)
        {
            out.push_back(bracket);
            return;
        }

        layouts.push_back({out.size(), luwonItems.size(), false});
        out.push_back('{');
    }

    // Before an item or entry of the innermost open container: the separator, unless it's the first
    void beforeItem(bool first)
    {
        if (!luwon)
        {
            if (!first)
                out.push_back(',');
            flushAfter();
            newline();
            return;
        }

        out += first ? " " : ", ";
        luwonItems.push_back({out.size(), ""});
    }

    // Closes the innermost open container
    void closeContainer(char bracket, bool hadItems)
    {
        if (luwon)
            closeLuwonLayout();
        else
            closeWith(bracket, hadItems);
    }

    // Closes the innermost Luwon table: `{}` when it's empty, `{ a, b }` when it fits on one line, and each item on a
    // line of its own, one level in, otherwise
    void closeLuwonLayout()
    {
        LuwonLayout layout = layouts.back();
        layouts.pop_back();
        size_t items = luwonItems.size() - layout.firstItem;
        if (items == 0)
        {
            out.push_back('}');
            return;
        }

        // `{ a, b }` is the text so far and ` }`, at the table's indentation
        size_t depth = layouts.size();
        size_t width = depth * kLuwonIndentWidth + (out.size() - layout.start) + 2;
        bool fits = !layout.multiline && width <= kLuwonLineWidth;
        if (fits)
        {
            out += " }";
            luwonItems.resize(layout.firstItem);
            return;
        }

        // `{\n`, then each item one level in with its comma and comment and `\n`, then `}` at the table's indentation. The
        // items are moved into place from the last, since each moves right.
        size_t indent = (depth + 1) * kLuwonIndentWidth;
        size_t oldSize = out.size();
        size_t newSize = layout.start + 2 + depth * kLuwonIndentWidth + 1;
        for (size_t i = layout.firstItem; i < luwonItems.size(); i++)
        {
            size_t end = i + 1 < luwonItems.size() ? luwonItems[i + 1].start - 2 : oldSize;
            size_t after = luwonItems[i].after.empty() ? 0 : luwonItems[i].after.size() + 1;
            newSize += indent + (end - luwonItems[i].start) + 1 + after + 1;
        }

        out.resize(newSize);
        char* text = out.data();
        size_t at = newSize;
        text[--at] = '}';
        at -= depth * kLuwonIndentWidth;
        memset(text + at, ' ', depth * kLuwonIndentWidth);
        for (size_t i = luwonItems.size(); i-- > layout.firstItem;)
        {
            size_t start = luwonItems[i].start;
            size_t end = i + 1 < luwonItems.size() ? luwonItems[i + 1].start - 2 : oldSize;
            text[--at] = '\n';
            const std::string& comment = luwonItems[i].after;
            if (!comment.empty())
            {
                at -= comment.size();
                memcpy(text + at, comment.data(), comment.size());
                text[--at] = ' ';
            }
            text[--at] = ',';
            at -= end - start;
            memmove(text + at, text + start, end - start);
            at -= indent;
            memset(text + at, ' ', indent);
        }
        LUAU_ASSERT(at == layout.start + 2);
        text[layout.start] = '{';
        text[layout.start + 1] = '\n';
        luwonItems.resize(layout.firstItem);
        if (!layouts.empty())
            layouts.back().multiline = true;
    }

    void writeNumber(double value)
    {
        if (luwon)
        {
            if (isnan(value))
                out += "0 / 0";
            else if (isinf(value))
                out += value < 0 ? "-1 / 0" : "1 / 0";
            else
                appendLuwonNumber(out, value);
            return;
        }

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
        if (luwon)
        {
            // a fourth component that's 0 isn't written, as `vector.create` takes three
            int count = LUA_VECTOR_SIZE == 4 && v[LUA_VECTOR_SIZE - 1] != 0.0f ? 4 : 3;
            out += "vector.create(";
            for (int i = 0; i < count; i++)
            {
                if (i > 0)
                    out += ", ";
                writeNumber(double(v[i]));
            }
            out.push_back(')');
            return;
        }

        out.push_back('[');
        for (int i = 0; i < LUA_VECTOR_SIZE; i++)
        {
            if (i > 0)
                out += options.pretty ? ", " : ",";
            writeNumber(double(v[i]));
        }
        out.push_back(']');
    }

    // Writes a string, or fails for one JSON can't hold: JSON text is UTF-8, and a string that isn't has no JSON form
    bool writeString(const char* text, size_t length)
    {
        if (luwon)
        {
            writeLuwonString(text, length);
            return true;
        }

        size_t first = findEscape(text, 0, length, kEscapes.escapes, false);
        if (first == length)
        {
            appendQuoted(text, length);
            return true;
        }

        out.push_back('"');
        size_t start = 0;
        size_t i = first;
        while (i < length)
        {
            char escape = kEscapes.escapes[(unsigned char)text[i]];
            if (escape == 'U')
            {
                size_t character = utf8CharacterLength(reinterpret_cast<const unsigned char*>(text + i), length - i);
                if (character == 0)
                {
                    return fail(format(
                        "can't write a string that isn't valid UTF-8 as JSON: byte 0x%02x at offset %zu isn't part of a UTF-8 character",
                        unsigned((unsigned char)text[i]),
                        i
                    ));
                }
                i = findEscape(text, i + character, length, kEscapes.escapes, false);
                continue;
            }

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
            i = findEscape(text, i + 1, length, kEscapes.escapes, false);
        }
        out.append(text + start, length - start);
        out.push_back('"');
        return true;
    }

    // Writes a string with nothing to escape between quotes
    void appendQuoted(const char* text, size_t length)
    {
        out.push_back('"');
        out.append(text, length);
        out.push_back('"');
    }

    // Writes a Luwon string. A Luwu string can hold any bytes, but Luwon text is UTF-8, so a byte that isn't part of a
    // UTF-8 character is written as a decimal escape (`\255`).
    void writeLuwonString(const char* text, size_t length)
    {
        size_t first = findEscape(text, 0, length, kLuwonEscapes.escapes, true);
        if (first == length)
        {
            appendQuoted(text, length);
            return;
        }

        out.push_back('"');
        size_t start = 0;
        size_t i = first;
        while (i < length)
        {
            unsigned char c = (unsigned char)text[i];
            char escape = kLuwonEscapes.escapes[c];
            if (escape == 'U')
            {
                size_t character = utf8CharacterLength(reinterpret_cast<const unsigned char*>(text + i), length - i);
                if (character != 0)
                {
                    i = findEscape(text, i + character, length, kLuwonEscapes.escapes, true);
                    continue;
                }
                escape = 'd';
            }

            out.append(text + start, i - start);
            start = i + 1;
            out.push_back('\\');
            if (escape == 'd')
            {
                out.push_back(char('0' + c / 100));
                out.push_back(char('0' + c / 10 % 10));
                out.push_back(char('0' + c % 10));
            }
            else
            {
                out.push_back(escape);
            }
            i = findEscape(text, i + 1, length, kLuwonEscapes.escapes, true);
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

    // The syntax's name in errors
    const char* syntaxName() const
    {
        return luwon ? "Luwon" : "JSON";
    }

    // An object, userdata or anything else that isn't data. JSON writes it as its `__tostring` when it has one.
    bool writeOther(int idx)
    {
        // room for the class lookups below: a bundle's values were pushed right up to the frame's limit
        if (!lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int type = lua_type(L, idx);
        if (std::optional<bool> written = writeTypeValue(idx))
            return *written;
        if (type == LUA_TOBJECT && lua_isopaque(L, idx))
            return fail(std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as " + syntaxName() + ": it's opaque");
        Collection collection = collectionOf(idx);
        if (collection != Collection::None)
            return writeCollection(idx, collection);
        if (type == LUA_TOBJECT && implementsFormat(idx))
            return writeSerialized(idx);
        if (luwon && lua_istag(L, idx))
            return writeLuwuTag(idx);
        if (luwon && isTagged(idx))
            return writeTagged(idx);
        if (isTagged(idx))
            return writeTaggedJson(idx);
        int base = lua_gettop(L);
        int bundled = type == LUA_TOBJECT ? lua_unpackbundle(L, idx) : -1;
        if (bundled >= 0)
            return writeBundle(base, bundled);

        bool printable = !luwon && (type == LUA_TOBJECT || type == LUA_TUSERDATA) && luaL_getmetafield(L, idx, "__tostring");
        if (!printable)
        {
            std::string format = "serialization." + plans->formatName;
            if (type == LUA_TOBJECT && luwon)
                return fail(std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as Luwon; implement " + format);
            if (type == LUA_TOBJECT)
                return fail(
                    std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as JSON; implement " + format +
                    " or give the class a __tostring"
                );
            return fail(std::string("can't write ") + withArticle(lua_typename(L, type)) + " as " + syntaxName());
        }

        lua_pop(L, 1);
        size_t length = 0;
        const char* text = luaL_tolstring(L, idx, &length);
        bool written = writeString(text, length);
        lua_pop(L, 1);
        return written;
    }

    // Pushes the options a class's `serialize` gets: the caller's, with `lossless` set to what this encode does. A copy is
    // made the first time a format's default makes them differ.
    void pushSerializeOptions()
    {
        if (!serializeOptionsChecked)
        {
            lua_getref(L, optionsRef);
            int caller = lua_gettop(L);
            lua_getfield(L, caller, "lossless");
            bool matches = lua_type(L, -1) == LUA_TBOOLEAN && bool(lua_toboolean(L, -1)) == options.lossless;
            lua_pop(L, 1);
            if (!matches)
            {
                lua_newtable(L);
                for (int iter = 0; (iter = lua_rawiter(L, caller, iter)) >= 0;)
                    lua_rawset(L, -3);
                lua_pushboolean(L, options.lossless);
                lua_setfield(L, -2, "lossless");
                lua_unref(L, optionsRef);
                optionsRef = lua_ref(L, -1);
            }
            lua_settop(L, caller - 1);
            serializeOptionsChecked = true;
        }
        lua_getref(L, optionsRef);
    }

    // Whether the object at `idx` implements the format
    bool implementsFormat(int idx)
    {
        pushUpvalue(FormatTrait);
        bool implements = lua_istrait(L, -1) && lua_classimplements(L, idx, -1);
        lua_pop(L, 1);
        return implements;
    }

    // Writes the object at `idx`, whose class implements the format, through its `Fmt.serialize`. The default writes the
    // fields directly; a class's own version gets the writer object. Luwon writes the class's tag around what a class's
    // version writes: `Hex("ff00ff")`, or `Cat { ... }` for a map.
    bool writeSerialized(int idx)
    {
        pushUpvalue(FormatTrait);
        lua_getqualified(L, idx, -1, "serialize");
        lua_remove(L, -2);
        if (lua_tocfunction(L, -1) == codecSerializeFields)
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
        size_t valueStart = 0;
        bool wrapped = false;
        if (luwon)
        {
            if (!plans->pushPlan(idx))
                return fail(plans->problem);
            wrapped = options.lossless && lua_rawgetfield(L, -1, "tag") == LUA_TSTRING;
            if (wrapped && !writeTag(-1))
                return false;
            lua_settop(L, fn);
            if (wrapped)
                out.push_back('(');
            valueStart = out.size();
        }

        pushWriterObject();
        open.push_back(object);
        calls.push_back({stream.size(), false, object});

        lua_pushvalue(L, fn);
        lua_pushvalue(L, idx);
        pushSerializeOptions();
        lua_getref(L, writerRef);
        lua_call(L, 3, 0);
        lua_settop(L, fn - 1);

        // One table argument is written as `Cat { ... }`
        if (wrapped && valueStart < out.size() && out[valueStart] == '{')
            out[valueStart - 1] = ' ';
        else if (wrapped)
            out.push_back(')');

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
        writerData = static_cast<TreeWriterData*>(lua_tonativeobject(L, -1));
        writerData->writer = this;
        writerRef = lua_ref(L, -1);
        lua_pop(L, 1);
    }

    // Writes the object at `idx` as its named fields, in the order of their plan: the default for a class that implements
    // the format. Implementing it lets the format hold the private fields too. `selfSerializing` is set when the object's
    // own serialize function asked for its fields, so it's already in `open`.
    bool writeFields(int idx, bool selfSerializing = false)
    {
        // an object's fields carry no comments, whatever table holds it, and aren't written as consts' names
        CommentsOff noComments{itemComments};
        CommentsOff noRefs{itemRefs};
        // `obj:Json:serialize(...)` reaches here without writeOther, which refuses opaque objects
        if (lua_isopaque(L, idx))
            return fail(std::string("can't write an object of class '") + lua_getclassname(L, idx) + "' as " + syntaxName() + ": it's opaque");

        const void* object = lua_topointer(L, idx);
        if (!selfSerializing && std::find(open.begin(), open.end(), object) != open.end())
            return fail("an object can't contain itself");
        if (depth() >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int top = lua_gettop(L);
        if (!plans->pushPlan(idx))
            return fail(plans->problem);
        int plan = lua_gettop(L);
        int entries = lua_objlen(L, plan) / 2;
        if (luwon)
        {
            open.push_back(object);
            bool written = writeLuwonFields(idx, plan, entries);
            open.pop_back();
            lua_settop(L, top);
            return written;
        }

        // A lossless encode writes `{ "$tag": tag, "fields": { ... } }`, which decoding recognizes the class by. A class
        // without a `__tag` is tagged with its name.
        bool tagged = options.lossless;
        if (tagged)
        {
            if (lua_rawgetfield(L, plan, "tag") != LUA_TSTRING)
            {
                lua_pop(L, 1);
                lua_pushstring(L, lua_getclassname(L, idx));
            }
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

    // Luwu Tags (rfcs/tags.md): writes a tag the way Luwu code makes one: `Common`, or `Score(3)` with a value. The file
    // declares every tag in the text except the ones that hold a value and have functions. A decode gets those tags from
    // `options.classes`.
    bool writeLuwuTag(int idx)
    {
        const char* name = lua_gettagname(L, idx);
        if (!isLuwonName(name))
            return fail(std::string("can't write the tag '") + name + "' as Luwon: its name isn't a name a data file can declare");

        const char* field = lua_gettagfield(L, idx);
        int top = lua_gettop(L);
        int hasfunctions = 0;
        lua_getclassdatashape(L, idx, &hasfunctions);
        lua_settop(L, top);
        WrittenTag tag = {lua_tagid(L, idx), field ? field : "", /* declarable= */ !field || !hasfunctions};
        auto [found, added] = writtenTags.try_emplace(name, tag);
        if (!added && found->second.id != tag.id)
            return fail(std::string("two tags in this value are named '") + name + "'; rename one of them");
        takenNames.insert(name);
        out += name;

        if (lua_gettagpayload(L, idx) == LUA_TNONE)
            return true;
        if (depth() >= size_t(kJsonMaxDepth))
        {
            lua_settop(L, top);
            return fail("tables nest too deeply to write");
        }

        openBundles++;
        out.push_back('(');
        bool written = writeValue(top + 1);
        out.push_back(')');
        openBundles--;
        lua_settop(L, top);
        if (!written)
            problemPath = "." + std::string(tag.field) + problemPath;
        return written;
    }

    // The `tag` statements for the tags the text uses, ahead of a Luwon file's `return`: `tag Common, Library`, then
    // `tag Score(count: unknown)` for each tag with a field
    std::string tagStatements() const
    {
        std::string plain;
        std::string holders;
        for (const auto& [name, tag] : writtenTags)
        {
            if (!tag.declarable || fileDeclaredClasses.count(name) != 0)
                continue;
            if (tag.field.empty())
                plain += (plain.empty() ? "tag " : ", ") + name;
            else
                holders += "tag " + name + "(" + tag.field + ": unknown)\n";
        }

        std::string text = plain.empty() ? holders : plain + "\n" + holders;
        return text.empty() ? text : text + "\n";
    }

    // Writes a bundle's `count` values, which lua_unpackbundle pushed above `base`, as an array on one line
    bool writeBundle(int base, int count)
    {
        if (depth() >= size_t(kJsonMaxDepth))
        {
            lua_settop(L, base);
            return fail("tables nest too deeply to write");
        }

        openBundles++;
        out += luwon ? ".(" : "[";
        for (int i = 1; i <= count; i++)
        {
            if (i > 1)
                out += options.pretty || luwon ? ", " : ",";
            if (!writeValue(base + i))
            {
                problemPath = "[" + std::to_string(i) + "]" + problemPath;
                lua_settop(L, base);
                openBundles--;
                return false;
            }
        }
        out.push_back(luwon ? ')' : ']');
        lua_settop(L, base);
        openBundles--;
        return true;
    }

    // The names of the values of `types` and the integer modes of `integer`, by address, found the first time a value
    // might be one
    std::unordered_map<const void*, std::string> typeNames;
    // Luwu Tags (rfcs/tags.md): the name of each tag in the `types` library by its declaration id.
    // A tag has no address to look it up by.
    std::unordered_map<int, std::string> tagTypeNames;
    bool typeNamesFound = false;

    void findTypeNames()
    {
        typeNamesFound = true;
        for (const char* library : {"types", "integer"})
        {
            if (lua_getglobal(L, library) != LUA_TTABLE)
            {
                lua_pop(L, 1);
                continue;
            }
            int table = lua_gettop(L);
            for (int iter = 0; (iter = lua_rawiter(L, table, iter)) >= 0;)
            {
                int type = lua_type(L, -1);
                // `integer.suffixes` is a bundle, not a mode
                bool typeValue = type == LUA_TLIGHTUSERDATA || lua_istag(L, -1) || (type == LUA_TOBJECT && !lua_isbundle(L, -1));
                // the globals are the script's to replace, so a key is written only when it reads back as a name
                size_t length = 0;
                const char* key = lua_type(L, -2) == LUA_TSTRING ? lua_tolstring(L, -2, &length) : nullptr;
                bool named = typeValue && key && isLuwonName(std::string_view(key, length));
                std::string name = named ? std::string(library) + "." + std::string(key, length) : std::string();
                if (named && lua_istag(L, -1))
                    tagTypeNames.emplace(lua_tagid(L, -1), std::move(name));
                else if (named)
                    typeNames.emplace(lua_topointer(L, -1), std::move(name));
                lua_settop(L, table);
            }
            lua_pop(L, 1);
        }
    }

    // Writes a type a container's elements can have, which `v.type` gives: `types.number` or `integer.u8` as written in
    // Luwu, and a class or trait as its tag. JSON writes the same as a string. Returns nullopt for any other value.
    std::optional<bool> writeTypeValue(int idx)
    {
        int type = lua_type(L, idx);
        if (type == LUA_TCLASS)
        {
            int top = lua_gettop(L);
            bool tagged = lua_getmemberaccess(L, idx, "__tag") != LUA_MEMBERMISSING && lua_getfield(L, idx, "__tag") == LUA_TSTRING;
            if (!tagged)
            {
                lua_settop(L, top);
                lua_pushstring(L, lua_getclassname(L, idx));
            }
            size_t length = 0;
            const char* tag = lua_tolstring(L, -1, &length);
            bool written = luwon ? writeTag(lua_gettop(L)) : writeString(tag, length);
            lua_settop(L, top);
            return written;
        }

        std::string_view name = typeNameOf(idx);
        if (name.empty())
            return std::nullopt;
        if (luwon)
        {
            out += name;
            return true;
        }
        return writeString(name.data(), name.size());
    }

    // The name of the type at `idx` in `types` or `integer`, like "integer.u8", or "" for any other value
    std::string_view typeNameOf(int idx)
    {
        int type = lua_type(L, idx);
        bool tag = lua_istag(L, idx);
        if (type != LUA_TLIGHTUSERDATA && type != LUA_TOBJECT && !tag)
            return std::string_view();
        if (!typeNamesFound)
            findTypeNames();

        if (tag)
        {
            auto found = tagTypeNames.find(lua_tagid(L, idx));
            return found == tagTypeNames.end() ? std::string_view() : std::string_view(found->second);
        }
        auto found = typeNames.find(lua_topointer(L, idx));
        return found == typeNames.end() ? std::string_view() : std::string_view(found->second);
    }

    bool isTypeNamed(int idx, std::string_view name)
    {
        return typeNameOf(idx) == name;
    }

    // Replaces each integer in the list at `idx` with the same number when a double holds it exactly. A u64 past
    // INT64_MAX reads as negative, so `unsigned64` keeps those.
    void plainIntegers(int idx, bool unsigned64)
    {
        constexpr int64_t kExact = int64_t(1) << 53;
        int length = lua_objlen(L, idx);
        for (int i = 1; i <= length; i++)
        {
            lua_rawgeti(L, idx, i);
            bool integer = lua_type(L, -1) == LUA_TINTEGER;
            int64_t value = integer ? lua_tointeger64(L, -1, nullptr) : 0;
            lua_pop(L, 1);
            bool exact = integer && value <= kExact && value >= (unsigned64 ? 0 : -kExact);
            if (!exact)
                continue;
            lua_pushnumber(L, double(value));
            lua_rawseti(L, idx, i);
        }
    }

    // Which of `collections`' data structures the value at `idx` is, if any
    Collection collectionOf(int idx)
    {
        if (lua_type(L, idx) != LUA_TOBJECT)
            return Collection::None;
        for (Collection collection : {Collection::Vec, Collection::VecDeque, Collection::OrderedMap, Collection::Text})
        {
            pushUpvalue(Upvalue(VecClass + int(collection) - int(Collection::Vec)));
            bool is = !lua_isnil(L, -1) && lua_classis(L, idx, -1);
            lua_pop(L, 1);
            if (is)
                return collection;
        }
        return Collection::None;
    }

    // Writes one of `collections`' data structures: lossy, as the plain data it holds; lossless, as the record or call
    // Collections.h describes
    bool writeCollection(int idx, Collection collection)
    {
        const void* object = lua_topointer(L, idx);
        if (std::find(open.begin(), open.end(), object) != open.end())
            return fail(std::string(collection == Collection::OrderedMap ? "an " : "a ") + collectionName(collection) + " can't contain itself");
        bool sequence = collection == Collection::Vec || collection == Collection::VecDeque;
        if (sequence && !options.lossless)
            return writeSequence(idx);
        if (depth() >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 8))
            return fail("tables nest too deeply to write");

        int top = lua_gettop(L);
        open.push_back(object);
        bool written = !options.lossless ? writeCollectionData(idx, collection, CollectionData::Plain)
                       : sequence        ? writeSequenceRecord(idx, collection)
                       : luwon           ? writeCollectionCall(idx, collection)
                                         : writeCollectionRecord(idx, collection);
        open.pop_back();
        lua_settop(L, top);
        return written;
    }

    // Writes the plain data the collection at `idx` holds. A list is written as an array even when it's empty.
    bool writeCollectionData(int idx, Collection collection, CollectionData layout)
    {
        pushCollectionData(L, idx, collection, layout);
        bool list = collection != Collection::Text && layout != CollectionData::Plain;
        if (list)
            markArray();
        return writeValue(lua_gettop(L));
    }

    // Marks the table on top as an array, which JSON writes as `[]` when it's empty
    void markArray()
    {
        if (luwon)
            return;
        lua_createtable(L, 0, 1);
        lua_pushboolean(L, 1);
        lua_rawsetfield(L, -2, kArrayField);
        lua_setmetatable(L, -2);
    }

    // Luwon's `collections.Text("hé")` or `collections.OrderedMap { .("a", 1) }`
    bool writeCollectionCall(int idx, Collection collection)
    {
        out += collectionConstructor(collection);
        bool text = collection == Collection::Text;
        out.push_back(text ? '(' : ' ');
        if (!writeCollectionData(idx, collection, CollectionData::Bundles))
            return false;
        if (text)
            out.push_back(')');
        return true;
    }

    // Opens JSON's `{ "$tag": tag` of a collection's record
    void openCollectionRecord(Collection collection)
    {
        openContainer('{');
        beforeItem(true);
        writeString("$tag", 4);
        out += keySeparator();
        const char* tag = collectionTag(collection);
        writeString(tag, strlen(tag));
    }

    // Writes the entry `key = value` of a collection's record, with the value on top of the stack
    bool writeRecordEntry(const char* key, bool first)
    {
        lua_pushstring(L, key);
        lua_insert(L, -2);
        int keyidx = lua_gettop(L) - 1;
        bool written = writeEntry(keyidx, keyidx + 1, first);
        lua_settop(L, keyidx - 1);
        return written;
    }

    // JSON's `{ "$tag": "text", "value": "hé" }` and `{ "$tag": "orderedmap", "value": [["a", 1]] }`
    bool writeCollectionRecord(int idx, Collection collection)
    {
        CommentsOff noComments{itemComments};
        CommentsOff noRefs{itemRefs};
        openCollectionRecord(collection);
        pushCollectionData(L, idx, collection, CollectionData::Pairs);
        if (collection != Collection::Text)
            markArray();
        if (!writeRecordEntry("value", false))
            return false;
        closeContainer('}', true);
        return true;
    }

    // A Vec or VecDeque as Luwon's `collections.Vec.from { 1, 2 }` or JSON's `{ "$tag": "vec", "elements": [1, 2] }`.
    // The element type is written only when the first element doesn't give it: `collections.Vec.from({ 1 }, integer.u8)`,
    // `collections.Vec.of(types.string)` when it's empty, and `collections.Vec()` without one.
    bool writeSequenceRecord(int idx, Collection collection)
    {
        CommentsOff noComments{itemComments};
        CommentsOff noRefs{itemRefs};
        bool typed = pushElementType(L, idx);
        int type = typed ? lua_gettop(L) : 0;
        pushCollectionData(L, idx, collection, CollectionData::Plain);
        markArray();
        int elements = lua_gettop(L);
        bool empty = lua_objlen(L, elements) == 0;
        bool writesType = typed && (empty || !elementTypeImplied(L, idx, type));

        // Luwu Integers (rfcs/integers.md): a container of sized integers names its mode once and holds plain numbers,
        // which `from(list, mode)` takes back
        std::string_view typeName = typed ? typeNameOf(type) : std::string_view();
        bool sizedIntegers = typeName.substr(0, 8) == "integer." && typeName != "integer.dynamic";
        if (sizedIntegers)
        {
            writesType = true;
            plainIntegers(elements, typeName == "integer.u64");
        }

        if (luwon)
        {
            std::string name = std::string("collections.") + collectionName(collection);
            // Luwu Integers (rfcs/integers.md): a container of u8 integers is built from a string of its bytes
            if (typed && isTypeNamed(type, "integer.u8"))
            {
                lua_getfield(L, idx, "buffer");
                lua_pushvalue(L, idx);
                lua_call(L, 1, 1);
                size_t length = 0;
                const char* bytes = static_cast<const char*>(lua_tobuffer(L, -1, &length));
                out += name + ".from(";
                if (!writeString(bytes, length))
                    return false;
                out.push_back(')');
                return true;
            }

            if (empty)
            {
                out += name + (writesType ? ".of(" : "(");
                if (writesType && !writeValue(type))
                    return false;
                out.push_back(')');
                return true;
            }

            out += name + (writesType ? ".from(" : ".from ");
            if (!writeValue(elements))
                return false;
            if (writesType)
            {
                out += ", ";
                if (!writeValue(type))
                    return false;
                out.push_back(')');
            }
            return true;
        }

        openCollectionRecord(collection);
        if (writesType)
        {
            lua_pushvalue(L, type);
            if (!writeRecordEntry("type", false))
                return false;
        }
        lua_pushvalue(L, elements);
        if (!writeRecordEntry("elements", false))
            return false;
        closeContainer('}', true);
        return true;
    }

    // Writes the `Vec` or `VecDeque` at `idx` as an array of its items, read through its `__len` and `at`
    bool writeSequence(int idx)
    {
        const void* sequence = lua_topointer(L, idx);
        if (std::find(open.begin(), open.end(), sequence) != open.end())
            return fail("a Vec can't contain itself");
        if (depth() >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        luaL_callmeta(L, idx, "__len");
        int length = int(lua_tonumber(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, idx, "at");
        int at = lua_gettop(L);

        open.push_back(sequence);
        openContainer('[');
        for (int i = 1; i <= length; i++)
        {
            beforeItem(i == 1);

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
        closeContainer(']', length > 0);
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

        return lua_arraylength(L, idx) == length;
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
        if (depth() >= size_t(kJsonMaxDepth))
            return fail("tables nest too deeply to write");
        if (!lua_checkstack(L, 4))
            return fail("tables nest too deeply to write");

        int top = lua_gettop(L);
        int length = 0;
        bool array = isArray(idx, length);
        lua_settop(L, top);

        int saved = itemComments;
        itemComments = options.comments ? pushItemComments(idx) : 0;
        open.push_back(table);
        bool written = array ? writeArray(idx, length) : writeObject(idx);
        open.pop_back();
        itemComments = saved;
        lua_settop(L, top);
        return written;
    }

    // Pushes the table of comments of the items of the table at `idx` and returns its index, or returns 0 with nothing
    // pushed when they have none
    int pushItemComments(int idx)
    {
        bool foreign = false;
        if (!pushCommentMetatable(L, idx, foreign))
            return 0;
        if (lua_rawgetfield(L, -1, "fields") != LUA_TTABLE)
        {
            lua_pop(L, 2);
            return 0;
        }
        lua_remove(L, -2);
        return lua_gettop(L);
    }

    // Writes the comments above the item whose key is at `key`, and keeps the one after it for after its value. Returns
    // false for a comment JSONC can't hold.
    bool writeCommentsAbove(int key)
    {
        if (itemComments == 0)
            return true;

        int top = lua_gettop(L);
        lua_pushvalue(L, key);
        if (lua_rawget(L, itemComments) != LUA_TTABLE)
        {
            lua_settop(L, top);
            return true;
        }

        LuwonComments comments;
        bool read = readCommentInfo(L, -1, comments);
        lua_settop(L, top);
        if (!read)
            return fail("the comments stored for an item must be { above = { string }?, after = string? }");

        if (luwon)
            return writeLuwonComments(comments);

        for (const LuwonComment& comment : comments.above)
        {
            std::optional<std::string> text = jsoncCommentText(comment.text, !options.pretty);
            if (!text)
                return fail("can't write a comment that isn't one whole comment: " + comment.text);
            out += *text;
            if (options.pretty)
                newline();
        }

        if (comments.after)
        {
            std::optional<std::string> text = jsoncCommentText(comments.after->text, !options.pretty);
            if (!text)
                return fail("can't write a comment that isn't one whole comment: " + comments.after->text);
            afterItem = std::move(*text);
        }
        return true;
    }

    // Luwon: writes the comments above the item just started, each on a line of its own, and keeps the one after it for
    // after its comma. A table with comments is written one item per line.
    bool writeLuwonComments(const LuwonComments& comments)
    {
        for (const LuwonComment& comment : comments.above)
        {
            std::optional<std::string> text = luwonCommentText(comment.text);
            if (!text)
                return fail("can't write a comment that isn't one whole comment: " + comment.text);
            out += *text;
            out.push_back('\n');
            out.append(layouts.size() * kLuwonIndentWidth, ' ');
        }

        if (comments.after)
        {
            std::optional<std::string> text = luwonCommentText(comments.after->text);
            if (!text)
                return fail("can't write a comment that isn't one whole comment: " + comments.after->text);
            luwonItems.back().after = std::move(*text);
        }

        layouts.back().multiline = layouts.back().multiline || !comments.above.empty() || comments.after;
        return true;
    }

    // Puts the comment after the item just written after it: right after its value when compact, and after the comma
    // that follows it when pretty
    void endItem()
    {
        if (afterItem.empty())
            return;
        if (options.pretty)
        {
            pendingAfter = std::move(afterItem);
        }
        else
        {
            out += afterItem;
        }
        afterItem.clear();
    }

    void flushAfter()
    {
        if (pendingAfter.empty())
            return;
        out.push_back(' ');
        out += pendingAfter;
        pendingAfter.clear();
    }

    // Writes the comments above the value at `idx`, a table a text returned, before it
    bool writeHeader(int idx)
    {
        int top = lua_gettop(L);
        bool foreign = false;
        if (!lua_istable(L, idx) || !pushCommentMetatable(L, idx, foreign) || lua_rawgetfield(L, -1, "header") != LUA_TTABLE)
        {
            lua_settop(L, top);
            return true;
        }

        int header = lua_gettop(L);
        int count = lua_objlen(L, header);
        for (int i = 1; i <= count; i++)
        {
            lua_rawgeti(L, header, i);
            size_t length = 0;
            const char* raw = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : "";
            std::string_view comment(raw, length);
            std::optional<std::string> text = luwon ? luwonCommentText(comment) : jsoncCommentText(comment, !options.pretty);
            lua_pop(L, 1);
            if (!text)
            {
                lua_settop(L, top);
                return fail("can't write a comment that isn't one whole comment: " + std::string(raw, length));
            }
            out += *text;
            out.push_back(options.pretty || luwon ? '\n' : ' ');
        }
        lua_settop(L, top);
        return true;
    }

    bool writeArray(int idx, int length)
    {
        out.push_back('[');
        for (int i = 1; i <= length; i++)
        {
            beforeItem(i == 1);
            if (itemComments != 0)
            {
                lua_pushinteger(L, i);
                bool commented = writeCommentsAbove(lua_gettop(L));
                lua_pop(L, 1);
                if (!commented)
                    return false;
            }

            // a scalar is written as it's read, and anything else from the stack
            lua_Scalar value;
            Scalar scalar = lua_rawgetiscalar(L, idx, i, &value) != LUA_TNIL ? writeScalar(value) : Scalar::Stack;
            if (scalar == Scalar::Failed)
            {
                problemPath = "[" + std::to_string(i) + "]" + problemPath;
                return false;
            }
            if (scalar == Scalar::Written)
            {
                if (!afterItem.empty())
                    endItem();
                continue;
            }

            lua_rawgeti(L, idx, i);
            bool written = writeValue(lua_gettop(L));
            lua_pop(L, 1);
            if (!written)
            {
                problemPath = "[" + std::to_string(i) + "]" + problemPath;
                return false;
            }
            if (!afterItem.empty())
                endItem();
        }

        closeWith(']', length > 0);
        return true;
    }

    enum class Scalar
    {
        Written,
        // anything but a boolean, number or string, which is written from the stack
        Stack,
        Failed,
    };

    // Writes a boolean, number or string read with lua_rawgetiscalar or lua_rawiterscalars
    Scalar writeScalar(const lua_Scalar& value)
    {
        switch (value.type)
        {
        case LUA_TBOOLEAN:
            out += value.boolean ? "true" : "false";
            return Scalar::Written;
        case LUA_TNUMBER:
            writeNumber(value.number);
            return Scalar::Written;
        case LUA_TSTRING:
            return writeString(value.string, value.length) ? Scalar::Written : Scalar::Failed;
        default:
            return Scalar::Stack;
        }
    }

    // `.key` for an error's path, for a string key read with lua_rawiterscalars
    static std::string describeKeyText(const lua_Scalar& key)
    {
        return "." + std::string(key.string, key.length);
    }

    void closeWith(char bracket, bool hadItems)
    {
        flushAfter();
        if (hadItems && options.pretty)
        {
            out.push_back('\n');
            out.append((indentLevel() - 1) * 4, ' ');
        }
        out.push_back(bracket);
    }

    // Writes the key at `idx` with its colon (JSON) or `=` (Luwon), or fails for a key the format can't hold
    bool writeKey(int idx)
    {
        int type = lua_type(L, idx);
        if (type == LUA_TSTRING)
            return writeCachedKey(idx);
        if (luwon)
            return writeLuwonKey(idx);

        if (type == LUA_TNUMBER)
        {
            // writeNumber writes an infinity as `null`, so the keys 1 / 0 and -1 / 0 would both be "null"
            double key = lua_tonumber(L, idx);
            if (isinf(key))
                return fail(std::string("can't write the key ") + (key < 0 ? "-1 / 0" : "1 / 0") + " as JSON: JSON has no infinite numbers");
            out.push_back('"');
            writeNumber(key);
            out.push_back('"');
        }
        else
        {
            return fail(std::string("JSON keys are strings, so a ") + lua_typename(L, type) + " key can't be written");
        }

        out += keySeparator();
        return true;
    }

    const char* keySeparator() const
    {
        return luwon ? " = " : options.pretty ? ": " : ":";
    }

    // A string key's written text, by the string. A data's keys repeat from item to item, so each is escaped once.
    struct KeyText
    {
        const void* key = nullptr;
        std::string text;
    };
    static constexpr size_t kKeyCacheSize = 256;
    std::vector<KeyText> keyCache;
    // The table holding the cached keys, so a key isn't collected and its address reused while it's cached
    int keyAnchorRef = LUA_NOREF;

    // Writes the string key `key` of the entry `iter` of the table at `table` with its colon. A miss pushes the entry, so
    // the anchor table can hold the key.
    bool writeKeyText(const lua_Scalar& key, int table, int iter)
    {
        if (keyCache.empty())
            keyCache.resize(kKeyCacheSize);
        KeyText& slot = keyCache[(reinterpret_cast<uintptr_t>(key.string) >> 4) % kKeyCacheSize];
        if (slot.key != key.string)
        {
            lua_rawiter(L, table, iter - 1);
            bool written = writeCachedKey(lua_gettop(L) - 1);
            lua_pop(L, 2);
            return written;
        }
        out += slot.text;
        return true;
    }

    // Writes the string key at `idx` with what follows it: `"name":` in JSON, and `name = ` or `["not a name"] = ` in Luwon
    bool writeCachedKey(int idx)
    {
        const void* key = lua_tostring(L, idx);
        if (keyCache.empty())
            keyCache.resize(kKeyCacheSize);
        KeyText& slot = keyCache[(reinterpret_cast<uintptr_t>(key) >> 4) % kKeyCacheSize];
        if (slot.key == key)
        {
            out += slot.text;
            return true;
        }

        size_t start = out.size();
        size_t length = 0;
        const char* text = lua_tolstring(L, idx, &length);
        if (luwon)
        {
            if (!writeLuwonKey(idx))
                return false;
        }
        else
        {
            if (!writeString(text, length))
                return false;
            out += keySeparator();
        }
        if (length > 64)
            return true;

        if (keyAnchorRef == LUA_NOREF)
        {
            lua_newtable(L);
            keyAnchorRef = lua_ref(L, -1);
            lua_pop(L, 1);
        }
        lua_getref(L, keyAnchorRef);
        lua_pushvalue(L, idx);
        lua_pushboolean(L, 1);
        lua_rawset(L, -3);
        lua_pop(L, 1);
        slot.key = key;
        slot.text.assign(out, start, std::string::npos);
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
        beforeItem(first);
        if (itemComments != 0 && !writeCommentsAbove(keyidx))
            return false;

        if (!writeKey(keyidx) || !((itemRefs != 0 && writeConstRef(keyidx, valueidx)) || writeValue(valueidx)))
        {
            int top = lua_gettop(L);
            problemPath = describeKey(keyidx) + problemPath;
            lua_settop(L, top);
            return false;
        }
        if (!afterItem.empty())
            endItem();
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
            // An entry with a string key and a scalar value is written as it's read, and any other from the stack
            lua_Scalar key;
            lua_Scalar value;
            for (int iter = 0; (iter = lua_rawiterscalars(L, idx, iter, &key, &value)) >= 0;)
            {
                bool direct = itemComments == 0 && key.type == LUA_TSTRING &&
                              (value.type == LUA_TBOOLEAN || value.type == LUA_TNUMBER || value.type == LUA_TSTRING);
                if (direct)
                {
                    beforeItem(first);
                    bool written = writeKeyText(key, idx, iter) && writeScalar(value) == Scalar::Written;
                    if (!written)
                    {
                        problemPath = describeKeyText(key) + problemPath;
                        return false;
                    }
                    first = false;
                    continue;
                }

                lua_rawiter(L, idx, iter - 1);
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

    // Luwon's key: a name as it is (`name = `), and any other key in brackets (`["a b"] = `, `[1] = `)
    bool writeLuwonKey(int idx)
    {
        int type = lua_type(L, idx);
        if (type == LUA_TSTRING)
        {
            size_t length = 0;
            const char* text = lua_tolstring(L, idx, &length);
            if (isLuwonName(std::string_view(text, length)))
            {
                out.append(text, length);
                out += " = ";
                return true;
            }
        }
        else if (type == LUA_TNUMBER)
        {
            if (isnan(lua_tonumber(L, idx)))
                return fail("a table key in Luwon can't be NaN");
        }
        else if (type != LUA_TBOOLEAN && type != LUA_TINTEGER && type != LUA_THEAPINTEGER)
        {
            return fail(std::string("a table key in Luwon must be a string, number, integer or boolean, not a ") + lua_typename(L, type));
        }

        out.push_back('[');
        if (!writeValue(idx))
            return false;
        out += "] = ";
        return true;
    }

    // Whether `name` can be written without quotes: an identifier that isn't a keyword
    static bool isLuwonName(std::string_view name)
    {
        if (name.empty() || isdigit((unsigned char)name[0]))
            return false;
        for (char c : name)
        {
            if (!isalnum((unsigned char)c) && c != '_')
                return false;
        }
        return name.size() > kLongestKeyword || !Lexer::isReserved(std::string(name));
    }

    // The length of the longest keyword, `function`: a longer name is never one
    static constexpr size_t kLongestKeyword = 8;

    // Writes the tag at `idx` as the name of a Luwon call. A tag with a namespace is written as its class name, and the
    // file declares the class with the whole tag as its `__tag`. Fails for a tag that isn't a name or a namespaced name,
    // and for two tags with one class name.
    bool writeTag(int idx)
    {
        size_t length = 0;
        const char* tag = lua_tolstring(L, idx, &length);
        if (isLuwonName(std::string_view(tag, length)))
        {
            out.append(tag, length);
            takenNames.emplace(tag, length);
            return true;
        }

        size_t nameStart = 0;
        if (!isValidNativeTypeName(tag, length, nameStart))
            return fail(std::string("'") + tag + "' can't be the name of a Luwon call; use a name like 'Point', or a namespace, '.' and a name");

        std::string name(tag + nameStart, length - nameStart);
        auto [found, added] = declaredTags.try_emplace(name, tag, length);
        if (!added && found->second != std::string_view(tag, length))
            return fail(
                "two classes in this value are named '" + name + "' ('" + found->second + "' and '" + tag +
                "'); give one of them a tag with another name"
            );
        out += name;
        takenNames.insert(name);
        return true;
    }

    // The order Luwon writes a table's keys in after its positional items: numbers, then strings, then booleans
    struct LuwonKey
    {
        int rank;
        double number;
        // a string key's bytes, which the table holds while the keys are sorted
        std::string_view text;
        bool boolean;
        // the entry's position in the table, for lua_rawiter
        int position;

        bool operator<(const LuwonKey& other) const
        {
            if (rank != other.rank)
                return rank < other.rank;
            if (rank == 0)
                return number < other.number;
            if (rank == 1)
                return text < other.text;
            return rank == 2 && !boolean && other.boolean;
        }
    };

    // The sorted keys of each open Luwon table, reused by the tables written at the same depth. A deque keeps the open
    // tables' buffers in place while deeper ones are added.
    std::deque<std::vector<LuwonKey>> keyBuffers;

    // The sort key of an entry's key: numbers, then strings, then booleans, then anything else, which writing reports
    static LuwonKey sortKey(const lua_Scalar& key, int position)
    {
        LuwonKey sorted{3, 0.0, {}, false, position};
        if (key.type == LUA_TNUMBER)
        {
            sorted.rank = 0;
            sorted.number = key.number;
        }
        else if (key.type == LUA_TSTRING)
        {
            sorted.rank = 1;
            sorted.text = std::string_view(key.string, key.length);
        }
        else if (key.type == LUA_TBOOLEAN)
        {
            sorted.rank = 2;
            sorted.boolean = key.boolean != 0;
        }
        return sorted;
    }

    // A Luwon table: its positional items from 1 up to the first absent one, then its other entries in key order
    bool writeLuwonTable(int idx)
    {
        const void* table = lua_topointer(L, idx);
        if (std::find(open.begin(), open.end(), table) != open.end())
            return fail("a table can't contain itself");
        if (depth() >= size_t(kJsonMaxDepth) || !lua_checkstack(L, 6))
            return fail("tables nest too deeply to write");
        int base = lua_gettop(L);
        CommentsOff comments{itemComments};
        CommentsOff refs{itemRefs};
        itemComments = pushItemComments(idx);
        pushItemRefs(idx);

        open.push_back(table);
        openContainer('{');
        int top = lua_gettop(L);
        int length = 0;
        lua_Scalar item;
        for (;; length++)
        {
            if (lua_rawgetiscalar(L, idx, length + 1, &item) == LUA_TNIL)
                break;
            beforeItem(length == 0);
            Scalar scalar = itemComments == 0 && itemRefs == 0 ? writeScalar(item) : Scalar::Stack;
            if (scalar == Scalar::Written)
                continue;

            lua_rawgeti(L, idx, length + 1);
            if (itemComments != 0)
            {
                lua_pushinteger(L, length + 1);
                bool commented = writeCommentsAbove(lua_gettop(L));
                lua_settop(L, top + 1);
                if (!commented)
                {
                    open.pop_back();
                    return false;
                }
            }
            lua_pushinteger(L, length + 1);
            bool named = writeConstRef(top + 2, top + 1);
            lua_settop(L, top + 1);
            bool written = named || writeValue(top + 1);
            lua_settop(L, top);
            if (!written)
            {
                open.pop_back();
                problemPath = "[" + std::to_string(length + 1) + "]" + problemPath;
                return false;
            }
        }
        lua_settop(L, top);

        // The other keys are sorted. Each is entry `position` of the table, read again as it's written: a class's serialize
        // can change the table while its values are written, and the writer holds none of its strings across that.
        size_t level = open.size();
        if (keyBuffers.size() < level)
            keyBuffers.resize(level);
        std::vector<LuwonKey>& keys = keyBuffers[level - 1];
        keys.clear();
        lua_Scalar key;
        lua_Scalar value;
        for (int iter = 0; (iter = lua_rawiterscalars(L, idx, iter, &key, &value)) >= 0;)
        {
            bool positional = key.type == LUA_TNUMBER && key.number >= 1 && key.number <= length && key.number == double(int(key.number));
            if (!positional)
                keys.push_back(sortKey(key, iter));
        }
        std::stable_sort(keys.begin(), keys.end());

        bool first = length == 0;
        for (const LuwonKey& sorted : keys)
        {
            int iter = sorted.position;
            if (lua_rawiterscalars(L, idx, iter - 1, &key, &value) != iter)
            {
                open.pop_back();
                return fail("the table changed while it was written");
            }

            bool direct = itemComments == 0 && itemRefs == 0 && key.type == LUA_TSTRING &&
                          (value.type == LUA_TBOOLEAN || value.type == LUA_TNUMBER || value.type == LUA_TSTRING);
            if (direct)
            {
                beforeItem(first);
                writeKeyText(key, idx, iter);
                writeScalar(value);
                first = false;
                continue;
            }

            lua_rawiter(L, idx, iter - 1);
            int entry = lua_gettop(L);
            bool written = writeEntry(entry - 1, entry, first);
            lua_settop(L, top);
            if (!written)
            {
                open.pop_back();
                return false;
            }
            first = false;
        }
        lua_settop(L, top);

        closeContainer('}', length > 0 || !keys.empty());
        open.pop_back();
        lua_settop(L, base);
        return true;
    }

    // Writes the object at `idx`, whose plan is at `plan`, as Luwon's call to its tag: `Point(1, 2)` when its fields are
    // its primary constructor's parameters, and `Point { x = 1, y = 2 }` otherwise. One table field is written by name
    // too, since `Point { ... }` would read as the table of fields. A class whose config sets no tag is written as a table.
    bool writeLuwonFields(int idx, int plan, int entries)
    {
        int top = lua_gettop(L);
        bool tagged = options.lossless && lua_rawgetfield(L, plan, "tag") == LUA_TSTRING;
        if (tagged && !writeTag(-1))
            return false;
        lua_rawgetfield(L, plan, "parameters");
        int parameters = int(lua_tonumber(L, -1));
        lua_settop(L, top);

        bool positional = tagged && parameters == entries && lua_getconstructorcount(L, idx) == entries;
        if (positional && entries == 1)
        {
            lua_rawgeti(L, plan, 1);
            lua_getfieldslot(L, idx, int(lua_tonumber(L, -1)));
            positional = !lua_istable(L, -1);
            lua_settop(L, top);
        }

        if (positional)
        {
            out.push_back('(');
            for (int i = 0; i < entries; i++)
            {
                if (i > 0)
                    out += ", ";
                lua_rawgeti(L, plan, 2 * i + 1);
                lua_getfieldslot(L, idx, int(lua_tonumber(L, -1)));
                bool written = writeValue(lua_gettop(L));
                if (!written)
                {
                    lua_rawgeti(L, plan, 2 * i + 2);
                    problemPath = describeKey(lua_gettop(L)) + problemPath;
                }
                lua_settop(L, top);
                if (!written)
                    return false;
            }
            out.push_back(')');
            return true;
        }

        if (tagged)
            out.push_back(' ');
        openContainer('{');
        for (int i = 0; i < entries; i++)
        {
            lua_rawgeti(L, plan, 2 * i + 1);
            int slot = int(lua_tonumber(L, -1));
            lua_rawgeti(L, plan, 2 * i + 2);
            int key = lua_gettop(L);
            lua_getfieldslot(L, idx, slot);
            bool written = writeEntry(key, key + 1, i == 0);
            lua_settop(L, top);
            if (!written)
                return false;
        }
        closeContainer('}', entries > 0);
        return true;
    }

    // Whether the object at `idx` is a `serialization.Tagged`
    bool isTagged(int idx)
    {
        pushUpvalue(TaggedClass);
        bool tagged = !lua_isnil(L, -1) && lua_classis(L, idx, -1);
        lua_pop(L, 1);
        return tagged;
    }

    // JSON: writes a `serialization.Tagged` the way a class with a tag is written, `{ "$tag": name, "args": [...] }`
    bool writeTaggedJson(int idx)
    {
        int top = lua_gettop(L);
        lua_createtable(L, 0, 2);
        lua_getfield(L, idx, "name");
        lua_rawsetfield(L, -2, "$tag");
        lua_getfield(L, idx, "args");
        lua_rawsetfield(L, -2, "args");
        bool written = writeValue(lua_gettop(L));
        lua_settop(L, top);
        return written;
    }

    // Writes a `serialization.Tagged` as the call it holds: `name(args...)`, or `name { ... }` for one table argument
    bool writeTagged(int idx)
    {
        int top = lua_gettop(L);
        lua_getfield(L, idx, "name");
        lua_getfield(L, idx, "args");
        bool shaped = lua_type(L, top + 1) == LUA_TSTRING && lua_istable(L, top + 2);
        if (!shaped)
        {
            lua_settop(L, top);
            return fail("a serialization.Tagged needs a string name and a table of args");
        }
        if (!writeTag(top + 1))
        {
            lua_settop(L, top);
            return false;
        }

        int args = top + 2;
        const void* argsTable = lua_topointer(L, args);
        if (std::find(openTagged.begin(), openTagged.end(), argsTable) != openTagged.end())
        {
            lua_settop(L, top);
            return fail("a serialization.Tagged can't contain itself");
        }
        if (depth() >= size_t(kJsonMaxDepth))
        {
            lua_settop(L, top);
            return fail("tables nest too deeply to write");
        }

        int count = lua_objlen(L, args);
        lua_rawgeti(L, args, 1);
        bool tableArgument = count == 1 && lua_istable(L, -1);
        lua_settop(L, args);
        out.push_back(tableArgument ? ' ' : '(');
        openTagged.push_back(argsTable);
        for (int i = 1; i <= count; i++)
        {
            if (i > 1)
                out += ", ";
            lua_rawgeti(L, args, i);
            bool written = writeValue(lua_gettop(L));
            lua_settop(L, args);
            if (!written)
            {
                openTagged.pop_back();
                problemPath = "(argument " + std::to_string(i) + ")" + problemPath;
                lua_settop(L, top);
                return false;
            }
        }
        openTagged.pop_back();
        if (!tableArgument)
            out.push_back(')');
        lua_settop(L, top);
        return true;
    }

public:
    // Makes the writer use the stack of the thread that called one of its methods until the method ends. A serialize
    // function can use its writer from another thread than the one encoding.
    class ThreadScope
    {
    public:
        ThreadScope(TreeWriter& writer, lua_State* thread)
            : writer(writer)
            , previous(writer.L)
        {
            use(thread);
        }

        ~ThreadScope()
        {
            use(previous);
        }

        ThreadScope(const ThreadScope&) = delete;
        ThreadScope& operator=(const ThreadScope&) = delete;

    private:
        void use(lua_State* thread)
        {
            writer.L = thread;
            writer.plans->setThread(thread);
        }

        TreeWriter& writer;
        lua_State* previous;
    };

    // The writer's state before one write of a serialize function. A serialize function can catch the error a write
    // raises and keep writing, so a write that fails, or raises from a nested serialize function, puts this state back
    // instead of leaving its half-written value in the output.
    class Checkpoint
    {
    public:
        explicit Checkpoint(TreeWriter& writer)
            : writer(writer)
            , out(writer.out.size())
            , open(writer.open.size())
            , openBundles(writer.openBundles)
            , openTagged(writer.openTagged.size())
            , stream(writer.stream.size())
            , calls(writer.calls.size())
            , layouts(writer.layouts.size())
            , luwonItems(writer.luwonItems.size())
            , frame(writer.stream.empty() ? std::nullopt : std::optional<StreamFrame>(writer.stream.back()))
            , call(writer.calls.empty() ? std::nullopt : std::optional<Call>(writer.calls.back()))
            , itemComments(writer.itemComments)
            , pendingAfter(writer.pendingAfter)
            , afterItem(writer.afterItem)
            , declaredTags(writer.declaredTags)
            , writtenTags(writer.writtenTags)
            , constOrder(writer.constOrder.size())
        {
        }

        ~Checkpoint()
        {
            restore();
        }

        Checkpoint(const Checkpoint&) = delete;
        Checkpoint& operator=(const Checkpoint&) = delete;

        // The write succeeded: keep what it wrote
        void keep()
        {
            kept = true;
        }

        void restore()
        {
            if (kept)
                return;
            kept = true;

            writer.out.resize(out);
            writer.open.resize(open);
            writer.openBundles = openBundles;
            writer.openTagged.resize(openTagged);
            writer.stream.resize(stream);
            writer.calls.resize(calls);
            writer.layouts.resize(layouts);
            writer.luwonItems.resize(luwonItems);
            if (frame)
                writer.stream.back() = *frame;
            if (call)
                writer.calls.back() = *call;
            writer.itemComments = itemComments;
            writer.pendingAfter = pendingAfter;
            writer.afterItem = afterItem;
            writer.declaredTags = declaredTags;
            writer.writtenTags = writtenTags;
            for (size_t i = constOrder; i < writer.constOrder.size(); i++)
            {
                writer.consts[writer.constOrder[i]].defined = false;
                writer.consts[writer.constOrder[i]].text.clear();
            }
            writer.constOrder.resize(constOrder);
        }

    private:
        TreeWriter& writer;
        bool kept = false;
        size_t out;
        size_t open;
        size_t openBundles;
        size_t openTagged;
        size_t stream;
        size_t calls;
        size_t layouts;
        size_t luwonItems;
        std::optional<StreamFrame> frame;
        std::optional<Call> call;
        int itemComments;
        std::string pendingAfter;
        std::string afterItem;
        std::map<std::string, std::string> declaredTags;
        std::map<std::string, WrittenTag> writtenTags;
        size_t constOrder;
    };
};

// allow(copied-code): Analysis has the same function for type functions. The two libraries share only the VM's public API.
// It has no function to read a boolean property.
static bool optionalFlag(lua_State* L, int options, const char* name)
{
    lua_getfield(L, options, name);
    bool set = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return set;
}

// The writer of the `serialization.TreeWriter` at `idx`, or raises once its encode has ended
static TreeWriter* checkWriter(lua_State* L, int idx = 1)
{
    TreeWriterData* data = static_cast<TreeWriterData*>(luaL_checknativeobject(L, idx, kNamespace, "TreeWriter"));
    if (!data->writer)
        luaL_error(L, "this writer is finished; a serialize function can only write while it runs");
    return data->writer;
}

// Raises the problem `writer` stopped on
static l_noret raiseProblem(lua_State* L, TreeWriter* writer)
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
    TreeWriter* writer = checkWriter(L);
    luaL_checkany(L, 2);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamValue(2);
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

static int writerMap(lua_State* L)
{
    TreeWriter* writer = checkWriter(L);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamOpen(true);
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

static int writerArray(lua_State* L)
{
    TreeWriter* writer = checkWriter(L);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamOpen(false);
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

static int writerKey(lua_State* L)
{
    TreeWriter* writer = checkWriter(L);
    luaL_checkany(L, 2);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamKey(2);
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

static int writerEntry(lua_State* L)
{
    TreeWriter* writer = checkWriter(L);
    luaL_checkany(L, 2);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamKey(2) && writer->streamValue(3);
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

static int writerClose(lua_State* L)
{
    TreeWriter* writer = checkWriter(L);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamClose();
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

} // namespace

int codecSerializeFields(lua_State* L)
{
    // (self, options, out)
    luaL_checktype(L, 1, LUA_TOBJECT);
    TreeWriter* writer = checkWriter(L, 3);
    TreeWriter::ThreadScope thread(*writer, L);
    TreeWriter::Checkpoint checkpoint(*writer);
    bool written = writer->streamFields(1);
    if (!written)
    {
        checkpoint.restore();
        raiseProblem(L, writer);
    }
    checkpoint.keep();
    return 0;
}

void pushTreeWriterClass(lua_State* L, int writertrait)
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
    lua_newclass(L, kNamespace, "TreeWriter", members, int(sizeof(members) / sizeof(members[0])), sizeof(TreeWriterData));

    lua_pushvalue(L, writertrait);
    lua_implementtraits(L, -2, 1);
}

TreeWriteResult writeTree(lua_State* L, int valueidx, int optionsidx, const WriteOptions& options)
{
    TreeWriteResult result;
    TreeWriter writer(L, options, optionsidx);
    bool luwon = options.syntax == TreeSyntax::Luwon;
    std::string headerText;
    bool header = true;
    if (luwon && options.statement)
    {
        header = writer.writeHeader(lua_absindex(L, valueidx));
        headerText = std::move(writer.out);
        writer.out.clear();
    }
    else if (options.comments)
    {
        header = writer.writeHeader(lua_absindex(L, valueidx));
    }
    if (options.statement)
        writer.out += "return ";
    if (luwon && options.statement)
        header = header && writer.loadFile(lua_absindex(L, valueidx));
    if (header && luwon && options.statement && options.consts)
        writer.findSharedValues(lua_absindex(L, valueidx));
    bool written = header && writer.writeValue(lua_absindex(L, valueidx));
    // every serialize function's writes are done or rolled back
    LUAU_ASSERT(!written || (writer.calls.empty() && writer.stream.empty() && writer.open.empty()));
    if (written)
    {
        if (options.statement)
            writer.out.push_back('\n');
        written = writer.writeConstDeclarations();
    }
    if (written)
    {
        // a class the file's declarations declare keeps its declaration
        std::map<std::string, std::string> undeclared = writer.declaredTags;
        for (const std::string& name : writer.fileDeclaredClasses)
            undeclared.erase(name);
        if (options.statement)
            writer.out.insert(0, writer.tagStatements());
        if (options.statement && !undeclared.empty())
            writer.out.insert(0, luwonTagDeclarations(undeclared));
        writer.out.insert(0, headerText);
        result.text = std::move(writer.out);
        result.declaredTags = std::move(writer.declaredTags);
        return result;
    }

    result.problem = writer.problem;
    if (!writer.problemPath.empty())
        result.problem += " (at value" + writer.problemPath + ")";
    return result;
}

// Encodes the value at 1 with the options at 2 as JSON, writing the comments tables carry when `comments` is set
static int encodeJson(lua_State* L, bool comments)
{
    luaL_checkany(L, 1);
    WriteOptions options;
    options.comments = comments;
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
        options.lossless = optionalFlag(L, 2, "lossless");
    }
    lua_settop(L, 2);

    std::string problem;
    {
        TreeWriteResult written = writeTree(L, 1, 2, options);
        if (written.problem.empty())
        {
            lua_pushlstring(L, written.text.data(), written.text.size());
            return 1;
        }
        problem = std::move(written.problem);
    }

    lua_pushlstring(L, problem.data(), problem.size());
    lua_error(L);
}

std::string luwonTagDeclarations(const std::map<std::string, std::string>& tags)
{
    std::string text;
    for (const auto& [name, tag] : tags)
        text += "declare class " + name + " implements serialization.Luwon\n    static __tag = \"" + tag + "\"\nend\n\n";
    return text;
}

int jsonEncode(lua_State* L)
{
    return encodeJson(L, /* comments= */ false);
}

int jsoncEncode(lua_State* L)
{
    return encodeJson(L, /* comments= */ true);
}

} // namespace Serialization
} // namespace Luau
