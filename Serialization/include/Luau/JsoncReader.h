// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <charconv>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <string_view>

// Luwu Serialization (rfcs/serialization.md): a JSONC reader (JSON with `//` and `/* */` comments and trailing commas)
// that reports what it reads to a handler, with no VM and no allocation besides the scratch buffer for escaped strings.
// `serialization.Json` pushes values onto the Lua stack with it, and Config reads `.luaurc` files with it.
//
// A handler has these functions, each returning false to stop reading, and `problem()` saying why:
//
//     bool beginArray();             bool endArray();
//     bool beginObject();            bool key(std::string_view key);    bool endObject();
//     bool string(std::string_view value);    bool number(double value);    bool boolean(bool value);    bool null();
//     bool comment(std::string_view text, bool ownLine);    const char* problem();
//
// `comment` gets each comment with its `//` or `/* */`, and whether nothing but space comes before it on its line.

namespace Luau
{
namespace Serialization
{

// How deep arrays and objects may nest. It bounds the C stack the reader uses.
constexpr int kJsonMaxDepth = 512;

template<typename Handler>
class JsoncReader
{
public:
    // `strict` reads plain JSON, refusing comments and trailing commas
    JsoncReader(Handler& handler, const char* text, size_t size, bool strict = false)
        : handler(handler)
        , begin(text)
        , at(text)
        , end(text + size)
        , strict(strict)
    {
    }

    // Reads the whole text, which holds one value. Returns false when the text is wrong or the handler stopped.
    bool read()
    {
        if (!skipSpace() || !readValue(0) || !skipSpace())
            return false;

        if (at != end)
            return fail("expected the end of the text after the value");
        return true;
    }

    // Where in the text the reader is
    const char* position() const
    {
        return at;
    }

    // Why reading stopped, and where
    const char* problem = nullptr;
    const char* problemAt = nullptr;

    // The line and column (both from 1) of `problemAt`
    void problemPosition(int& line, int& column) const
    {
        line = 1;
        const char* lineStart = begin;
        for (const char* c = begin; c < problemAt; c++)
        {
            if (*c == '\n')
            {
                line++;
                lineStart = c + 1;
            }
        }
        column = int(problemAt - lineStart) + 1;
    }

private:
    Handler& handler;
    const char* begin;
    const char* at;
    const char* end;
    bool strict;
    std::string scratch;
    // The string readString read: a view of the text, or of `scratch` when it had escapes
    std::string_view text;

    bool fail(const char* message)
    {
        problem = message;
        problemAt = at;
        return false;
    }

    // Records the handler's reason for stopping
    bool handled(bool ok)
    {
        if (!ok)
            return fail(handler.problem());
        return true;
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
            else if (c == '/' && strict && at + 1 < end && (at[1] == '/' || at[1] == '*'))
            {
                return fail("JSON has no comments; remove this one, or read the text as JSONC");
            }
            else if (c == '/' && at + 1 < end && at[1] == '/')
            {
                const char* start = at;
                while (at < end && *at != '\n' && *at != '\r')
                    at++;
                if (!handled(handler.comment(std::string_view(start, size_t(at - start)), startsLine(start))))
                    return false;
            }
            else if (c == '/' && at + 1 < end && at[1] == '*')
            {
                const char* start = at;
                const char* close = at + 2;
                while (close + 1 < end && !(close[0] == '*' && close[1] == '/'))
                    close++;
                if (close + 1 >= end)
                    return fail("a /* comment isn't closed");
                at = close + 2;
                if (!handled(handler.comment(std::string_view(start, size_t(at - start)), startsLine(start))))
                    return false;
            }
            else
            {
                break;
            }
        }
        return true;
    }

    // Whether only spaces and tabs come before `position` on its line
    bool startsLine(const char* position) const
    {
        for (const char* c = position; c > begin; c--)
        {
            char before = c[-1];
            if (before == '\n' || before == '\r')
                return true;
            if (before != ' ' && before != '\t')
                return false;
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
            if (!readString())
                return false;
            return handled(handler.string(text));
        case 't':
            return expectLiteral("true", 4) && handled(handler.boolean(true));
        case 'f':
            return expectLiteral("false", 5) && handled(handler.boolean(false));
        case 'n':
            return expectLiteral("null", 4) && handled(handler.null());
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
            return handled(handler.number(negative ? -double(value) : double(value)));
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

        return handled(handler.number(value));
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

        const char* escape = at - 2;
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

        // The text is UTF-8, which has no encoding for half of a UTF-16 surrogate pair
        bool loneSurrogate = codepoint >= 0xD800 && codepoint <= 0xDFFF;
        if (loneSurrogate)
        {
            at = escape;
            return fail("a lone surrogate isn't a character; escape a character past U+FFFF as a pair, like \\uD83D\\uDE00");
        }

        appendUtf8(codepoint);
        return true;
    }

    // Reads the string at `at`, which starts with its opening quote, into `text`
    bool readString()
    {
        at++;
        const char* start = at;
        while (at < end && *at != '"' && *at != '\\' && (unsigned char)*at >= 0x20)
            at++;

        if (at < end && *at == '"')
        {
            text = std::string_view(start, size_t(at - start));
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
                text = std::string_view(scratch.data(), scratch.size());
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

    // Skips the space after an item, and the comma that separates it from the next, or fails unless `close` follows
    bool afterItem(char close, const char* message)
    {
        if (!skipSpace())
            return false;
        if (at < end && *at == ',')
        {
            at++;
            if (!skipSpace())
                return false;
            if (strict && at < end && *at == close)
                return fail("JSON has no trailing commas; remove the comma before this, or read the text as JSONC");
            return true;
        }
        if (at < end && *at != close)
            return fail(message);
        return true;
    }

    bool readArray(int depth)
    {
        if (depth > kJsonMaxDepth)
            return fail("the text nests arrays and objects too deeply to read");

        at++;
        if (!handled(handler.beginArray()) || !skipSpace())
            return false;

        while (at < end && *at != ']')
        {
            if (!readValue(depth) || !afterItem(']', "expected ',' or ']' after an array item"))
                return false;
        }

        if (at == end)
            return fail("an array isn't closed with ']'");
        at++;
        return handled(handler.endArray());
    }

    bool readObject(int depth)
    {
        if (depth > kJsonMaxDepth)
            return fail("the text nests arrays and objects too deeply to read");

        at++;
        if (!handled(handler.beginObject()) || !skipSpace())
            return false;

        while (at < end && *at != '}')
        {
            if (*at != '"')
                return fail("expected a key in double quotes");
            if (!readString() || !handled(handler.key(text)))
                return false;

            if (!skipSpace())
                return false;
            if (at == end || *at != ':')
                return fail("expected ':' after a key");
            at++;

            if (!skipSpace() || !readValue(depth) || !afterItem('}', "expected ',' or '}' after an object's entry"))
                return false;
        }

        if (at == end)
            return fail("an object isn't closed with '}'");
        at++;
        return handled(handler.endObject());
    }
};

} // namespace Serialization
} // namespace Luau
