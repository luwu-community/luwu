// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Allocator.h"
#include "Luau/Ast.h"
#include "Luau/Location.h"
#include "Luau/DenseHash.h"
#include "Luau/Common.h"

#include <optional>
#include <string_view>
#include <vector>

namespace Luau
{

struct CompileBudget;

struct Lexeme
{
    enum Type
    {
        Eof = 0,

        // 1..255 means actual character values
        Char_END = 256,

        Equal,
        LessEqual,
        GreaterEqual,
        NotEqual,
        Dot2,
        Dot3,
        SkinnyArrow,
        DoubleColon,
        FloorDiv,

        InterpStringBegin,
        InterpStringMid,
        InterpStringEnd,
        // An interpolated string with no expressions (like `x`)
        InterpStringSimple,

        AddAssign,
        SubAssign,
        MulAssign,
        DivAssign,
        FloorDivAssign,
        ModAssign,
        PowAssign,
        ConcatAssign,

        // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `<+`. `<-` syntax: pop's `<-` isn't a lexeme, since
        // `a<-b` is `a < -b`.
        Push,

        RawString,
        QuotedString,
        Number,
        Name,

        Comment,
        BlockComment,

        Attribute,
        AttributeOpen,

        BrokenString,
        BrokenComment,
        BrokenUnicode,
        BrokenInterpDoubleBrace,
        // Luwu: a line pasted from elsewhere that can't be code, which the parser reports and skips (Lexer::readPastedLine).
        // A Markdown code fence, then a git merge conflict's `<<<<<<<`, its `|||||||` or `=======`, and its `>>>>>>>`. The
        // lexeme for `|||||||` or `=======` takes the rest of the conflict through its `>>>>>>>` and is a ConflictMarkerEnd,
        // so only the first side is parsed.
        PastedCodeFence,
        ConflictMarkerStart,
        ConflictMarker,
        ConflictMarkerEnd,
        Error,

        Reserved_BEGIN,
        ReservedAnd = Reserved_BEGIN,
        ReservedBreak,
        ReservedDo,
        ReservedElse,
        ReservedElseif,
        ReservedEnd,
        ReservedFalse,
        ReservedFor,
        ReservedFunction,
        ReservedIf,
        ReservedIn,
        ReservedLocal,
        ReservedNil,
        ReservedNot,
        ReservedOr,
        ReservedRepeat,
        ReservedReturn,
        ReservedThen,
        ReservedTrue,
        ReservedUntil,
        ReservedWhile,
        Reserved_END
    };

    enum struct QuoteStyle
    {
        Single,
        Double,
    };

    Type type;
    Location location;

    // Field declared here, before the union, to ensure that Lexeme size is 32 bytes.
private:
    // length is used to extract a slice from the input buffer.
    // This field is only valid for certain lexeme types which don't duplicate portions of input
    // but instead store a pointer to a location in the input buffer and the length of lexeme.
    unsigned int length;

public:
    union
    {
        const char* data;       // String, Number, Comment
        const char* name;       // Name
        unsigned int codepoint; // BrokenUnicode
    };

    Lexeme(const Location& location, Type type);
    Lexeme(const Location& location, char character);
    Lexeme(const Location& location, Type type, const char* data, size_t size);
    Lexeme(const Location& location, Type type, const char* name);

    unsigned int getLength() const;
    unsigned int getBlockDepth() const;
    QuoteStyle getQuoteStyle() const;

    std::string toString() const;
};

std::string toString(Lexeme::Type type);

template<>
std::optional<Lexeme::Type> fromString<Lexeme::Type>(std::string_view s);

static_assert(sizeof(Lexeme) <= 32, "Size of `Lexeme` struct should be up to 32 bytes.");

class AstNameTable
{
public:
    AstNameTable(Allocator& allocator);

    AstName addStatic(const char* name, Lexeme::Type type = Lexeme::Name);

    std::pair<AstName, Lexeme::Type> getOrAddWithType(const char* name, size_t length);
    std::pair<AstName, Lexeme::Type> getWithType(const char* name, size_t length) const;

    AstName getOrAdd(const char* name, size_t len);
    AstName getOrAdd(const char* name);
    AstName get(const char* name) const;

private:
    struct Entry
    {
        AstName value;
        uint32_t length;
        Lexeme::Type type;

        bool operator==(const Entry& other) const;
    };

    struct EntryHash
    {
        size_t operator()(const Entry& e) const;
    };

    DenseHashSet<Entry, EntryHash> data;

    Allocator& allocator;
};

class Lexer
{
public:
    Lexer(const char* buffer, std::size_t bufferSize, AstNameTable& names, Position startPosition = {0, 0});

