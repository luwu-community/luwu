// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Common.h"
#include "Luau/Lexer.h"
#include "Luau/LuwonSyntax.h"
#include "Luau/StringUtils.h"

#include "Luau/LuwonNotation.h"

#include <algorithm>
#include <charconv>
#include <deque>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuTags)

// Luwu Serialization (rfcs/serialization.md): the Luwon reader. It reads a data file's tokens once, evaluates its consts
// and expressions, and reports the values and comments it reads to a handler, with no VM. It's the only reader of the
// notation: `serialization.Luwon` builds Lua values with it, through the builder JSON's reader feeds.
//
// The reader keeps strings, numbers, booleans, vectors, integers, nil and none itself. Tables, objects, bundles and
// buffers are the handler's: it builds them, and a const holding one is a slot the handler stores it in. Luwu Integers
// (rfcs/integers.md): an integer is kept as the literal that writes it, and the handler reads, computes and prints
// integers with the VM, since a bigint's arithmetic is the VM's. A handler has these functions, each returning false to
// stop reading, with `problem()` saying why:
//
//     bool comment(std::string_view text, bool ownLine);
//     bool beginStatement(bool returns);     // a const, a declaration, or the return starts
//     bool scalar(const LuwonScalar& value); // a value of the item being read
//     bool buffer(std::string_view bytes);
//     bool typeValue(const std::string& name, const char* at); // `types.number`, `integer.u8`, or a name no const has
//     bool beginTable(const char* at);       bool key(const LuwonScalar& key, const char* at);    bool endTable();
//     bool beginCall(const char* at);        bool endCall(const std::string& name, const char* at);
//     bool beginBundle(const char* at);      bool endBundle();
//     bool pushConst(size_t slot);           // a const's value, as a temporary that isn't an item yet
//     bool dupTemp();                        void popTemp();
//     bool commit();                         // the temporary on top is the value of the item being read
//     bool readField(const LuwonScalar& key, const char* at, LuwonScalar& scalar, const char*& kind);
//     bool readPosition(size_t position, const char* at, LuwonScalar& scalar, const char*& kind);
//     bool storeConst(size_t slot, const std::string& name);              // takes the value on top
//     bool scalarConst(const std::string& name, const LuwonScalar& value);
//     bool itemConst(const std::string& name);  // the item being read is the const's name
//     bool declaration(std::string_view text, const std::string& declaredClass); // a type or declaration, as written
//     bool tag(const std::string& name, const std::string& tag);
//     bool declareTag(const std::string& name, const std::string& field, const char* at); // `tag Score(count: number)`, or no field
//     bool hasNested(const std::string& name); // whether the decode was given a class, trait or enum called `name`
//     bool integer(std::string_view written, const char* at, std::string& literal); // `0xffu8` gives "255u8"
//     bool arithmetic(LuwonArithmetic op, const LuwonScalar& a, const LuwonScalar& b, const char* at,
//                     LuwonScalar& result, std::string& literal); // `a op b` with an integer; `literal` holds an integer result
//     bool integerText(const LuwonScalar& value, std::string& text); // the integer as `tostring` gives it
//     const char* problem();                 const char* problemPosition();   // null for the reader's position
//
// readField and readPosition replace the temporary on top with what they read: a scalar in `scalar` with nothing pushed
// and `kind` null, or a temporary of `kind` ("table", "object", ...).

namespace Luau
{
namespace Serialization
{

// How deep tables, objects and bundles in a data file can nest. It bounds the recursion of everything that walks a value.
inline constexpr size_t kLuwonMaxDepth = 200;

// How deep expressions and patterns in a data file can nest, counting what tables don't: `((1))`, `- -1`, `t[t[1]]`
// and `const .{ a as .{ b } } = t`. It bounds the reader's recursion.
inline constexpr size_t kLuwonMaxNesting = 1000;

// How many bytes string building (`..` and interpolation) can produce in one file. Doubling a string through a chain of
// consts grows it exponentially in the file's length.
inline constexpr size_t kLuwonMaxBuiltBytes = 256 * 1024 * 1024;

// Luwu Integers (rfcs/integers.md): how many decimal digits an integer in a data file can have. A chain of consts that
// squares an integer doubles its digits each time, and the VM allows ints of up to 2^32 bits.
inline constexpr size_t kLuwonMaxIntegerDigits = 4096;

// An arithmetic operator the reader has the handler apply to an integer
enum class LuwonArithmetic
{
    Add,
    Sub,
    Mul,
    Div,
    FloorDiv,
    Mod,
    Pow,
    Negate,
};

// A value the reader keeps: anything but a table, object, bundle or buffer
struct LuwonScalar
{
    enum class Kind
    {
        Nil,
        None,
        Boolean,
        Number,
        String,
        Vector,
        // Luwu Integers (rfcs/integers.md): `view` is the literal that writes it, as lua_pushintegerliteral gives it
        Integer,
    };

    Kind kind = Kind::Nil;
    bool boolean = false;
    double number = 0.0;
    // A string's bytes, or an integer's literal: in the text when they're written there as they are, in the lexer's
    // names for a name, and in the reader's strings otherwise. They stay put while the reader reads.
    std::string_view view;
    // the bytes are a name the lexer interned, so two names are the same exactly when their pointers are
    bool interned = false;
    float vector[4] = {};

    std::string_view text() const
    {
        return view;
    }

    static LuwonScalar viewing(std::string_view text)
    {
        LuwonScalar value;
        value.kind = Kind::String;
        value.view = text;
        return value;
    }

    static LuwonScalar name(const char* name)
    {
        LuwonScalar value = viewing(name);
        value.interned = true;
        return value;
    }

    const char* kindName() const
    {
        switch (kind)
        {
        case Kind::Nil:
            return "nil";
        case Kind::None:
            return "none";
        case Kind::Boolean:
            return "boolean";
        case Kind::Number:
            return "number";
        case Kind::String:
            return "string";
        case Kind::Vector:
            return "vector";
        case Kind::Integer:
            return "integer";
        }
        LUAU_UNREACHABLE();
    }
};

template<typename Handler>
class LuwonReader
{
public:
    LuwonReader(Handler& handler, std::string_view source)
        : handler(handler)
        , source(source)
        , names(allocator)
        , lexer(source.data(), source.size(), names)
    {
        lexer.setSkipComments(false);
        lineStarts.push_back(0);
        const char* end = source.data() + source.size();
        for (const char* c = source.data(); (c = static_cast<const char*>(memchr(c, '\n', end - c))) != nullptr;)
            lineStarts.push_back(size_t(++c - source.data()));
    }

    // Why reading stopped, and where in the text
    std::string problem;
    const char* problemAt = nullptr;

    bool read()
    {
        try
        {
            readFile();
            return true;
        }
        catch (const Stop&)
        {
            return false;
        }
    }

private:
    // Thrown to stop reading once `problem` is set
    struct Stop
    {
    };

    // A value an expression gave: a scalar, or a temporary on the handler's stack. A temporary that a constructor built
    // in place is the item already.
    struct Operand
    {
        LuwonScalar scalar;
        // "table", "object", "bundle" or "buffer" for a value on the handler's stack, or null for a scalar
        const char* kind = nullptr;
        // built in place, so it's the item already, rather than a const's value read as a temporary
        bool built = false;
        // how deep it nests
        size_t depth = 0;
        // the const the expression is the name of, as the lexer interned it, or null
        const char* constName = nullptr;
        const char* at = nullptr;
    };

    struct Const
    {
        // the slot of a value on the handler's side, or the value
        bool stored = false;
        size_t slot = 0;
        LuwonScalar scalar;
        const char* kind = nullptr;
        size_t depth = 0;
    };

    // A destructuring pattern: a name that binds the whole value, and the parts it takes from it
    struct Pattern;
    struct PatternPart
    {
        // `.{ name }` reads a field, `.( a )` a position, `.[ a ]` an index
        enum class Read
        {
            Field,
            Position,
            Index,
        };
        Read read = Read::Field;
        LuwonScalar key;
        size_t position = 0;
        const char* at = nullptr;
        std::vector<Pattern> target;
    };
    struct Pattern
    {
        // the name binding the whole value, as the lexer interned it, or null
        const char* name = nullptr;
        const char* at = nullptr;
        std::vector<PatternPart> parts;
        bool destructures = false;
    };

    Handler& handler;
    std::string_view source;
    std::vector<size_t> lineStarts;
    Allocator allocator;
    AstNameTable names;
    Lexer lexer;
    // by the name as the lexer interned it, so a lookup compares pointers
    std::unordered_map<const char*, Const> consts;
    size_t nextSlot = 1;
    size_t depth = 0;
    // The deepest nesting reached since the value being read began
    size_t deepest = 0;
    // How many readExpression and readPattern calls are running
    size_t nesting = 0;
    size_t builtBytes = 0;
    // The end of the last lexeme that isn't a comment, for positional reads that must touch it
    Position previousEnd{0, 0};
    struct QueuedComment
    {
        std::string_view text;
        bool ownLine;
    };
    // The strings the reader made, which the scalars it gives view; a deque doesn't move them as it grows
    std::deque<std::string> madeStrings;
    // The comments read but not given to the handler yet
    std::vector<QueuedComment> comments;

