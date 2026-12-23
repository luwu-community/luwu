// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Parser.h"

#include "doctest.h"

#include <optional>
#include <string>

// Luwu: the offset of `position` in `source`
inline size_t offsetInSource(const std::string& source, Luau::Position position)
{
    size_t offset = 0;
    for (unsigned int line = 0; line < position.line; ++line)
        offset = source.find('\n', offset) + 1;
    return offset + position.column;
}

// Luwu: `source` with the edit of the first parse error fix called `title`, and nothing when no error has that fix
inline std::optional<std::string> applyParseFix(const std::string& source, const std::string& title, const Luau::ParseOptions& options = {})
{
    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseResult result = Luau::Parser::parse(source.c_str(), source.size(), names, allocator, options);

    for (const Luau::ParseError& error : result.errors)
    {
        for (const Luau::ParseError::Fix& fix : error.getFixes())
        {
            if (fix.title != title)
                continue;

            size_t begin = offsetInSource(source, fix.range.begin);
            size_t end = offsetInSource(source, fix.range.end);
            std::string fixed = source;
            return fixed.replace(begin, end - begin, fix.replacement);
        }
    }
    return std::nullopt;
}

// Luwu: checks that a parse error in `source` has the fix `title` (ParseError::Fix), that the fix turns `source` into
// `expected`, and that `expected` parses
inline void checkParseFix(const std::string& title, const std::string& source, const std::string& expected, const Luau::ParseOptions& options = {})
{
    INFO("fix: ", title, "\nsource:\n", source);
    CHECK_EQ(applyParseFix(source, title, options).value_or("no error has this fix"), expected);

    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseResult result = Luau::Parser::parse(expected.c_str(), expected.size(), names, allocator, options);
    CHECK_MESSAGE(result.errors.empty(), "the fixed code doesn't parse: ", result.errors.empty() ? "" : result.errors[0].getMessage());
}
