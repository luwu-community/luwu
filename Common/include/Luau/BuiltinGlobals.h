// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <string_view>
#include <unordered_set>

namespace Luau
{

// Whether `name` is a global of Luau's base library or one of its libraries. Luwu has them too. Globals that an embedder
// adds aren't included: seal's `p`, Roblox's `game`, or the `luwu` command line tool's `collectgarbage`.
inline bool isLuauGlobal(std::string_view name)
{
    static const std::unordered_set<std::string_view> kGlobals = {
        // the base library
        "assert", "error", "gcinfo", "getfenv", "getmetatable", "ipairs", "next", "newproxy", "pairs", "pcall", "print",
        "rawequal", "rawget", "rawlen", "rawset", "require", "select", "setfenv", "setmetatable", "tonumber", "tostring",
        "type", "typeof", "unpack", "xpcall", "_G", "_VERSION",
        // the libraries
        "bit32", "buffer", "coroutine", "debug", "math", "os", "string", "table", "utf8", "vector",
    };
    return kGlobals.count(name) != 0;
}

// Luwu: whether `name` is a global library, class, or value only Luwu has, such as `collections`. The LuwuOnlyApi lint
// reports it in Luau and Lua modules, and autocomplete doesn't offer it there.
// allow(similar-code): the compiler's isResultLibraryType is about type names in annotations and knows only the result library
inline bool isLuwuOnlyGlobal(std::string_view name)
{
    // Luwu try expressions: options and results
    if (name == "Ok" || name == "Err" || name == "Some" || name == "None" || name == "Option" || name == "Result")
        return true;
    // Luwu structured runtime errors: the error variants and the globals that raise them
    if (name == "Error" || name == "unreachable" || name == "todo")
        return true;
    // Luwu try expressions: `pcall` with the error's object and traceback
    if (name == "rawpcall")
        return true;
    return name == "collections" || name == "bundle" || name == "serialization" || name == "ast";
}

// Whether `name` is a global of the language in a Luwu module
inline bool isBuiltinGlobal(std::string_view name)
{
    // the LuwuOnlyApi lint doesn't report these names, which is why isLuwuOnlyGlobal leaves them out
    bool unreported = name == "none" || name == "class" || name == "integer" || name == "types";
    return unreported || isLuauGlobal(name) || isLuwuOnlyGlobal(name);
}

} // namespace Luau