    // Positions and errors

    const char* at(const Position& position) const
    {
        if (position.line >= lineStarts.size())
            return source.data() + source.size();
        size_t offset = lineStarts[position.line] + position.column;
        return source.data() + std::min(offset, source.size());
    }

    const char* here() const
    {
        return at(lexer.current().location.begin);
    }

    LUAU_NORETURN void fail(const char* where, std::string message)
    {
        problem = std::move(message);
        problemAt = where;
        throw Stop{};
    }

    // Stops when the handler did
    void check(bool ok)
    {
        if (!ok)
        {
            problem = handler.problem() ? handler.problem() : "the value couldn't be built";
            problemAt = handler.problemPosition() ? handler.problemPosition() : here();
            throw Stop{};
        }
    }

    // Tokens

    const Lexeme& current() const
    {
        return lexer.current();
    }

    // Moves to the next lexeme, giving the handler each comment on the way
    const Lexeme& next()
    {
        previousEnd = lexer.current().location.end;
        for (;;)
        {
            const Lexeme& lexeme = lexer.next();
            if (lexeme.type == Lexeme::BrokenComment)
                fail(at(lexeme.location.begin), "This comment doesn't end: close it with ']]'");
            if (lexeme.type != Lexeme::Comment && lexeme.type != Lexeme::BlockComment)
                return lexeme;

            const char* begin = at(lexeme.location.begin);
            const char* end = at(lexeme.location.end);
            comments.push_back({std::string_view(begin, end - begin), startsLine(begin)});
        }
    }

    // Gives the handler the comments read so far. Comments are read ahead of the values they follow, so they wait for the
    // next item or statement to start, or for the value before them to be given.
    LUAU_FORCEINLINE void flushComments()
    {
        if (!comments.empty())
            flushQueuedComments();
    }

    void flushQueuedComments()
    {
        for (const QueuedComment& comment : comments)
            check(handler.comment(comment.text, comment.ownLine));
        comments.clear();
    }

    // Whether only space comes before `position` on its line
    bool startsLine(const char* position) const
    {
        const char* c = position;
        while (c > source.data() && (c[-1] == ' ' || c[-1] == '\t' || c[-1] == '\r'))
            c--;
        return c == source.data() || c[-1] == '\n';
    }

    bool isName(const char* name) const
    {
        return current().type == Lexeme::Name && strcmp(current().name, name) == 0;
    }

    void expect(char type, const char* what)
    {
        if (current().type != Lexeme::Type(type))
            fail(here(), format("Expected '%c' %s, got %s", type, what, current().toString().c_str()));
        next();
    }

    // Counts one level of `nesting` while it's alive
    class Nested
    {
    public:
        Nested(LuwonReader& reader, const char* where)
            : reader(reader)
        {
            if (++reader.nesting > kLuwonMaxNesting)
                reader.fail(where, format("Expressions in a data file can't nest more than %zu deep", kLuwonMaxNesting));
        }

        ~Nested()
        {
            reader.nesting--;
        }

        Nested(const Nested&) = delete;
        Nested& operator=(const Nested&) = delete;

    private:
        LuwonReader& reader;
    };

    void enter(const char* where)
    {
        depth++;
        deepest = std::max(deepest, depth);
        if (depth > kLuwonMaxDepth)
            fail(where, format("Tables in a data file can't nest more than %zu deep", kLuwonMaxDepth));
    }

    // Statements

    void readFile()
    {
        next();
        for (;;)
        {
            const Lexeme& lexeme = current();
            if (lexeme.type == Lexeme::Eof)
                fail(here(), "End the data file with 'return <value>'");

            if (lexeme.type == Lexeme::ReservedReturn)
            {
                readReturn();
                return;
            }

            readStatement();
            if (current().type == ';')
                next();
        }
    }

    void readStatement()
    {
        flushComments();
        const Lexeme& lexeme = current();
        const char* start = here();
        switch (int(lexeme.type))
        {
        case Lexeme::ReservedLocal:
        {
            Lexeme name = lexer.lookahead();
            if (name.type == '.' || (name.type == Lexeme::Name && lexer.lookaheadSecond().type == '.'))
                fail(start, "Destructure with 'const': data files have no 'local' bindings");
            std::string bound = name.type == Lexeme::Name ? name.name : "it";
            fail(start, "Declare '" + bound + "' with 'const': data files have no 'local' bindings");
        }
        case Lexeme::ReservedFunction:
            fail(start, "Data files can't define functions");
        case Lexeme::ReservedIf:
            fail(start, "Data files can't branch: 'if' statements aren't allowed");
        case Lexeme::ReservedWhile:
        case Lexeme::ReservedRepeat:
        case Lexeme::ReservedFor:
            fail(start, "Data files can't loop");
        case Lexeme::Name:
            break;
        default:
            fail(start, "Data files can only hold 'const' and 'type' declarations and a final 'return'");
        }

        if (isName("const"))
        {
            check(handler.beginStatement(/* returns= */ false));
            readConst();
            return;
        }

        bool exported = isName("export");
        if (exported)
        {
            Lexeme after = lexer.lookahead();
            bool exportsValue = after.type == Lexeme::ReservedLocal || (after.type == Lexeme::Name && strcmp(after.name, "const") == 0) ||
                                after.type == '.';
            if (exportsValue)
                fail(start, "Remove 'export': a data file's value is what it returns");
        }

        if (isName("type") || isName("declare") || exported)
        {
            check(handler.beginStatement(/* returns= */ false));
            readDeclaration();
            return;
        }

        bool definesType = (isName("class") || isName("trait") || isName("enum")) && lexer.lookahead().type == Lexeme::Name &&
                           strcmp(lexer.lookahead().name, "type") == 0;
        if (definesType)
        {
            check(handler.beginStatement(/* returns= */ false));
            readDeclaration();
            return;
        }
        bool declaresTag = isName("tag") && lexer.lookahead().type == Lexeme::Name;
        if (declaresTag)
        {
            check(handler.beginStatement(/* returns= */ false));
            readTags();
            return;
        }
        if (isName("enum") && lexer.lookahead().type == Lexeme::Name)
            fail(start, "Data files can't define enums: define the enum in a module and pass the enum to Luwon.decode in 'options.classes'");
        if (isName("class") || isName("trait"))
            fail(start, "Data files can't define classes: define the class in a module and pass the class to Luwon.decode in 'options.classes'");

        // An expression statement: an assignment or a call
        Lexeme after = lexer.lookahead();
        bool assigns = after.type == '=' || after.type == ',' || (after.type >= Lexeme::AddAssign && after.type <= Lexeme::ConcatAssign);
        if (assigns)
            fail(start, "Data files can't reassign anything: every binding is const");
        bool calls = after.type == '(' || after.type == '{' || after.type == '.' || after.type == ':' || after.type == Lexeme::QuotedString;
        if (calls)
            fail(start, "A data file can only call 'vector.create', 'buffer.fromstring' and classes, and only to give a const or the returned value");
        fail(start, "Data files can only hold 'const' and 'type' declarations and a final 'return'");
    }

    void readReturn()
    {
        flushComments();
        check(handler.beginStatement(/* returns= */ true));
        next();
        deepest = 0;
        Operand value = readExpression();
        if (current().type == ',')
            fail(here(), "Return exactly one value from a data file");
        emit(value);
        if (current().type == ';')
            next();
        if (current().type != Lexeme::Eof)
            fail(here(), format("Expected <eof> after the data file's 'return', got %s", current().toString().c_str()));
        flushComments();
    }

    // `const a = 1`, `const a, b = 1, 2`, `const a: T = 1` and destructuring: `const .{ a, b as c } = t`
    void readConst()
    {
        next();
        std::vector<Pattern> targets;
        for (;;)
        {
            targets.push_back(readPattern());
            if (current().type != ',')
                break;
            next();
        }

        if (current().type != '=')
            fail(here(), format("Expected '=' after the names of a const, got %s", current().toString().c_str()));
        next();

        // Like code, `const a, b = 1, a` reads an outer `a`: every value is read before any name is bound
        std::vector<Operand> values;
        for (;;)
        {
            deepest = 0;
            Operand value = readExpression();
            value.depth = std::max(value.depth, deepest);
            values.push_back(std::move(value));
            if (current().type != ',')
                break;
            next();
        }

        // Values past the names are dropped; the temporaries on top are the last values
        while (values.size() > targets.size())
        {
            if (values.back().kind)
                handler.popTemp();
            values.pop_back();
        }
        for (size_t i = targets.size(); i-- > 0;)
        {
            Operand value = i < values.size() ? values[i] : Operand{};
            bind(targets[i], value);
        }
        flushComments();
    }

