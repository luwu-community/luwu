// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/LuaIntegers.h"

namespace Luau
{

namespace
{

// Each of Lua 5.3's integer names, and what a Luwu module writes instead
struct LuaIntegerName
{
    const char* member;
    const char* luwuMessage;
};

const LuaIntegerName kLuaIntegerNames[] = {
    {"mininteger", "Write 'integer.i64.min' instead of 'math.mininteger', which is Lua 5.3's"},
    {"maxinteger", "Write 'integer.i64.max' instead of 'math.maxinteger', which is Lua 5.3's"},
    {"tointeger", "Write 'integer.cast(x, integer.i64)' instead of 'math.tointeger(x)', which is Lua 5.3's; it raises where Lua's gives nil"},
    {"type", "Use 'typeof' instead of 'math.type', which is Lua 5.3's: it gives an integer's mode ('i64', 'int', ...) or 'number'"},
    {"ult", "Compare 'u64' integers with '<' instead of calling 'math.ult', which is Lua 5.3's"},
};

const LuaIntegerName* findLuaIntegerName(const std::string& name)
{
    for (const LuaIntegerName& entry : kLuaIntegerNames)
    {
        if (name == std::string("math.") + entry.member)
            return &entry;
    }
    return nullptr;
}

} // namespace

std::optional<std::string> luaIntegerName(const AstExprIndexName* node)
{
    if (node->op != '.')
        return std::nullopt;

    // a local named `math` is the module's own
    const AstExprGlobal* math = node->expr->as<AstExprGlobal>();
    if (!math || math->name != "math")
        return std::nullopt;

    std::string name = std::string("math.") + node->index.value;
    if (!findLuaIntegerName(name))
        return std::nullopt;
    return name;
}

std::string luaIntegerUseMessage(Language language, const std::string& name)
{
    if (language == Language::Lua)
        return "Luwu typechecking doesn't support Lua integers";
    if (language == Language::Luau)
        return "Luau (based on Lua 5.1) doesn't support Lua 5.3's integers";

    const LuaIntegerName* entry = findLuaIntegerName(name);
    return entry ? entry->luwuMessage : "Luwu typechecking doesn't support Lua integers";
}

} // namespace Luau
