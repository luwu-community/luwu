// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <string.h>

// Luwu runtime types library: `types` names two libraries. In a type function it builds and reads types, and at runtime
// it holds the values `v.type` gives. Each library looks up the other's names here, so reading one of them raises an
// error saying where the name works instead of giving nil. Names both libraries have (`types.number`) aren't listed.
namespace Luau
{

// Whether only the type function `types` library has `name`
inline bool isTypeFunctionTypesName(const char* name)
{
    static const char* const names[] = {
        "unknown",
        "never",
        "any",
        "none",
        "integer",
        "singleton",
        "negationof",
        "unionof",
        "intersectionof",
        "optional",
        "newtable",
        "newfunction",
        "copy",
        "generic",
        "error",
        "newclass",
        "newtrait",
        "format",
        "raises",
    };

    for (const char* candidate : names)
    {
        if (strcmp(candidate, name) == 0)
            return true;
    }
    return false;
}

// Whether only the runtime `types` library has `name`
inline bool isRuntimeTypesName(const char* name)
{
    static const char* const names[] = {
        "lightuserdata",
        "vector",
        "table",
        "function",
        "userdata",
        "class",
        "register",
        "definitions",
        "analyze",
        "at",
        "completions",
        "modules",
    };

    for (const char* candidate : names)
    {
        if (strcmp(candidate, name) == 0)
            return true;
    }
    return false;
}

} // namespace Luau