    Pattern readPattern()
    {
        Nested nested(*this, here());
        Pattern pattern;
        pattern.at = here();
        if (current().type == Lexeme::Name)
        {
            pattern.name = current().name;
            next();
            // `name: T`
            if (current().type == ':')
            {
                next();
                skipType();
            }
        }
        else if (current().type != '.')
        {
            fail(here(), format("Expected a name after 'const', got %s", current().toString().c_str()));
        }

        if (current().type == '.')
        {
            if (!FFlag::LuwuDestructuring)
                fail(here(), "Destructuring isn't available in this runtime (FFlag LuwuDestructuring)");
            readPatternParts(pattern);
        }
        return pattern;
    }

    // `.{ ... }`, `.( ... )` or `.[ ... ]` after a pattern's name, at the `.`
    void readPatternParts(Pattern& pattern)
    {
        pattern.destructures = true;
        next();
        Lexeme::Type open = current().type;
        if (open != '{' && open != '(' && open != '[')
            fail(here(), format("Expected '{', '(' or '[' after '.' in a pattern, got %s", current().toString().c_str()));
        Lexeme::Type close = open == '{' ? Lexeme::Type('}') : open == '(' ? Lexeme::Type(')') : Lexeme::Type(']');
        next();

        size_t index = 0;
        while (current().type != close)
        {
            index++;
            PatternPart part;
            part.at = here();
            if (open == '{')
                readFieldPart(part);
            else
            {
                part.read = open == '(' ? PatternPart::Read::Position : PatternPart::Read::Index;
                part.position = index;
                part.key.kind = LuwonScalar::Kind::Number;
                part.key.number = double(index);
                part.target.push_back(readPattern());
            }
            pattern.parts.push_back(std::move(part));

            if (current().type == ',')
                next();
            else if (current().type != close)
                fail(here(), format("Expected ',' or '%c' in the pattern, got %s", char(close), current().toString().c_str()));
        }
        next();
    }

    // A part of `.{ ... }`: `name`, `name as target`, `[key] as target` or `2 as target`
    void readFieldPart(PatternPart& part)
    {
        if (current().type == '[')
        {
            next();
            Operand key = readExpression();
            if (key.kind)
                fail(part.at, "A pattern's key must be a string, number, integer or boolean");
            part.key = key.scalar;
            expect(']', "after a pattern's key");
        }
        else if (current().type == Lexeme::Number)
        {
            part.read = PatternPart::Read::Position;
            // a position that isn't a whole number from 1 is 0, which nothing has
            double number = readNumber().number;
            bool whole = number >= 1 && number <= double(INT_MAX) && number == floor(number);
            part.position = whole ? size_t(number) : 0;
        }
        else if (current().type == Lexeme::Name)
        {
            part.key = LuwonScalar::name(current().name);
            Pattern target;
            target.name = current().name;
            target.at = part.at;
            next();
            if (!isName("as"))
            {
                if (current().type == ':')
                {
                    next();
                    skipType();
                }
                part.target.push_back(std::move(target));
                return;
            }
        }
        else
        {
            fail(here(), format("Expected a name, '[key]' or a position in the pattern, got %s", current().toString().c_str()));
        }

        if (!isName("as"))
            fail(here(), "Name what a computed key or a position binds with 'as': '[1] as head'");
        next();
        part.target.push_back(readPattern());
    }

    // Binds `pattern` to `value`, which is on the handler's stack when it isn't a scalar, and takes it off
    void bind(const Pattern& pattern, const Operand& value)
    {
        for (const PatternPart& part : pattern.parts)
        {
            if (value.kind)
                check(handler.dupTemp());
            Operand read = readPart(value, part);
            bind(part.target.front(), read);
        }

        if (pattern.name)
            defineConst(pattern.name, value);
        else if (value.kind)
            handler.popTemp();
    }

    // What one part of a pattern takes from `value`. A temporary `value` was duplicated for it, and the read replaces the
    // copy.
    Operand readPart(const Operand& value, const PatternPart& part)
    {
        if (part.read == PatternPart::Read::Position)
            return readPosition(value, part.position, part.at);
        return readField(value, part.key, part.at);
    }

    void defineConst(const char* name, const Operand& value)
    {
        Const binding;
        binding.depth = value.depth;
        if (value.kind)
        {
            binding.stored = true;
            binding.slot = nextSlot++;
            binding.kind = value.kind;
            check(handler.storeConst(binding.slot, name));
        }
        else
        {
            binding.scalar = value.scalar;
            check(handler.scalarConst(name, value.scalar));
        }
        consts[name] = std::move(binding);
    }

    // A statement only Analysis reads: a type, a type function, a `declare` or `class type`. A `declare class` whose only
    // member is `static __tag = "..."` gives the class's calls that tag, and encoding writes it back from the tags it uses.
    void readDeclaration()
    {
        const char* start = here();
        bool declares = isName("declare");
        std::string declaredClass;
        bool onlyTag = false;

        if (declares)
        {
            next();
            if ((isName("class") || isName("trait") || isName("enum")) && lexer.lookahead().type == Lexeme::Name)
            {
                next();
                declaredClass = current().name;
                onlyTag = readClassBody(declaredClass);
            }
            else if (isName("extern"))
                skipToEnd();
            else if (current().type == Lexeme::ReservedFunction)
                skipFunctionSignature();
            else if (current().type == Lexeme::Name)
            {
                // `declare name: T`
                next();
                if (current().type != ':')
                    fail(here(), format("Expected ':' after the declared name, got %s", current().toString().c_str()));
                next();
                skipType();
            }
            else
                fail(here(), format("Expected a declaration after 'declare', got %s", current().toString().c_str()));
        }
        else if (isName("class") || isName("trait") || isName("enum"))
        {
            // `class type Name`
            next();
            next();
            readClassBody("");
        }
        else
        {
            if (isName("export"))
                next();
            if (!isName("type"))
                fail(here(), "Data files can only hold 'const' and 'type' declarations and a final 'return'");
            next();
            if (current().type == Lexeme::ReservedFunction)
                skipBlock();
            else
                skipTypeAlias();
        }

        std::string_view text = declarationText(start);
        if (!onlyTag)
            check(handler.declaration(text, declaredClass));
    }

    // Luwu Tags (rfcs/tags.md): `tag Common, Library` or `tag Score(count: number)`
    void readTags()
    {
        const char* start = here();
        if (!FFlag::DebugLuwuTags)
            fail(start, "Tags aren't available in this runtime (FFlag DebugLuwuTags)");

        size_t declared = 0;
        do
        {
            next();
            const char* where = here();
            if (current().type != Lexeme::Name)
                fail(where, format("Expected a tag's name, got %s", current().toString().c_str()));
            if (isName("class") && lexer.lookahead().type == Lexeme::Name)
                fail(where, format("Remove 'class': write 'tag %s'", lexer.lookahead().name));

            std::string name = current().name;
            if (consts.count(current().name))
                fail(where, format("'%s' is already the name of a const", name.c_str()));
            next();

            std::string field;
            if (current().type == '(')
            {
                if (declared > 0)
                    fail(here(), format("Declare 'tag %s(...)' on a separate line: a comma list only declares tags without a field", name.c_str()));
                field = readTagField();
            }
            if (isName("implements"))
                fail(
                    here(),
                    format(
                        "Data files can't implement traits: declare '%s' in a module and pass the tag to Luwon.decode in 'options.classes'", name.c_str()
                    )
                );
            if (isName("with"))
                fail(
                    here(),
                    format(
                        "Data files can't give a tag a 'with' body: declare '%s' in a module and pass the tag to Luwon.decode in 'options.classes'",
                        name.c_str()
                    )
                );
            check(handler.declareTag(name, field, where));
            declared++;

            if (current().type == ',' && !field.empty())
                fail(here(), format("Declare 'tag %s(...)' on a separate line: a comma list only declares tags without a field", name.c_str()));
        } while (current().type == ',');

        check(handler.declaration(declarationText(start), ""));
    }

    // `(count: number)` after a tag's name. Returns the field's name.
    std::string readTagField()
    {
        next();
        if (current().type != Lexeme::Name)
            fail(here(), format("Expected the name of the tag's field, got %s", current().toString().c_str()));
        std::string field = current().name;
        next();
        if (current().type == ':')
        {
            next();
            skipType();
        }
        if (current().type == '=')
            fail(here(), "Remove the default: a data file has to write the value of every tag");
        if (current().type == ',')
            fail(here(), "A tag holds one field: define a class in a module for more");
        if (current().type != ')')
            fail(here(), format("Expected ')' after the tag's field, got %s", current().toString().c_str()));
        next();
        return field;
    }