    void setSkipComments(bool skip);
    void setReadNames(bool read);
    // Luwu: every token lexed spends a unit of `budget`, and copies of the lexer share it. A stop raises a ParseError.
    void setBudget(CompileBudget* budget);
    // Luwu Unicode Identifiers (rfcs/unicode-identifiers.md): names may use XID_Start and XID_Continue characters.
    void setUnicodeNames(bool allow);

    const Location& previousLocation() const
    {
        return prevLocation;
    }

    const Lexeme& next();
    const Lexeme& next(bool skipComments, bool updatePrevLocation);
    void nextline();

    Lexeme lookahead();
    // Luwu: the lexeme after lookahead(), and the one after that, for the few places one token of lookahead can't decide.
    Lexeme lookaheadSecond();
    Lexeme lookaheadThird();

    const Lexeme& current() const
    {
        return lexeme;
    }

    // Luwu Negation Types: turns the current `~=` into its `=`, for a parser that has read the `~`
    void splitNotEqual();

    static bool isReserved(const std::string& word);

    static bool fixupQuotedString(std::string& data);
    static void fixupMultilineString(std::string& data);

    unsigned int getOffset() const
    {
        return offset;
    }

    enum class BraceType
    {
        InterpolatedString,
        Normal
    };

    std::optional<Lexer::BraceType> peekBraceStackTop();

    // Luwu: the offset of `position` in the buffer. It counts lines from the current one, so call it only for errors.
    std::size_t offsetOf(Position position) const;
    // Luwu: the source between two offsets, up to the end of the buffer
    std::string_view source(std::size_t begin, std::size_t end) const;

private:
    // Luwu: the lexeme `count` lexemes after the current one, for count >= 2 (lookahead() is the fast path for 1)
    Lexeme lookaheadBy(unsigned int count);

    char peekch() const;
    char peekch(unsigned int lookahead) const;

    Position position() const;

    // consume() assumes current character is not a newline for performance; when that is not known, consumeAny() should be used instead.
    void consume();
    void consumeAny();

    Lexeme readCommentBody();

    // Given a sequence [===[ or ]===], returns:
    // 1. number of equal signs (or 0 if none present) between the brackets
    // 2. -1 if this is not a long comment/string separator
    // 3. -N if this is a malformed separator
    // Does *not* consume the closing brace.
    int skipLongSeparator();

    Lexeme readLongString(const Position& start, int sep, Lexeme::Type ok, Lexeme::Type broken);
    Lexeme readQuotedString();

    Lexeme readInterpolatedStringBegin();
    Lexeme readInterpolatedStringSection(Position start, Lexeme::Type formatType, Lexeme::Type endType);

    void readBackslashInString();

    std::pair<AstName, Lexeme::Type> readName();
    size_t unicodeNameCharSize(bool start) const;

    Lexeme readNumber(const Position& start, unsigned int startOffset);

    Lexeme readUtf8Error();
    std::optional<Lexeme::Type> pastedLineType() const;
    bool conflictMarkerAt(std::size_t at, char ch) const;
    unsigned int conflictEndOffset() const;
    bool conflictStartsBefore() const;
    Lexeme readNext();

    const char* buffer;
    std::size_t bufferSize;

    unsigned int offset;

    unsigned int line;
    unsigned int lineOffset;

    Lexeme lexeme;

    Location prevLocation;

    AstNameTable& names;

    bool skipComments;
    bool readNames;
    bool unicodeNames;

    std::vector<BraceType> braceStack;

    // Luwu: the token lookahead() read and where the lexer is after it. The parser asks about the same token several times
    // and then moves to it, and this way it's read once.
    struct Peeked
    {
        Lexeme lexeme;
        unsigned int offset;
        unsigned int line;
        unsigned int lineOffset;
        // Whether comments were skipped to get to the token
        bool skippedComments;
        // What the token did to braceStack: -1 closed a brace, 1 opened `openedBrace` and 0 left the stack as it was
        int braceChange;
        BraceType openedBrace;
    };

    std::optional<Peeked> peeked;

    static bool isSkippableComment(const Lexeme& lexeme)
    {
        return lexeme.type == Lexeme::Comment || lexeme.type == Lexeme::BlockComment;
    }

    void moveToPeeked();

    CompileBudget* budget = nullptr;

    // Luwu: the offset of the first `<<<<<<<` line, or bufferSize when there's none. conflictStartsBefore finds it once
    // instead of rescanning the buffer for every `>>>>>>>` line.
    mutable std::optional<std::size_t> firstConflictStart;

    // Luwu: the last forward scan for the `>>>>>>>` that ends a conflict (conflictEndOffset). Scans from any offset in
    // [from, stop] stop at the same line and give the same result.
    struct ConflictEndScan
    {
        std::size_t from = 0;
        std::size_t stop = 0;
        unsigned int end = 0;
    };
    mutable std::optional<ConflictEndScan> lastConflictEndScan;
};

inline bool isSpace(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
}

} // namespace Luau
