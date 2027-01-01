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
    {"mininteger", "Write 'integer.i64.min' instead of Lua 5.3's 'math.mininteger'"},
    {"maxinteger", "Write 'integer.i64.max' instead of Lua 5.3's 'math.maxinteger'"},
    {"tointeger", "Write 'integer.cast(x, integer.i64)' instead of Lua 5.3's 'math.tointeger(x)'. 'integer.cast' raises an error where 'math.tointeger' gives nil"},
    {"type", "Use 'typeof' instead of Lua 5.3's 'math.type': 'typeof' gives an integer's mode ('i64', 'int', ...) or 'number'"},
    {"ult", "Compare 'u64' integers with '<' instead of calling Lua 5.3's 'math.ult'"},
};

// Each function of Luau 0.730's integer library that Luwu's library lacks, and what to write instead
const LuaIntegerName kLuauIntegerNames[] = {
    {"create", "Write 'integer.cast(x, integer.i64)' instead of Luau's 'integer.create(x)'. 'integer.cast' raises an error where 'integer.create' gives nil"},
    {"fromstring", "Write 'integer.cast(text, integer.i64)' instead of Luau's 'integer.fromstring(text)'. 'integer.cast' raises an error where 'integer.fromstring' gives nil"},
    {"neg", "Write '-a' instead of Luau's 'integer.neg(a)'"},
    {"add", "Write 'a + b' instead of Luau's 'integer.add(a, b)'"},
    {"sub", "Write 'a - b' instead of Luau's 'integer.sub(a, b)'"},
    {"mul", "Write 'a * b' instead of Luau's 'integer.mul(a, b)'"},
    {"div", "Write 'a / b' instead of Luau's 'integer.div(a, b)'"},
    {"idiv", "Write 'a // b' instead of Luau's 'integer.idiv(a, b)'"},
    {"mod", "Write 'a % b' instead of Luau's 'integer.mod(a, b)'"},
    {"rem", "Write 'a - (a / b) * b' instead of Luau's 'integer.rem(a, b)'"},
    {"udiv", "Divide 'u64' integers with '/' instead of calling Luau's 'integer.udiv'"},
    {"urem", "Take the remainder of 'u64' integers with '%' instead of calling Luau's 'integer.urem'"},
    {"lt", "Write 'a < b' instead of Luau's 'integer.lt(a, b)'"},
    {"le", "Write 'a <= b' instead of Luau's 'integer.le(a, b)'"},
    {"gt", "Write 'a > b' instead of Luau's 'integer.gt(a, b)'"},
    {"ge", "Write 'a >= b' instead of Luau's 'integer.ge(a, b)'"},
    {"ult", "Compare 'u64' integers with '<' instead of calling Luau's 'integer.ult'"},
    {"ule", "Compare 'u64' integers with '<=' instead of calling Luau's 'integer.ule'"},
    {"ugt", "Compare 'u64' integers with '>' instead of calling Luau's 'integer.ugt'"},
    {"uge", "Compare 'u64' integers with '>=' instead of calling Luau's 'integer.uge'"},
    {"arshift", "Use 'integer.rshift' instead of Luau's 'integer.arshift': it keeps the sign of a signed integer"},
    {"maxsigned", "Write 'integer.i64.max' instead of Luau's 'integer.maxsigned'"},
    {"minsigned", "Write 'integer.i64.min' instead of Luau's 'integer.minsigned'"},
};

const LuaIntegerName* findLuauIntegerName(const std::string& name)
{
    for (const LuaIntegerName& entry : kLuauIntegerNames)
    {
        if (name == std::string("integer.") + entry.member)
            return &entry;
    }
    return nullptr;
}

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

// `math.type` or `integer.add` as written, when the library is the global one. A local named `math` or `integer` isn't the library, and gets no message.
static std::optional<std::string> globalMemberName(const AstExprIndexName* node, const char* library)
{
    if (node->op != '.')
        return std::nullopt;

    const AstExprGlobal* global = node->expr->as<AstExprGlobal>();
    if (!global || global->name != library)
        return std::nullopt;

    return std::string(library) + "." + node->index.value;
}

std::optional<std::string> luaIntegerName(const AstExprIndexName* node)
{
    std::optional<std::string> name = globalMemberName(node, "math");
    if (!name || !findLuaIntegerName(*name))
        return std::nullopt;
    return name;
}

std::optional<std::string> removedLuauIntegerName(const AstExprIndexName* node)
{
    std::optional<std::string> name = globalMemberName(node, "integer");
    if (!name || !findLuauIntegerName(*name))
        return std::nullopt;
    return name;
}

std::string luaIntegerUseMessage(Language language, const std::string& name)
{
    // Luwu removed Luau's integer library from Luau modules as well as Luwu modules: both get one message
    if (const LuaIntegerName* removed = findLuauIntegerName(name))
        return removed->luwuMessage;

    if (language == Language::Lua)
        return "Luwu typechecking doesn't support Lua integers";
    if (language == Language::Luau)
        return "Luau (based on Lua 5.1) doesn't support Lua 5.3's integers";

    const LuaIntegerName* entry = findLuaIntegerName(name);
    return entry ? entry->luwuMessage : "Luwu typechecking doesn't support Lua integers";
}

} // namespace Luau