    // The declaration that starts at `start` and ends before the current lexeme, as written. The comments inside it are part
    // of its text. Comments after it are read later.
    std::string_view declarationText(const char* start)
    {
        const char* end = at(previousEnd);
        comments.erase(
            std::remove_if(
                comments.begin(),
                comments.end(),
                [&](const QueuedComment& comment)
                {
                    return comment.text.data() < end;
                }
            ),
            comments.end()
        );
        return std::string_view(start, end - start);
    }

    // From a class's name to its `end`. Reads `static __tag = "..."` into the class's tag and returns whether that was its
    // only member.
    bool readClassBody(const std::string& name)
    {
        next();
        if (current().type == '<')
            skipBalanced();
        if (current().type == '(')
            skipBalanced();
        // `implements a.B, C`: dotted names joined by commas
        while (isName("implements") || isName("needs"))
        {
            do
            {
                next();
                while (current().type == Lexeme::Name && lexer.lookahead().type == '.')
                {
                    next();
                    next();
                }
                if (current().type == Lexeme::Name)
                    next();
            } while (current().type == ',');
        }

        bool tagged = false;
        bool others = false;
        // Luwu Nested Declarations (rfcs/nested-declarations.md): how many nested bodies are open
        size_t nested = 0;
        while (current().type != Lexeme::ReservedEnd || nested > 0)
        {
            if (current().type == Lexeme::Eof)
                fail(here(), "Expected 'end' to close the class declaration");

            bool opensDeclaration = (isName("class") || isName("trait") || isName("enum")) && lexer.lookahead().type == Lexeme::Name;
            // Luwu Tags (rfcs/tags.md): the body of `tag Meters(value: number) with`. A member can be named `with` too.
            bool opensTagBody = isName("with") && lexer.lookahead().type != ':' && lexer.lookahead().type != '(';
            if (opensDeclaration || opensTagBody)
                nested++;
            else if (current().type == Lexeme::ReservedEnd)
                nested--;

            bool tagMember = nested == 0 && isName("static") && lexer.lookahead().type == Lexeme::Name && strcmp(lexer.lookahead().name, "__tag") == 0;
            if (tagMember && !name.empty())
            {
                next();
                next();
                if (current().type == '=' && next().type == Lexeme::QuotedString)
                {
                    std::string tag = readStringToken();
                    check(handler.tag(name, tag));
                    tagged = true;
                    continue;
                }
            }

            others = true;
            next();
        }
        next();
        return tagged && !others;
    }

    void skipToEnd()
    {
        while (current().type != Lexeme::ReservedEnd)
        {
            if (current().type == Lexeme::Eof)
                fail(here(), "Expected 'end' to close the declaration");
            next();
        }
        next();
    }

    // `function name(params): T` without a body
    void skipFunctionSignature()
    {
        next();
        while (current().type != '(' && current().type != Lexeme::Eof)
            next();
        skipBalanced();
        if (current().type == ':')
        {
            next();
            skipType();
        }
    }

    // From a block's opening keyword past its `end`
    void skipBlock()
    {
        int blocks = 0;
        do
        {
            switch (int(current().type))
            {
            case Lexeme::ReservedFunction:
            case Lexeme::ReservedDo:
            case Lexeme::ReservedIf:
            case Lexeme::ReservedRepeat:
                blocks++;
                break;
            case Lexeme::ReservedEnd:
            case Lexeme::ReservedUntil:
                blocks--;
                break;
            case Lexeme::Eof:
                fail(here(), "Expected 'end' to close the type function");
            }
            next();
        } while (blocks > 0);
    }

    // `Name<T> = type` after `type`
    void skipTypeAlias()
    {
        if (current().type != Lexeme::Name)
            fail(here(), format("Expected the type's name after 'type', got %s", current().toString().c_str()));
        next();
        if (current().type == '<')
            skipBalanced();
        if (current().type != '=')
            fail(here(), format("Expected '=' after the type's name, got %s", current().toString().c_str()));
        next();
        skipType();
    }

    static bool opens(Lexeme::Type type)
    {
        return type == '(' || type == '{' || type == '[' || type == '<';
    }

    static bool closes(Lexeme::Type type)
    {
        return type == ')' || type == '}' || type == ']' || type == '>';
    }

    // From an opening bracket past its closing one
    void skipBalanced()
    {
        int open = 0;
        do
        {
            if (current().type == Lexeme::Eof)
                fail(here(), "Expected a closing bracket");
            if (opens(current().type))
                open++;
            else if (closes(current().type))
                open--;
            next();
        } while (open > 0);
    }

    // Whether a statement starts at the current lexeme, which ends a type
    bool startsStatement() const
    {
        switch (int(current().type))
        {
        case Lexeme::ReservedReturn:
        case Lexeme::ReservedLocal:
        case Lexeme::ReservedFunction:
        case Lexeme::Eof:
            return true;
        case Lexeme::Name:
            return isName("const") || isName("type") || isName("export") || isName("declare") || isName("class") || isName("trait") ||
                   isName("enum") ||
                   (FFlag::DebugLuwuTags && isName("tag"));
        default:
            return false;
        }
    }

    // A type, which only Analysis reads: up to what can't continue it outside brackets
    void skipType()
    {
        int open = 0;
        for (;;)
        {
            Lexeme::Type type = current().type;
            if (open == 0)
            {
                bool ends = type == '=' || type == ',' || type == ';' || closes(type) || type == Lexeme::Dot2 || type == '+' ||
                            type == '-' || type == '*' || type == '/' || type == Lexeme::FloorDiv || type == '%' || type == '^' ||
                            startsStatement();
                if (ends)
                    return;
            }
            if (type == Lexeme::Eof)
                return;
            if (opens(type))
                open++;
            else if (closes(type))
                open--;
            next();
        }
    }

    // Expressions

    // The priorities Luau's parser gives binary operators: left, then right
    struct Priority
    {
        int left;
        int right;
    };

    enum class Binary
    {
        None,
        Add,
        Sub,
        Mul,
        Div,
        FloorDiv,
        Mod,
        Pow,
        Concat,
        Branch,
    };

    Binary binaryAt(Priority& priority, const char*& written) const
    {
        switch (int(current().type))
        {
        case '+':
            priority = {6, 6};
            written = "+";
            return Binary::Add;
        case '-':
            priority = {6, 6};
            written = "-";
            return Binary::Sub;
        case '*':
            priority = {7, 7};
            written = "*";
            return Binary::Mul;
        case '/':
            priority = {7, 7};
            written = "/";
            return Binary::Div;
        case Lexeme::FloorDiv:
            priority = {7, 7};
            written = "//";
            return Binary::FloorDiv;
        case '%':
            priority = {7, 7};
            written = "%";
            return Binary::Mod;
        case '^':
            priority = {10, 9};
            written = "^";
            return Binary::Pow;
        case Lexeme::Dot2:
            priority = {5, 4};
            written = "..";
            return Binary::Concat;
        case Lexeme::ReservedAnd:
            priority = {2, 2};
            written = "and";
            return Binary::Branch;
        case Lexeme::ReservedOr:
            priority = {1, 1};
            written = "or";
            return Binary::Branch;
        case Lexeme::Equal:
            priority = {3, 3};
            written = "==";
            return Binary::Branch;
        case Lexeme::NotEqual:
            priority = {3, 3};
            written = "~=";
            return Binary::Branch;
        case '<':
            priority = {3, 3};
            written = "<";
            return Binary::Branch;
        case '>':
            priority = {3, 3};
            written = ">";
            return Binary::Branch;
        case Lexeme::LessEqual:
            priority = {3, 3};
            written = "<=";
            return Binary::Branch;
        case Lexeme::GreaterEqual:
            priority = {3, 3};
            written = ">=";
            return Binary::Branch;
        default:
            return Binary::None;
        }
    }

    Operand readExpression(int limit = 0)
    {
        Nested nested(*this, here());
        Operand left;
        const char* start = here();
        if (current().type == '-')
        {
            next();
            // Luwu Integers (rfcs/integers.md): `-128i8` is read whole, since 128i8 is out of range. `-2int ^ 2int` is
            // still `-(2int ^ 2int)`.
            bool negatedInteger = current().type == Lexeme::Number && isIntegerLiteral(current()) && lexer.lookahead().type != '^';
            if (negatedInteger)
                left = literalOperand(readNumber(/* negated= */ true), start);
            else
                left = negate(readExpression(8), start);
        }
        else if (current().type == Lexeme::ReservedNot)
            fail(start, "Data files can't branch: 'not' isn't allowed");
        else if (current().type == '#')
            fail(start, "'#' isn't allowed in a data file");
        else
            left = readSimpleExpression();

        return continueExpression(std::move(left), limit, start);
    }

