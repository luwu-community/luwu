// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/ParseOptions.h"

#include <optional>
#include <string>

namespace Luau
{

// Luwu Integers (rfcs/integers.md): the name `node` reads when it's one of Lua 5.3's integer functions and constants
// (`math.tointeger`, `math.maxinteger`, ...), which neither Luau nor Luwu has, or nullopt
std::optional<std::string> luaIntegerName(const AstExprIndexName* node);

// Luwu Integers (rfcs/integers.md): what to say about the Lua 5.3 integer name `name` in a module of `language`. A Luwu
// module is told what to write instead.
// `integer.add` and the other names of Luau 0.730's integer library that Luwu's library lacks, or nullopt
std::optional<std::string> removedLuauIntegerName(const AstExprIndexName* node);

std::string luaIntegerUseMessage(Language language, const std::string& name);

} // namespace Luau
