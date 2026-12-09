// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/LuwonNotation.h"

#include <charconv>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string_view>

namespace Luau
{
namespace Serialization
{

// Lays out a number's digits the way the VM's `luai_num2str` does (`lnumprint.cpp`). The digits come from the shortest
// `%e` precision that reads back as the same number: the shortest digits Schubfach gives the VM.
std::string formatLuwonNumber(double number)
{
    if (isinf(number))
        return number < 0 ? "-inf" : "inf";
    if (isnan(number))
        return "nan";
    std::string result;
    appendLuwonNumber(result, number);
    return result;
}

void appendLuwonNumber(std::string& out, double number)
{
    if (number == 0.0)
    {
        out += signbit(number) ? "-0" : "0";
        return;
    }

    // Whole numbers below 2^53 print as their digits; the range check runs first, since converting a double past
    // int64_t's range is undefined behavior
    char buffer[32];
    if (fabs(number) < 9007199254740992.0 && number == double(int64_t(number)))
    {
        std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), int64_t(number));
        out.append(buffer, result.ptr);
        return;
    }

    // The shortest digits that read back as `number`, as "-d.ddde+XX"
    std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), number, std::chars_format::scientific);
    std::string_view text(buffer, size_t(result.ptr - buffer));
    bool negative = text[0] == '-';
    size_t e = text.find('e');
    char digits[24];
    int declen = 0;
    for (size_t i = negative ? 1 : 0; i < e; i++)
    {
        if (text[i] != '.')
            digits[declen++] = text[i];
    }
    int exponent = atoi(std::string(text.substr(e + 1)).c_str());
    while (declen > 1 && digits[declen - 1] == '0')
        declen--;

    if (negative)
        out.push_back('-');

    int dot = exponent + 1;
    if (dot >= -5 && dot <= 21)
    {
        if (dot <= 0)
        {
            out += "0.";
            out.append(size_t(-dot), '0');
            out.append(digits, size_t(declen));
        }
        else if (dot >= declen)
        {
            out.append(digits, size_t(declen));
            out.append(size_t(dot - declen), '0');
        }
        else
        {
            out.append(digits, size_t(dot));
            out.push_back('.');
            out.append(digits + dot, size_t(declen - dot));
        }
        return;
    }

    out.push_back(digits[0]);
    if (declen > 1)
    {
        out.push_back('.');
        out.append(digits + 1, size_t(declen - 1));
    }

    int printed = dot - 1;
    out += printed < 0 ? "e-" : "e+";
    int magnitude = printed < 0 ? -printed : printed;
    if (magnitude < 10)
        out.push_back('0');
    out += std::to_string(magnitude);
}

// How many `=` the long bracket that opens a block comment has, or -1 when `text` is a line comment
static int blockCommentLevel(const std::string& text)
{
    if (text.compare(0, 3, "--[") != 0)
        return -1;

    size_t i = 3;
    while (i < text.size() && text[i] == '=')
        i++;

    return i < text.size() && text[i] == '[' ? int(i - 3) : -1;
}

bool isWholeLuwonComment(const std::string& text)
{
    if (text.compare(0, 2, "--") != 0 || text.find('\0') != std::string::npos)
        return false;

    int level = blockCommentLevel(text);
    if (level < 0)
        return text.find_first_of("\r\n") == std::string::npos;

    std::string closer = "]" + std::string(size_t(level), '=') + "]";
    size_t closes = text.find(closer, size_t(level) + 4);
    return closes != std::string::npos && closes + closer.size() == text.size();
}

} // namespace Serialization
} // namespace Luau