    // The binary operators after `left`, which starts at `start`, that bind tighter than `limit`
    Operand continueExpression(Operand left, int limit, const char* start)
    {
        for (;;)
        {
            Priority priority{0, 0};
            const char* written = "";
            const char* opAt = here();
            Binary op = binaryAt(priority, written);
            if (op == Binary::None || priority.left <= limit)
                return left;
            if (op == Binary::Branch)
                fail(start, format("Data files can't branch: '%s' isn't allowed", written));

            next();
            Operand right = readExpression(priority.right);
            left = applyBinary(op, written, left, right, start, opAt);
        }
    }

    Operand scalarOperand(LuwonScalar value, const char* where)
    {
        Operand operand;
        operand.scalar = std::move(value);
        operand.at = where;
        return operand;
    }

    // A literal the reader is past. Like Luau, a literal can take `:: T` but no other suffix.
    Operand literalOperand(LuwonScalar value, const char* where)
    {
        if (current().type == Lexeme::DoubleColon)
        {
            next();
            skipType();
        }
        return scalarOperand(std::move(value), where);
    }

    Operand readSimpleExpression()
    {
        const char* start = here();
        const Lexeme& lexeme = current();
        switch (int(lexeme.type))
        {
        case Lexeme::ReservedNil:
            next();
            return literalOperand(LuwonScalar{}, start);
        case Lexeme::ReservedTrue:
        case Lexeme::ReservedFalse:
        {
            LuwonScalar value;
            value.kind = LuwonScalar::Kind::Boolean;
            value.boolean = lexeme.type == Lexeme::ReservedTrue;
            next();
            return literalOperand(std::move(value), start);
        }
        case Lexeme::Number:
            return literalOperand(readNumber(), start);
        case Lexeme::QuotedString:
        case Lexeme::RawString:
        case Lexeme::InterpStringSimple:
            return literalOperand(readStringScalar(), start);
        case Lexeme::InterpStringBegin:
            return literalOperand(readInterpString(), start);
        case Lexeme::BrokenString:
            fail(start, "Malformed string; did you forget to finish it?");
        case Lexeme::BrokenInterpDoubleBrace:
            fail(start, "Double braces are not permitted within interpolated strings; did you mean '\\{'?");
        case '{':
            return readSuffixes(readTable(start, /* shorthand= */ false));
        case '(':
        {
            next();
            Operand inner = readExpression();
            expect(')', "to close the parentheses");
            return readSuffixes(std::move(inner));
        }
        case '.':
        {
            Lexeme after = lexer.lookahead();
            if (after.type == '{')
            {
                next();
                return readSuffixes(readTable(start, /* shorthand= */ true));
            }
            if (after.type == '(')
                return readSuffixes(readBundle(start));
            break;
        }
        case Lexeme::Name:
        {
            const char* name = lexeme.name;
            next();
            return readName(name, start);
        }
        case Lexeme::ReservedFunction:
            fail(start, "Data files can't define functions");
        case Lexeme::ReservedIf:
            fail(start, "Data files can't branch: if-else expressions aren't allowed");
        case Lexeme::Dot3:
            fail(start, "'...' isn't allowed in a data file");
        default:
            break;
        }
        fail(start, format("Expected a value, got %s", lexeme.toString().c_str()));
    }

    // A name, which the lexer is past: `None` (or `none`), a const, a constructor call, or a library's constructor
    Operand readName(const char* name, const char* start)
    {
        Lexeme::Type after = current().type;
        bool callFollows = after == '(' || after == '{' || after == Lexeme::QuotedString || after == Lexeme::RawString;
        Lexeme::Type second = after == '.' ? lexer.lookahead().type : Lexeme::Eof;
        bool shorthandFollows = second == '{';

        auto found = consts.find(name);
        if (found != consts.end())
        {
            if (callFollows || shorthandFollows || after == ':')
                fail(start, "Only 'vector.create', 'buffer.fromstring' and classes can be called in a data file");
            Operand operand = constOperand(name, found->second, start);
            return readSuffixes(std::move(operand));
        }

        if ((strcmp(name, "None") == 0 || strcmp(name, "none") == 0) && !callFollows && after != '.')
        {
            if (!FFlag::LuwuNonePrimitive)
                fail(start, "'None' isn't available in this runtime (FFlag LuwuNonePrimitive)");
            LuwonScalar value;
            value.kind = LuwonScalar::Kind::None;
            return scalarOperand(std::move(value), start);
        }

        if (callFollows || shorthandFollows)
            return readSuffixes(readCall(name, start));

        if (second == Lexeme::Name)
            return readLibraryCall(name, start);

        // a class or trait the decode was given, as a container's element type
        return readTypeValue(name, start);
    }

    // A type a container's elements can have: `types.number`, `integer.u8`, or a class's tag
    Operand readTypeValue(const std::string& name, const char* start)
    {
        check(handler.typeValue(name, start));
        Operand operand;
        operand.kind = "type";
        operand.built = true;
        operand.at = start;
        return readSuffixes(std::move(operand));
    }

    Operand constOperand(const char* name, const Const& binding, const char* where)
    {
        Operand operand;
        operand.at = where;
        operand.constName = name;
        operand.depth = binding.depth;
        if (binding.stored)
        {
            if (depth + binding.depth > kLuwonMaxDepth)
                fail(where, format("Tables in a data file can't nest more than %zu deep", kLuwonMaxDepth));
            deepest = std::max(deepest, depth + binding.depth);
            check(handler.pushConst(binding.slot));
            operand.kind = binding.kind;
        }
        else
        {
            operand.scalar = binding.scalar;
        }
        return operand;
    }

    // Reads after a value: `.name`, `[key]`, `.1` and `:: T`
    Operand readSuffixes(Operand value)
    {
        for (;;)
        {
            const char* start = here();
            const Lexeme& lexeme = current();
            bool positional = lexeme.type == Lexeme::Number && lexeme.getLength() > 0 && lexeme.data[0] == '.' &&
                              lexeme.location.begin == previousEnd;
            if (positional)
            {
                if (!FFlag::LuwuDestructuring)
                    fail(start, "Positional reads aren't available in this runtime (FFlag LuwuDestructuring)");
                value = readPositions(value, start);
                continue;
            }

            switch (int(lexeme.type))
            {
            case '.':
            {
                next();
                if (current().type != Lexeme::Name)
                    fail(here(), format("Expected a field's name after '.', got %s", current().toString().c_str()));
                LuwonScalar key = LuwonScalar::name(current().name);
                next();
                value = readFieldOf(value, key, start);
                break;
            }
            case '[':
            {
                next();
                Operand key = readExpression();
                expect(']', "to close the index");
                if (key.kind)
                    fail(key.at, format("A table key in a data file must be a string, number, integer or boolean, not a %s", key.kind));
                value = readFieldOf(value, key.scalar, start);
                break;
            }
            case Lexeme::DoubleColon:
                next();
                skipType();
                break;
            case '(':
            case '{':
            case ':':
            case Lexeme::QuotedString:
                fail(start, "Only 'vector.create', 'buffer.fromstring' and classes can be called in a data file");
            default:
                return value;
            }
        }
    }

    // The value at `key` in `value`, which a read through a suffix takes over: it's no longer the const's name
    Operand readFieldOf(Operand value, const LuwonScalar& key, const char* where)
    {
        if (value.built)
            fail(where, "Only constant values are allowed in a data file");
        Operand result = readField(value, key, where);
        return result;
    }

    Operand readField(const Operand& value, const LuwonScalar& key, const char* where)
    {
        if (!value.kind)
        {
            if (value.scalar.kind == LuwonScalar::Kind::Vector)
                return vectorComponent(value.scalar, key, where);
            fail(where, format("Can't read a field from a %s", value.scalar.kindName()));
        }

        Operand result;
        result.at = where;
        result.depth = value.depth > 0 ? value.depth - 1 : 0;
        const char* kind = nullptr;
        check(handler.readField(key, where, result.scalar, kind));
        result.kind = kind;
        keepRead(result.scalar);
        return result;
    }

    Operand readPosition(const Operand& value, size_t position, const char* where)
    {
        if (!value.kind)
        {
            fail(
                where,
                format("A %s has no positions; read its item with '[%zu]' or '.[...]'", value.scalar.kindName(), position)
            );
        }

        Operand result;
        result.at = where;
        result.depth = value.depth > 0 ? value.depth - 1 : 0;
        const char* kind = nullptr;
        check(handler.readPosition(position, where, result.scalar, kind));
        result.kind = kind;
        keepRead(result.scalar);
        return result;
    }

    // A string read out of a table is a copy: a class's code or a GC step can free the string before the reader is done
    void keepRead(LuwonScalar& scalar)
    {
        if (scalar.kind == LuwonScalar::Kind::String || scalar.kind == LuwonScalar::Kind::Integer)
            scalar.view = keep(std::string(scalar.text()));
    }

