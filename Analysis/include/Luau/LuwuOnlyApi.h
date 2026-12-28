// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/TypesLibraryNames.h"

#include <string>
#include <string_view>

namespace Luau
{

// Luwu Integers (rfcs/integers.md): the members of the `integer` library upstream Luau 0.730's didn't have
inline bool isLuwuOnlyIntegerMember(std::string_view member)
{
    static const std::string_view kMembers[] = {
        "Mode", "dynamic", "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "suffixes", "cast", "mode", "isbig", "signum", "sadd",
        "ssub", "smul", "cadd", "csub", "cmul", "cdiv", "pow", "spow", "cpow", "sqrt", "log2", "log10", "popcount",
    };
    for (std::string_view name : kMembers)
    {
        if (member == name)
            return true;
    }
    return false;
}

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): `buffer.pack*` and `buffer.unpack*` for each number format
inline bool isBatchedBufferMember(std::string_view member)
{
    for (std::string_view format : {"i8", "u8", "i16", "u16", "i32", "u32", "f32", "f64"})
    {
        bool endsWithFormat = member.size() > format.size() && member.substr(member.size() - format.size()) == format;
        if (!endsWithFormat)
            continue;

        std::string_view verb = member.substr(0, member.size() - format.size());
        return verb == "pack" || verb == "unpack";
    }
    return false;
}

// Luwu: whether `library.member` is a member Luwu adds to a library upstream Luau also has (`table.discard`, `class.of`). A
// Luau or Lua module can't use one: the LuwuOnlyApi lint reports it there, and autocomplete doesn't offer it. A string
// method (`s:startswith`) is a member of `string`. Every Luwu-only API goes here when it's added.
inline bool isLuwuOnlyMember(std::string_view library, std::string_view member)
{
    // Upstream's `class` library has `isinstance` too, and `classof` where Luwu has `of`
    if (library == "class")
        return member == "of" || member == "name" || member == "implements" || member == "fields" || member == "members" || member == "member" ||
               member == "Member" || member == "Opaque" || member == "parent" || member == "children" || member == "path" ||
               member == "Path" || member == "traits";
    if (library == "table")
        return member == "discard";
    // Luwu Math Extensions (rfcs/math-extensions.md)
    if (library == "math")
        return member == "inf" || member == "epsilon" || member == "exactlimit" || member == "isclose" || member == "ulp";
    if (library == "vector")
        return member == "ulp";
    if (library == "buffer" && isBatchedBufferMember(member))
        return true;
    if (library == "buffer")
        return member == "isfrozen" || member == "order" || member == "equals";
    // Luwu String Extensions (rfcs/string-extensions.md)
    if (library == "string")
        return member == "trim" || member == "trimstart" || member == "trimend" || member == "cutstart" || member == "cutend" ||
               member == "startswith" || member == "endswith" || member == "contains" || member == "replace" || member == "text";
    // Luwu runtime types library: the runtime `types` library's members that type functions' `types` lacks, and
    // `debug.fflags`. Luwu try expressions: `debug.rescue`
    if (library == "types" && isRuntimeTypesName(std::string(member).c_str()))
        return true;
    if (library == "debug")
        return member == "fflags" || member == "rescue";
    // Luwu try expressions
    if (library == "types")
        return member == "raises";
    // Luwu Integers (rfcs/integers.md): the members upstream Luau 0.730's `integer` library didn't have
    if (library == "integer")
        return isLuwuOnlyIntegerMember(member);
    return false;
}

// Luwu: whether `name` is a global library, class or value only Luwu has, such as `collections`. The LuwuOnlyApi lint
// reports it in Luau and Lua modules, and autocomplete doesn't offer it there.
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

} // namespace Luau
