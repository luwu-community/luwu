// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/LuwonJsonCommand.h"

#include "Luau/Common.h"
#include "Luau/FileUtils.h"

#include "lua.h"
#include "lualib.h"
#include "luwuserialization.h"

#include <stdio.h>
#include <string.h>

LUAU_FASTFLAG(DebugLuwuSerialization)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuNonePrimitive)

enum class LuwonJsonConversion
{
    ToJson,
    ToLuwon,
};

static std::optional<LuwonJsonConversion> conversionOf(const char* arg)
{
    if (strcmp(arg, "--json") == 0 || strcmp(arg, "--luwon-to-json") == 0)
        return LuwonJsonConversion::ToJson;
    if (strcmp(arg, "--luwon") == 0 || strcmp(arg, "--json-to-luwon") == 0)
        return LuwonJsonConversion::ToLuwon;
    return std::nullopt;
}

// Calls `serialization.<format>.<function>` with the value on top and an options table, leaving its result or error on top.
// Returns whether it succeeded.
static bool callFormat(lua_State* L, const char* format, const char* function, bool pretty)
{
    int value = lua_gettop(L);
    lua_getglobal(L, "serialization");
    lua_getfield(L, -1, format);
    lua_getfield(L, -1, function);
    lua_pushvalue(L, value);
    lua_createtable(L, 0, 1);
    if (pretty)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "pretty");
    }
    bool ok = lua_pcall(L, 2, 1, 0) == LUA_OK;
    lua_replace(L, value);
    lua_settop(L, value);
    return ok;
}

std::optional<int> runLuwonJsonCommand(int argc, char** argv)
{
    std::optional<LuwonJsonConversion> conversion;
    const char* option = nullptr;
    const char* input = nullptr;
    for (int i = 1; i < argc; i++)
    {
        if (std::optional<LuwonJsonConversion> asked = conversionOf(argv[i]))
        {
            conversion = asked;
            option = argv[i];
        }
        else if (!input && (argv[i][0] != '-' || strcmp(argv[i], "-") == 0))
            input = argv[i];
    }

    if (!conversion)
        return std::nullopt;

    if (!input)
    {
        fprintf(stderr, "%s needs a file to read, or - to read stdin\n", option);
        return 1;
    }

    bool fromStdin = strcmp(input, "-") == 0;
    std::optional<std::string> source = fromStdin ? readStdin() : readFile(input);
    if (!source)
    {
        fprintf(stderr, "Couldn't read %s\n", input);
        return 1;
    }

    // Luwu Serialization (rfcs/serialization.md): the conversion is the `serialization` library's decode and encode, which
    // need these features whatever flags the command line sets after it
    FFlag::DebugLuwuSerialization.value = true;
    FFlag::LuwuClasses.value = true;
    FFlag::LuwuTraits.value = true;
    FFlag::LuwuNonePrimitive.value = true;

    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_pop(L, luaopen_serialization(L));

    bool toLuwon = *conversion == LuwonJsonConversion::ToLuwon;
    lua_pushlstring(L, source->data(), source->size());
    bool converted = callFormat(L, toLuwon ? "Jsonc" : "Luwon", "decode", false) && callFormat(L, toLuwon ? "Luwon" : "Json", "encode", true);

    size_t length = 0;
    const char* text = lua_tolstring(L, -1, &length);
    const char* name = fromStdin ? "stdin" : input;
    if (!converted)
    {
        fprintf(stderr, "%s: %s\n", name, text ? text : "the conversion failed");
    }
    else
    {
        fwrite(text, 1, length, stdout);
        if (!toLuwon)
            fputc('\n', stdout);
    }

    lua_close(L);
    return converted ? 0 : 1;
}