    // `.1.2`, which the lexer reads as one number
    Operand readPositions(Operand value, const char* where)
    {
        std::string written(current().data, current().getLength());
        next();
        size_t dot = 0;
        while (dot < written.size())
        {
            size_t end = written.find('.', dot + 1);
            if (end == std::string::npos)
                end = written.size();
            std::string digits = written.substr(dot + 1, end - dot - 1);
            bool valid = !digits.empty() && digits.find_first_not_of("0123456789") == std::string::npos;
            if (!valid || digits[0] == '0')
                fail(where, "A position is a whole number from 1: 'x.1'");
            if (value.built)
                fail(where, "Only constant values are allowed in a data file");
            value = readPosition(value, size_t(strtoull(digits.c_str(), nullptr, 10)), where);
            dot = end;
        }
        return value;
    }

    Operand vectorComponent(const LuwonScalar& vector, const LuwonScalar& key, const char* where)
    {
        static const char* kComponents = "xyzw";
        bool isComponent = key.kind == LuwonScalar::Kind::String && key.text().size() == 1;
        const char* component = isComponent ? strchr(kComponents, tolower((unsigned char)key.text()[0])) : nullptr;
        if (!component || *component == 0)
            fail(where, "A vector only has the fields 'x', 'y', 'z' and 'w'");

        LuwonScalar value;
        value.kind = LuwonScalar::Kind::Number;
        value.number = vector.vector[component - kComponents];
        return scalarOperand(std::move(value), where);
    }

    // `lib.name(...)`: `vector.create`, `buffer.fromstring` or a builtin class. The lexer is at the `.`.
    Operand readLibraryCall(const std::string& library, const char* start)
    {
        next();
        std::string function = current().name;
        next();
        bool calls = current().type == '(';

        if (library == "vector" && function == "create" && calls)
            return readVectorCreate(start);
        // Luwu Integers (rfcs/integers.md): the limits of `int`, `integer.dynamic.max` and `integer.dynamic.min`
        bool limitFollows = library == "integer" && function == "dynamic" && current().type == '.' && lexer.lookahead().type == Lexeme::Name;
        if (limitFollows)
        {
            const char* limit = lexer.lookahead().name;
            bool named = strcmp(limit, "max") == 0 || strcmp(limit, "min") == 0;
            if (named)
            {
                if (!FFlag::DebugLuwuIntegers)
                    fail(start, "Integers aren't available in this runtime (FFlag DebugLuwuIntegers)");
                next();
                next();
                std::string literal;
                check(handler.integer(std::string("integer.dynamic.") + limit, start, literal));
                return readSuffixes(literalOperand(integerScalar(std::move(literal), start), start));
            }
        }
        if ((library == "types" || library == "integer") && !calls)
            return readTypeValue(library + "." + function, start);

        // `collections.Text("hé")`, `collections.Vec.from { 1, 2 }`
        if (library == "collections")
        {
            std::string written = library + "." + function;
            if (current().type == '.' && lexer.lookahead().type == Lexeme::Name)
            {
                next();
                written += std::string(".") + current().name;
                next();
            }
            bool callFollows = current().type == '(' || current().type == '{';
            for (const LuwonCollection& collection : luwonCollections())
            {
                if (callFollows && written == collection.constructor)
                    return readSuffixes(readCall(written, start));
            }
            fail(start, "'" + written + "' isn't a collection a data file can build; write 'collections.Vec(...)', "
                        "'collections.Vec.from(...)', 'collections.Vec.of(...)', the same for VecDeque, 'collections.OrderedMap { ... }' "
                        "or 'collections.Text(\"...\")'");
        }
        if (library == "buffer" && function == "fromstring" && calls)
            return readBufferFromString(start);

        for (const LuwonBuiltinClass& builtin : luwonBuiltinClasses())
        {
            bool named = library == builtin.library && function == builtin.name;
            bool callFollows = current().type == '(' || current().type == '{';
            if (named && callFollows)
                return readSuffixes(readCall(library + "." + function, start));
        }

        // Luwu Nested Declarations (rfcs/nested-declarations.md): `Shape.Circle(2)` and `Status.Working`
        if (handler.hasNested(library))
        {
            std::string path = library + "." + function;
            while (current().type == '.' && lexer.lookahead().type == Lexeme::Name)
            {
                next();
                path += std::string(".") + current().name;
                next();
            }
            bool callFollows = current().type == '(' || current().type == '{';
            return callFollows ? readSuffixes(readCall(path, start)) : readTypeValue(path, start);
        }

        if (library == "vector" || library == "buffer" || calls)
            fail(start, "Only 'vector.create', 'buffer.fromstring' and classes can be called in a data file");
        fail(start, "Unknown name '" + library + "': a data file can only use consts declared above");
    }

    std::vector<Operand> readScalarArguments()
    {
        std::vector<Operand> args;
        next();
        while (current().type != ')')
        {
            args.push_back(readExpression());
            if (current().type == ',')
                next();
            else if (current().type != ')')
                fail(here(), format("Expected ',' or ')' after an argument, got %s", current().toString().c_str()));
        }
        next();
        return args;
    }

    Operand readVectorCreate(const char* start)
    {
        std::vector<Operand> args = readScalarArguments();
        if (args.size() != 3 && args.size() != 4)
            fail(start, format("vector.create takes 3 or 4 numbers, but got %zu", args.size()));

        LuwonScalar value;
        value.kind = LuwonScalar::Kind::Vector;
        for (size_t i = 0; i < args.size(); i++)
        {
            if (args[i].kind)
                handler.popTemp();
            bool number = !args[i].kind && args[i].scalar.kind == LuwonScalar::Kind::Number;
            if (!number)
            {
                const char* kind = args[i].kind ? args[i].kind : args[i].scalar.kindName();
                fail(args[i].at, format("vector.create takes numbers, but argument %zu is a %s", i + 1, kind));
            }
            value.vector[i] = float(args[i].scalar.number);
        }
        return readSuffixes(scalarOperand(std::move(value), start));
    }

    Operand readBufferFromString(const char* start)
    {
        std::vector<Operand> args = readScalarArguments();
        bool oneString = args.size() == 1 && !args[0].kind && args[0].scalar.kind == LuwonScalar::Kind::String;
        if (!oneString)
            fail(start, "buffer.fromstring takes one string");

        check(handler.buffer(args[0].scalar.text()));
        Operand operand;
        operand.kind = "buffer";
        operand.built = true;
        operand.at = start;
        return readSuffixes(std::move(operand));
    }

    // `Name(args)`, `Name { ... }`, `Name.{ ... }` or `Name "text"`; the lexer is past the name
    Operand readCall(const std::string& name, const char* start)
    {
        enter(start);
        check(handler.beginCall(start));
        if (current().type == '(')
        {
            next();
            while (current().type != ')')
            {
                readItemValue();
                if (current().type == ',')
                    next();
                else if (current().type != ')')
                    fail(here(), format("Expected ',' or ')' after an argument, got %s", current().toString().c_str()));
            }
            next();
        }
        else
        {
            // one table or string argument
            readItemValue();
        }
        depth--;
        flushComments();
        check(handler.endCall(name, start));

        Operand operand;
        operand.kind = "object";
        operand.built = true;
        operand.at = start;
        return operand;
    }

    // `.(a, b)`, a bundle of its values
    Operand readBundle(const char* start)
    {
        next();
        enter(start);
        check(handler.beginBundle(start));
        next();
        while (current().type != ')')
        {
            readItemValue();
            if (current().type == ',')
                next();
            else if (current().type != ')')
                fail(here(), format("Expected ',' or ')' in the bundle, got %s", current().toString().c_str()));
        }
        next();
        depth--;
        flushComments();
        check(handler.endBundle());

        Operand operand;
        operand.kind = "bundle";
        operand.built = true;
        operand.at = start;
        return operand;
    }

    // `{ items }`, or `.{ name, key = value }` where a bare name is a field of the same name. The lexer is at the `{`.
    // The string keys of a table being read, as the lexer's names interned them, so a key written twice is found by
    // comparing pointers
    struct TableKeys
    {
        std::vector<const char*> few;
        std::unordered_set<const char*> many;

        // Adds `key` and returns whether it was new
        bool insert(const char* key)
        {
            if (many.empty())
            {
                if (std::find(few.begin(), few.end(), key) != few.end())
                    return false;
                few.push_back(key);
                if (few.size() <= 16)
                    return true;
                many.insert(few.begin(), few.end());
                return true;
            }
            return many.insert(key).second;
        }
    };

    Operand readTable(const char* start, bool shorthand)
    {
        enter(start);
        check(handler.beginTable(start));
        next();
        TableKeys keys;
        while (current().type != '}')
        {
            readTableItem(shorthand, keys);
            if (current().type == ',' || current().type == ';')
                next();
            else if (current().type != '}')
                fail(here(), format("Expected ',' or '}' after a table's item, got %s", current().toString().c_str()));
        }
        next();
        depth--;
        flushComments();
        check(handler.endTable());

        Operand operand;
        operand.kind = "table";
        operand.built = true;
        operand.at = start;
        return operand;
    }

    // Gives the handler a string key, which a table can only have once
    void stringKey(const char* name, const char* at, TableKeys& keys)
    {
        if (!keys.insert(name))
            fail(at, "This key is already in the table");
        check(handler.key(LuwonScalar::name(name), at));
    }

    void readTableItem(bool shorthand, TableKeys& keys)
    {
        flushComments();
        const char* start = here();
        if (current().type == '[')
        {
            next();
            Operand key = readExpression();
            expect(']', "to close the key");
            if (current().type != '=')
                fail(here(), format("Expected '=' after the key, got %s", current().toString().c_str()));
            next();
            readKeyedItem(key, start, keys);
            return;
        }

        if (current().type != Lexeme::Name)
        {
            readItemValue();
            return;
        }

        // `name = value`, a bare name in `.{ ... }`, or a value that starts with a name
        const char* name = current().name;
        next();
        if (current().type == '=')
        {
            next();
            stringKey(name, start, keys);
            readItemValue();
            return;
        }

        if (shorthand)
            stringKey(name, start, keys);
        Operand first = readName(name, start);
        emit(continueExpression(std::move(first), 0, start));
    }

    void readKeyedItem(const Operand& key, const char* start, TableKeys& keys)
    {
        if (key.kind)
            fail(key.at, format("A table key in a data file must be a string, number, integer or boolean, not a %s", key.kind));
        bool number = key.scalar.kind == LuwonScalar::Kind::Number;
        bool valid = number || key.scalar.kind == LuwonScalar::Kind::String || key.scalar.kind == LuwonScalar::Kind::Boolean ||
                     key.scalar.kind == LuwonScalar::Kind::Integer;
        if (number && key.scalar.number != key.scalar.number)
            fail(key.at, "A table key can't be NaN");
        if (!valid)
            fail(key.at, format("A table key in a data file must be a string, number, integer or boolean, not a %s", key.scalar.kindName()));
        // the name table can't hold an empty name or a NUL byte, so those keys go to the handler as they are
        std::string_view text = key.scalar.kind == LuwonScalar::Kind::String ? key.scalar.text() : std::string_view();
        bool nameable = !text.empty() && text.find('\0') == std::string_view::npos;
        if (nameable)
        {
            stringKey(names.getOrAdd(text.data(), text.size()).value, start, keys);
        }
        else
        {
            check(handler.key(key.scalar, start));
        }
        readItemValue();
    }

    // The value of an item of a table, call or bundle, given to the handler
    void readItemValue()
    {
        flushComments();
        Operand value = readExpression();
        emit(value);
    }

    // Gives the handler a value it doesn't hold yet, then the comments read past it
    void emit(const Operand& value)
    {
        if (value.constName)
            check(handler.itemConst(value.constName));
        if (!value.kind)
            check(handler.scalar(value.scalar));
        else if (!value.built)
            check(handler.commit());
        flushComments();
    }

    // Scalars

    // Luwu Integers (rfcs/integers.md): whether the number lexeme is an integer literal. Only an integer's suffix (`int`,
    // `u8`, `i64`, ...) puts an 'i' or a 'u' in a number: hex digits, exponents and base prefixes don't have one.
    static bool isIntegerLiteral(const Lexeme& lexeme)
    {
        size_t length = lexeme.getLength();
        return memchr(lexeme.data, 'i', length) || memchr(lexeme.data, 'u', length);
    }

    // An integer literal, with the minus before it when it's `negated`
    LuwonScalar readInteger(bool negated)
    {
        const Lexeme& lexeme = current();
        const char* start = here();
        std::string_view written(lexeme.data, lexeme.getLength());
        if (written.back() == 'i')
            fail(start, "Luau's 'i' integer suffix isn't allowed in a data file");
        if (!FFlag::DebugLuwuIntegers)
            fail(start, "Integers aren't available in this runtime (FFlag DebugLuwuIntegers)");

        // like the parser, which drops every underscore: `0b1010_u16` is `0b1010u16`
        std::string text = negated ? "-" : "";
        for (char c : written)
        {
            if (c != '_')
                text.push_back(c);
        }

        // reading digits into an integer and writing them back takes time cubic in their count, so the limit comes first.
        // Leading zeros don't count, and a hex, binary or octal literal has at most 64 bits.
        std::string_view significant = text;
        significant.remove_prefix(text.find_first_not_of("-0"));
        checkIntegerDigits(countDigits(significant), start);

        std::string literal;
        check(handler.integer(text, start, literal));
        next();
        return integerScalar(std::move(literal), start);
    }

    void checkIntegerDigits(size_t count, const char* where)
    {
        if (count > kLuwonMaxIntegerDigits)
            fail(where, format("Integers in a data file can't have more than %zu digits", kLuwonMaxIntegerDigits));
    }

    LuwonScalar integerScalar(std::string literal, const char* where)
    {
        checkIntegerDigits(countDigits(literal), where);

        LuwonScalar value;
        value.kind = LuwonScalar::Kind::Integer;
        value.view = keep(std::move(literal));
        return value;
    }

    LuwonScalar readNumber(bool negated = false)
    {
        const Lexeme& lexeme = current();
        if (isIntegerLiteral(lexeme))
            return readInteger(negated);
        LUAU_ASSERT(!negated);

        const char* digits = lexeme.data;
        const char* digitsEnd = digits + lexeme.getLength();
        bool plain = digits < digitsEnd && (digits[0] != '0' || digitsEnd - digits < 2 || (digits[1] != 'x' && digits[1] != 'X' && digits[1] != 'b' && digits[1] != 'B'));
        if (plain && !memchr(digits, '_', digitsEnd - digits) && digitsEnd[-1] != 'i')
        {
            LuwonScalar value;
            value.kind = LuwonScalar::Kind::Number;
            std::from_chars_result parsed = std::from_chars(digits, digitsEnd, value.number);
            if (parsed.ec == std::errc() && parsed.ptr == digitsEnd)
            {
                next();
                return value;
            }
        }

        std::string written;
        written.reserve(lexeme.getLength());
        for (const char* c = lexeme.data; c < lexeme.data + lexeme.getLength(); c++)
        {
            if (*c != '_')
                written.push_back(*c);
        }

        double number = 0.0;
        bool parsed = false;
        const char* text = written.c_str();
        char* end = nullptr;
        bool binary = text[0] == '0' && (text[1] == 'b' || text[1] == 'B') && text[2];
        bool hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X') && text[2];
        if (binary || hex)
        {
            errno = 0;
            unsigned long long value = strtoull(binary ? text + 2 : text, &end, binary ? 2 : 16);
            parsed = *end == 0 && errno != ERANGE;
            number = double(value);
        }
        else
        {
            number = strtod(text, &end);
            parsed = *end == 0;
        }
        if (!parsed)
            fail(here(), "Malformed number");

        next();
        LuwonScalar value;
        value.kind = LuwonScalar::Kind::Number;
        value.number = number;
        return value;
    }

    // A quoted, long or simple interpolated string, its escapes read. One without escapes is a view of the text.
    LuwonScalar readStringScalar()
    {
        const Lexeme& lexeme = current();
        std::string_view raw(lexeme.data, lexeme.getLength());
        bool asWritten = lexeme.type != Lexeme::RawString && raw.find('\\') == std::string_view::npos;
        if (asWritten)
        {
            next();
            return LuwonScalar::viewing(raw);
        }

        return LuwonScalar::viewing(keep(readStringToken()));
    }

    // Keeps a string the reader made for as long as it reads, and gives a view of it
    std::string_view keep(std::string text)
    {
        madeStrings.push_back(std::move(text));
        return madeStrings.back();
    }

    std::string readStringToken()
    {
        const Lexeme& lexeme = current();
        std::string text(lexeme.data, lexeme.getLength());
        if (lexeme.type == Lexeme::RawString)
            Lexer::fixupMultilineString(text);
        else if (!Lexer::fixupQuotedString(text))
            fail(here(), "String literal contains malformed escape sequence");
        next();
        return text;
    }

    LuwonScalar readInterpString()
    {
        const char* start = here();
        std::string text;
        for (;;)
        {
            const Lexeme& part = current();
            bool last = part.type == Lexeme::InterpStringEnd || part.type == Lexeme::InterpStringSimple;
            std::string chunk(part.data, part.getLength());
            if (!Lexer::fixupQuotedString(chunk))
                fail(here(), "Interpolated string literal contains malformed escape sequence");
            text += chunk;
            next();
            if (last)
                break;

            if (current().type == Lexeme::InterpStringMid || current().type == Lexeme::InterpStringEnd)
                fail(here(), "Malformed interpolated string, expected expression inside '{}'");
            if (current().type == Lexeme::BrokenString || current().type == Lexeme::Eof)
                fail(here(), "Malformed interpolated string; did you forget to add a '`'?");

            Operand value = readExpression();
            text += toText(value, "An interpolated string");
            if (current().type == Lexeme::BrokenInterpDoubleBrace)
                fail(here(), "Double braces are not permitted within interpolated strings; did you mean '\\{'?");
            bool continues = current().type == Lexeme::InterpStringMid || current().type == Lexeme::InterpStringEnd;
            if (!continues)
                fail(here(), "Malformed interpolated string; did you forget to add a '`'?");
        }

        return builtString(std::move(text), start);
    }

    LuwonScalar builtString(std::string text, const char* where)
    {
        builtBytes += text.size();
        if (builtBytes > kLuwonMaxBuiltBytes)
            fail(where, format("Strings built in a data file can't add up to more than %zu bytes", kLuwonMaxBuiltBytes));

        return LuwonScalar::viewing(keep(std::move(text)));
    }

    // A string or number as the text `..` and interpolation give it
    std::string toText(const Operand& value, const char* what)
    {
        if (value.kind)
            fail(value.at, format("%s needs strings or numbers, but got a %s", what, value.kind));
        if (value.scalar.kind == LuwonScalar::Kind::String)
            return std::string(value.scalar.text());
        if (value.scalar.kind == LuwonScalar::Kind::Number)
            return formatLuwonNumber(value.scalar.number);
        if (value.scalar.kind == LuwonScalar::Kind::Integer)
        {
            std::string text;
            check(handler.integerText(value.scalar, text));
            return text;
        }
        fail(value.at, format("%s needs strings or numbers, but got a %s", what, value.scalar.kindName()));
    }

    // Luwu Integers (rfcs/integers.md): `a op b` where `a` or `b` is an integer, which the handler computes with the VM.
    // `*` and `^` are checked first, so a chain of consts can't make an int too long to print.
    Operand integerArithmetic(LuwonArithmetic op, const LuwonScalar& a, const LuwonScalar& b, const char* where)
    {
        bool grows = op == LuwonArithmetic::Mul || op == LuwonArithmetic::Pow;
        bool tooLong = grows && a.kind == LuwonScalar::Kind::Integer && b.kind == LuwonScalar::Kind::Integer &&
                       resultDigits(op, a.text(), b.text()) > kLuwonMaxIntegerDigits;
        if (tooLong)
            fail(where, format("Integers in a data file can't have more than %zu digits", kLuwonMaxIntegerDigits));

        LuwonScalar result;
        std::string literal;
        check(handler.arithmetic(op, a, b, where, result, literal));
        if (result.kind == LuwonScalar::Kind::Integer)
            result = integerScalar(std::move(literal), where);
        return scalarOperand(std::move(result), where);
    }

    // About how many digits `a * b` or `a ^ b` has, from the literals. A limit's literal has no digits, and a power of
    // 0, 1 or -1 doesn't grow.
    static size_t resultDigits(LuwonArithmetic op, std::string_view a, std::string_view b)
    {
        double aLog = log10Of(a);
        if (op == LuwonArithmetic::Mul)
            return size_t(aLog + log10Of(b)) + 1;

        bool negativeExponent = b[0] == '-';
        if (aLog == 0.0 || negativeExponent)
            return 0;
        size_t bDigits = countDigits(b);
        if (bDigits > 9)
            return SIZE_MAX;
        double exponent = strtod(std::string(b.substr(0, bDigits)).c_str(), nullptr);
        return size_t(exponent * aLog) + 1;
    }

    // The base 10 logarithm of the magnitude an integer's literal writes, from its leading digits. It's 0 for 0, 1 and a
    // literal without digits.
    static double log10Of(std::string_view literal)
    {
        constexpr size_t kLeadingDigits = 15;
        size_t start = !literal.empty() && literal[0] == '-' ? 1 : 0;
        size_t count = countDigits(literal);
        size_t leading = std::min(count, kLeadingDigits);
        double head = strtod(std::string(literal.substr(start, leading)).c_str(), nullptr);
        if (head < 1.0)
            return 0.0;
        return log10(head) + double(count - leading);
    }

    // The digits a literal starts with, after its minus
    static size_t countDigits(std::string_view literal)
    {
        size_t start = !literal.empty() && literal[0] == '-' ? 1 : 0;
        size_t end = start;
        while (end < literal.size() && isdigit((unsigned char)literal[end]))
            end++;
        return end - start;
    }

    Operand negate(const Operand& operand, const char* where)
    {
        if (!operand.kind && operand.scalar.kind == LuwonScalar::Kind::Integer)
            return integerArithmetic(LuwonArithmetic::Negate, operand.scalar, operand.scalar, where);
        if (!operand.kind && operand.scalar.kind == LuwonScalar::Kind::Number)
        {
            LuwonScalar value = operand.scalar;
            value.number = -value.number;
            return scalarOperand(std::move(value), where);
        }
        if (!operand.kind && operand.scalar.kind == LuwonScalar::Kind::Vector)
        {
            LuwonScalar value = operand.scalar;
            for (float& component : value.vector)
                component = -component;
            return scalarOperand(std::move(value), where);
        }
        const char* kind = operand.kind ? operand.kind : operand.scalar.kindName();
        fail(where, format("'-' needs a number or a vector, but got a %s", kind));
    }

    // The VM's luai_num* macros (`lnumutils.h`)
    static double numberArithmetic(Binary op, double a, double b)
    {
        switch (op)
        {
        case Binary::Add:
            return a + b;
        case Binary::Sub:
            return a - b;
        case Binary::Mul:
            return a * b;
        case Binary::Div:
            return a / b;
        case Binary::FloorDiv:
            return floor(a / b);
        case Binary::Mod:
            return a - floor(a / b) * b;
        case Binary::Pow:
            return pow(a, b);
        default:
            LUAU_UNREACHABLE();
        }
    }

    static LuwonArithmetic arithmeticOf(Binary op)
    {
        switch (op)
        {
        case Binary::Add:
            return LuwonArithmetic::Add;
        case Binary::Sub:
            return LuwonArithmetic::Sub;
        case Binary::Mul:
            return LuwonArithmetic::Mul;
        case Binary::Div:
            return LuwonArithmetic::Div;
        case Binary::FloorDiv:
            return LuwonArithmetic::FloorDiv;
        case Binary::Mod:
            return LuwonArithmetic::Mod;
        case Binary::Pow:
            return LuwonArithmetic::Pow;
        default:
            LUAU_UNREACHABLE();
        }
    }

    Operand applyBinary(Binary op, const char* written, const Operand& left, const Operand& right, const char* where, const char* opAt)
    {
        if (op == Binary::Concat)
        {
            std::string text = toText(left, "'..'") + toText(right, "'..'");
            return scalarOperand(builtString(std::move(text), where), where);
        }

        const char* leftKind = left.kind ? left.kind : left.scalar.kindName();
        const char* rightKind = right.kind ? right.kind : right.scalar.kindName();
        if (left.kind || right.kind)
            fail(where, format("'%s' needs numbers, but got a %s and a %s", written, leftKind, rightKind));

        const LuwonScalar& a = left.scalar;
        const LuwonScalar& b = right.scalar;
        if (a.kind == LuwonScalar::Kind::Integer || b.kind == LuwonScalar::Kind::Integer)
            return integerArithmetic(arithmeticOf(op), a, b, where);

        bool numbers = a.kind == LuwonScalar::Kind::Number && b.kind == LuwonScalar::Kind::Number;
        if (numbers)
        {
            LuwonScalar value;
            value.kind = LuwonScalar::Kind::Number;
            value.number = numberArithmetic(op, a.number, b.number);
            return scalarOperand(std::move(value), where);
        }

        // The VM's vector arithmetic: `+` and `-` between vectors, and `*`, `/` and `//` between vectors or with a number
        // on either side
        bool leftVector = a.kind == LuwonScalar::Kind::Vector;
        bool rightVector = b.kind == LuwonScalar::Kind::Vector;
        bool leftNumber = a.kind == LuwonScalar::Kind::Number;
        bool rightNumber = b.kind == LuwonScalar::Kind::Number;
        bool scales = op == Binary::Mul || op == Binary::Div || op == Binary::FloorDiv;
        bool adds = op == Binary::Add || op == Binary::Sub;
        bool bothVectors = leftVector && rightVector;
        bool vectorAndNumber = (leftVector && rightNumber) || (leftNumber && rightVector);
        if ((bothVectors && (adds || scales)) || (vectorAndNumber && scales))
        {
            LuwonScalar value;
            value.kind = LuwonScalar::Kind::Vector;
            for (int i = 0; i < 4; i++)
            {
                double x = leftVector ? a.vector[i] : a.number;
                double y = rightVector ? b.vector[i] : b.number;
                value.vector[i] = float(numberArithmetic(op, float(x), float(y)));
            }
            return scalarOperand(std::move(value), where);
        }

        (void)opAt;
        fail(where, format("'%s' needs numbers, but got a %s and a %s", written, leftKind, rightKind));
    }
};

} // namespace Serialization
} // namespace Luau
